/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "accelgyro.h"
#include "cros_cbi.h"
#include "driver/accel_bma4xx.h"
#include "driver/accel_da618.h"
#include "driver/accel_lis2dw12_public.h"
#include "gpio/gpio_int.h"
#include "hooks.h"
#include "motion_sense.h"
#include "motionsense_sensors.h"

#include <string.h>

#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/fff.h>
#include <zephyr/ztest.h>

FAKE_VALUE_FUNC(bool, cros_cbi_ufsc_check_match, enum cbi_ufsc_value_id);
FAKE_VOID_FUNC(da618_interrupt, enum gpio_signal);
FAKE_VOID_FUNC(bma4xx_interrupt, enum gpio_signal);
FAKE_VOID_FUNC(lis2dw12_interrupt, enum gpio_signal);

static struct motion_sensor_t default_sensors[SENSOR_COUNT];
static enum cbi_ufsc_value_id fake_base_ufsc;
static enum cbi_ufsc_value_id fake_lid_ufsc;

static bool cros_cbi_ufsc_check_match_custom_fake(enum cbi_ufsc_value_id id)
{
	return (id == fake_base_ufsc || id == fake_lid_ufsc);
}

static void pulse_imu_irq(void)
{
	const struct gpio_dt_spec *imu_irq =
		GPIO_DT_FROM_NODELABEL(gpio_imu_int_ec_l);

	zassert_ok(gpio_emul_input_set_dt(imu_irq, 1));
	zassert_ok(gpio_emul_input_set_dt(imu_irq, 0));
	zassert_ok(gpio_emul_input_set_dt(imu_irq, 1));
}

static void *bandit_sensor_setup(void)
{
	memcpy(default_sensors, motion_sensors, sizeof(default_sensors));
	return NULL;
}

static void bandit_sensor_before(void *fixture)
{
	const struct gpio_dt_spec *imu_irq =
		GPIO_DT_FROM_NODELABEL(gpio_imu_int_ec_l);

	ARG_UNUSED(fixture);

	memcpy(motion_sensors, default_sensors, sizeof(default_sensors));

	RESET_FAKE(cros_cbi_ufsc_check_match);
	RESET_FAKE(da618_interrupt);
	RESET_FAKE(bma4xx_interrupt);
	RESET_FAKE(lis2dw12_interrupt);

	fake_base_ufsc = CBI_UFSC_VALUE_COUNT;
	fake_lid_ufsc = CBI_UFSC_VALUE_COUNT;
	cros_cbi_ufsc_check_match_fake.custom_fake =
		cros_cbi_ufsc_check_match_custom_fake;

	zassert_ok(gpio_emul_input_set_dt(imu_irq, 1));
	zassert_ok(gpio_disable_dt_interrupt(GPIO_INT_FROM_NODELABEL(int_imu)));
}

ZTEST_SUITE(bandit_sensor, NULL, bandit_sensor_setup, bandit_sensor_before,
	    NULL, NULL);

ZTEST(bandit_sensor, test_ufsc_da618)
{
	const enum gpio_signal imu_sig =
		GPIO_SIGNAL(DT_NODELABEL(gpio_imu_int_ec_l));
	const struct motion_sensor_t *base =
		&motion_sensors[SENSOR_ID(DT_NODELABEL(base_accel))];
	const struct motion_sensor_t *lid =
		&motion_sensors[SENSOR_ID(DT_NODELABEL(lid_accel))];

	fake_base_ufsc =
		CBI_UFSC_VALUE_ID(DT_NODELABEL(ufsc_base_sensor_da618));
	fake_lid_ufsc = CBI_UFSC_VALUE_ID(DT_NODELABEL(ufsc_lid_sensor_da618));
	hook_notify(HOOK_INIT);

	zassert_equal(motion_sensor_count, 2);
	zassert_equal(base->chip, MOTIONSENSE_CHIP_DA618);
	zassert_equal(base->drv, &da618_accel_drv);
	zassert_equal(base->i2c_spi_addr_flags, DA618_ADDR0_FLAGS);
	zassert_equal(lid->chip, MOTIONSENSE_CHIP_DA618);
	zassert_equal(lid->drv, &da618_accel_drv);
	zassert_equal(lid->i2c_spi_addr_flags, DA618_ADDR1_FLAGS);

	pulse_imu_irq();
	zassert_equal(da618_interrupt_fake.call_count, 1);
	zassert_equal(da618_interrupt_fake.arg0_val, imu_sig);
	zassert_equal(bma4xx_interrupt_fake.call_count, 0);
	zassert_equal(lis2dw12_interrupt_fake.call_count, 0);
}

