/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "chipset.h"
#include "rtq3700.h"

#ifdef CONFIG_AP_PWRSEQ_DRIVER
#include <ap_power/ap_pwrseq_sm.h>
#endif

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/byteorder.h>

LOG_MODULE_REGISTER(imvp_rtq3700, LOG_LEVEL_INF);

#define DT_DRV_COMPAT richtek_rtq3700

#define RTQ3700_PAGE_INVALID 0xFF

#define RTQ3700_LAST_REGISTER 0xFF

/* Longest NVM entry exported by the design tool is a 10-byte block write. */
#define RTQ3700_MAX_WRITE_BYTES 16

/*
 * Retry transient I2C write NACKs. The RTQ3700 can NACK the first accesses
 * right after the S5 rail comes up while it finishes power-up / NVM loading.
 */
#define RTQ3700_I2C_WRITE_RETRIES 3

/*
 * Retry budget for the NVM programming flow chart (Richtek RTQ3700 NVM
 * Programming Guide):
 *  - step 10 waits up to 3 x 100 ms for PGM_DONE before reporting Fault 4;
 *  - steps 3 and 13 poll the NVM status with the default 1 ms cadence;
 *  - step 14 restarts from step 7 up to 3 times before reporting Fault 6.
 */
#define RTQ3700_UPDATE_ATTEMPTS 3
#define RTQ3700_PGM_RETRIES 3
#define RTQ3700_PGM_RETRY_MS 100
#define RTQ3700_STATUS_RETRIES 100
#define RTQ3700_STATUS_RETRY_MS 1

/* Upper bound for the AP to reach S5 or deeper before the update starts. */
#define RTQ3700_SHUTDOWN_TIMEOUT_MS 1000
#define RTQ3700_SHUTDOWN_POLL_MS 50

BUILD_ASSERT(DT_NUM_INST_STATUS_OKAY(DT_DRV_COMPAT) == 1,
	     "only one 'richtek,rtq3700' compatible node may be present");

/*
 * The NVM update flow and its data are only built when they can be reached,
 * i.e. through the factory-update hook or the console. With both disabled the
 * image would otherwise leave these symbols unreferenced, which breaks builds
 * that set CONFIG_COMPILER_WARNINGS_AS_ERRORS.
 */
#if defined(CONFIG_IMVP_FACTORY_UPDATE) || defined(CONFIG_IMVP_RTQ3700_CONSOLE)
/* Raw NVM programming stream: repeated [command, byte_count, data...]. */
static const uint8_t raw_data[] = DT_PROP(DT_DRV_INST(0), update_data);
static const uint32_t expected_crc = DT_PROP(DT_DRV_INST(0), update_crc);

/*
 * Page 0 identity/version values from the approval sheet. MFR_REVISION,
 * MFR_CONFIG_ID, MFR_PROJECT_CODE and FW version are all required by the
 * binding so that the step 4 identity checks and the step 5/5-1 version checks
 * always run.
 */
static const uint16_t expected_mfr_revision =
	DT_PROP(DT_DRV_INST(0), mfr_revision);
static const uint16_t expected_mfr_config_id =
	DT_PROP(DT_DRV_INST(0), mfr_config_id);
static const uint16_t expected_mfr_project_code =
	DT_PROP(DT_DRV_INST(0), mfr_project_code);
static const uint16_t expected_fw_version = DT_PROP(DT_DRV_INST(0), fw_version);

/*
 * MFR_FW_VERSION does not hold a real version on an erased/blank NVM. Treat
 * either all-zero or all-ones as "not programmed" so step 5-1 never mistakes a
 * blank part for a newer one and skips programming it.
 */
#define RTQ3700_FW_VERSION_BLANK 0x0000
#define RTQ3700_FW_VERSION_ERASED 0xFFFF

#endif /* CONFIG_IMVP_FACTORY_UPDATE || CONFIG_IMVP_RTQ3700_CONSOLE */

struct rtq3700_data {
	/*
	 * Keep cur_page as the first field: the unit test mirrors the leading
	 * byte of this struct by offset to reset the cached page.
	 */
	uint8_t cur_page;
	struct k_mutex lock;
};

struct rtq3700_config {
	struct i2c_dt_spec i2c;
	struct gpio_dt_spec enable_gpio;
};

static const struct rtq3700_config *rtq3700_config;

static struct rtq3700_data data0 = {
	.cur_page = RTQ3700_PAGE_INVALID,
};

static const struct rtq3700_config config0 = {
	.i2c = I2C_DT_SPEC_INST_GET(0),
	.enable_gpio = GPIO_DT_SPEC_GET(DT_DRV_INST(0), enable_gpios),
};

#if defined(CONFIG_IMVP_FACTORY_UPDATE) || defined(CONFIG_IMVP_RTQ3700_CONSOLE)
static int rtq3700_update(const struct device *dev);

static const struct device *rtq3700_dev = DEVICE_DT_GET(DT_DRV_INST(0));

/*
 * Serialize the page-sensitive PMBus sequences.  The NVM update runs on the
 * ap_pwrseq thread while the console commands run on the shell thread, and
 * both program the shared PAGE register.  Without mutual exclusion a command
 * interleaving with the update replay would redirect the remaining writes to
 * the wrong page right before STORE_USER_ALL commits the image.
 */
static void rtq3700_lock(const struct device *dev)
{
	struct rtq3700_data *data = dev->data;

	k_mutex_lock(&data->lock, K_FOREVER);
}

static void rtq3700_unlock(const struct device *dev)
{
	struct rtq3700_data *data = dev->data;

	k_mutex_unlock(&data->lock);
}

