/* Copyright 2021 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "battery.h"
#include "battery_fuel_gauge.h"
#include "battery_smart.h"
#include "crc8.h"
#include "emul/emul_common_i2c.h"
#include "emul/emul_smart_battery.h"
#include "test/drivers/test_state.h"
#include "test/drivers/utils.h"

#include <zephyr/drivers/emul.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/fff.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#define GPIO_BATT_PRES_ODL_PATH NAMED_GPIOS_GPIO_NODE(ec_batt_pres_odl)
#define GPIO_BATT_PRES_ODL_PORT DT_GPIO_PIN(GPIO_BATT_PRES_ODL_PATH, gpios)

FAKE_VALUE_FUNC(int, battery2_write_func, const struct emul *, int, uint8_t,
		int, void *);
FAKE_VALUE_FUNC(int, battery2_read_func, const struct emul *, int, uint8_t *,
		int, void *);

bool authenticate_battery_type(int index, const char *manuf_name);

extern const struct batt_conf_embed *battery_conf;

struct battery_fixture {
	struct i2c_common_emul_data *battery_i2c_common;
	i2c_common_emul_finish_write_func finish_write_func;
	i2c_common_emul_start_read_func start_read_func;
};

static void *battery_setup(void)
{
	static struct battery_fixture fixture;
	static const struct emul *emul = EMUL_DT_GET(DT_NODELABEL(battery));

	fixture.battery_i2c_common =
		emul_smart_battery_get_i2c_common_data(emul);

	return &fixture;
}

static void battery_before(void *data)
{
	struct battery_fixture *fixture = data;

	RESET_FAKE(battery2_write_func);
	RESET_FAKE(battery2_read_func);
	fixture->finish_write_func = fixture->battery_i2c_common->finish_write;
	fixture->start_read_func = fixture->battery_i2c_common->start_read;
}

static void battery_after(void *data)
{
	struct battery_fixture *fixture = data;
	const struct device *dev =
		DEVICE_DT_GET(DT_GPIO_CTLR(GPIO_BATT_PRES_ODL_PATH, gpios));

	/* Set default state (battery is present) */
	gpio_emul_input_set(dev, GPIO_BATT_PRES_ODL_PORT, 0);

	i2c_common_emul_set_write_func(fixture->battery_i2c_common, NULL, NULL);
	i2c_common_emul_set_read_func(fixture->battery_i2c_common, NULL, NULL);
	fixture->battery_i2c_common->finish_write = fixture->finish_write_func;
	fixture->battery_i2c_common->start_read = fixture->start_read_func;
}

ZTEST_SUITE(battery, drivers_predicate_post_main, battery_setup, battery_before,
	    battery_after, NULL);

ZTEST_USER(battery, test_battery_is_present_gpio)
{
	const struct device *dev =
		DEVICE_DT_GET(DT_GPIO_CTLR(GPIO_BATT_PRES_ODL_PATH, gpios));

	zassert_not_null(dev, NULL);
	/* ec_batt_pres_odl = 0 means battery present. */
	zassert_ok(gpio_emul_input_set(dev, GPIO_BATT_PRES_ODL_PORT, 0));
	zassert_equal(BP_YES, battery_is_present());
	/* ec_batt_pres_odl = 1 means battery missing. */
	zassert_ok(gpio_emul_input_set(dev, GPIO_BATT_PRES_ODL_PORT, 1));
	zassert_equal(BP_NO, battery_is_present());
}

ZTEST(battery, test_authenticate_battery_type)
{
	/* Invalid index */
	zassert_false(authenticate_battery_type(BATTERY_TYPE_COUNT, NULL));
	/* Use fuel-gauge 1's manufacturer name for index 0 */
	zassert_false(
		authenticate_battery_type(0, board_battery_info[1].manuf_name));
	/* Use the correct manufacturer name, but wrong device name (because the
	 * index is 1 and not 0)
	 */
	zassert_false(
		authenticate_battery_type(1, board_battery_info[1].manuf_name));
}

ZTEST(battery, test_board_get_default_battery_type)
{
	zassert_equal(DEFAULT_BATTERY_TYPE, board_get_default_battery_type());
}

