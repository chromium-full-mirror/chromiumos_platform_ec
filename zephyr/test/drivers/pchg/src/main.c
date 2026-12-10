/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "console.h"
#include "driver/nfc/ctn730.h"
#include "driver/wpc/cps8100.h"
#include "emul/emul_common_i2c.h"
#include "emul/i2c_mock.h"
#include "gpio.h"
#include "i2c.h"
#include "peripheral_charger.h"

#include <string.h>

#include <zephyr/drivers/emul.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/shell/shell.h>
#include <zephyr/ztest.h>

/* Exposed by test_export_static in common/peripheral_charger.c */
const char *_text_event(enum pchg_event event);
const char *_text_state(enum pchg_state state);

static int ctn730_mock_read_mode;

static int ctn730_mock_write_fn(const struct emul *emul, int reg, uint8_t val,
				int bytes, void *data)
{
	ARG_UNUSED(emul);
	ARG_UNUSED(reg);
	ARG_UNUSED(val);
	ARG_UNUSED(bytes);
	ARG_UNUSED(data);
	return 0;
}

static int ctn730_mock_read_fn(const struct emul *emul, int reg, uint8_t *val,
			       int bytes, void *data)
{
	ARG_UNUSED(emul);
	ARG_UNUSED(reg);
	ARG_UNUSED(data);

	if (ctn730_mock_read_mode == 1) {
		/* Overflow response: length = 0x40 > CTN730_MESSAGE_BUFFER_SIZE
		 */
		if (bytes == 0)
			*val = (CTN730_MESSAGE_TYPE_RESPONSE << 6) |
			       WLC_HOST_CTRL_DUMP_STATUS;
		else if (bytes == 1)
			*val = 0x40;
		else
			*val = 0;
	} else {
		/* Normal response: length = 2, payload[0] = WLC_HOST_STATUS_OK
		 */
		if (bytes == 0)
			*val = (CTN730_MESSAGE_TYPE_RESPONSE << 6) |
			       WLC_HOST_CTRL_DUMP_STATUS;
		else if (bytes == 1)
			*val = 2;
		else
			*val = WLC_HOST_STATUS_OK;
	}
	return 0;
}

ZTEST_SUITE(pchg, NULL, NULL, NULL, NULL, NULL);

ZTEST(pchg, test_text_event_limits)
{
	/* Valid boundary events (first and last valid indices) */
	zassert_equal(0, strcmp("NONE", _text_event(PCHG_EVENT_NONE)));
	zassert_equal(0, strcmp("INITIALIZED",
				_text_event(PCHG_EVENT_INITIALIZED)));
	zassert_equal(0, strcmp("UPDATE_ERROR",
				_text_event(PCHG_EVENT_UPDATE_ERROR)));

	/* Invalid event indices */
	zassert_equal(0, strcmp("UNDEF", _text_event((enum pchg_event) - 1)));
	zassert_equal(0, strcmp("UNDEF", _text_event(PCHG_EVENT_COUNT)));
	zassert_equal(0, strcmp("UNDEF", _text_event(PCHG_EVENT_COUNT + 1)));
}

ZTEST(pchg, test_text_state_limits)
{
	/* Valid boundary states (first and last valid indices) */
	zassert_equal(0, strcmp("RESET", _text_state(PCHG_STATE_RESET)));
	zassert_equal(0, strcmp("BIST", _text_state(PCHG_STATE_BIST)));

	/* Invalid state indices */
	zassert_equal(0, strcmp("UNDEF", _text_state((enum pchg_state) - 1)));
	zassert_equal(0, strcmp("UNDEF", _text_state(PCHG_STATE_COUNT)));
	zassert_equal(0, strcmp("UNDEF", _text_state(PCHG_STATE_COUNT + 1)));
}

