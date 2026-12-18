/* Copyright 2024 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "charge_state.h"
#include "charger.h"
#include "charger_profile_override.h"
#include "common.h"
#include "config.h"
#include "hooks.h"
#include "temp_sensor.h"
#include "temp_sensor/temp_sensor.h"
#include "util.h"

#include <zephyr/drivers/adc.h>
#include <zephyr/drivers/adc/adc_emul.h>
#include <zephyr/fff.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

FAKE_VALUE_FUNC(enum led_pwr_state, led_pwr_get_state);

#define ADC_DEVICE_NODE DT_NODELABEL(adc0)
#define CHARGER_TEMP TEMP_SENSOR_ID(DT_NODELABEL(temp_charger))
#define ORIGINAL_CURRENT 2400
#define LOW_CURRENT 365

struct charge_state_data curr;
static int fake_voltage;
int count;

/* Limit charging current table : 2400/1400/365
 * note this should be in descending order.
 */

struct current_table_struct {
	int temperature;
	int current;
};

static const struct current_table_struct current_table[] = {
	{ 0, 2400 },
	{ 55, 1400 },
	{ 57, 365 },
};

#define CURRENT_LEVELS ARRAY_SIZE(current_table)

static void heating_device(void)
{
	for (int i = 0; i < 55; i++) {
		hook_notify(HOOK_SECOND);
		curr.requested_current = ORIGINAL_CURRENT;
		charger_profile_override(&curr);
	}
}

static void cool_down_device(void)
{
	for (int i = 0; i < 55; i++) {
		hook_notify(HOOK_SECOND);
		curr.requested_current = LOW_CURRENT;
		charger_profile_override(&curr);
	}
}

int setup_faketemp(int fake_voltage)
{
	const struct device *adc_dev = DEVICE_DT_GET(ADC_DEVICE_NODE);
	const uint8_t channel_id =
		DT_IO_CHANNELS_INPUT(DT_NODELABEL(adc_charger));
	int emul_temp;

	emul_temp = adc_emul_const_value_set(adc_dev, channel_id, fake_voltage);
	return emul_temp;
}

ZTEST(temp_skitty, test_decrease_current_level)
{
	fake_voltage = 350;
	curr.batt.flags |= BATT_FLAG_RESPONSIVE;
	count = 0;

	setup_faketemp(fake_voltage);
	heating_device();
	zassert_equal(curr.requested_current, current_table[count].current);
	for (int uptime_time = 0; uptime_time < 13; uptime_time++) {
		hook_notify(HOOK_SECOND);
		curr.requested_current = ORIGINAL_CURRENT;
		charger_profile_override(&curr);
		if (uptime_time % 6 == 0) {
			if (curr.requested_current != ORIGINAL_CURRENT) {
				count++;
				zassert_equal(curr.requested_current,
					      current_table[count].current);
			}
		}
	}
}

ZTEST(temp_skitty, test_increase_current)
{
	fake_voltage = 400;
	curr.batt.flags |= BATT_FLAG_RESPONSIVE;
	count = 2;

	setup_faketemp(fake_voltage);
	cool_down_device();
	zassert_equal(curr.requested_current, current_table[count].current);

	for (int uptime_time = 0; uptime_time < 60; uptime_time++) {
		hook_notify(HOOK_SECOND);
		curr.requested_current = ORIGINAL_CURRENT;
		charger_profile_override(&curr);
		if (uptime_time % 6 == 0) {
			if (curr.requested_current != ORIGINAL_CURRENT) {
				count--;
				zassert_equal(curr.requested_current,
					      current_table[count].current);
			}
		}
	}
}

ZTEST(temp_skitty, test_battery_no_response)
{
	int rv;

	curr.batt.flags &= ~BATT_FLAG_RESPONSIVE;
	rv = charger_profile_override(&curr);
	zassert_equal(rv, 0);
}

ZTEST(temp_skitty, test_charger_profile_override_get_param)
{
	int rv;

	rv = charger_profile_override_get_param(0, 0);

	zassert_equal(rv, 3);
}

