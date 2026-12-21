/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "emul/emul_common_i2c.h"
#include "emul/emul_rtq3700.h"
#include "util.h"
#include "zephyr/drivers/imvp/rtq3700.h"

#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/emul_stub_device.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(emul_rtq3700, LOG_LEVEL_INF);

#define DT_DRV_COMPAT richtek_rtq3700

/* NVM pages exported by the design tool are 0x50..0x58. */
#define RTQ3700_PAGE_EMUL_MAX 0x58

#define RTQ3700_PAGE_REGS_MAX 0xFF

/*
 * Byte count prefix returned by the PMBus block reads for MFR_ID/MFR_MODEL
 * followed by the two USASCII characters.
 */
#define RTQ3700_MFR_STRING_LEN 2

/* Page 0 identity defaults reported before the NVM is (re)programmed. */
#define RTQ3700_EMUL_MFR_REVISION 0x3230
#define RTQ3700_EMUL_MFR_CONFIG_ID 0x00
#define RTQ3700_EMUL_MFR_PROJECT_CODE 0x5A5A
/* FW version reported at 0xEF once the image has been committed. */
#define RTQ3700_EMUL_FW_VERSION_PROGRAMMED 0x0001

struct rtq3700_page_regs {
	uint8_t data[RTQ3700_PAGE_EMUL_MAX + 1][RTQ3700_PAGE_REGS_MAX + 1];
};

struct rtq3700_data {
	struct i2c_common_emul_data common;
	/* Currently selected PMBus page (PAGE command 0x00). */
	uint8_t page;
	/* NVM Status_0, reported at 0xED. */
	uint8_t nvm_stat;
	/* Set once the correct 16-bit password is written to 0xFC. */
	bool unlocked;
	/* LSB of a 16-bit password write, latched until the MSB arrives. */
	uint8_t password_lsb;
	/* MFR_ID / MFR_MODEL block read payloads. */
	uint16_t mfr_id;
	uint16_t mfr_model;
	/* MFR_REVISION (0x9B) block read payload. */
	uint16_t mfr_revision;
	/* MFR_CONFIG_ID (0x9E) block read payload (single byte). */
	uint8_t mfr_config_id;
	/* MFR_PROJECT_CODE (0x9F) block read payload. */
	uint16_t mfr_project_code;
	/* FW version reported at 0xEF (PMBus Read Word). */
	uint16_t fw_version;
	/* Project code / FW version loaded when STORE_USER_ALL (0x15) is
	 * received. */
	uint16_t program_project_code;
	uint16_t program_fw_version;
	/*
	 * Byte count override for the MFR_REVISION / MFR_CONFIG_ID /
	 * MFR_PROJECT_CODE block reads.  0 keeps the register's real length.
	 */
	uint8_t mfr_block_len;
	/* Checksum currently loaded from NVM (MFR_NVM_CHECKSUM 0xF0). */
	uint32_t checksum;
	/* Checksum that is loaded when STORE_USER_ALL (0x15) is received. */
	uint32_t program_checksum;
	/* Number of data bytes accepted by the NVM bank, for test assertions.
	 */
	uint32_t nvm_write_bytes;
	/*
	 * Send Byte command latched by finish_write. It is committed when the
	 * next transfer starts, so a plain register read of 0x15/0x16 (which
	 * issues a register-address-only write first) is not mistaken for a
	 * STORE/RESTORE command.
	 */
	uint8_t pending_cmd;
	/* Remaining transient write NACKs to inject, for retry tests. */
	unsigned int write_nacks;
	/* Message-level NACK injection, -1 == disabled. */
	int write_nack_reg;
	unsigned int write_nack_skip;
	unsigned int write_nack_count;
	int read_nack_reg;
	unsigned int read_nack_skip;
	unsigned int read_nack_count;
	/* Byte count returned by MFR_ID/MFR_MODEL block reads. */
	uint8_t mfr_str_len;
	struct rtq3700_page_regs page_regs;
};

