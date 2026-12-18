/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "include/power_button.h"

#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/ztest.h>

#define TEST_TIMER_MARGIN_MS 1000
BUILD_ASSERT(CONFIG_PLATFORM_EC_BTN_IGN_IN_DELAY_MS > TEST_TIMER_MARGIN_MS,
	     "Ignore delay must exceed test timer margin");
#define TEST_BEFORE_TIMEOUT_MS \
	(CONFIG_PLATFORM_EC_BTN_IGN_IN_DELAY_MS - TEST_TIMER_MARGIN_MS)
#define TEST_AFTER_TIMEOUT_STEP_MS (2 * TEST_TIMER_MARGIN_MS)
#define TEST_LONG_PRESS_MS                                     \
	(TEST_BEFORE_TIMEOUT_MS + TEST_AFTER_TIMEOUT_STEP_MS + \
	 TEST_TIMER_MARGIN_MS)
#define TEST_CLEANUP_WAIT_MS (TEST_LONG_PRESS_MS + TEST_TIMER_MARGIN_MS)

static void assert_btn_ign(void)
{
	const struct gpio_dt_spec *gp_btn_ign =
		GPIO_DT_FROM_NODELABEL(gpio_btn_ign);

	zassert_ok(gpio_emul_input_set_dt(gp_btn_ign, 1),
		   "Failed to set BTN_IGN high");
}

static void deassert_btn_ign(void)
{
	const struct gpio_dt_spec *gp_btn_ign =
		GPIO_DT_FROM_NODELABEL(gpio_btn_ign);

	zassert_ok(gpio_emul_input_set_dt(gp_btn_ign, 0),
		   "Failed to set BTN_IGN low");
}

static void btn_ign_in_before(void *fixture)
{
	ARG_UNUSED(fixture);

	deassert_btn_ign();
}

static void btn_ign_in_after(void *fixture)
{
	ARG_UNUSED(fixture);

	deassert_btn_ign();
	/* Allow any pending simulated press and deferred callback to finish. */
	k_sleep(K_MSEC(TEST_CLEANUP_WAIT_MS));
	zassert_equal(0, power_button_is_pressed(),
		      "Power button should be released after test");
}

ZTEST(btn_ign_in, test_btn_ign_not_set)
{
	deassert_btn_ign();
	power_button_simulate_press(TEST_LONG_PRESS_MS);
	zassert_equal(1, power_button_is_pressed(),
		      "Power button should not be ignored after 0s");
	k_sleep(K_MSEC(TEST_BEFORE_TIMEOUT_MS));
	zassert_equal(1, power_button_is_pressed(),
		      "Power button should not be ignored before timeout");
	k_sleep(K_MSEC(TEST_AFTER_TIMEOUT_STEP_MS));
	zassert_equal(1, power_button_is_pressed(),
		      "Power button should not be ignored after timeout");
}

ZTEST(btn_ign_in, test_btn_ign_set)
{
	assert_btn_ign();
	power_button_simulate_press(TEST_LONG_PRESS_MS);
	zassert_equal(0, power_button_is_pressed(),
		      "Power button should be ignored after 0s");
	k_sleep(K_MSEC(TEST_BEFORE_TIMEOUT_MS));
	zassert_equal(0, power_button_is_pressed(),
		      "Power button should be ignored before timeout");
	k_sleep(K_MSEC(TEST_AFTER_TIMEOUT_STEP_MS));
	zassert_equal(1, power_button_is_pressed(),
		      "Power button should not be ignored after timeout");
}

ZTEST_SUITE(btn_ign_in, NULL, NULL, btn_ign_in_before, btn_ign_in_after, NULL);