ZTEST_F(battery, test_board_cutoff_actuates_driver)
{
	/* We check the return type because board_is_cut_off() is set outside of
	 * board_cut_off_battery() and may be changed by other factors.
	 */

	/* Setup error conditions for battery 1*/
	fixture->battery_i2c_common->finish_write = NULL;
	i2c_common_emul_set_write_func(fixture->battery_i2c_common,
				       battery2_write_func, NULL);

	/* Check that i2c error returns EC_RES_ERROR */
	battery2_write_func_fake.return_val = -1;
	zassert_equal(EC_RES_ERROR, board_cut_off_battery());

	/* Check for OK when i2c succeeds */
	battery2_write_func_fake.return_val = 0;
	zassert_ok(board_cut_off_battery());
}

ZTEST_F(battery, test_sleep)
{
	/* Check 1st battery (lgc,ac17a8m) */
	battery_conf = &board_battery_info[0];
	zassert_equal(EC_ERROR_UNIMPLEMENTED, battery_sleep_fuel_gauge());

	/* Check 2nd battery (panasonic,ap15l5j) */
	battery_conf = &board_battery_info[1];
	fixture->battery_i2c_common->finish_write = NULL;
	i2c_common_emul_set_write_func(fixture->battery_i2c_common,
				       battery2_write_func, NULL);
	zassert_ok(battery_sleep_fuel_gauge());
}

struct battery2_read_data {
	size_t count;
	const uint8_t *values;
};

static int battery2_read(const struct emul *target, int reg, uint8_t *val,
			 int bytes, void *d)
{
	struct battery2_read_data *data = d;

	if (bytes < data->count) {
		*val = data->values[bytes];
	}

	return 0;
}

ZTEST(battery, test_is_charge_fet_disabled__cfet_mask_is_0)
{
	battery_conf = &board_battery_info[2];
	zassert_equal(0, battery_is_charge_fet_disabled());
}

ZTEST_F(battery, test_is_charge_fet_disabled__i2c_error)
{
	/* Set the battery to battery 1 */
	battery_conf = &board_battery_info[1];

	/* Override the finish_write common callback since we don't actually
	 * want to be messing with the emulator.
	 */
	fixture->battery_i2c_common->finish_write = NULL;

	/* Set up an error condition for battery 1 to fail writing to i2c */
	battery2_write_func_fake.return_val = -1;
	i2c_common_emul_set_write_func(fixture->battery_i2c_common,
				       battery2_write_func, NULL);

	/* Verify the error */
	zassert_equal(-1, battery_is_charge_fet_disabled());
}

ZTEST_F(battery, test_is_charge_fet_disabled)
{
	static uint8_t values[] = { 0x20, 0x54, 0xFF };

	static struct battery2_read_data data = {
		/* assume no PEC for count. We'll add it later if we need it */
		.count = ARRAY_SIZE(values) - 1,
		.values = values,
	};

	/* TODO(b/279203401): This code should actually live in an API to tell
	 * the emulator what an expected response is, rather than in the test
	 */
	if (IS_ENABLED(CONFIG_SMBUS_PEC)) {
		uint8_t pec;

		/* make room for the R/W bit */
		const uint8_t addr_8bit = 0xb << 1;

		/* from the DT battery node, grab fet_reg_addr,
		 * default is 0x0 MFG
		 */
		const uint8_t reg =
			DT_PROP_OR(DT_NODELABEL(battery), fet_reg_addr, 0x0);

		/* copied from i2c_controller.c:platform_ec_i2c_read
		 *
		 * We start our CRC with the front part of the i2c packet,
		 * which is the host driving address+reg/cmd, and then
		 * redriving address with read bit. This goes into "out"
		 * Then we complete the CRC across the two data bytes.
		 * This is the target driving it back.
		 * Finally, we'll append PEC to the end of the data, also
		 * something the target would return back.
		 * See: SMBUS Specification 3.2 page 40, & Sec 6.5
		 * http://smbus.org/specs/SMBus_3_2_20220112.pdf
		 */

		const uint8_t out[3] = { addr_8bit, reg, addr_8bit | 1 };

		pec = cros_crc8(out, ARRAY_SIZE(out));
		pec = cros_crc8_arg(values, ARRAY_SIZE(values) - 1, pec);

		values[ARRAY_SIZE(values) - 1] = pec;
		data.count++; /* update for PEC */
	}

	/* Set up the fake read function */
	battery2_read_func_fake.custom_fake = battery2_read;
	i2c_common_emul_set_read_func(fixture->battery_i2c_common,
				      battery2_read_func, &data);

	/* Override the finish_write and start_read common callback since we
	 * don't actually want to be messing with the emulator.
	 */
	fixture->battery_i2c_common->finish_write = NULL;
	fixture->battery_i2c_common->start_read = NULL;

	int rv = battery_is_charge_fet_disabled();

	zassert_equal(1, rv, "RV=%x", rv);
}

