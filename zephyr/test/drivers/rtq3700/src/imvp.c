/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "console.h"
#include "drivers/imvp/rtq3700.h"
#include "emul/emul_rtq3700.h"
#include "power.h"
#include "test/drivers/test_state.h"

#include <string.h>

#include <zephyr/drivers/gpio.h>
#include <zephyr/shell/shell.h>
#include <zephyr/shell/shell_dummy.h>
#include <zephyr/ztest.h>

#define RTQ3700_EMUL_NODE DT_NODELABEL(rtq3700_emul)

const struct emul *emul = EMUL_DT_GET(RTQ3700_EMUL_NODE);
const struct device *dev = DEVICE_DT_GET(RTQ3700_EMUL_NODE);

static const struct gpio_dt_spec en_gpio =
	GPIO_DT_SPEC_GET(RTQ3700_EMUL_NODE, enable_gpios);

/* Mirror of the driver's private data so tests can reset the cached page. */
struct rtq3700_test_data {
	uint8_t cur_page;
};

#define RTQ3700_TEST_PAGE_INVALID 0xFF

/* Checksum the DTS image is expected to program (update-crc). */
#define RTQ3700_TEST_EXPECTED_CRC 0x03E0

/* Mirror of the driver's I2C write retry budget (RTQ3700_TEST_WRITE_RETRIES).
 */
#define RTQ3700_TEST_WRITE_RETRIES 3

/*
 * The driver keeps these helpers static in firmware builds. They are only
 * exported (test_export_static) so this test can drive them directly.
 */
test_export_static int rtq3700_read_reg(const struct device *dev, uint8_t reg,
					uint8_t *val);
test_export_static int rtq3700_write_reg(const struct device *dev, uint8_t reg,
					 uint8_t val);
test_export_static int rtq3700_set_page(const struct device *dev, uint8_t page);
test_export_static int rtq3700_unlock_nvm(const struct device *dev);
test_export_static int rtq3700_lock_nvm(const struct device *dev);
test_export_static int rtq3700_store_config(const struct device *dev);
test_export_static int rtq3700_load_config(const struct device *dev);

static void rtq3700_imvp_test_reset(void *fixture)
{
	struct rtq3700_test_data *data = dev->data;

	rtq3700_emul_reset_regs(emul);
	data->cur_page = RTQ3700_TEST_PAGE_INVALID;
}

ZTEST(rtq3700_imvp, test_set_page_requires_off)
{
	/* The page can only be changed while the AP is off. */
	power_set_state(POWER_S0);
	zassert_equal(rtq3700_set_page(dev, RTQ3700_PAGE_NVM0), -EINVAL);

	power_set_state(POWER_G3);
	zassert_ok(rtq3700_set_page(dev, RTQ3700_PAGE_NVM0));
}

ZTEST(rtq3700_imvp, test_set_page_out_of_range)
{
	const char *buffer;
	size_t buffer_size;

	/* Allow shell thread to start and become active for console output */
	k_msleep(10);
	power_set_state(POWER_G3);
	shell_backend_dummy_clear_output(get_ec_shell());

	zassert_not_ok(shell_execute_cmd(get_ec_shell(), "imvp set_page 0x59"));
	buffer = shell_backend_dummy_get_output(get_ec_shell(), &buffer_size);
	zassert_not_null(strstr(buffer, "Page number out of range"));

	/* The last valid NVM page must still be accepted. */
	zassert_ok(shell_execute_cmd(get_ec_shell(), "imvp set_page 0x58"));
}

ZTEST(rtq3700_imvp, test_set_page_invalid_arg)
{
	/* A non-numeric page argument must be rejected before any I2C access.
	 */
	power_set_state(POWER_G3);

	zassert_not_ok(shell_execute_cmd(get_ec_shell(), "imvp set_page abc"));
}

ZTEST(rtq3700_imvp, test_page_isolation)
{
	uint8_t val;

	power_set_state(POWER_G3);
	zassert_ok(rtq3700_unlock_nvm(dev));

	zassert_ok(rtq3700_set_page(dev, RTQ3700_PAGE_NVM0));
	zassert_ok(rtq3700_write_reg(dev, 0x40, 0xAB));

	/* A different NVM page must not see the value written to page 0x50. */
	zassert_ok(rtq3700_set_page(dev, RTQ3700_PAGE_NVM0 + 1));
	zassert_ok(rtq3700_read_reg(dev, 0x40, &val));
	zassert_equal(val, 0x00);

	zassert_ok(rtq3700_set_page(dev, RTQ3700_PAGE_NVM0));
	zassert_ok(rtq3700_read_reg(dev, 0x40, &val));
	zassert_equal(val, 0xAB);
}

ZTEST(rtq3700_imvp, test_write_locked_nack)
{
	power_set_state(POWER_G3);
	zassert_ok(rtq3700_set_page(dev, RTQ3700_PAGE_NVM0));

	/* Bank 5x is password protected, so the write must be NACKed. */
	zassert_equal(rtq3700_write_reg(dev, 0x40, 0xAB), -EIO);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_write_retry_recovers)
{
	uint8_t val;

	power_set_state(POWER_G3);
	zassert_ok(rtq3700_unlock_nvm(dev));
	zassert_ok(rtq3700_set_page(dev, RTQ3700_PAGE_NVM0));

	/* A single transient NACK must be absorbed by the driver retry. */
	rtq3700_emul_set_write_nacks(emul, 1);
	zassert_ok(rtq3700_write_reg(dev, 0x40, 0xAB));
	zassert_equal(rtq3700_emul_get_write_nacks(emul), 0);

	/* The retried write must still have taken effect. */
	zassert_ok(rtq3700_read_reg(dev, 0x40, &val));
	zassert_equal(val, 0xAB);
}

