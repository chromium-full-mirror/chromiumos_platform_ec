/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "charger.h"
#include "charger_test.h"
#include "driver/charger/bq25710.h"
#include "emul/emul_common_i2c.h"
#include "emul/i2c_mock.h"
#include "hooks.h"
#include "i2c.h"

#include <zephyr/devicetree.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/ztest.h>

/* Latched VINDPM after 20V attach: 3200 mV + (0x3CC0 >> 6) * 64 mV = 18.75 V */
#define INPUT_VOLTAGE_LATCHED_20V 0x3CC0
#define BQ25720_EMUL EMUL_DT_GET(DT_NODELABEL(charger))

static uint16_t input_voltage_reg;
static int post_main_initial_input_voltage = -1;

static int mock_write_fn(const struct emul *target, int reg, uint8_t val,
			 int bytes, void *data)
{
	ARG_UNUSED(target);
	ARG_UNUSED(data);

	if (reg != BQ25710_REG_INPUT_VOLTAGE) {
		return 1;
	}

	/* i2c_write16() sends register address (byte 0), then LSB (1), MSB (2).
	 */
	if (bytes == 1) {
		input_voltage_reg = (input_voltage_reg & 0xFF00) | val;
	} else if (bytes == 2) {
		input_voltage_reg = (input_voltage_reg & 0x00FF) |
				    ((uint16_t)val << 8);
	}

	return 0;
}

static int mock_read_fn(const struct emul *target, int reg, uint8_t *val,
			int bytes, void *data)
{
	ARG_UNUSED(target);
	ARG_UNUSED(data);

	if (reg != BQ25710_REG_INPUT_VOLTAGE) {
		return 1;
	}

	/* i2c_read16() reads LSB (byte 0), then MSB (byte 1). */
	if (bytes == 0) {
		*val = input_voltage_reg & 0xFF;
	} else if (bytes == 1) {
		*val = (input_voltage_reg >> 8) & 0xFF;
	}

	return 0;
}

static void set_input_voltage(int val)
{
	zassert_ok(i2c_write16(chg_chips[0].i2c_port,
			       chg_chips[0].i2c_addr_flags,
			       BQ25710_REG_INPUT_VOLTAGE, val));
}

static int get_input_voltage(void)
{
	int val = -1;

	zassert_ok(i2c_read16(chg_chips[0].i2c_port,
			      chg_chips[0].i2c_addr_flags,
			      BQ25710_REG_INPUT_VOLTAGE, &val));
	return val;
}

static void *bq257x0_pre_main_setup(void)
{
	struct i2c_common_emul_data *common =
		emul_i2c_mock_get_i2c_common_data(BQ25720_EMUL);

	input_voltage_reg = 0;
	i2c_common_emul_set_write_func(common, mock_write_fn, NULL);
	i2c_common_emul_set_read_func(common, mock_read_fn, NULL);
	return NULL;
}

ZTEST_SUITE(bq257x0_min_input_voltage_pre, charger_predicate_pre_main,
	    bq257x0_pre_main_setup, NULL, NULL, NULL);

ZTEST(bq257x0_min_input_voltage_pre, test_seed_latched_input_voltage)
{
	set_input_voltage(INPUT_VOLTAGE_LATCHED_20V);
	zassert_equal(get_input_voltage(), INPUT_VOLTAGE_LATCHED_20V);
}

static void *bq257x0_post_main_setup(void)
{
	post_main_initial_input_voltage = get_input_voltage();
	return NULL;
}

static void bq257x0_post_main_after(void *fixture)
{
	ARG_UNUSED(fixture);

#ifdef CONFIG_PLATFORM_EC_CHARGER_RUNTIME_CONFIG
	chg_chips[0].drv = &bq25710_drv;
#endif
}

static void bq257x0_post_main_teardown(void *fixture)
{
	ARG_UNUSED(fixture);

	i2c_mock_reset(BQ25720_EMUL);
}

ZTEST_SUITE(bq257x0_min_input_voltage, charger_predicate_post_main,
	    bq257x0_post_main_setup, NULL, bq257x0_post_main_after,
	    bq257x0_post_main_teardown);

#ifdef CONFIG_PLATFORM_EC_CHARGER_BQ257X0_MIN_INPUT_VOLTAGE
ZTEST(bq257x0_min_input_voltage, test_init_clears_input_voltage)
{
	zassert_equal(post_main_initial_input_voltage, 0);

	set_input_voltage(INPUT_VOLTAGE_LATCHED_20V);
	zassert_equal(get_input_voltage(), INPUT_VOLTAGE_LATCHED_20V);

	hook_notify(HOOK_INIT);
	zassert_equal(get_input_voltage(), 0);
}

ZTEST(bq257x0_min_input_voltage, test_ac_change_clears_input_voltage)
{
	set_input_voltage(INPUT_VOLTAGE_LATCHED_20V);
	zassert_equal(get_input_voltage(), INPUT_VOLTAGE_LATCHED_20V);

	hook_notify(HOOK_AC_CHANGE);
	zassert_equal(get_input_voltage(), 0);
}

ZTEST(bq257x0_min_input_voltage, test_skips_non_bq25710_charger)
{
	chg_chips[0].drv = NULL;
	set_input_voltage(INPUT_VOLTAGE_LATCHED_20V);

	hook_notify(HOOK_AC_CHANGE);
	zassert_equal(get_input_voltage(), INPUT_VOLTAGE_LATCHED_20V);
}
#else
ZTEST(bq257x0_min_input_voltage, test_disabled_preserves_input_voltage)
{
	zassert_equal(post_main_initial_input_voltage,
		      INPUT_VOLTAGE_LATCHED_20V);

	hook_notify(HOOK_AC_CHANGE);
	zassert_equal(get_input_voltage(), INPUT_VOLTAGE_LATCHED_20V);
}
#endif