ZTEST(temp_skitty, test_charger_profile_override_set_param)
{
	int rv;

	rv = charger_profile_override_set_param(0, 0);

	zassert_equal(rv, 3);
}

static int adc_err_calls;

static int adc_error_func(const struct device *dev, unsigned int channel,
			  void *param, uint32_t *result)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(channel);
	ARG_UNUSED(param);
	ARG_UNUSED(result);

	adc_err_calls++;
	return -EINVAL;
}

static void reset_thermal_state(const struct device *adc_dev,
				uint8_t channel_id)
{
	/* Flush the 60-sample window back to 0 C (731 mV) and reset level. */
	zassert_ok(adc_emul_const_value_set(adc_dev, channel_id, 731));
	led_pwr_get_state_fake.return_val = LED_PWRS_CHARGE;
	for (int i = 0; i < 60; i++) {
		hook_notify(HOOK_SECOND);
	}
	led_pwr_get_state_fake.return_val = LED_PWRS_DISCHARGE;
	hook_notify(HOOK_SECOND);
	led_pwr_get_state_fake.return_val = LED_PWRS_CHARGE;
}

ZTEST(temp_skitty, test_read_error_and_discharge)
{
	const struct device *adc_dev = DEVICE_DT_GET(ADC_DEVICE_NODE);
	const uint8_t channel_id =
		DT_IO_CHANNELS_INPUT(DT_NODELABEL(adc_charger));
	int charge_calls;
	int level1_current = 0;

	curr.batt.flags |= BATT_FLAG_RESPONSIVE;
	reset_thermal_state(adc_dev, channel_id);

	/* Warm up to intermediate level 1 (1400 mA), not saturated at max. */
	setup_faketemp(350);
	for (int i = 0; i < 75; i++) {
		hook_notify(HOOK_SECOND);
		curr.requested_current = ORIGINAL_CURRENT;
		zassert_ok(charger_profile_override(&curr));
		if (curr.requested_current < ORIGINAL_CURRENT) {
			level1_current = curr.requested_current;
			break;
		}
	}
	zassert_equal(level1_current, 1400);
	for (int i = 0; i < 2; i++) {
		hook_notify(HOOK_SECOND);
	}

	/* ADC read failures must not escalate level 1 to max or drop it. */
	zassert_ok(adc_emul_value_func_set(adc_dev, channel_id, adc_error_func,
					   NULL));
	adc_err_calls = 0;
	hook_notify(HOOK_SECOND);
	charge_calls = adc_err_calls;
	zassert_true(charge_calls > 0);
	for (int i = 1; i < 15; i++) {
		hook_notify(HOOK_SECOND);
	}
	curr.requested_current = ORIGINAL_CURRENT;
	zassert_ok(charger_profile_override(&curr));
	zassert_equal(curr.requested_current, level1_current);

	/* Discharge must reset level without sampling the charger ADC. */
	adc_err_calls = 0;
	led_pwr_get_state_fake.return_val = LED_PWRS_DISCHARGE;
	hook_notify(HOOK_SECOND);
	zassert_equal(adc_err_calls, charge_calls - 1);
	curr.requested_current = ORIGINAL_CURRENT;
	zassert_ok(charger_profile_override(&curr));
	zassert_equal(curr.requested_current, ORIGINAL_CURRENT);

	/* Errors starting from level 0 must also preserve ORIGINAL_CURRENT. */
	led_pwr_get_state_fake.return_val = LED_PWRS_CHARGE;
	for (int i = 0; i < 10; i++) {
		hook_notify(HOOK_SECOND);
	}
	curr.requested_current = ORIGINAL_CURRENT;
	zassert_ok(charger_profile_override(&curr));
	zassert_equal(curr.requested_current, ORIGINAL_CURRENT);

	reset_thermal_state(adc_dev, channel_id);
}

static void temp_skitty_before(void *fixture)
{
	ARG_UNUSED(fixture);

	RESET_FAKE(led_pwr_get_state);
	led_pwr_get_state_fake.return_val = LED_PWRS_CHARGE;
}

ZTEST_SUITE(temp_skitty, NULL, NULL, temp_skitty_before, NULL, NULL);