ZTEST(rtq3700_imvp, test_write_retry_exhausted)
{
	power_set_state(POWER_G3);
	zassert_ok(rtq3700_unlock_nvm(dev));
	zassert_ok(rtq3700_set_page(dev, RTQ3700_PAGE_NVM0));

	/*
	 * More NACKs than the retry budget: the write must fail, and exactly
	 * RTQ3700_TEST_WRITE_RETRIES (3) attempts must be consumed.
	 */
	rtq3700_emul_set_write_nacks(emul, 10);
	zassert_equal(rtq3700_write_reg(dev, 0x40, 0xAB), -EIO);
	zassert_equal(rtq3700_emul_get_write_nacks(emul), 7);
}

ZTEST(rtq3700_imvp, test_unlock_write_and_relock)
{
	uint8_t val;

	power_set_state(POWER_G3);

	/* Once unlocked, the same register write must be accepted. */
	zassert_ok(rtq3700_unlock_nvm(dev));
	zassert_true(rtq3700_emul_is_unlocked(emul));
	zassert_ok(rtq3700_set_page(dev, RTQ3700_PAGE_NVM0));
	zassert_ok(rtq3700_write_reg(dev, 0x40, 0x5A));
	zassert_ok(rtq3700_read_reg(dev, 0x40, &val));
	zassert_equal(val, 0x5A);

	/* Locking the bank again must restore the protection. */
	zassert_ok(rtq3700_lock_nvm(dev));
	zassert_false(rtq3700_emul_is_unlocked(emul));
	zassert_ok(rtq3700_set_page(dev, RTQ3700_PAGE_NVM0));
	zassert_equal(rtq3700_write_reg(dev, 0x40, 0x00), -EIO);
}

ZTEST(rtq3700_imvp, test_dump_regs)
{
	const char *buffer;
	size_t buffer_size;

	/* Allow shell thread to start and become active for console output */
	k_msleep(10);
	power_set_state(POWER_G3);
	shell_backend_dummy_clear_output(get_ec_shell());

	/* No page selected yet. */
	zassert_ok(shell_execute_cmd(get_ec_shell(), "imvp dump_regs"));
	buffer = shell_backend_dummy_get_output(get_ec_shell(), &buffer_size);
	zassert_not_null(strstr(buffer, "No active page set"));

	/*
	 * dump_regs only reports the registers present in the NVM image for
	 * the selected page, and reads them back using the PMBus width encoded
	 * in the stream. Select page 0x50 and load it with the image values so
	 * every entry must match without a diff.
	 */
	zassert_ok(rtq3700_unlock_nvm(dev));
	zassert_ok(rtq3700_set_page(dev, RTQ3700_PAGE_NVM0));
	/* reg 0x21 is a byte; reg 0x22 is a little-endian word (0x1234). */
	zassert_ok(rtq3700_write_reg(dev, 0x21, 0x5A));
	zassert_ok(rtq3700_write_reg(dev, 0x22, 0x34));
	zassert_ok(rtq3700_write_reg(dev, 0x23, 0x12));
	/* reg 0x30..0x33 is a block write (len 3). */
	zassert_ok(rtq3700_write_reg(dev, 0x30, 0x03));
	zassert_ok(rtq3700_write_reg(dev, 0x31, 0x11));
	zassert_ok(rtq3700_write_reg(dev, 0x32, 0x22));
	zassert_ok(rtq3700_write_reg(dev, 0x33, 0x33));
	/* reg 0x34..0x37 is a 32-bit value (0x11223344). */
	zassert_ok(rtq3700_write_reg(dev, 0x34, 0x44));
	zassert_ok(rtq3700_write_reg(dev, 0x35, 0x33));
	zassert_ok(rtq3700_write_reg(dev, 0x36, 0x22));
	zassert_ok(rtq3700_write_reg(dev, 0x37, 0x11));
	/* reg 0x3A..0x3E is a raw 5-byte value. */
	zassert_ok(rtq3700_write_reg(dev, 0x3A, 0x01));
	zassert_ok(rtq3700_write_reg(dev, 0x3B, 0x02));
	zassert_ok(rtq3700_write_reg(dev, 0x3C, 0x03));
	zassert_ok(rtq3700_write_reg(dev, 0x3D, 0x04));
	zassert_ok(rtq3700_write_reg(dev, 0x3E, 0x05));

	shell_backend_dummy_clear_output(get_ec_shell());
	zassert_ok(shell_execute_cmd(get_ec_shell(), "imvp dump_regs"));
	buffer = shell_backend_dummy_get_output(get_ec_shell(), &buffer_size);
	zassert_not_null(strstr(buffer, "Page: 0x50"));
	zassert_not_null(strstr(buffer, "[21h] = 0x5A"));
	zassert_not_null(strstr(buffer, "[22h] = 0x1234"));
	zassert_not_null(strstr(buffer, "[30h] block len 3: 11 22 33"));
	zassert_not_null(strstr(buffer, "[34h] = 0x11223344"));
	zassert_not_null(strstr(buffer, "[3Ah] raw: 01 02 03 04 05"));
	zassert_true(strstr(buffer, "No NVM entries") == NULL);
	zassert_true(strstr(buffer, "<-- diff") == NULL);
}