ZTEST_F(battery, test_get_disconnect_state__fail_i2c_read)
{
	/* Use battery 0 */
	battery_conf = &board_battery_info[0];

	/* Configure i2c to fail on read */
	battery2_read_func_fake.return_val = -1;
	i2c_common_emul_set_read_func(fixture->battery_i2c_common,
				      battery2_read_func, NULL);

	/* Check for disconnect error */
	zassert_equal(BATTERY_DISCONNECT_ERROR, battery_get_disconnect_state());
}

ZTEST_F(battery, test_get_disconnect_state)
{
	uint8_t values[] = { 0x00, 0x20, 0xFF };
	struct battery2_read_data data = {
		/* assume no PEC for count. We'll add it later if we need it */
		.count = ARRAY_SIZE(values) - 1,
		.values = values,
	};

	/* Use battery 0 */
	battery_conf = &board_battery_info[0];

	/* TODO(b/279203401): This code should actually live in an API to tell
	 * the emulator what an expected response is, rather than in the test
	 */
	if (IS_ENABLED(CONFIG_SMBUS_PEC)) {
		uint8_t pec;

		/* make room for the R/W bit */
		const uint8_t addr_8bit = 0xb << 1;

		/* reg is normally 0x0 for manufacturer access, but it can
		 * come from elsewhere. use the device tree for this purpose
		 */
		uint8_t mfg_reg = DT_PROP_OR(DT_NODELABEL(battery),
					     ship_mode_reg_addr, 0x0);
		const uint8_t out[3] = { addr_8bit, mfg_reg, addr_8bit | 1 };

		pec = cros_crc8(out, ARRAY_SIZE(out));
		pec = cros_crc8_arg(values, 2, pec);

		values[2] = pec;
		data.count = 3; /* update for PEC */
	}

	/* Enable i2c reads and set them to always return 0x2000 */
	battery2_read_func_fake.custom_fake = battery2_read;
	i2c_common_emul_set_read_func(fixture->battery_i2c_common,
				      battery2_read_func, &data);

	int rv = battery_get_disconnect_state();

	zassert_equal(BATTERY_DISCONNECTED, rv, "RV=%x", rv);
}

/* Test setting, getting, and applying fake SoC and temperature parameters */
ZTEST(battery, test_battery_fake_params)
{
	struct batt_params batt = { 0 };

	batt.full_capacity = 5000;
	batt.flags = BATT_FLAG_BAD_TEMPERATURE | BATT_FLAG_BAD_STATE_OF_CHARGE |
		     BATT_FLAG_BAD_REMAINING_CAPACITY;

	battery_set_fake_soc(75);
	battery_set_fake_temp(3000);

	zassert_equal(75, battery_get_fake_soc());
	zassert_equal(3000, battery_get_fake_temp());

	battery_apply_fake_params(&batt);

	zassert_equal(75, batt.state_of_charge);
	zassert_equal(3000, batt.temperature);
	zassert_equal(3750, batt.remaining_capacity);
	zassert_false(batt.flags & BATT_FLAG_BAD_TEMPERATURE);
	zassert_false(batt.flags & BATT_FLAG_BAD_STATE_OF_CHARGE);
	zassert_false(batt.flags & BATT_FLAG_BAD_REMAINING_CAPACITY);
}

static int soc_change_hook_count;
static void soc_change_hook_handler(void)
{
	soc_change_hook_count++;
}
DECLARE_HOOK(HOOK_BATTERY_SOC_CHANGE, soc_change_hook_handler,
	     HOOK_PRIO_DEFAULT);

void check_battery_soc_change(struct batt_params batt);

/* Test check_battery_soc_change notification logic on SoC and display charge
 * changes */