ZTEST(bandit_sensor, test_ufsc_bma422)
{
	const enum gpio_signal imu_sig =
		GPIO_SIGNAL(DT_NODELABEL(gpio_imu_int_ec_l));
	const struct motion_sensor_t *base =
		&motion_sensors[SENSOR_ID(DT_NODELABEL(base_accel))];
	const struct motion_sensor_t *lid =
		&motion_sensors[SENSOR_ID(DT_NODELABEL(lid_accel))];

	fake_base_ufsc =
		CBI_UFSC_VALUE_ID(DT_NODELABEL(ufsc_base_sensor_bma422));
	fake_lid_ufsc = CBI_UFSC_VALUE_ID(DT_NODELABEL(ufsc_lid_sensor_bma422));
	hook_notify(HOOK_INIT);

	zassert_equal(motion_sensor_count, 2);
	zassert_equal(base->chip, MOTIONSENSE_CHIP_BMA422);
	zassert_equal(base->drv, &bma4_accel_drv);
	zassert_equal(base->i2c_spi_addr_flags, BMA4_I2C_ADDR_PRIMARY);
	zassert_equal(lid->chip, MOTIONSENSE_CHIP_BMA422);
	zassert_equal(lid->drv, &bma4_accel_drv);
	zassert_equal(lid->i2c_spi_addr_flags, BMA4_I2C_ADDR_SECONDARY);

	pulse_imu_irq();
	zassert_equal(da618_interrupt_fake.call_count, 0);
	zassert_equal(bma4xx_interrupt_fake.call_count, 1);
	zassert_equal(bma4xx_interrupt_fake.arg0_val, imu_sig);
	zassert_equal(lis2dw12_interrupt_fake.call_count, 0);
}

ZTEST(bandit_sensor, test_ufsc_lis2dw12)
{
	const enum gpio_signal imu_sig =
		GPIO_SIGNAL(DT_NODELABEL(gpio_imu_int_ec_l));
	const struct motion_sensor_t *base =
		&motion_sensors[SENSOR_ID(DT_NODELABEL(base_accel))];
	const struct motion_sensor_t *lid =
		&motion_sensors[SENSOR_ID(DT_NODELABEL(lid_accel))];

	fake_base_ufsc =
		CBI_UFSC_VALUE_ID(DT_NODELABEL(ufsc_base_sensor_lis2dw12));
	fake_lid_ufsc =
		CBI_UFSC_VALUE_ID(DT_NODELABEL(ufsc_lid_sensor_lis2dw12));
	hook_notify(HOOK_INIT);

	zassert_equal(motion_sensor_count, 2);
	zassert_equal(base->chip, MOTIONSENSE_CHIP_LIS2DW12);
	zassert_equal(base->drv, &lis2dw12_drv);
	zassert_equal(base->i2c_spi_addr_flags, LIS2DWL_ADDR0_FLAGS);
	zassert_equal(lid->chip, MOTIONSENSE_CHIP_LIS2DW12);
	zassert_equal(lid->drv, &lis2dw12_drv);
	zassert_equal(lid->i2c_spi_addr_flags, LIS2DWL_ADDR1_FLAGS);

	pulse_imu_irq();
	zassert_equal(da618_interrupt_fake.call_count, 0);
	zassert_equal(bma4xx_interrupt_fake.call_count, 0);
	zassert_equal(lis2dw12_interrupt_fake.call_count, 1);
	zassert_equal(lis2dw12_interrupt_fake.arg0_val, imu_sig);
}