ZTEST(rtq3700_imvp, test_dump_regs_diff)
{
	const char *buffer;
	size_t buffer_size;

	/* Allow shell thread to start and become active for console output */
	k_msleep(10);
	power_set_state(POWER_G3);
	/* Bank 5x is left blank, so every image entry must show a diff. */
	zassert_ok(rtq3700_set_page(dev, RTQ3700_PAGE_NVM0));
	shell_backend_dummy_clear_output(get_ec_shell());

	zassert_ok(shell_execute_cmd(get_ec_shell(), "imvp dump_regs"));
	buffer = shell_backend_dummy_get_output(get_ec_shell(), &buffer_size);
	zassert_not_null(strstr(buffer, "Page: 0x50"));
	/* Read Byte / Read Word mismatch. */
	zassert_not_null(strstr(buffer, "[21h] = 0x00  <-- diff"));
	zassert_not_null(strstr(buffer, "img 0x5A"));
	zassert_not_null(strstr(buffer, "[22h] = 0x0000  <-- diff"));
	zassert_not_null(strstr(buffer, "img 0x1234"));
	/* Block Read mismatch. */
	zassert_not_null(strstr(buffer, "[30h] block len 0: 00 00 00"));
	zassert_not_null(strstr(buffer, "img len 3: 11 22 33"));
	/* Read 32 mismatch. */
	zassert_not_null(strstr(buffer, "[34h] = 0x00000000  <-- diff"));
	zassert_not_null(strstr(buffer, "img 0x11223344"));
	/* Raw mismatch. */
	zassert_not_null(strstr(buffer, "[3Ah] raw: 00 00 00 00 00"));
	zassert_not_null(strstr(buffer, "img: 01 02 03 04 05"));
}

ZTEST(rtq3700_imvp, test_dump_regs_read_error)
{
	const char *buffer;
	size_t buffer_size;

	/* Allow shell thread to start and become active for console output */
	k_msleep(10);
	power_set_state(POWER_G3);
	zassert_ok(rtq3700_set_page(dev, RTQ3700_PAGE_NVM0));

	/* Read Byte path error. */
	rtq3700_emul_set_read_nack(emul, 0x21, 0, 1);
	shell_backend_dummy_clear_output(get_ec_shell());
	zassert_ok(shell_execute_cmd(get_ec_shell(), "imvp dump_regs"));
	buffer = shell_backend_dummy_get_output(get_ec_shell(), &buffer_size);
	zassert_not_null(strstr(buffer, "[21h] read error"));

	/* Burst Read path error (word entry 0x22). */
	rtq3700_emul_set_read_nack(emul, 0x22, 0, 1);
	shell_backend_dummy_clear_output(get_ec_shell());
	zassert_ok(shell_execute_cmd(get_ec_shell(), "imvp dump_regs"));
	buffer = shell_backend_dummy_get_output(get_ec_shell(), &buffer_size);
	zassert_not_null(strstr(buffer, "[22h] read error"));
}

ZTEST(rtq3700_imvp, test_dump_regs_no_entries)
{
	const char *buffer;
	size_t buffer_size;

	/* Allow shell thread to start and become active for console output */
	k_msleep(10);
	power_set_state(POWER_G3);
	/* The global page holds no registers in the image. */
	zassert_ok(rtq3700_set_page(dev, RTQ3700_PAGE_GLOBAL));
	shell_backend_dummy_clear_output(get_ec_shell());

	zassert_ok(shell_execute_cmd(get_ec_shell(), "imvp dump_regs"));
	buffer = shell_backend_dummy_get_output(get_ec_shell(), &buffer_size);
	zassert_not_null(strstr(buffer, "No NVM entries for this page"));
}

ZTEST(rtq3700_imvp, test_set_regs_skip)
{
	uint8_t val;

	power_set_state(POWER_G3);
	zassert_ok(rtq3700_set_page(dev, RTQ3700_PAGE_GLOBAL));
	/* Reg 0 is the PAGE command and is intercepted by the emulator, so
	 * plain registers are used instead.
	 */
	zassert_ok(rtq3700_write_reg(dev, 1, 0x10));
	zassert_ok(rtq3700_write_reg(dev, 2, 0x20));
	zassert_ok(rtq3700_write_reg(dev, 3, 0x30));

	/* '-' must leave the middle register untouched. */
	zassert_ok(shell_execute_cmd(get_ec_shell(),
				     "imvp set_regs 1 0x11 - 0x33"));

	zassert_ok(rtq3700_read_reg(dev, 1, &val));
	zassert_equal(val, 0x11);
	zassert_ok(rtq3700_read_reg(dev, 2, &val));
	zassert_equal(val, 0x20);
	zassert_ok(rtq3700_read_reg(dev, 3, &val));
	zassert_equal(val, 0x33);
}