test_export_static int rtq3700_read_reg(const struct device *dev, uint8_t reg,
					uint8_t *val)
{
	const struct rtq3700_config *config = dev->config;

	return i2c_reg_read_byte_dt(&config->i2c, reg, val);
}

test_export_static int rtq3700_write_reg(const struct device *dev, uint8_t reg,
					 uint8_t val)
{
	const struct rtq3700_config *config = dev->config;
	int rv;

	for (int retry = 0; retry < RTQ3700_I2C_WRITE_RETRIES; retry++) {
		rv = i2c_reg_write_byte_dt(&config->i2c, reg, val);
		if (!rv) {
			return 0;
		}
		k_msleep(1);
	}

	return rv;
}

test_export_static int rtq3700_set_page(const struct device *dev, uint8_t page)
{
	struct rtq3700_data *data = dev->data;
	int rv;

	if (!chipset_in_state(CHIPSET_STATE_ANY_OFF)) {
		return -EINVAL;
	}

	rv = rtq3700_write_reg(dev, RTQ3700_PAGE_REG, page);
	if (rv) {
		return rv;
	}

	data->cur_page = page;

	return 0;
}

static int rtq3700_i2c_write(const struct device *dev, const uint8_t *buf,
			     uint32_t len)
{
	const struct rtq3700_config *config = dev->config;
	int rv;

	for (int retry = 0; retry < RTQ3700_I2C_WRITE_RETRIES; retry++) {
		rv = i2c_write_dt(&config->i2c, buf, len);
		if (!rv) {
			return 0;
		}
		k_msleep(1);
	}

	return rv;
}

static int rtq3700_send_byte(const struct device *dev, uint8_t cmd)
{
	return rtq3700_i2c_write(dev, &cmd, 1);
}

/* PMBus Write Word: command byte followed by the value, LSB first. */
static int rtq3700_write_word(const struct device *dev, uint8_t cmd,
			      uint16_t val)
{
	uint8_t buf[] = { cmd, (uint8_t)(val & 0xFF), (uint8_t)(val >> 8) };

	return rtq3700_i2c_write(dev, buf, sizeof(buf));
}

static int rtq3700_read_checksum(const struct device *dev, uint32_t *checksum)
{
	const struct rtq3700_config *config = dev->config;
	uint8_t buf[sizeof(uint32_t)];
	int rv;

	/*
	 * MFR_NVM_CHECKSUM (0xF0) is a PMBus Read 32 (Datasheet Table 88):
	 * the part returns exactly four data bytes, LSB first, with no
	 * byte-count prefix.  Only bits 9:0 hold the checksum.
	 */
	rv = i2c_burst_read_dt(&config->i2c, RTQ3700_MFR_NVM_CHECKSUM_REG, buf,
			       sizeof(buf));
	if (rv) {
		return rv;
	}

	*checksum = sys_get_le32(buf);

	return 0;
}

/*
 * MFR_ID/MFR_MODEL are PMBus block reads: the reply is a byte count followed
 * by the USASCII payload (e.g. 02 52 54 for MFR_ID "RT").
 */
static int rtq3700_read_mfr_string(const struct device *dev, uint8_t cmd,
				   uint16_t *val)
{
	const struct rtq3700_config *config = dev->config;
	uint8_t buf[3];
	int rv;

	rv = i2c_burst_read_dt(&config->i2c, cmd, buf, sizeof(buf));
	if (rv) {
		return rv;
	}

	if (buf[0] < 2) {
		return -EPROTO;
	}

	*val = sys_get_le16(&buf[1]);

	return 0;
}

/*
 * MFR_REVISION (0x9B) and MFR_PROJECT_CODE (0x9F) are 2-byte block reads,
 * MFR_CONFIG_ID (0x9E) is a 1-byte block read (Programming Guide Ver.B,
 * page 0x00 register table).  The reply is a byte count followed by the
 * LSB-first payload.
 */
static int rtq3700_read_block_u16(const struct device *dev, uint8_t cmd,
				  uint8_t len, uint16_t *val)
{
	const struct rtq3700_config *config = dev->config;
	uint8_t buf[3];
	int rv;

	rv = i2c_burst_read_dt(&config->i2c, cmd, buf, len + 1);
	if (rv) {
		return rv;
	}

	if (buf[0] != len) {
		return -EPROTO;
	}

	if (len == 2) {
		*val = sys_get_le16(&buf[1]);
	} else {
		*val = buf[1];
	}

	return 0;
}

/* MFR_FW_VERSION (0xEF) is a PMBus Read Word: 2 bytes, LSB first. */
static int rtq3700_read_fw_version(const struct device *dev, uint16_t *val)
{
	const struct rtq3700_config *config = dev->config;
	uint8_t buf[2];
	int rv;

	rv = i2c_burst_read_dt(&config->i2c, RTQ3700_MFR_FW_VERSION_REG, buf,
			       sizeof(buf));
	if (rv) {
		return rv;
	}

	*val = sys_get_le16(buf);

	return 0;
}

static int rtq3700_check_expected(const char *name, uint16_t actual,
				  uint16_t expected)
{
	if (actual == expected) {
		return 0;
	}

	LOG_ERR("%s mismatch: 0x%04x != 0x%04x", name, actual, expected);

	return -EINVAL;
}