ZTEST(bandit_sensor, test_ufsc_mixed_sensors)
{
	const enum gpio_signal imu_sig =
		GPIO_SIGNAL(DT_NODELABEL(gpio_imu_int_ec_l));
	const struct motion_sensor_t *base =
		&motion_sensors[SENSOR_ID(DT_NODELABEL(base_accel))];
	const struct motion_sensor_t *lid =
		&motion_sensors[SENSOR_ID(DT_NODELABEL(lid_accel))];

	fake_base_ufsc =
		CBI_UFSC_VALUE_ID(DT_NODELABEL(ufsc_base_sensor_bma422));
	fake_lid_ufsc =
		CBI_UFSC_VALUE_ID(DT_NODELABEL(ufsc_lid_sensor_lis2dw12));
	hook_notify(HOOK_INIT);

	zassert_equal(motion_sensor_count, 2);
	zassert_equal(base->chip, MOTIONSENSE_CHIP_BMA422);
	zassert_equal(base->drv, &bma4_accel_drv);
	zassert_equal(base->i2c_spi_addr_flags, BMA4_I2C_ADDR_PRIMARY);
	zassert_equal(lid->chip, MOTIONSENSE_CHIP_LIS2DW12);
	zassert_equal(lid->drv, &lis2dw12_drv);
	zassert_equal(lid->i2c_spi_addr_flags, LIS2DWL_ADDR1_FLAGS);

	pulse_imu_irq();
	zassert_equal(da618_interrupt_fake.call_count, 0);
	zassert_equal(bma4xx_interrupt_fake.call_count, 1);
	zassert_equal(bma4xx_interrupt_fake.arg0_val, imu_sig);
	zassert_equal(lis2dw12_interrupt_fake.call_count, 0);
}

ZTEST(bandit_sensor, test_ufsc_unconfigured_defaults_to_da618)
{
	const enum gpio_signal imu_sig =
		GPIO_SIGNAL(DT_NODELABEL(gpio_imu_int_ec_l));
	const struct motion_sensor_t *base =
		&motion_sensors[SENSOR_ID(DT_NODELABEL(base_accel))];
	const struct motion_sensor_t *lid =
		&motion_sensors[SENSOR_ID(DT_NODELABEL(lid_accel))];

	/* First select an alternate sensor, then verify fallback resets IRQ. */
	fake_base_ufsc =
		CBI_UFSC_VALUE_ID(DT_NODELABEL(ufsc_base_sensor_bma422));
	fake_lid_ufsc = CBI_UFSC_VALUE_ID(DT_NODELABEL(ufsc_lid_sensor_bma422));
	hook_notify(HOOK_INIT);

	memcpy(motion_sensors, default_sensors, sizeof(default_sensors));
	fake_base_ufsc = CBI_UFSC_VALUE_COUNT;
	fake_lid_ufsc = CBI_UFSC_VALUE_COUNT;
	hook_notify(HOOK_INIT);

	zassert_equal(motion_sensor_count, 2);
	zassert_equal(base->chip, MOTIONSENSE_CHIP_DA618);
	zassert_equal(base->drv, &da618_accel_drv);
	zassert_equal(base->i2c_spi_addr_flags, DA618_ADDR0_FLAGS);
	zassert_equal(lid->chip, MOTIONSENSE_CHIP_DA618);
	zassert_equal(lid->drv, &da618_accel_drv);
	zassert_equal(lid->i2c_spi_addr_flags, DA618_ADDR1_FLAGS);

	pulse_imu_irq();
	zassert_equal(da618_interrupt_fake.call_count, 1);
	zassert_equal(da618_interrupt_fake.arg0_val, imu_sig);
	zassert_equal(bma4xx_interrupt_fake.call_count, 0);
	zassert_equal(lis2dw12_interrupt_fake.call_count, 0);
}