ZTEST(rtq3700_imvp, test_set_regs_high_register)
{
	uint8_t val;

	power_set_state(POWER_G3);
	zassert_ok(rtq3700_set_page(dev, RTQ3700_PAGE_GLOBAL));

	/* Registers above 0x7F must be addressable through the shell. */
	zassert_ok(
		shell_execute_cmd(get_ec_shell(), "imvp set_regs 0x80 0x5a"));
	zassert_ok(rtq3700_read_reg(dev, 0x80, &val));
	zassert_equal(val, 0x5a);

	/* Consecutive writes reaching 0xFF must not wrap back to 0x00. */
	zassert_ok(shell_execute_cmd(get_ec_shell(),
				     "imvp set_regs 0xfe 0xa5 0x5a"));
	zassert_ok(rtq3700_read_reg(dev, 0xfe, &val));
	zassert_equal(val, 0xa5);
	zassert_ok(rtq3700_read_reg(dev, 0xff, &val));
	zassert_equal(val, 0x5a);

	/* Reg 0x00 is the PAGE command and must not be touched. */
	zassert_ok(rtq3700_read_reg(dev, 0x01, &val));
	zassert_equal(val, 0x00);
}

ZTEST(rtq3700_imvp, test_set_regs_rejects_invalid)
{
	uint8_t val;

	power_set_state(POWER_G3);
	zassert_ok(rtq3700_set_page(dev, RTQ3700_PAGE_GLOBAL));
	zassert_ok(rtq3700_write_reg(dev, 0x80, 0x11));

	/* Addresses outside the 8-bit PMBus range are rejected. */
	zassert_not_ok(
		shell_execute_cmd(get_ec_shell(), "imvp set_regs 0x100 0x22"));
	/* Non-numeric start register is rejected instead of defaulting to 0. */
	zassert_not_ok(
		shell_execute_cmd(get_ec_shell(), "imvp set_regs zero 0x22"));
	/* The PAGE register must be changed with 'imvp set_page'. */
	zassert_not_ok(
		shell_execute_cmd(get_ec_shell(), "imvp set_regs 0x00 0x52"));
	/* Values wider than one byte are rejected instead of truncated. */
	zassert_not_ok(
		shell_execute_cmd(get_ec_shell(), "imvp set_regs 0x80 0x100"));
	/* At least one value argument is required. */
	zassert_not_ok(shell_execute_cmd(get_ec_shell(), "imvp set_regs 0x01"));

	/* No write reached the emulator and the page selection is unchanged. */
	zassert_ok(rtq3700_read_reg(dev, 0x80, &val));
	zassert_equal(val, 0x11);
	zassert_ok(rtq3700_read_reg(dev, 0x01, &val));
	zassert_equal(val, 0x00);
}

ZTEST(rtq3700_imvp, test_info)
{
	const char *buffer;
	size_t buffer_size;

	/* Allow shell thread to start and become active for console output */
	k_msleep(10);
	power_set_state(POWER_G3);
	rtq3700_emul_set_checksum(emul, RTQ3700_TEST_EXPECTED_CRC);
	shell_backend_dummy_clear_output(get_ec_shell());

	zassert_ok(shell_execute_cmd(get_ec_shell(), "imvp info"));
	buffer = shell_backend_dummy_get_output(get_ec_shell(), &buffer_size);

	/* MFR_ID "RT", MFR_MODEL "FH" and the loaded checksum. */
	zassert_not_null(strstr(buffer, "0x5452"));
	zassert_not_null(strstr(buffer, "0x4846"));
	zassert_not_null(strstr(buffer, "0x03E0"));
}

ZTEST(rtq3700_imvp, test_update_full_flow)
{
	struct rtq3700_test_data *data = dev->data;

	power_set_state(POWER_G3);

	/* NVM starts blank so the programming path must run. */
	zassert_equal(rtq3700_emul_get_checksum(emul), 0x0000);
	rtq3700_emul_set_program_checksum(emul, RTQ3700_TEST_EXPECTED_CRC);

	zassert_ok(shell_execute_cmd(get_ec_shell(), "imvp update"));

	/* STORE_USER_ALL must expose the freshly programmed checksum. */
	zassert_equal(rtq3700_emul_get_checksum(emul),
		      RTQ3700_TEST_EXPECTED_CRC);
	/* 16 image bytes (1 + 2 + 4 + 4 + 5) and the redo auto-calibration
	 * trigger written on page 0x50.
	 */
	zassert_equal(rtq3700_emul_get_nvm_write_bytes(emul), 17);
	/* The bank must be re-locked once the update finishes. */
	zassert_false(rtq3700_emul_is_unlocked(emul));
	/* The rail was cut afterwards, so no page may stay cached. */
	zassert_equal(data->cur_page, RTQ3700_TEST_PAGE_INVALID);
}