ZTEST(pchg, test_ctn730_console_cmd)
{
	const struct emul *ctn_emul = EMUL_DT_GET(DT_NODELABEL(ctn730_emul));
	struct i2c_common_emul_data *common_data =
		emul_i2c_mock_get_i2c_common_data(ctn_emul);
	const struct gpio_dt_spec *irq_gpio = gpio_get_dt_spec(GPIO_WPC_IRQ);

	i2c_common_emul_set_write_func(common_data, ctn730_mock_write_fn, NULL);
	i2c_common_emul_set_read_func(common_data, ctn730_mock_read_fn, NULL);

	/* Invalid parameter cases */
	zassert_equal(shell_execute_cmd(get_ec_shell(), "ctn730 -1 dump 0"),
		      -EINVAL);
	zassert_equal(shell_execute_cmd(get_ec_shell(), "ctn730 99 dump 0"),
		      -EINVAL);
	zassert_equal(shell_execute_cmd(get_ec_shell(), "ctn730 bad dump 0"),
		      -EINVAL);
	zassert_equal(shell_execute_cmd(get_ec_shell(), "ctn730 0 dump -1"),
		      -EINVAL);
	zassert_equal(shell_execute_cmd(get_ec_shell(), "ctn730 0 dump 8"),
		      -EINVAL);
	zassert_equal(shell_execute_cmd(get_ec_shell(), "ctn730 0 dump bad"),
		      -EINVAL);
	zassert_equal(shell_execute_cmd(get_ec_shell(), "ctn730 0 bist -1"),
		      -EINVAL);
	zassert_equal(shell_execute_cmd(get_ec_shell(), "ctn730 0 bist 99"),
		      -EINVAL);
	zassert_equal(shell_execute_cmd(get_ec_shell(), "ctn730 0 bist bad"),
		      -EINVAL);
	zassert_equal(shell_execute_cmd(get_ec_shell(), "ctn730 0 invalid 0"),
		      -EINVAL);

	/* 1. Success paths (IRQ pin high = response ready) */
	zassert_ok(gpio_emul_input_set(irq_gpio->port, irq_gpio->pin, 1));
	ctn730_mock_read_mode = 0;
	zassert_ok(shell_execute_cmd(get_ec_shell(), "ctn730 0 dump 0"));
	zassert_ok(shell_execute_cmd(get_ec_shell(), "ctn730 0 bist 1"));
	zassert_ok(shell_execute_cmd(get_ec_shell(), "ctn730 0 bist 2"));
	zassert_ok(shell_execute_cmd(get_ec_shell(), "ctn730 0 bist 4"));

	/* 2. Overflow response path */
	ctn730_mock_read_mode = 1;
	zassert_equal(shell_execute_cmd(get_ec_shell(), "ctn730 0 dump 0"),
		      -EOVERFLOW);

	/* Restore i2c_mock */
	i2c_mock_reset(ctn_emul);
}

static int cps8200_mock_read_fn(const struct emul *emul, int reg, uint8_t *val,
				int bytes, void *data)
{
	ARG_UNUSED(emul);
	ARG_UNUSED(reg);
	ARG_UNUSED(data);

	/* Return CPS8200_CHIPID (0x8200) in little-endian */
	if (bytes == 0)
		*val = 0x00;
	else if (bytes == 1)
		*val = 0x82;
	else
		*val = 0x01;
	return 0;
}

ZTEST(pchg, test_pchg_console_cmd)
{
	const struct emul *cps_emul = EMUL_DT_GET(DT_NODELABEL(cps8200_emul));
	struct i2c_common_emul_data *cps_common =
		emul_i2c_mock_get_i2c_common_data(cps_emul);

	pchg_startup();

	zassert_equal(shell_execute_cmd(get_ec_shell(), "pchg -1"), -EINVAL);
	zassert_equal(shell_execute_cmd(get_ec_shell(), "pchg 99"), -EINVAL);
	zassert_equal(shell_execute_cmd(get_ec_shell(), "pchg bad"), -EINVAL);

	zassert_ok(shell_execute_cmd(get_ec_shell(), "pchg 0"));
	zassert_ok(shell_execute_cmd(get_ec_shell(), "pchg 0 reset"));
	zassert_ok(shell_execute_cmd(get_ec_shell(), "pchg 0 reset download"));
	zassert_equal(shell_execute_cmd(get_ec_shell(), "pchg 0 reset invalid"),
		      -EINVAL);
	zassert_ok(shell_execute_cmd(get_ec_shell(), "pchg 0 enable"));
	zassert_ok(shell_execute_cmd(get_ec_shell(), "pchg 0 disable"));
	zassert_equal(shell_execute_cmd(get_ec_shell(), "pchg 0 invalid"),
		      -EINVAL);

	i2c_common_emul_set_write_func(cps_common, ctn730_mock_write_fn, NULL);
	i2c_common_emul_set_read_func(cps_common, cps8200_mock_read_fn, NULL);
	zassert_ok(cps8200_drv.get_chip_info(&pchgs[0]));

	zassert_equal(shell_execute_cmd(get_ec_shell(), "cps8100 -1"), -EINVAL);
	zassert_equal(shell_execute_cmd(get_ec_shell(), "cps8100 99"), -EINVAL);
	zassert_equal(shell_execute_cmd(get_ec_shell(), "cps8100 bad"),
		      -EINVAL);
	zassert_ok(shell_execute_cmd(get_ec_shell(), "cps8100 0"));
	zassert_ok(shell_execute_cmd(get_ec_shell(), "cps8100 0 reset"));
	zassert_equal(shell_execute_cmd(get_ec_shell(), "cps8100 0 invalid"),
		      -EINVAL);

	i2c_mock_reset(cps_emul);
}