static int rtq3700_apply_update_data(const struct device *dev)
{
	const uint8_t *p = raw_data;
	const uint8_t *end = raw_data + sizeof(raw_data);
	uint8_t cur_page = RTQ3700_PAGE_INVALID;
	int rv;

	while (p < end) {
		uint8_t buf[1 + RTQ3700_MAX_WRITE_BYTES];
		uint8_t cmd;
		uint8_t count;

		if ((size_t)(end - p) < 2) {
			LOG_ERR("Truncated NVM entry header");
			return -EINVAL;
		}

		cmd = *p++;
		count = *p++;
		if ((size_t)(end - p) < count ||
		    count > RTQ3700_MAX_WRITE_BYTES) {
			LOG_ERR("Malformed NVM entry cmd 0x%02x len %u", cmd,
				count);
			return -EINVAL;
		}

		buf[0] = cmd;
		memcpy(&buf[1], p, count);

		rv = rtq3700_i2c_write(dev, buf, count + 1);
		if (rv) {
			LOG_ERR("NVM write page 0x%02x cmd 0x%02x failed (%d)",
				cur_page, cmd, rv);
			return rv;
		}

		/*
		 * The PAGE command needs a short settling delay before use.
		 * Only a one-byte payload is a PAGE write, matching the parser
		 * in cmd_rtq3700_dump_regs(), so a zero-length entry never
		 * reads buf[1] past the bytes that were actually copied in.
		 */
		if (cmd == RTQ3700_PAGE_REG && count == 1) {
			cur_page = buf[1];
			k_msleep(1);
		}

		p += count;
	}

	return 0;
}

test_export_static int rtq3700_nvm_status_wait(const struct device *dev,
					       uint8_t mask, uint8_t expected,
					       int retries, int delay_ms)
{
	uint8_t status = 0;
	int rv = -ETIMEDOUT;

	/*
	 * A NACK on the first accesses right after the S5 rail is enabled is
	 * expected while the RTQ3700 finishes power-up / NVM loading, so retry
	 * on I2C errors as well instead of aborting on the first one.
	 */
	for (int retry = 0; retry < retries; retry++) {
		rv = rtq3700_set_page(dev, RTQ3700_PAGE_NVM0);
		if (rv) {
			k_msleep(delay_ms);
			continue;
		}

		rv = rtq3700_read_reg(dev, RTQ3700_NVM_STATUS_REG, &status);
		if (rv) {
			k_msleep(delay_ms);
			continue;
		}

		if ((status & mask) == expected) {
			LOG_DBG("NVM status 0x%02x matched", status);
			return 0;
		}

		k_msleep(delay_ms);
	}

	LOG_ERR("NVM status timeout, last 0x%02x (err %d)", status, rv);

	return -ETIMEDOUT;
}

test_export_static int rtq3700_unlock_nvm(const struct device *dev)
{
	int rv;

	rv = rtq3700_set_page(dev, RTQ3700_PAGE_GLOBAL);
	if (rv) {
		return rv;
	}

	rv = rtq3700_write_word(dev, RTQ3700_NVM_PASSWORD_REG,
				RTQ3700_NVM_PASSWORD);
	if (!rv) {
		LOG_DBG("NVM unlocked");
	}

	return rv;
}

test_export_static int rtq3700_lock_nvm(const struct device *dev)
{
	int rv;

	rv = rtq3700_set_page(dev, RTQ3700_PAGE_GLOBAL);
	if (rv) {
		return rv;
	}

	rv = rtq3700_write_word(dev, RTQ3700_NVM_PASSWORD_REG,
				RTQ3700_NVM_LOCK_VALUE);
	if (!rv) {
		LOG_DBG("NVM locked");
	}

	return rv;
}

test_export_static int rtq3700_store_config(const struct device *dev)
{
	int rv;

	if (!chipset_in_state(CHIPSET_STATE_ANY_OFF)) {
		return -EINVAL;
	}

	rv = rtq3700_set_page(dev, RTQ3700_PAGE_NVM0);
	if (rv) {
		return rv;
	}

	return rtq3700_send_byte(dev, RTQ3700_CMD_STORE_USER_ALL);
}

test_export_static int rtq3700_load_config(const struct device *dev)
{
	int rv;

	if (!chipset_in_state(CHIPSET_STATE_ANY_OFF)) {
		return -EINVAL;
	}

	rv = rtq3700_set_page(dev, RTQ3700_PAGE_NVM0);
	if (rv) {
		return rv;
	}

	return rtq3700_send_byte(dev, RTQ3700_CMD_RESTORE_USER_ALL);
}