static void rtq3700_emul_commit_pending(struct rtq3700_data *data)
{
	if (data->pending_cmd == RTQ3700_CMD_STORE_USER_ALL) {
		data->checksum = data->program_checksum;
		data->mfr_project_code = data->program_project_code;
		data->fw_version = data->program_fw_version;
		LOG_INF("STORE_USER_ALL: checksum 0x%08x, FW 0x%04x",
			data->checksum, data->fw_version);
	} else if (data->pending_cmd == RTQ3700_CMD_RESTORE_USER_ALL) {
		LOG_INF("RESTORE_USER_ALL");
	}

	data->pending_cmd = 0;
}

static bool rtq3700_emul_is_nvm_page(const struct rtq3700_data *data)
{
	return data->page >= RTQ3700_PAGE_NVM0 &&
	       data->page <= RTQ3700_PAGE_NVM_LAST;
}

static uint8_t rtq3700_emul_block_byte(const struct rtq3700_data *data,
				       uint16_t value, uint8_t len, int bytes)
{
	if (bytes == 0) {
		return data->mfr_block_len != 0 ? data->mfr_block_len : len;
	}

	if (bytes == 1) {
		return (uint8_t)value;
	}

	return (uint8_t)(value >> 8);
}

static uint8_t rtq3700_emul_read_value(const struct rtq3700_data *data, int reg,
				       int bytes)
{
	switch (reg) {
	case RTQ3700_MFR_ID_REG:
		/* PMBus block read: count byte followed by the payload. */
		if (bytes == 0) {
			return data->mfr_str_len;
		} else if (bytes == 1) {
			return (uint8_t)(data->mfr_id & 0xFF);
		}
		return (uint8_t)(data->mfr_id >> 8);
	case RTQ3700_MFR_MODEL_REG:
		if (bytes == 0) {
			return data->mfr_str_len;
		} else if (bytes == 1) {
			return (uint8_t)(data->mfr_model & 0xFF);
		}
		return (uint8_t)(data->mfr_model >> 8);
	case RTQ3700_MFR_REVISION_REG:
		return rtq3700_emul_block_byte(data, data->mfr_revision, 2,
					       bytes);
	case RTQ3700_MFR_CONFIG_ID_REG:
		return rtq3700_emul_block_byte(data, data->mfr_config_id, 1,
					       bytes);
	case RTQ3700_MFR_PROJECT_CODE_REG:
		return rtq3700_emul_block_byte(data, data->mfr_project_code, 2,
					       bytes);
	case RTQ3700_MFR_FW_VERSION_REG:
		/* PMBus Read Word: two bytes, LSB first, no count prefix. */
		return bytes == 0 ? (uint8_t)data->fw_version :
				    (uint8_t)(data->fw_version >> 8);
	case RTQ3700_MFR_NVM_CHECKSUM_REG:
		/* PMBus Read 32, least significant byte first. */
		if (bytes >= (int)sizeof(uint32_t)) {
			return 0;
		}
		return (uint8_t)(data->checksum >> (8 * bytes));
	case RTQ3700_NVM_STATUS_REG:
		return data->nvm_stat;
	default:
		break;
	}

	if (reg < 0 || reg + bytes > RTQ3700_PAGE_REGS_MAX) {
		return 0;
	}

	return data->page_regs.data[data->page][reg + bytes];
}

int rtq3700_emul_read_reg(const struct emul *emul, int reg, uint8_t *val)
{
	struct rtq3700_data *data = emul->data;

	if (val == NULL || data->page > RTQ3700_PAGE_EMUL_MAX) {
		return -EINVAL;
	}

	*val = rtq3700_emul_read_value(data, reg, 0);

	return 0;
}

static int rtq3700_emul_read(const struct emul *emul, int reg, uint8_t *val,
			     int bytes, void *unused_data)
{
	struct rtq3700_data *data = emul->data;

	if (val == NULL || data->page > RTQ3700_PAGE_EMUL_MAX) {
		return -EINVAL;
	}

	*val = rtq3700_emul_read_value(data, reg, bytes);
	LOG_DBG("Read page 0x%02x reg 0x%02x byte %d = 0x%02x", data->page, reg,
		bytes, *val);

	return 0;
}

