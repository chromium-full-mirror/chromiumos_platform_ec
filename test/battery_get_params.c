/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 *
 * Test battery_get_params() display_charge compensation on non-smart gauges.
 */

#include "battery.h"
#include "common.h"
#include "i2c.h"
#include "test_util.h"

#include <string.h>

#ifdef TEST_BATTERY_GET_PARAMS_MAX17055
#include "driver/battery/max17055.h"

const struct max17055_batt_profile *max17055_get_batt_profile(void)
{
	static const struct max17055_batt_profile profile = { 0 };

	return &profile;
}
#elif defined(TEST_BATTERY_GET_PARAMS_MM8013)
#include "driver/battery/mm8013.h"
#endif

#if defined(TEST_BATTERY_GET_PARAMS_BQ27541)
#define MOCK_ADDR_FLAGS BQ27541_ADDR
#define MOCK_REG_TEMP 0x06
#define MOCK_REG_VOLT 0x08
#define MOCK_REG_FLAGS 0x0a
#define MOCK_REG_REMAIN 0x10
#define MOCK_REG_FULL 0x12
#define MOCK_REG_CURR 0x14
#define MOCK_REG_SOC 0x2c
#elif defined(TEST_BATTERY_GET_PARAMS_MAX17055)
#define MOCK_ADDR_FLAGS MAX17055_ADDR_FLAGS
#define MOCK_REG_REMAIN REG_REMAINING_CAPACITY
#define MOCK_REG_FULL REG_FULL_CHARGE_CAPACITY
#elif defined(TEST_BATTERY_GET_PARAMS_MM8013)
#define MOCK_ADDR_FLAGS MM8013_ADDR_FLAGS
#define MOCK_REG_REMAIN REG_REMAINING_CAPACITY
#define MOCK_REG_FULL REG_FULL_CHARGE_CAPACITY
#endif

static uint16_t mock_regs[256];
static bool mock_reg_fail[256];
static bool mock_fail_all;
static int board_compensate_calls;
static int board_compensate_seen_display_charge;

static const struct battery_info mock_batt_info = {
	.voltage_max = 8700,
	.voltage_normal = 7700,
	.voltage_min = 6000,
};

const struct battery_info *battery_get_info(void)
{
	return &mock_batt_info;
}

__override void board_battery_compensate_params(struct batt_params *batt)
{
	board_compensate_calls++;
	board_compensate_seen_display_charge = batt->display_charge;
}

static int mock_i2c_xfer(int port, uint16_t addr_flags, const uint8_t *out,
			 int out_size, uint8_t *in, int in_size, int flags)
{
	uint8_t reg;

	if (port != I2C_PORT_BATTERY || addr_flags != MOCK_ADDR_FLAGS)
		return EC_ERROR_INVAL;

	if (mock_fail_all)
		return EC_ERROR_UNKNOWN;

	if (out_size != 1 || !in || in_size < 1 || in_size > 2)
		return EC_ERROR_UNIMPLEMENTED;

	reg = out[0];
	if (mock_reg_fail[reg])
		return EC_ERROR_UNKNOWN;

	in[0] = mock_regs[reg] & 0xff;
	if (in_size == 2)
		in[1] = (mock_regs[reg] >> 8) & 0xff;

	return EC_SUCCESS;
}
DECLARE_TEST_I2C_XFER(mock_i2c_xfer);

static void reset_mock_battery(bool present)
{
	memset(mock_regs, 0, sizeof(mock_regs));
	memset(mock_reg_fail, 0, sizeof(mock_reg_fail));
	mock_fail_all = false;
	board_compensate_calls = 0;
	board_compensate_seen_display_charge = -1;

	/*
	 * With default full_factor=97 and shutdown_pct=4, remain=2525 and
	 * full=5000 yields display_charge=500 (50.0%) cleanly.
	 */
	mock_regs[MOCK_REG_REMAIN] = 2525;
	mock_regs[MOCK_REG_FULL] = 5000;

#if defined(TEST_BATTERY_GET_PARAMS_BQ27541)
	if (present) {
		mock_regs[MOCK_REG_TEMP] = 2981;
		mock_regs[MOCK_REG_VOLT] = 7700;
		mock_regs[MOCK_REG_CURR] = 500;
		mock_regs[MOCK_REG_SOC] = 50;
		mock_regs[MOCK_REG_FLAGS] = 0x8;
	} else {
		mock_fail_all = true;
	}
#elif defined(TEST_BATTERY_GET_PARAMS_MAX17055)
	if (present) {
		mock_regs[REG_STATUS] = 0;
		mock_regs[REG_TIMERH] = 1;
		mock_regs[REG_STATE_OF_CHARGE] = 50 << 8;
	} else {
		mock_regs[REG_STATUS] = STATUS_BST;
	}
#elif defined(TEST_BATTERY_GET_PARAMS_MM8013)
	if (present) {
		mock_regs[REG_TEMPERATURE] = 2981;
		mock_regs[REG_VOLTAGE] = 7700;
		mock_regs[REG_STATE_OF_CHARGE] = 50;
		mock_regs[REG_FLAGS] = MM8013_FLAG_CHG;
	} else {
		mock_reg_fail[REG_TEMPERATURE] = true;
	}
#endif
}

test_static int test_present_computes_display_charge(void)
{
	struct batt_params batt;

	reset_mock_battery(true);
	batt.display_charge = 123;

	battery_get_params(&batt);

	TEST_EQ(batt.is_present, BP_YES, "%d");
	TEST_EQ(batt.flags & (BATT_FLAG_BAD_REMAINING_CAPACITY |
			      BATT_FLAG_BAD_FULL_CAPACITY),
		0, "%d");
	TEST_EQ(batt.display_charge, 500, "%d");
	TEST_EQ(board_compensate_calls, 1, "%d");
	TEST_EQ(board_compensate_seen_display_charge, 500, "%d");

	return EC_SUCCESS;
}

test_static int test_absent_resets_display_charge(void)
{
	struct batt_params batt;

	reset_mock_battery(false);
	batt.display_charge = 500;

	battery_get_params(&batt);

	TEST_EQ(batt.is_present, BP_NO, "%d");
	TEST_EQ(batt.display_charge, 0, "%d");
	TEST_EQ(board_compensate_calls, 0, "%d");

	return EC_SUCCESS;
}

test_static int test_bad_capacity_preserves_display_charge(void)
{
	struct batt_params batt;

	reset_mock_battery(true);
	mock_reg_fail[MOCK_REG_REMAIN] = true;
	batt.display_charge = 500;

	battery_get_params(&batt);

	TEST_EQ(batt.is_present, BP_YES, "%d");
	TEST_ASSERT(batt.flags & BATT_FLAG_BAD_REMAINING_CAPACITY);
	TEST_EQ(batt.display_charge, 500, "%d");
	TEST_EQ(board_compensate_calls, 1, "%d");
	TEST_EQ(board_compensate_seen_display_charge, 500, "%d");

	return EC_SUCCESS;
}

void run_test(int argc, const char **argv)
{
	test_reset();

	RUN_TEST(test_present_computes_display_charge);
	RUN_TEST(test_absent_resets_display_charge);
	RUN_TEST(test_bad_capacity_preserves_display_charge);

	test_print_result();
}