static int rtq3700_update(const struct device *dev)
{
	uint16_t mfr_id;
	uint16_t mfr_model;
	uint16_t mfr_revision;
	uint16_t mfr_config_id;
	uint16_t mfr_project_code;
	uint16_t fw_version;
	uint32_t checksum;
	/* Checksum read before programming, used to verify a failure reload. */
	uint32_t prev_checksum = 0;
	bool unlocked = false;
	int attempt;
	int rv;

	/* Step 3: wait for the NVM to finish loading before touching it. */
	rv = rtq3700_nvm_status_wait(dev, RTQ3700_NVM_STATUS_LOAD_DONE,
				     RTQ3700_NVM_STATUS_LOAD_DONE,
				     RTQ3700_STATUS_RETRIES,
				     RTQ3700_STATUS_RETRY_MS);
	if (rv) {
		LOG_ERR("NVM load not done");
		return rv;
	}

	/* Step 4: verify the device identity on the global page. */
	rv = rtq3700_set_page(dev, RTQ3700_PAGE_GLOBAL);
	if (rv) {
		return rv;
	}

	rv = rtq3700_read_mfr_string(dev, RTQ3700_MFR_ID_REG, &mfr_id);
	if (rv) {
		LOG_ERR("Read MFR_ID failed");
		goto lock_nvm;
	}

	rv = rtq3700_read_mfr_string(dev, RTQ3700_MFR_MODEL_REG, &mfr_model);
	if (rv) {
		LOG_ERR("Read MFR_MODEL failed");
		goto lock_nvm;
	}

	if (mfr_id != RTQ3700_MFR_ID || mfr_model != RTQ3700_MFR_MODEL_FH) {
		LOG_ERR("Wrong device: MFR_ID=0x%04x MFR_MODEL=0x%04x", mfr_id,
			mfr_model);
		rv = -ENODEV;
		goto lock_nvm;
	}

	/* Step 4: read the remaining Page 0 identity/version registers. */
	rv = rtq3700_read_block_u16(dev, RTQ3700_MFR_REVISION_REG, 2,
				    &mfr_revision);
	if (rv) {
		LOG_ERR("Read MFR_REVISION failed");
		goto lock_nvm;
	}

	rv = rtq3700_read_block_u16(dev, RTQ3700_MFR_CONFIG_ID_REG, 1,
				    &mfr_config_id);
	if (rv) {
		LOG_ERR("Read MFR_CONFIG_ID failed");
		goto lock_nvm;
	}

	rv = rtq3700_read_block_u16(dev, RTQ3700_MFR_PROJECT_CODE_REG, 2,
				    &mfr_project_code);
	if (rv) {
		LOG_ERR("Read MFR_PROJECT_CODE failed");
		goto lock_nvm;
	}

	rv = rtq3700_read_fw_version(dev, &fw_version);
	if (rv) {
		LOG_ERR("Read FW version failed");
		goto lock_nvm;
	}

	LOG_INF("IMVP identity: ID 0x%04x MODEL 0x%04x REV 0x%04x "
		"CONFIG_ID 0x%02x PROJECT 0x%04x FW 0x%04x",
		mfr_id, mfr_model, mfr_revision, mfr_config_id,
		mfr_project_code, fw_version);

	if ((rv = rtq3700_check_expected("MFR_REVISION", mfr_revision,
					 expected_mfr_revision))) {
		goto lock_nvm;
	}

	if ((rv = rtq3700_check_expected("MFR_CONFIG_ID", mfr_config_id,
					 expected_mfr_config_id))) {
		goto lock_nvm;
	}

	if ((rv = rtq3700_check_expected("MFR_PROJECT_CODE", mfr_project_code,
					 expected_mfr_project_code))) {
		goto lock_nvm;
	}

	/*
	 * Step 5: skip only when FW version and checksum both match.  The NVM
	 * is rated for 28 programming cycles (datasheet), so an image that is
	 * already in place must not be rewritten.
	 */
	rv = rtq3700_read_checksum(dev, &checksum);
	if (rv) {
		LOG_ERR("Read NVM checksum failed");
		goto lock_nvm;
	}
	prev_checksum = checksum;

	if (fw_version == expected_fw_version &&
	    (checksum & RTQ3700_NVM_CHECKSUM_MASK) ==
		    (expected_crc & RTQ3700_NVM_CHECKSUM_MASK)) {
		LOG_INF("No IMVP update needed (FW 0x%04x, checksum 0x%04x)",
			fw_version, (unsigned int)checksum);
		rv = 0;
		goto lock_nvm;
	}

	/*
	 * Step 5-1: never downgrade.  If the target image is older than the
	 * version already programmed, leave the NVM untouched.  A blank or
	 * erased FW version is not a real version, so it must not trigger the
	 * guard, otherwise a blank part would be treated as newer and never
	 * get programmed.
	 */
	if (expected_fw_version < fw_version &&
	    fw_version != RTQ3700_FW_VERSION_BLANK &&
	    fw_version != RTQ3700_FW_VERSION_ERASED) {
		LOG_INF("Skip downgrade: new FW 0x%04x < current 0x%04x",
			expected_fw_version, fw_version);
		rv = 0;
		goto lock_nvm;
	}

	LOG_DBG("Programming IMVP NVM: checksum 0x%04x -> 0x%04x",
		(unsigned int)checksum, (unsigned int)expected_crc);

	/* Step 6: unlock the NVM. */
	rv = rtq3700_unlock_nvm(dev);
	if (rv) {
		LOG_ERR("Unlock IMVP failed");
		goto lock_nvm;
	}
	unlocked = true;
	k_msleep(1);

	/*
	 * Steps 7-14: program the full NVM image and verify it. The Richtek
	 * flow chart restarts from step 7 when the step 14 read-back does not
	 * match, up to RTQ3700_UPDATE_ATTEMPTS times (Fault 6 afterwards).
	 */
	for (attempt = 0; attempt < RTQ3700_UPDATE_ATTEMPTS; attempt++) {
		/* Step 7: write the full NVM image. */
		rv = rtq3700_apply_update_data(dev);
		if (rv) {
			LOG_ERR("NVM data update failed");
			goto lock_nvm;
		}

		/* Step 8: commit the image to NVM. */
		rv = rtq3700_store_config(dev);
		if (rv) {
			LOG_ERR("NVM store failed");
			goto lock_nvm;
		}
		k_msleep(500);

		/* Step 10: wait for programming to complete. */
		rv = rtq3700_nvm_status_wait(dev, RTQ3700_NVM_STATUS_PGM_DONE,
					     RTQ3700_NVM_STATUS_PGM_DONE,
					     RTQ3700_PGM_RETRIES,
					     RTQ3700_PGM_RETRY_MS);
		if (rv) {
			LOG_ERR("NVM programming failed");
			goto lock_nvm;
		}

		/* Step 11: reload the freshly programmed image. */
		rv = rtq3700_load_config(dev);
		if (rv) {
			LOG_ERR("NVM restore failed");
			goto lock_nvm;
		}
		k_msleep(1);

		/* Step 13: confirm the full status is the expected 0xE0. */
		rv = rtq3700_nvm_status_wait(dev, 0xFF, RTQ3700_NVM_STATUS_OK,
					     RTQ3700_STATUS_RETRIES,
					     RTQ3700_STATUS_RETRY_MS);
		if (rv) {
			LOG_ERR("NVM status is not 0x%02x",
				RTQ3700_NVM_STATUS_OK);
			goto lock_nvm;
		}

		/* Step 13-1/13-2: redo auto calibration. */
		rv = rtq3700_set_page(dev, RTQ3700_PAGE_NVM0);
		if (rv) {
			goto lock_nvm;
		}

		rv = rtq3700_write_reg(dev, RTQ3700_REDO_AUTOK_REG,
				       RTQ3700_REDO_AUTOK_START);
		if (rv) {
			LOG_ERR("Redo auto calibration failed");
			goto lock_nvm;
		}
		k_msleep(2);

		/*
		 * Step 14: validate the new FW version, checksum and project
		 * code. A mismatch restarts from step 7; a read error is fatal.
		 */
		rv = rtq3700_set_page(dev, RTQ3700_PAGE_GLOBAL);
		if (rv) {
			goto lock_nvm;
		}

		rv = rtq3700_read_fw_version(dev, &fw_version);
		if (rv) {
			LOG_ERR("Read back FW version failed");
			goto lock_nvm;
		}

		rv = rtq3700_read_checksum(dev, &checksum);
		if (rv) {
			LOG_ERR("Read back NVM checksum failed");
			goto lock_nvm;
		}

		rv = rtq3700_read_block_u16(dev, RTQ3700_MFR_PROJECT_CODE_REG,
					    2, &mfr_project_code);
		if (rv) {
			LOG_ERR("Read back MFR_PROJECT_CODE failed");
			goto lock_nvm;
		}

		if ((checksum & RTQ3700_NVM_CHECKSUM_MASK) !=
		    (expected_crc & RTQ3700_NVM_CHECKSUM_MASK)) {
			LOG_ERR("Checksum mismatch after update: "
				"0x%04x != 0x%04x",
				(unsigned int)checksum,
				(unsigned int)expected_crc);
			rv = -EINVAL;
		} else if (rtq3700_check_expected("FW version", fw_version,
						  expected_fw_version)) {
			rv = -EINVAL;
		} else if (rtq3700_check_expected("MFR_PROJECT_CODE",
						  mfr_project_code,
						  expected_mfr_project_code)) {
			rv = -EINVAL;
		} else {
			LOG_INF("IMVP NVM updated, FW 0x%04x checksum 0x%04x",
				fw_version, (unsigned int)checksum);
			rv = 0;
			break;
		}

		if (attempt + 1 < RTQ3700_UPDATE_ATTEMPTS) {
			LOG_ERR("IMVP verify failed, retry from step 7 (%d/%d)",
				attempt + 1, RTQ3700_UPDATE_ATTEMPTS);
		} else {
			LOG_ERR("IMVP verify failed after %d attempts",
				RTQ3700_UPDATE_ATTEMPTS);
		}
	}

lock_nvm:
	/*
	 * If programming was interrupted after the NVM was unlocked, restore a
	 * known state by reloading the last committed NVM image, otherwise the
	 * AP would boot with whatever volatile state the failed step left
	 * behind. Best effort only; the original error is preserved. Guarded by
	 * "unlocked" so a mismatched device is never touched.
	 */
	if (unlocked && rv) {
		int reload_rv = rtq3700_load_config(dev);

		if (reload_rv) {
			LOG_WRN("NVM reload after failure failed (%d)",
				reload_rv);
		} else {
			uint32_t restored_checksum;

			/*
			 * Read the checksum back to tell whether the reload
			 * brought back the pre-update image (STORE never
			 * committed) or the newly committed one.
			 */
			if (rtq3700_set_page(dev, RTQ3700_PAGE_GLOBAL) ||
			    rtq3700_read_checksum(dev, &restored_checksum)) {
				LOG_WRN("Cannot verify NVM reload");
			} else if ((restored_checksum &
				    RTQ3700_NVM_CHECKSUM_MASK) ==
				   (prev_checksum &
				    RTQ3700_NVM_CHECKSUM_MASK)) {
				LOG_INF("NVM reloaded previous image "
					"(checksum 0x%04x)",
					(unsigned int)restored_checksum);
			} else {
				LOG_INF("NVM reloaded committed image "
					"(checksum 0x%04x, previous 0x%04x)",
					(unsigned int)restored_checksum,
					(unsigned int)prev_checksum);
			}
		}
	}

	/*
	 * Step 15: lock the NVM again, but only if we actually unlocked it.
	 * On an identity mismatch the device at this address may not be the
	 * RTQ3700, so avoid writing the lock word to it.
	 */
	if (unlocked) {
		int lock_rv = rtq3700_lock_nvm(dev);

		if (lock_rv) {
			LOG_ERR("NVM lock failed (%d)", lock_rv);
			if (!rv) {
				rv = lock_rv;
			}
		}
	}

	return rv;
}