static int rtq3700_emul_write(const struct emul *emul, int reg, uint8_t val,
			      int bytes, void *unused_data)
{
	struct rtq3700_data *data = emul->data;

	/* Test hook: simulate transient I2C NACKs to exercise driver retry. */
	if (data->write_nacks > 0) {
		data->write_nacks--;
		LOG_WRN("Injected write NACK (%u left)", data->write_nacks);
		return -EIO;
	}

	/* PAGE command (0x00): selects the active page on any bank. */
	if (reg == RTQ3700_PAGE_REG) {
		if (bytes == 1 && val <= RTQ3700_PAGE_EMUL_MAX) {
			data->page = val;
		}
		return 0;
	}

	/*
	 * NVM password / MFR_PASSWORD_SET_1 (0xFC) is a 16-bit register. It
	 * must be written as a PMBus Write Word; writing the full password
	 * value unlocks the bank, any other value locks it again.
	 */
	if (reg == RTQ3700_NVM_PASSWORD_REG) {
		if (bytes == 1) {
			data->password_lsb = val;
		} else if (bytes == 2) {
			uint16_t word = (uint16_t)data->password_lsb |
					((uint16_t)val << 8);

			data->unlocked = (word == RTQ3700_NVM_PASSWORD);
			LOG_DBG("Password write 0x%04x, unlocked=%d", word,
				data->unlocked);
		}
		return 0;
	}

	/*
	 * Bank 5x configuration registers are protected while locked. Mirror
	 * the part: a write to a protected register is NACKed, which surfaces
	 * as -EIO from the I2C emulation layer.
	 */
	if (rtq3700_emul_is_nvm_page(data) && !data->unlocked) {
		LOG_WRN("Write page 0x%02x reg 0x%02x NACKed (locked)",
			data->page, reg);
		return -EIO;
	}

	if (data->page <= RTQ3700_PAGE_EMUL_MAX) {
		int idx = reg + bytes - 1;

		if (idx >= 0 && idx <= RTQ3700_PAGE_REGS_MAX) {
			data->page_regs.data[data->page][idx] = val;
			LOG_DBG("Write page 0x%02x reg 0x%02x = 0x%02x",
				data->page, idx, val);
		}
		if (rtq3700_emul_is_nvm_page(data)) {
			data->nvm_write_bytes++;
		}
	}

	return 0;
}

static int rtq3700_emul_start_write(const struct emul *emul, int reg)
{
	struct rtq3700_data *data = emul->data;

	/* A new write transaction started; commit the previous Send Byte. */
	rtq3700_emul_commit_pending(data);

	/*
	 * Test hook: NACK the whole write message for a given register. This
	 * survives the driver's internal retries, so it can exhaust the retry
	 * budget and reach the error return paths.
	 */
	if (data->write_nack_reg == reg && data->write_nack_count > 0) {
		if (data->write_nack_skip > 0) {
			data->write_nack_skip--;
		} else {
			data->write_nack_count--;
			LOG_WRN("Injected write NACK for reg 0x%02x", reg);
			return -EIO;
		}
	}

	return 0;
}

static int rtq3700_emul_start_read(const struct emul *emul, int reg)
{
	struct rtq3700_data *data = emul->data;

	/*
	 * A read started, so the preceding register-address-only write was not
	 * a Send Byte. Drop any command latched for that write.
	 */
	data->pending_cmd = 0;

	/* Test hook: NACK the whole read transaction for a given register. */
	if (data->read_nack_reg == reg && data->read_nack_count > 0) {
		if (data->read_nack_skip > 0) {
			data->read_nack_skip--;
		} else {
			data->read_nack_count--;
			LOG_WRN("Injected read NACK for reg 0x%02x", reg);
			return -EIO;
		}
	}

	return 0;
}