ZTEST(battery, test_check_battery_soc_change)
{
	struct batt_params batt = { 0 };

	soc_change_hook_count = 0;

	batt.state_of_charge = 50;
	batt.display_charge = 500;
	check_battery_soc_change(batt);
	zassert_equal(1, soc_change_hook_count);

	/* Calling again with same SoC and display charge shouldn't notify */
	check_battery_soc_change(batt);
	zassert_equal(1, soc_change_hook_count);

	/* Calling with changed SoC */
	batt.state_of_charge = 60;
	check_battery_soc_change(batt);
	zassert_equal(2, soc_change_hook_count);

	/* Calling with changed display charge */
	batt.display_charge = 650;
	check_battery_soc_change(batt);
	zassert_equal(3, soc_change_hook_count);

	/* Bad state of charge flag should not trigger on SoC change */
	batt.flags |= BATT_FLAG_BAD_STATE_OF_CHARGE;
	batt.state_of_charge = 70;
	check_battery_soc_change(batt);
	zassert_equal(3, soc_change_hook_count);

	/* Bad state of charge flag should still trigger if display charge
	 * changes */
	batt.display_charge = 700;
	check_battery_soc_change(batt);
	zassert_equal(4, soc_change_hook_count);
}

#ifdef CONFIG_BATT_FULL_CHIPSET_OFF_INPUT_LIMIT_MV
bool board_wants_reduced_input_voltage(void);

ZTEST(battery, test_board_wants_reduced_input_voltage_cutoff)
{
	set_ac_enabled(true);
	hook_notify(HOOK_AC_CHANGE);
	test_set_chipset_to_power_level(POWER_G3);

	/* At 50% SoC, battery wants charge so input voltage is not reduced */
	test_set_battery_level(50);
	zassert_true(WAIT_FOR(battery_is_ready(), 1000000, k_msleep(50)));
	zassert_false(board_wants_reduced_input_voltage());

	/* At 100% SoC in G3, full ready battery requests reduced voltage */
	test_set_battery_level(100);
	zassert_true(WAIT_FOR(battery_is_ready(), 1000000, k_msleep(50)));
	zassert_true(board_wants_reduced_input_voltage());

	/* Cutoff prevents reducing input voltage while chipset is off */
	zassert_ok(shell_execute_cmd(get_ec_shell(), "cutoff"));
	zassert_true(battery_cutoff_in_progress());
	zassert_false(board_wants_reduced_input_voltage());

	zassert_true(WAIT_FOR(battery_is_cut_off(), 2105000, k_msleep(250)));
	zassert_false(board_wants_reduced_input_voltage());

	/* Restore AC to clear cutoff state */
	set_ac_enabled(true);
	hook_notify(HOOK_AC_CHANGE);
	zassert_false(battery_is_cut_off());
	test_set_chipset_to_s0();
}
#endif /* CONFIG_BATT_FULL_CHIPSET_OFF_INPUT_LIMIT_MV */
=======

/* Test setting, getting, and applying fake SoC and temperature parameters */
ZTEST(battery, test_battery_fake_params)
{
	struct batt_params batt = { 0 };

	batt.full_capacity = 5000;
	batt.flags = BATT_FLAG_BAD_TEMPERATURE | BATT_FLAG_BAD_STATE_OF_CHARGE |
		     BATT_FLAG_BAD_REMAINING_CAPACITY;

	battery_set_fake_soc(75);
	battery_set_fake_temp(3000);

	zassert_equal(75, battery_get_fake_soc());
	zassert_equal(3000, battery_get_fake_temp());

	battery_apply_fake_params(&batt);

	zassert_equal(75, batt.state_of_charge);
	zassert_equal(3000, batt.temperature);
	zassert_equal(3750, batt.remaining_capacity);
	zassert_false(batt.flags & BATT_FLAG_BAD_TEMPERATURE);
	zassert_false(batt.flags & BATT_FLAG_BAD_STATE_OF_CHARGE);
	zassert_false(batt.flags & BATT_FLAG_BAD_REMAINING_CAPACITY);
}

static int soc_change_hook_count;
static void soc_change_hook_handler(void)
{
	soc_change_hook_count++;
}
DECLARE_HOOK(HOOK_BATTERY_SOC_CHANGE, soc_change_hook_handler,
	     HOOK_PRIO_DEFAULT);

void check_battery_soc_change(struct batt_params batt);

/* Test check_battery_soc_change notification logic on SoC and display charge
 * changes */