static int rtq3700_initiate_update(const struct device *dev)
{
	const struct rtq3700_config *config = dev->config;
	int rv;

	rtq3700_lock(dev);

	gpio_pin_configure_dt(&config->enable_gpio, GPIO_OUTPUT_ACTIVE);

	/* Reasonable delay for the supply to stabilize. */
	k_msleep(30);

	rv = rtq3700_update(dev);

	rtq3700_unlock(dev);

	if (!rv) {
		LOG_INF("IMVP update success");
	} else {
		LOG_ERR("IMVP update failed");
	}

	return rv;
}
#endif /* CONFIG_IMVP_FACTORY_UPDATE || CONFIG_IMVP_RTQ3700_CONSOLE */

#if defined(CONFIG_IMVP_FACTORY_UPDATE)
static void imvp_init_cb(const struct device *dev,
			 const enum ap_pwrseq_state entry,
			 const enum ap_pwrseq_state exit)
{
	if (entry == AP_POWER_STATE_S5) {
		/* Update failures are logged inside; nothing to do here. */
		(void)rtq3700_initiate_update(rtq3700_dev);
	}
}
AP_PWRSEQ_STATE_EXIT_CALLBACK_DEFINE(imvp_init_cb, AP_POWER_STATE_G3);
#endif

#ifdef CONFIG_IMVP_RTQ3700_CONSOLE