ZTEST(rtq3700_imvp, test_update_no_need)
{
	power_set_state(POWER_G3);

	/* FW version and checksum both match the image: nothing to program. */
	rtq3700_emul_set_fw_version(emul, 0x0001);
	rtq3700_emul_set_checksum(emul, RTQ3700_TEST_EXPECTED_CRC);
	rtq3700_emul_set_program_checksum(emul, RTQ3700_TEST_EXPECTED_CRC);

	zassert_ok(shell_execute_cmd(get_ec_shell(), "imvp update"));

	zassert_equal(rtq3700_emul_get_checksum(emul),
		      RTQ3700_TEST_EXPECTED_CRC);
	/* Nothing was programmed and the bank was never unlocked. */
	zassert_equal(rtq3700_emul_get_nvm_write_bytes(emul), 0);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_wrong_identity)
{
	power_set_state(POWER_G3);

	/* A foreign part must be rejected before the bank is touched. */
	rtq3700_emul_set_mfr_model(emul, 0x0000);
	rtq3700_emul_set_program_checksum(emul, RTQ3700_TEST_EXPECTED_CRC);

	zassert_not_ok(shell_execute_cmd(get_ec_shell(), "imvp update"));

	zassert_equal(rtq3700_emul_get_nvm_write_bytes(emul), 0);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_load_not_done)
{
	power_set_state(POWER_G3);

	/* LOAD_DONE (bit 7) is clear, so the update must abort early. */
	rtq3700_emul_set_nvm_stat(emul, 0x00);
	rtq3700_emul_set_program_checksum(emul, RTQ3700_TEST_EXPECTED_CRC);

	zassert_not_ok(shell_execute_cmd(get_ec_shell(), "imvp update"));

	zassert_equal(rtq3700_emul_get_nvm_write_bytes(emul), 0);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_store_load_requires_off)
{
	power_set_state(POWER_S0);

	zassert_equal(rtq3700_set_page(dev, RTQ3700_PAGE_NVM0), -EINVAL);
	zassert_equal(rtq3700_store_config(dev), -EINVAL);
	zassert_equal(rtq3700_load_config(dev), -EINVAL);
}