ZTEST(battery, test_check_battery_soc_change)
{
	struct batt_params batt = { 0 };

	soc_change_hook_count = 0;

	batt.state_of_charge = 50;
	batt.display_charge = 500;
	check_battery_soc_change(batt);
	zassert_equal(1, soc_change_hook_count);

	/* Calling again with same SoC and display charge shouldn't notify */
	check_battery_soc_change(batt);
	zassert_equal(1, soc_change_hook_count);

	/* Calling with changed SoC */
	batt.state_of_charge = 60;
	check_battery_soc_change(batt);
	zassert_equal(2, soc_change_hook_count);

	/* Calling with changed display charge */
	batt.display_charge = 650;
	check_battery_soc_change(batt);
	zassert_equal(3, soc_change_hook_count);

	/* Bad state of charge flag should not trigger on SoC change */
	batt.flags |= BATT_FLAG_BAD_STATE_OF_CHARGE;
	batt.state_of_charge = 70;
	check_battery_soc_change(batt);
	zassert_equal(3, soc_change_hook_count);

	/* Bad state of charge flag should still trigger if display charge
	 * changes */
	batt.display_charge = 700;
	check_battery_soc_change(batt);
	zassert_equal(4, soc_change_hook_count);
}

#ifdef CONFIG_BATT_FULL_CHIPSET_OFF_INPUT_LIMIT_MV
bool board_wants_reduced_input_voltage(void);

ZTEST(battery, test_board_wants_reduced_input_voltage_cutoff)
{
	set_ac_enabled(true);
	hook_notify(HOOK_AC_CHANGE);
	test_set_chipset_to_power_level(POWER_G3);

	/* At 50% SoC, battery wants charge so input voltage is not reduced */
	test_set_battery_level(50);
	zassert_true(WAIT_FOR(battery_is_ready(), 1000000, k_msleep(50)));
	zassert_false(board_wants_reduced_input_voltage());

	/* At 100% SoC in G3, full ready battery requests reduced voltage */
	test_set_battery_level(100);
	zassert_true(WAIT_FOR(battery_is_ready(), 1000000, k_msleep(50)));
	zassert_true(board_wants_reduced_input_voltage());

	/* Cutoff prevents reducing input voltage while chipset is off */
	zassert_ok(shell_execute_cmd(get_ec_shell(), "cutoff"));
	zassert_true(battery_cutoff_in_progress());
	zassert_false(board_wants_reduced_input_voltage());

	zassert_true(WAIT_FOR(battery_is_cut_off(), 2105000, k_msleep(250)));
	zassert_false(board_wants_reduced_input_voltage());

	/* Restore AC to clear cutoff state */
	set_ac_enabled(true);
	hook_notify(HOOK_AC_CHANGE);
	zassert_false(battery_is_cut_off());
	test_set_chipset_to_s0();
}
#endif /* CONFIG_BATT_FULL_CHIPSET_OFF_INPUT_LIMIT_MV */

#ifdef CONFIG_PLATFORM_EC_BATTERY_CUTOFF_DFET_RETRY
/*
 * Make the battery 0 emulator (lgc,ac17a8m: no MFGACC flag, FET status
 * register 0x00, mask 0x2000, disconnect value 0x2000) report the given
 * FET status register value to raw i2c reads. A PEC byte is appended if
 * SMBus PEC is enabled in this build.
 */
static void battery_cutoff_setup_fet_read(struct battery_fixture *fixture,
					  uint16_t reg)
{
	/* reg is normally 0x0 for manufacturer access, but it can come from
	 * elsewhere. use the device tree for this purpose
	 */
	static uint8_t values[3];
	static struct battery2_read_data data;

	values[0] = reg & 0xff;
	values[1] = reg >> 8;
	data.count = 2;
	data.values = values;

	if (IS_ENABLED(CONFIG_PLATFORM_EC_SMBUS_PEC)) {
		uint8_t pec;

		/* make room for the R/W bit */
		const uint8_t addr_8bit = 0xb << 1;
		const uint8_t out[3] = { addr_8bit, 0x00, addr_8bit | 1 };

		pec = cros_crc8(out, ARRAY_SIZE(out));
		pec = cros_crc8_arg(values, 2, pec);

		values[2] = pec;
		data.count = 3;
	}

	battery2_read_func_fake.custom_fake = battery2_read;
	i2c_common_emul_set_read_func(fixture->battery_i2c_common,
				      battery2_read_func, &data);
}