static int cmd_rtq3700_set_page(const struct shell *sh, size_t argc,
				char **argv)
{
	long arg;
	int err = 0;
	int rv;

	if (!chipset_in_state(CHIPSET_STATE_ANY_OFF)) {
		shell_error(sh,
			    "Can not change registers while higher than S5");
		return -EINVAL;
	}

	arg = shell_strtol(argv[1], 0, &err);
	if (err) {
		shell_error(sh, "Invalid page number");
		return -EINVAL;
	}

	if (arg < 0 || arg > RTQ3700_PAGE_NVM_LAST) {
		shell_error(sh, "Page number out of range");
		return -EINVAL;
	}

	rtq3700_lock(rtq3700_dev);
	rv = rtq3700_set_page(rtq3700_dev, (uint8_t)arg);
	rtq3700_unlock(rtq3700_dev);

	return rv;
}

static void rtq3700_dump_bytes(const struct shell *sh, const uint8_t *buf,
			       uint8_t len)
{
	for (uint8_t i = 0; i < len; i++) {
		shell_fprintf(sh, SHELL_INFO, " %02X", buf[i]);
	}
}

/*
 * Read back one register using the PMBus transaction width recorded in the
 * update stream.  For every entry <cmd> <count> <data...> the count fixes the
 * access type:
 *   count == 1                       -> Read Byte
 *   count == 2                       -> Read Word    (2 bytes, LSB first)
 *   count == 4, data[0] != count - 1 -> Read 32      (4 bytes, LSB first)
 *   count >= 3, data[0] == count - 1 -> Block Read   (reply: len + payload)
 * A Block Write keeps its length in the first data byte, so the count == 4
 * case has to be told apart from a Read 32.  The raw bytes are compared
 * against the image regardless of the display format, so a misclassification
 * only affects how the value is printed, never the mismatch detection.
 */
static int rtq3700_dump_entry(const struct shell *sh, uint8_t cmd,
			      uint8_t count, const uint8_t *img)
{
	const struct rtq3700_config *config = rtq3700_dev->config;
	bool block = (count >= 3) && (img[0] == count - 1);
	bool diff;
	uint8_t buf[RTQ3700_MAX_WRITE_BYTES];
	int rv;

	if (count == 1) {
		rv = rtq3700_read_reg(rtq3700_dev, cmd, &buf[0]);
		if (rv) {
			shell_fprintf(sh, SHELL_INFO,
				      "[%02Xh] read error (%d)\n", cmd, rv);
			return rv;
		}
		diff = buf[0] != img[0];
		shell_fprintf(sh, SHELL_INFO, "[%02Xh] = 0x%02X%s\n", cmd,
			      buf[0], diff ? "  <-- diff" : "");
		if (diff) {
			shell_fprintf(sh, SHELL_INFO, "        img 0x%02X\n",
				      img[0]);
		}
		return 0;
	}

	rv = i2c_burst_read_dt(&config->i2c, cmd, buf, count);
	if (rv) {
		shell_fprintf(sh, SHELL_INFO, "[%02Xh] read error (%d)\n", cmd,
			      rv);
		return rv;
	}

	diff = memcmp(buf, img, count) != 0;

	if (block) {
		shell_fprintf(sh, SHELL_INFO, "[%02Xh] block len %u:", cmd,
			      (unsigned int)buf[0]);
		rtq3700_dump_bytes(sh, &buf[1], count - 1);
		if (diff) {
			shell_fprintf(sh, SHELL_INFO, "  <-- diff, img len %u:",
				      (unsigned int)img[0]);
			rtq3700_dump_bytes(sh, &img[1], count - 1);
		}
		shell_fprintf(sh, SHELL_INFO, "\n");
	} else if (count == 2) {
		uint16_t val = sys_get_le16(buf);

		shell_fprintf(sh, SHELL_INFO, "[%02Xh] = 0x%04X%s\n", cmd, val,
			      diff ? "  <-- diff" : "");
		if (diff) {
			shell_fprintf(sh, SHELL_INFO, "        img 0x%04X\n",
				      sys_get_le16(img));
		}
	} else if (count == 4) {
		uint32_t val = sys_get_le32(buf);

		shell_fprintf(sh, SHELL_INFO, "[%02Xh] = 0x%08X%s\n", cmd,
			      (unsigned int)val, diff ? "  <-- diff" : "");
		if (diff) {
			uint32_t imgval = sys_get_le32(img);

			shell_fprintf(sh, SHELL_INFO, "        img 0x%08X\n",
				      (unsigned int)imgval);
		}
	} else {
		shell_fprintf(sh, SHELL_INFO, "[%02Xh] raw:", cmd);
		rtq3700_dump_bytes(sh, buf, count);
		if (diff) {
			shell_fprintf(sh, SHELL_INFO, "  <-- diff, img:");
			rtq3700_dump_bytes(sh, img, count);
		}
		shell_fprintf(sh, SHELL_INFO, "\n");
	}

	return 0;
}