static int rtq3700_emul_finish_write(const struct emul *emul, int reg,
				     int bytes)
{
	struct rtq3700_data *data = emul->data;

	/*
	 * Send Byte commands have a single byte message (the command itself),
	 * so they never reach the per-byte write handler above. Register writes
	 * always carry at least one data byte (bytes >= 2). The command is only
	 * latched here; it is committed when the next transfer starts (see
	 * rtq3700_emul_start_write).
	 */
	if (bytes == 1 && (reg == RTQ3700_CMD_STORE_USER_ALL ||
			   reg == RTQ3700_CMD_RESTORE_USER_ALL)) {
		data->pending_cmd = reg;
	}

	return 0;
}

static int rtq3700_emul_init(const struct emul *emul,
			     const struct device *parent)
{
	struct rtq3700_data *data = (struct rtq3700_data *)emul->data;
	struct i2c_common_emul_data *common_data = &data->common;

	i2c_common_emul_init(common_data);
	i2c_common_emul_set_read_func(common_data, rtq3700_emul_read, NULL);
	i2c_common_emul_set_write_func(common_data, rtq3700_emul_write, NULL);
	/* These have no public setters; assign the exposed fields directly. */
	common_data->start_write = rtq3700_emul_start_write;
	common_data->start_read = rtq3700_emul_start_read;
	common_data->finish_write = rtq3700_emul_finish_write;

	rtq3700_emul_reset_regs(emul);

	return 0;
}

void rtq3700_emul_reset_regs(const struct emul *emul)
{
	struct rtq3700_data *data = emul->data;

	data->page = RTQ3700_PAGE_GLOBAL;
	data->nvm_stat = RTQ3700_NVM_STATUS_OK;
	data->unlocked = false;
	data->password_lsb = 0;
	data->mfr_id = RTQ3700_MFR_ID;
	data->mfr_model = RTQ3700_MFR_MODEL_FH;
	data->mfr_revision = RTQ3700_EMUL_MFR_REVISION;
	data->mfr_config_id = RTQ3700_EMUL_MFR_CONFIG_ID;
	data->mfr_project_code = RTQ3700_EMUL_MFR_PROJECT_CODE;
	data->fw_version = 0;
	data->program_project_code = RTQ3700_EMUL_MFR_PROJECT_CODE;
	data->program_fw_version = RTQ3700_EMUL_FW_VERSION_PROGRAMMED;
	data->mfr_block_len = 0;
	data->checksum = 0;
	data->program_checksum = 0;
	data->nvm_write_bytes = 0;
	data->pending_cmd = 0;
	data->write_nacks = 0;
	data->write_nack_reg = -1;
	data->write_nack_skip = 0;
	data->write_nack_count = 0;
	data->read_nack_reg = -1;
	data->read_nack_skip = 0;
	data->read_nack_count = 0;
	data->mfr_str_len = RTQ3700_MFR_STRING_LEN;
	/* Reset the shared message state machine after a NACKed write. */
	data->common.msg_state = I2C_COMMON_EMUL_NONE_MSG;
	data->common.msg_byte = 0;
	data->common.cur_reg = 0;
	memset(&data->page_regs, 0, sizeof(data->page_regs));
}

void rtq3700_emul_set_nvm_stat(const struct emul *emul, uint8_t stat)
{
	struct rtq3700_data *data = emul->data;

	data->nvm_stat = stat;
}

void rtq3700_emul_set_mfr_id(const struct emul *emul, uint16_t id)
{
	struct rtq3700_data *data = emul->data;

	data->mfr_id = id;
}

void rtq3700_emul_set_mfr_model(const struct emul *emul, uint16_t model)
{
	struct rtq3700_data *data = emul->data;

	data->mfr_model = model;
}

void rtq3700_emul_set_checksum(const struct emul *emul, uint32_t checksum)
{
	struct rtq3700_data *data = emul->data;

	data->checksum = checksum;
}