/* The battery reports its D-FET off: the cutoff verification passes */
ZTEST_F(battery, test_board_cutoff_succeeded__dfet_off)
{
	battery_conf = &board_battery_info[0];
	battery_cutoff_setup_fet_read(fixture, 0x2000);

	zassert_true(board_battery_cutoff_succeeded());
}

/* The battery still reports its D-FET on: the cutoff verification fails
 * and the cutoff command will be re-sent.
 */
ZTEST_F(battery, test_board_cutoff_succeeded__dfet_on)
{
	battery_conf = &board_battery_info[0];
	battery_cutoff_setup_fet_read(fixture, 0x0000);

	zassert_false(board_battery_cutoff_succeeded());
}

/* A FET status read error fails the cutoff verification */
ZTEST_F(battery, test_board_cutoff_succeeded__i2c_error)
{
	battery_conf = &board_battery_info[0];

	battery2_read_func_fake.return_val = -1;
	i2c_common_emul_set_read_func(fixture->battery_i2c_common,
				      battery2_read_func, NULL);

	zassert_false(board_battery_cutoff_succeeded());
}

/* An unknown battery has no FET configuration to check */
ZTEST_F(battery, test_board_cutoff_succeeded__no_battery_conf)
{
	const struct batt_conf_embed *saved_battery_conf = battery_conf;

	battery_conf = NULL;

	zassert_false(board_battery_cutoff_succeeded());

	/* Restore, so that later tests and the charger task see a valid
	 * battery config.
	 */
	battery_conf = saved_battery_conf;
}

/*
 * While a cutoff is in progress, the sb_read*() wrappers stay available:
 * the cutoff state machine needs to re-send the cutoff command and to read
 * the FET status to tell whether the cutoff completed. Access is only
 * denied after the cutoff completed, to avoid waking the battery up.
 */
ZTEST_F(battery, test_board_cutoff_succeeded__during_cutoff_in_progress)
{
	int reg;

	battery_conf = &board_battery_info[0];

	/* Cutoff is delayed until the AC is removed */
	set_ac_enabled(true);
	hook_notify(HOOK_AC_CHANGE);

	/* Without AC, the cutoff state machine polls
	 * board_battery_cutoff_succeeded() instead of assuming completion.
	 */
	set_ac_enabled(false);
	hook_notify(HOOK_AC_CHANGE);

	zassert_ok(shell_execute_cmd(get_ec_shell(), "cutoff"));
	zassert_true(battery_cutoff_in_progress());

	/* The sb_read() wrapper is still denied while the cutoff is in progress
	 */
	zassert_equal(EC_ERROR_ACCESS_DENIED, sb_read(0x00, &reg));

	/*
	 * ... but the cutoff verification reads the FET status through
	 * the raw i2c primitives.
	 */
	battery_cutoff_setup_fet_read(fixture, 0x2000);
	zassert_true(board_battery_cutoff_succeeded());
	battery_cutoff_setup_fet_read(fixture, 0x0000);
	zassert_false(board_battery_cutoff_succeeded());

	/* Restore AC to clear the cutoff state */
	set_ac_enabled(true);
	hook_notify(HOOK_AC_CHANGE);
	zassert_false(battery_cutoff_in_progress());
}

/*
 * Make the battery 1 emulator (panasonic,ap16l5j: MFGACC flag, FET status in
 * bit 14 of OperationStatus(), mask 0x4000, disconnect value 0x0000)
 * report the given FET status register value in response to an
 * OperationStatus() read via ManufacturerBlockAccess. A PEC byte is appended
 * if SMBus PEC is enabled in this build.
 */