static int cmd_rtq3700_dump_regs(const struct shell *sh, size_t argc,
				 char **argv)
{
	struct rtq3700_data *data = rtq3700_dev->data;
	const uint8_t *p = raw_data;
	const uint8_t *end = raw_data + sizeof(raw_data);
	uint8_t cur_page = RTQ3700_PAGE_INVALID;
	uint8_t active_page;
	int shown = 0;

	if (!chipset_in_state(CHIPSET_STATE_ANY_OFF)) {
		shell_error(sh, "Can not dump registers while higher than S5");
		return -EINVAL;
	}

	/*
	 * Hold the lock across the whole dump: the reads below assume the
	 * hardware PAGE register still holds the cached page, so a concurrent
	 * imvp command or the G3-exit update must not interleave.  The cached
	 * page itself is only read here, never written back.
	 */
	rtq3700_lock(rtq3700_dev);
	active_page = data->cur_page;

	if (active_page == RTQ3700_PAGE_INVALID) {
		rtq3700_unlock(rtq3700_dev);
		shell_print(sh, "No active page set");
		return 0;
	}

	shell_fprintf(sh, SHELL_INFO,
		      "Page: 0x%02X (registers programmed by the NVM image)\n",
		      active_page);

	while (p < end) {
		uint8_t cmd;
		uint8_t count;

		if ((size_t)(end - p) < 2) {
			break;
		}

		cmd = *p++;
		count = *p++;
		if ((size_t)(end - p) < count ||
		    count > RTQ3700_MAX_WRITE_BYTES) {
			break;
		}

		if (cmd == RTQ3700_PAGE_REG && count == 1) {
			cur_page = *p;
		} else if (cur_page == active_page) {
			rtq3700_dump_entry(sh, cmd, count, p);
			shown++;
		}

		p += count;
	}

	if (!shown) {
		shell_print(sh, "No NVM entries for this page");
	}

	rtq3700_unlock(rtq3700_dev);

	return 0;
}

static int cmd_rtq3700_set_regs(const struct shell *sh, size_t argc,
				char **argv)
{
	struct rtq3700_data *data = rtq3700_dev->data;
	unsigned int reg;
	int err = 0;
	int rv;

	if (!chipset_in_state(CHIPSET_STATE_ANY_OFF)) {
		shell_error(sh,
			    "Can not change registers while higher than S5");
		return -EINVAL;
	}

	rtq3700_lock(rtq3700_dev);

	if (data->cur_page == RTQ3700_PAGE_INVALID) {
		shell_error(sh, "No active page set");
		rtq3700_unlock(rtq3700_dev);
		return -EINVAL;
	}

	reg = shell_strtoul(argv[1], 0, &err);
	if (err != 0 || reg > RTQ3700_LAST_REGISTER) {
		shell_error(sh, "Invalid start register '%s'", argv[1]);
		rtq3700_unlock(rtq3700_dev);
		return -EINVAL;
	}

	if (reg == RTQ3700_PAGE_REG) {
		shell_error(sh, "Use 'imvp set_page' to change the page");
		rtq3700_unlock(rtq3700_dev);
		return -EINVAL;
	}

	for (int i = 2; (i < argc) && (reg <= RTQ3700_LAST_REGISTER);
	     i++, reg++) {
		unsigned long val;

		if (*argv[i] == '-') {
			continue;
		}

		err = 0;
		val = shell_strtoul(argv[i], 0, &err);
		if (err != 0 || val > UINT8_MAX) {
			shell_error(sh, "Invalid value '%s'", argv[i]);
			rtq3700_unlock(rtq3700_dev);
			return -EINVAL;
		}

		rv = rtq3700_write_reg(rtq3700_dev, (uint8_t)reg, (uint8_t)val);
		if (rv) {
			rtq3700_unlock(rtq3700_dev);
			return rv;
		}
	}

	rtq3700_unlock(rtq3700_dev);

	return 0;
}

static int rtq3700_print_info(const struct shell *sh)
{
	uint16_t mfr_id;
	uint16_t mfr_model;
	uint16_t mfr_revision;
	uint16_t mfr_config_id;
	uint16_t mfr_project_code;
	uint16_t fw_version;
	uint8_t status;
	uint32_t checksum;
	int rv;

	if (!chipset_in_state(CHIPSET_STATE_ANY_OFF)) {
		shell_error(sh, "Put system in G3/S5 to access the IMVP");
		return -EINVAL;
	}

	rv = rtq3700_set_page(rtq3700_dev, RTQ3700_PAGE_GLOBAL);
	if (rv) {
		return rv;
	}

	rv = rtq3700_read_mfr_string(rtq3700_dev, RTQ3700_MFR_ID_REG, &mfr_id);
	if (rv) {
		return rv;
	}

	rv = rtq3700_read_mfr_string(rtq3700_dev, RTQ3700_MFR_MODEL_REG,
				     &mfr_model);
	if (rv) {
		return rv;
	}

	rv = rtq3700_read_block_u16(rtq3700_dev, RTQ3700_MFR_REVISION_REG, 2,
				    &mfr_revision);
	if (rv) {
		return rv;
	}

	rv = rtq3700_read_block_u16(rtq3700_dev, RTQ3700_MFR_CONFIG_ID_REG, 1,
				    &mfr_config_id);
	if (rv) {
		return rv;
	}

	rv = rtq3700_read_block_u16(rtq3700_dev, RTQ3700_MFR_PROJECT_CODE_REG,
				    2, &mfr_project_code);
	if (rv) {
		return rv;
	}

	rv = rtq3700_read_fw_version(rtq3700_dev, &fw_version);
	if (rv) {
		return rv;
	}

	rv = rtq3700_read_checksum(rtq3700_dev, &checksum);
	if (rv) {
		return rv;
	}

	rv = rtq3700_set_page(rtq3700_dev, RTQ3700_PAGE_NVM0);
	if (rv) {
		return rv;
	}

	rv = rtq3700_read_reg(rtq3700_dev, RTQ3700_NVM_STATUS_REG, &status);
	if (rv) {
		return rv;
	}

	shell_fprintf(sh, SHELL_INFO, "MFR_ID     : 0x%04X\n", mfr_id);
	shell_fprintf(sh, SHELL_INFO, "MFR_MODEL  : 0x%04X\n", mfr_model);
	shell_fprintf(sh, SHELL_INFO, "MFR_REVISION: 0x%04X\n", mfr_revision);
	shell_fprintf(sh, SHELL_INFO, "MFR_CONFIG_ID: 0x%02X\n", mfr_config_id);
	shell_fprintf(sh, SHELL_INFO, "MFR_PROJECT : 0x%04X\n",
		      mfr_project_code);
	shell_fprintf(sh, SHELL_INFO, "FW version : 0x%04X\n", fw_version);
	shell_fprintf(sh, SHELL_INFO, "NVM checksum: 0x%04X (expect 0x%04X)\n",
		      (unsigned int)(checksum & RTQ3700_NVM_CHECKSUM_MASK),
		      (unsigned int)(expected_crc & RTQ3700_NVM_CHECKSUM_MASK));
	shell_fprintf(sh, SHELL_INFO, "NVM status  : 0x%02X\n", status);

	return 0;
}