ZTEST(rtq3700_imvp, test_update_requires_off)
{
	const char *buffer;
	size_t buffer_size;

	power_set_state(POWER_S0);
	zassert_ok(gpio_pin_configure_dt(&en_gpio, GPIO_OUTPUT_INACTIVE));
	shell_backend_dummy_clear_output(get_ec_shell());

	zassert_not_ok(shell_execute_cmd(get_ec_shell(), "imvp update"));
	buffer = shell_backend_dummy_get_output(get_ec_shell(), &buffer_size);
	zassert_not_null(strstr(buffer, "AP not off"));

	/* The rail must stay up and the NVM must remain untouched. */
	zassert_equal(gpio_pin_get_dt(&en_gpio), 0);
	zassert_equal(rtq3700_emul_get_nvm_write_bytes(emul), 0);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

/*
 * Run the update shell command with the given image checksum and return its
 * result, so a failed update is reported to the caller instead of being
 * silently swallowed.
 */
static int run_update(void)
{
	power_set_state(POWER_G3);
	rtq3700_emul_set_program_checksum(emul, RTQ3700_TEST_EXPECTED_CRC);
	return shell_execute_cmd(get_ec_shell(), "imvp update");
}

ZTEST(rtq3700_imvp, test_set_page_write_fail)
{
	power_set_state(POWER_G3);

	/* Exhaust the write retries on the PAGE command itself. */
	rtq3700_emul_set_write_nack(emul, RTQ3700_PAGE_REG, 0,
				    RTQ3700_TEST_WRITE_RETRIES);
	zassert_equal(rtq3700_set_page(dev, RTQ3700_PAGE_NVM0), -EIO);
}

ZTEST(rtq3700_imvp, test_update_set_page_fail)
{
	/* The first PAGE write (NVM status poll) succeeds, the next fails. */
	rtq3700_emul_set_write_nack(emul, RTQ3700_PAGE_REG, 1,
				    RTQ3700_TEST_WRITE_RETRIES);
	zassert_not_ok(run_update());

	/* Nothing was programmed. */
	zassert_equal(rtq3700_emul_get_nvm_write_bytes(emul), 0);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_mfr_id_read_fail)
{
	rtq3700_emul_set_read_nack(emul, RTQ3700_MFR_ID_REG, 0, 1);
	zassert_not_ok(run_update());

	zassert_equal(rtq3700_emul_get_nvm_write_bytes(emul), 0);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_mfr_model_read_fail)
{
	rtq3700_emul_set_read_nack(emul, RTQ3700_MFR_MODEL_REG, 0, 1);
	zassert_not_ok(run_update());

	zassert_equal(rtq3700_emul_get_nvm_write_bytes(emul), 0);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_mfr_short_string)
{
	/* A malformed block read (count < 2) must be rejected with -EPROTO. */
	rtq3700_emul_set_mfr_str_len(emul, 1);
	zassert_not_ok(run_update());

	zassert_equal(rtq3700_emul_get_nvm_write_bytes(emul), 0);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_checksum_read_fail)
{
	rtq3700_emul_set_read_nack(emul, RTQ3700_MFR_NVM_CHECKSUM_REG, 0, 1);
	zassert_not_ok(run_update());

	zassert_equal(rtq3700_emul_get_nvm_write_bytes(emul), 0);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_unlock_fail)
{
	/* All unlock password writes are NACKed, so the image is not sent. */
	rtq3700_emul_set_write_nack(emul, RTQ3700_NVM_PASSWORD_REG, 0,
				    RTQ3700_TEST_WRITE_RETRIES);
	zassert_not_ok(run_update());

	zassert_equal(rtq3700_emul_get_nvm_write_bytes(emul), 0);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_apply_fail)
{
	/* The first image register write fails, aborting the replay. */
	rtq3700_emul_set_write_nack(emul, 0x21, 0, RTQ3700_TEST_WRITE_RETRIES);
	zassert_not_ok(run_update());

	zassert_equal(rtq3700_emul_get_nvm_write_bytes(emul), 0);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_store_fail)
{
	/* The whole image is written but STORE_USER_ALL is NACKed. */
	rtq3700_emul_set_write_nack(emul, RTQ3700_CMD_STORE_USER_ALL, 0,
				    RTQ3700_TEST_WRITE_RETRIES);
	zassert_not_ok(run_update());

	zassert_equal(rtq3700_emul_get_nvm_write_bytes(emul), 16);
	/* Without a successful store the checksum must be unchanged. */
	zassert_equal(rtq3700_emul_get_checksum(emul), 0);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_pgm_timeout)
{
	/* PGM_DONE (bit 6) never reports done after the store. */
	rtq3700_emul_set_nvm_stat(emul, RTQ3700_NVM_STATUS_LOAD_DONE);
	zassert_not_ok(run_update());

	zassert_equal(rtq3700_emul_get_checksum(emul),
		      RTQ3700_TEST_EXPECTED_CRC);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_restore_fail)
{
	/* Program succeeds but RESTORE_USER_ALL is NACKed. */
	rtq3700_emul_set_write_nack(emul, RTQ3700_CMD_RESTORE_USER_ALL, 0,
				    RTQ3700_TEST_WRITE_RETRIES);
	zassert_not_ok(run_update());

	zassert_equal(rtq3700_emul_get_checksum(emul),
		      RTQ3700_TEST_EXPECTED_CRC);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_status_not_ok)
{
	/* Status never reaches 0xE0 (bit 5 stuck low). */
	rtq3700_emul_set_nvm_stat(emul, RTQ3700_NVM_STATUS_LOAD_DONE |
						RTQ3700_NVM_STATUS_PGM_DONE);
	zassert_not_ok(run_update());

	zassert_equal(rtq3700_emul_get_checksum(emul),
		      RTQ3700_TEST_EXPECTED_CRC);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_autocal_set_page_fail)
{
	/* The 9th PAGE command selects the NVM page for auto calibration. */
	rtq3700_emul_set_write_nack(emul, RTQ3700_PAGE_REG, 8,
				    RTQ3700_TEST_WRITE_RETRIES);
	zassert_not_ok(run_update());

	zassert_equal(rtq3700_emul_get_checksum(emul),
		      RTQ3700_TEST_EXPECTED_CRC);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_autocal_fail)
{
	rtq3700_emul_set_write_nack(emul, RTQ3700_REDO_AUTOK_REG, 0,
				    RTQ3700_TEST_WRITE_RETRIES);
	zassert_not_ok(run_update());

	zassert_equal(rtq3700_emul_get_checksum(emul),
		      RTQ3700_TEST_EXPECTED_CRC);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_verify_set_page_fail)
{
	/* The 10th PAGE command selects the global page for verification. */
	rtq3700_emul_set_write_nack(emul, RTQ3700_PAGE_REG, 9,
				    RTQ3700_TEST_WRITE_RETRIES);
	zassert_not_ok(run_update());

	zassert_equal(rtq3700_emul_get_checksum(emul),
		      RTQ3700_TEST_EXPECTED_CRC);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_readback_fail)
{
	/* The first checksum read passes, the read-back after programming
	 * fails. */
	rtq3700_emul_set_read_nack(emul, RTQ3700_MFR_NVM_CHECKSUM_REG, 1, 1);
	zassert_not_ok(run_update());

	zassert_equal(rtq3700_emul_get_checksum(emul),
		      RTQ3700_TEST_EXPECTED_CRC);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_checksum_mismatch)
{
	/* Program a different checksum than the image expects. */
	power_set_state(POWER_G3);
	rtq3700_emul_set_program_checksum(emul, 0x0123);
	zassert_not_ok(shell_execute_cmd(get_ec_shell(), "imvp update"));

	/* Step 14 retries from step 7 three times before giving up. */
	zassert_equal(rtq3700_emul_get_nvm_write_bytes(emul), 17 * 3);
	zassert_equal(rtq3700_emul_get_checksum(emul), 0x0123);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_lock_fail)
{
	/* The unlock succeeds, but re-locking the bank is NACKed. */
	rtq3700_emul_set_write_nack(emul, RTQ3700_NVM_PASSWORD_REG, 1,
				    RTQ3700_TEST_WRITE_RETRIES);
	zassert_not_ok(run_update());

	zassert_equal(rtq3700_emul_get_checksum(emul),
		      RTQ3700_TEST_EXPECTED_CRC);
	/* The lock word never reached the part. */
	zassert_true(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_shell_requires_off)
{
	/* Allow shell thread to start and become active for console output */
	k_msleep(10);
	power_set_state(POWER_S0);

	zassert_not_ok(shell_execute_cmd(get_ec_shell(), "imvp set_page 0x50"));
	zassert_not_ok(
		shell_execute_cmd(get_ec_shell(), "imvp set_regs 0x01 0x11"));
	zassert_not_ok(shell_execute_cmd(get_ec_shell(), "imvp info"));
	zassert_not_ok(shell_execute_cmd(get_ec_shell(), "imvp dump_regs"));
}

ZTEST(rtq3700_imvp, test_set_regs_error)
{
	power_set_state(POWER_G3);

	/* No page selected yet. */
	zassert_not_ok(
		shell_execute_cmd(get_ec_shell(), "imvp set_regs 0x01 0x11"));

	/* A register write failure aborts the command. */
	zassert_ok(rtq3700_set_page(dev, RTQ3700_PAGE_GLOBAL));
	rtq3700_emul_set_write_nack(emul, 0x01, 0, RTQ3700_TEST_WRITE_RETRIES);
	zassert_not_ok(
		shell_execute_cmd(get_ec_shell(), "imvp set_regs 0x01 0x11"));
}

ZTEST(rtq3700_imvp, test_info_set_page_fail)
{
	power_set_state(POWER_G3);

	rtq3700_emul_set_write_nack(emul, RTQ3700_PAGE_REG, 0,
				    RTQ3700_TEST_WRITE_RETRIES);
	zassert_not_ok(shell_execute_cmd(get_ec_shell(), "imvp info"));
}

ZTEST(rtq3700_imvp, test_info_mfr_id_read_fail)
{
	power_set_state(POWER_G3);

	rtq3700_emul_set_read_nack(emul, RTQ3700_MFR_ID_REG, 0, 1);
	zassert_not_ok(shell_execute_cmd(get_ec_shell(), "imvp info"));
}

ZTEST(rtq3700_imvp, test_info_mfr_model_read_fail)
{
	power_set_state(POWER_G3);

	rtq3700_emul_set_read_nack(emul, RTQ3700_MFR_MODEL_REG, 0, 1);
	zassert_not_ok(shell_execute_cmd(get_ec_shell(), "imvp info"));
}

ZTEST(rtq3700_imvp, test_info_mfr_revision_read_fail)
{
	power_set_state(POWER_G3);

	rtq3700_emul_set_read_nack(emul, RTQ3700_MFR_REVISION_REG, 0, 1);
	zassert_not_ok(shell_execute_cmd(get_ec_shell(), "imvp info"));
}

ZTEST(rtq3700_imvp, test_info_mfr_config_id_read_fail)
{
	power_set_state(POWER_G3);

	rtq3700_emul_set_read_nack(emul, RTQ3700_MFR_CONFIG_ID_REG, 0, 1);
	zassert_not_ok(shell_execute_cmd(get_ec_shell(), "imvp info"));
}

ZTEST(rtq3700_imvp, test_info_mfr_project_code_read_fail)
{
	power_set_state(POWER_G3);

	rtq3700_emul_set_read_nack(emul, RTQ3700_MFR_PROJECT_CODE_REG, 0, 1);
	zassert_not_ok(shell_execute_cmd(get_ec_shell(), "imvp info"));
}

ZTEST(rtq3700_imvp, test_info_fw_version_read_fail)
{
	power_set_state(POWER_G3);

	rtq3700_emul_set_read_nack(emul, RTQ3700_MFR_FW_VERSION_REG, 0, 1);
	zassert_not_ok(shell_execute_cmd(get_ec_shell(), "imvp info"));
}

ZTEST(rtq3700_imvp, test_info_checksum_read_fail)
{
	power_set_state(POWER_G3);

	rtq3700_emul_set_read_nack(emul, RTQ3700_MFR_NVM_CHECKSUM_REG, 0, 1);
	zassert_not_ok(shell_execute_cmd(get_ec_shell(), "imvp info"));
}

ZTEST(rtq3700_imvp, test_info_set_page_nvm_fail)
{
	power_set_state(POWER_G3);

	/* The first PAGE write (GLOBAL) must pass, the NVM0 one must fail. */
	rtq3700_emul_set_write_nack(emul, RTQ3700_PAGE_REG, 1,
				    RTQ3700_TEST_WRITE_RETRIES);
	zassert_not_ok(shell_execute_cmd(get_ec_shell(), "imvp info"));
}

ZTEST(rtq3700_imvp, test_info_status_read_fail)
{
	power_set_state(POWER_G3);

	rtq3700_emul_set_read_nack(emul, RTQ3700_NVM_STATUS_REG, 0, 1);
	zassert_not_ok(shell_execute_cmd(get_ec_shell(), "imvp info"));
}

ZTEST(rtq3700_imvp, test_load_store_shell)
{
	power_set_state(POWER_G3);

	zassert_ok(shell_execute_cmd(get_ec_shell(), "imvp load_cfg"));
	zassert_ok(shell_execute_cmd(get_ec_shell(), "imvp store_cfg"));
}

ZTEST(rtq3700_imvp, test_config_helpers_set_page_fail)
{
	power_set_state(POWER_G3);

	/* Each helper selects a page first; fail that PAGE write in turn. */
	rtq3700_emul_set_write_nack(emul, RTQ3700_PAGE_REG, 0,
				    RTQ3700_TEST_WRITE_RETRIES);
	zassert_equal(rtq3700_unlock_nvm(dev), -EIO);

	rtq3700_emul_set_write_nack(emul, RTQ3700_PAGE_REG, 0,
				    RTQ3700_TEST_WRITE_RETRIES);
	zassert_equal(rtq3700_lock_nvm(dev), -EIO);

	rtq3700_emul_set_write_nack(emul, RTQ3700_PAGE_REG, 0,
				    RTQ3700_TEST_WRITE_RETRIES);
	zassert_equal(rtq3700_store_config(dev), -EIO);

	rtq3700_emul_set_write_nack(emul, RTQ3700_PAGE_REG, 0,
				    RTQ3700_TEST_WRITE_RETRIES);
	zassert_equal(rtq3700_load_config(dev), -EIO);
}

ZTEST(rtq3700_imvp, test_update_mfr_revision_read_fail)
{
	rtq3700_emul_set_read_nack(emul, RTQ3700_MFR_REVISION_REG, 0, 1);
	zassert_not_ok(run_update());

	zassert_equal(rtq3700_emul_get_nvm_write_bytes(emul), 0);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_mfr_config_id_read_fail)
{
	rtq3700_emul_set_read_nack(emul, RTQ3700_MFR_CONFIG_ID_REG, 0, 1);
	zassert_not_ok(run_update());

	zassert_equal(rtq3700_emul_get_nvm_write_bytes(emul), 0);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_mfr_project_code_read_fail)
{
	rtq3700_emul_set_read_nack(emul, RTQ3700_MFR_PROJECT_CODE_REG, 0, 1);
	zassert_not_ok(run_update());

	zassert_equal(rtq3700_emul_get_nvm_write_bytes(emul), 0);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_fw_version_read_fail)
{
	rtq3700_emul_set_read_nack(emul, RTQ3700_MFR_FW_VERSION_REG, 0, 1);
	zassert_not_ok(run_update());

	zassert_equal(rtq3700_emul_get_nvm_write_bytes(emul), 0);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_block_len_mismatch)
{
	/* A malformed block reply must be rejected with -EPROTO. */
	rtq3700_emul_set_mfr_block_len(emul, 1);
	zassert_not_ok(run_update());

	zassert_equal(rtq3700_emul_get_nvm_write_bytes(emul), 0);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_revision_mismatch)
{
	rtq3700_emul_set_mfr_revision(emul, 0x1111);
	zassert_not_ok(run_update());

	zassert_equal(rtq3700_emul_get_nvm_write_bytes(emul), 0);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_config_id_mismatch)
{
	rtq3700_emul_set_mfr_config_id(emul, 0x5A);
	zassert_not_ok(run_update());

	zassert_equal(rtq3700_emul_get_nvm_write_bytes(emul), 0);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_project_code_mismatch)
{
	rtq3700_emul_set_mfr_project_code(emul, 0x1234);
	zassert_not_ok(run_update());

	zassert_equal(rtq3700_emul_get_nvm_write_bytes(emul), 0);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_fw_version_only_still_programs)
{
	/*
	 * A matching FW version alone must not skip the update: step 5 also
	 * requires the checksum to match, otherwise a corrupted image whose
	 * version register still looks valid would never be repaired.
	 */
	rtq3700_emul_set_fw_version(emul, 0x0001);
	zassert_ok(run_update());

	zassert_equal(rtq3700_emul_get_nvm_write_bytes(emul), 17);
	zassert_equal(rtq3700_emul_get_checksum(emul),
		      RTQ3700_TEST_EXPECTED_CRC);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_downgrade_skip)
{
	/* The programmed version is newer than the image: do not downgrade. */
	rtq3700_emul_set_fw_version(emul, 0x0002);
	zassert_ok(run_update());

	zassert_equal(rtq3700_emul_get_nvm_write_bytes(emul), 0);
	zassert_equal(rtq3700_emul_get_checksum(emul), 0);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_erased_fw_still_programs)
{
	/*
	 * An erased FW version (0xFFFF) must not be mistaken for a newer part;
	 * a blank chip still has to be programmed.
	 */
	rtq3700_emul_set_fw_version(emul, 0xFFFF);
	zassert_ok(run_update());

	zassert_equal(rtq3700_emul_get_nvm_write_bytes(emul), 17);
	zassert_equal(rtq3700_emul_get_checksum(emul),
		      RTQ3700_TEST_EXPECTED_CRC);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_post_fw_version_mismatch)
{
	/* STORE_USER_ALL commits a FW version that does not match the DT. */
	rtq3700_emul_set_program_fw_version(emul, 0x0002);
	zassert_not_ok(run_update());

	/* The image was programmed but the step 14 check failed every retry. */
	zassert_equal(rtq3700_emul_get_nvm_write_bytes(emul), 17 * 3);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST(rtq3700_imvp, test_update_post_project_code_mismatch)
{
	/* STORE_USER_ALL commits a project code that does not match the DT. */
	rtq3700_emul_set_program_project_code(emul, 0x1234);
	zassert_not_ok(run_update());

	zassert_equal(rtq3700_emul_get_nvm_write_bytes(emul), 17 * 3);
	zassert_false(rtq3700_emul_is_unlocked(emul));
}

ZTEST_SUITE(rtq3700_imvp, drivers_predicate_pre_main, NULL,
	    rtq3700_imvp_test_reset, NULL, NULL);