static void battery_cutoff_setup_mfgacc_read(struct battery_fixture *fixture,
					     uint16_t reg)
{
	/*
	 * SMBus block response:
	 * [length][cmd LSB][cmd MSB][FET status LSB][FET status MSB][PEC?]
	 */
	static uint8_t values[6];
	static struct battery2_read_data data;

	values[0] = 4;
	values[1] = PARAM_OPERATION_STATUS & 0xff;
	values[2] = PARAM_OPERATION_STATUS >> 8;
	values[3] = reg & 0xff;
	values[4] = reg >> 8;
	data.count = 5;
	data.values = values;

	if (IS_ENABLED(CONFIG_PLATFORM_EC_SMBUS_PEC)) {
		uint8_t pec;

		/* make room for the R/W bit */
		const uint8_t addr_8bit = 0xb << 1;
		const uint8_t out[3] = { addr_8bit, SB_ALT_MANUFACTURER_ACCESS,
					 addr_8bit | 1 };

		pec = cros_crc8(out, ARRAY_SIZE(out));
		pec = cros_crc8_arg(values, 5, pec);

		values[5] = pec;
		data.count = 6;
	}

	/*
	 * Let the emulator handle the write of the OperationStatus()
	 * command through its write_func callback, but disable its
	 * finish_write and start_read callbacks so they do not disturb
	 * the fake response.
	 */
	fixture->battery_i2c_common->finish_write = NULL;
	fixture->battery_i2c_common->start_read = NULL;
	battery2_write_func_fake.return_val = 0;
	i2c_common_emul_set_write_func(fixture->battery_i2c_common,
				       battery2_write_func, NULL);

	battery2_read_func_fake.custom_fake = battery2_read;
	i2c_common_emul_set_read_func(fixture->battery_i2c_common,
				      battery2_read_func, &data);
}

/*
 * MFGACC battery reporting its D-FET off in OperationStatus(): the cutoff
 * verification passes without any raw i2c access.
 */
ZTEST_F(battery, test_board_cutoff_succeeded__mfgacc_dfet_off)
{
	battery_conf = &board_battery_info[1];
	battery_cutoff_setup_mfgacc_read(fixture, 0x0000);

	zassert_true(board_battery_cutoff_succeeded());
}

/*
 * MFGACC battery still reporting its D-FET on in OperationStatus(): the
 * cutoff verification fails and the cutoff command will be re-sent.
 */
ZTEST_F(battery, test_board_cutoff_succeeded__mfgacc_dfet_on)
{
	battery_conf = &board_battery_info[1];
	battery_cutoff_setup_mfgacc_read(fixture, 0x4000);

	zassert_false(board_battery_cutoff_succeeded());
}

/*
 * MFGACC battery answering with a block response too short to hold the FET
 * status (only the echoed command): the cutoff verification fails instead
 * of reading uninitialized data.
 */
ZTEST_F(battery, test_board_cutoff_succeeded__mfgacc_short_response)
{
	static uint8_t values[4];
	static struct battery2_read_data data;

	battery_conf = &board_battery_info[1];

	values[0] = 2; /* block_length: only the echoed command */
	values[1] = PARAM_OPERATION_STATUS & 0xff;
	values[2] = PARAM_OPERATION_STATUS >> 8;
	data.count = 3;
	data.values = values;

	if (IS_ENABLED(CONFIG_PLATFORM_EC_SMBUS_PEC)) {
		uint8_t pec;

		/* make room for the R/W bit */
		const uint8_t addr_8bit = 0xb << 1;
		const uint8_t out[3] = { addr_8bit, SB_ALT_MANUFACTURER_ACCESS,
					 addr_8bit | 1 };

		pec = cros_crc8(out, ARRAY_SIZE(out));
		pec = cros_crc8_arg(values, 3, pec);

		values[3] = pec;
		data.count = 4;
	}

	fixture->battery_i2c_common->finish_write = NULL;
	fixture->battery_i2c_common->start_read = NULL;
	battery2_write_func_fake.return_val = 0;
	i2c_common_emul_set_write_func(fixture->battery_i2c_common,
				       battery2_write_func, NULL);

	battery2_read_func_fake.custom_fake = battery2_read;
	i2c_common_emul_set_read_func(fixture->battery_i2c_common,
				      battery2_read_func, &data);

	zassert_false(board_battery_cutoff_succeeded());
}

/*
 * MFGACC battery using the SMB block protocol to send the OperationStatus()
 * command: the cutoff verification passes.
 */
ZTEST_F(battery, test_board_cutoff_succeeded__mfgacc_smb_block)
{
	/* Battery 1 configuration with the SMB block protocol flag */
	static struct batt_conf_embed smb_block_conf;

	memcpy(&smb_block_conf, &board_battery_info[1], sizeof(smb_block_conf));
	smb_block_conf.config.fuel_gauge.flags |=
		FUEL_GAUGE_FLAG_MFGACC_SMB_BLOCK;

	battery_conf = &smb_block_conf;
	battery_cutoff_setup_mfgacc_read(fixture, 0x0000);

	zassert_true(board_battery_cutoff_succeeded());
}
#endif /* CONFIG_PLATFORM_EC_BATTERY_CUTOFF_DFET_RETRY */