static int cmd_rtq3700_info(const struct shell *sh, size_t argc, char **argv)
{
	int rv;

	rtq3700_lock(rtq3700_dev);
	rv = rtq3700_print_info(sh);
	rtq3700_unlock(rtq3700_dev);

	return rv;
}

static int cmd_rtq3700_load(const struct shell *sh, size_t argc, char **argv)
{
	int rv;

	rtq3700_lock(rtq3700_dev);
	rv = rtq3700_load_config(rtq3700_dev);
	rtq3700_unlock(rtq3700_dev);

	return rv;
}

static int cmd_rtq3700_store(const struct shell *sh, size_t argc, char **argv)
{
	int rv;

	rtq3700_lock(rtq3700_dev);
	rv = rtq3700_store_config(rtq3700_dev);
	rtq3700_unlock(rtq3700_dev);

	return rv;
}

static int cmd_rtq3700_update(const struct shell *sh, size_t argc, char **argv)
{
	struct rtq3700_data *data = rtq3700_dev->data;
	int rv;

	if (!chipset_in_state(CHIPSET_STATE_ANY_OFF)) {
		chipset_force_shutdown(CHIPSET_SHUTDOWN_G3);
		LOG_INF("System shutting down for IMVP update");

		for (int waited = 0; !chipset_in_state(CHIPSET_STATE_ANY_OFF);
		     waited += RTQ3700_SHUTDOWN_POLL_MS) {
			if (waited >= RTQ3700_SHUTDOWN_TIMEOUT_MS) {
				shell_error(sh, "AP not off, update aborted");
				return -ETIMEDOUT;
			}
			k_msleep(RTQ3700_SHUTDOWN_POLL_MS);
		}
	}

	rv = rtq3700_initiate_update(rtq3700_dev);

	rtq3700_lock(rtq3700_dev);
	gpio_pin_set_dt(&rtq3700_config->enable_gpio, 0);
	/* Cutting the rail resets PAGE, so the cached page no longer holds. */
	data->cur_page = RTQ3700_PAGE_INVALID;
	rtq3700_unlock(rtq3700_dev);

	LOG_INF("Press power button / enter 'powerbtn' to boot the system");

	return rv;
}

SHELL_STATIC_SUBCMD_SET_CREATE(
	sub_imvp_cmds,
	SHELL_CMD(info, NULL,
		  SHELL_HELP("Print IMVP identity, checksum and NVM status",
			     NULL),
		  cmd_rtq3700_info),
	SHELL_CMD_ARG(set_page, NULL,
		      SHELL_HELP("Set active page", "<page number>"),
		      cmd_rtq3700_set_page, 2, 0),
	SHELL_CMD_ARG(set_regs, NULL,
		      SHELL_HELP("Write registers on the active page",
				 "<start_reg> <value | -> [value | -]..."),
		      cmd_rtq3700_set_regs, 3, 16),
	SHELL_CMD(
		dump_regs, NULL,
		"Dump image registers of the active page with correct PMBus width\n",
		cmd_rtq3700_dump_regs),
	SHELL_CMD(load_cfg, NULL, SHELL_HELP("Restore config from NVM", NULL),
		  cmd_rtq3700_load),
	SHELL_CMD(store_cfg, NULL, SHELL_HELP("Store config into NVM", NULL),
		  cmd_rtq3700_store),
	SHELL_CMD(update, NULL, "Update IMVP controller\n", cmd_rtq3700_update),
	SHELL_SUBCMD_SET_END /* Array terminated. */
);

SHELL_CMD_REGISTER(imvp, &sub_imvp_cmds, "IMVP commands", NULL);
#endif /* CONFIG_IMVP_RTQ3700_CONSOLE */

static int rtq3700_init(const struct device *dev)
{
	DEVICE_DT_INST_ASSUME_ANY(dev);

	struct rtq3700_data *data = dev->data;

	rtq3700_config = dev->config;
	k_mutex_init(&data->lock);

	return 0;
}

DEVICE_DT_INST_DEFINE(0, rtq3700_init, NULL, &data0, &config0, POST_KERNEL,
		      CONFIG_APPLICATION_INIT_PRIORITY, NULL);