void rtq3700_emul_set_program_checksum(const struct emul *emul,
				       uint32_t checksum)
{
	struct rtq3700_data *data = emul->data;

	data->program_checksum = checksum;
}

uint32_t rtq3700_emul_get_checksum(const struct emul *emul)
{
	struct rtq3700_data *data = emul->data;

	return data->checksum;
}

bool rtq3700_emul_is_unlocked(const struct emul *emul)
{
	struct rtq3700_data *data = emul->data;

	return data->unlocked;
}

uint32_t rtq3700_emul_get_nvm_write_bytes(const struct emul *emul)
{
	struct rtq3700_data *data = emul->data;

	return data->nvm_write_bytes;
}

void rtq3700_emul_set_write_nacks(const struct emul *emul, unsigned int nacks)
{
	struct rtq3700_data *data = emul->data;

	data->write_nacks = nacks;
}

unsigned int rtq3700_emul_get_write_nacks(const struct emul *emul)
{
	struct rtq3700_data *data = emul->data;

	return data->write_nacks;
}

void rtq3700_emul_set_write_nack(const struct emul *emul, int reg,
				 unsigned int skip, unsigned int count)
{
	struct rtq3700_data *data = emul->data;

	data->write_nack_reg = reg;
	data->write_nack_skip = skip;
	data->write_nack_count = count;
}

void rtq3700_emul_set_read_nack(const struct emul *emul, int reg,
				unsigned int skip, unsigned int count)
{
	struct rtq3700_data *data = emul->data;

	data->read_nack_reg = reg;
	data->read_nack_skip = skip;
	data->read_nack_count = count;
}

void rtq3700_emul_set_mfr_str_len(const struct emul *emul, uint8_t len)
{
	struct rtq3700_data *data = emul->data;

	data->mfr_str_len = len;
}

void rtq3700_emul_set_mfr_revision(const struct emul *emul, uint16_t revision)
{
	struct rtq3700_data *data = emul->data;

	data->mfr_revision = revision;
}

void rtq3700_emul_set_mfr_config_id(const struct emul *emul, uint8_t config_id)
{
	struct rtq3700_data *data = emul->data;

	data->mfr_config_id = config_id;
}

void rtq3700_emul_set_mfr_project_code(const struct emul *emul, uint16_t code)
{
	struct rtq3700_data *data = emul->data;

	data->mfr_project_code = code;
	data->program_project_code = code;
}

void rtq3700_emul_set_program_project_code(const struct emul *emul,
					   uint16_t code)
{
	struct rtq3700_data *data = emul->data;

	data->program_project_code = code;
}

void rtq3700_emul_set_fw_version(const struct emul *emul, uint16_t version)
{
	struct rtq3700_data *data = emul->data;

	data->fw_version = version;
}

void rtq3700_emul_set_program_fw_version(const struct emul *emul,
					 uint16_t version)
{
	struct rtq3700_data *data = emul->data;

	data->program_fw_version = version;
}

void rtq3700_emul_set_mfr_block_len(const struct emul *emul, uint8_t len)
{
	struct rtq3700_data *data = emul->data;

	data->mfr_block_len = len;
}

#define INIT_RTQ3700_EMUL(n)                                         \
	static struct i2c_common_emul_cfg common_cfg_##n;            \
	static struct rtq3700_data rtq3700_data_##n;                 \
	static struct i2c_common_emul_cfg common_cfg_##n = {         \
		.dev_label = DT_NODE_FULL_NAME(DT_DRV_INST(n)),      \
		.data = &rtq3700_data_##n.common,                    \
		.addr = DT_INST_REG_ADDR(n)                          \
	};                                                           \
	static struct rtq3700_data rtq3700_data_##n = {              \
		.common = { .cfg = &common_cfg_##n }                 \
	};                                                           \
	EMUL_DT_INST_DEFINE(n, rtq3700_emul_init, &rtq3700_data_##n, \
			    &common_cfg_##n, &i2c_common_emul_api, NULL)

DT_INST_FOREACH_STATUS_OKAY(INIT_RTQ3700_EMUL)
