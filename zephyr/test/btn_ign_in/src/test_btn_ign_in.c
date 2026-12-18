/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "chipset.h"
#include "hooks.h"
#include "include/power_button.h"
#include "timer.h"

#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#define TEST_SHORT_PRESS_MS 200
#define TEST_RELEASE_WAIT_MS (TEST_SHORT_PRESS_MS + 100)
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

static int current_chipset_state;
static int press_count;
static int release_count;

int chipset_in_state(int state_mask)
{
	return (state_mask & current_chipset_state) != 0;
}

static void power_button_change_hook(void)
{
	if (power_button_is_pressed()) {
		press_count++;
	} else {
		release_count++;
	}
}
DECLARE_HOOK(HOOK_POWER_BUTTON_CHANGE, power_button_change_hook,
	     HOOK_PRIO_DEFAULT);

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

	current_chipset_state = CHIPSET_STATE_ON;
	press_count = 0;
	release_count = 0;
	deassert_btn_ign();
}

static void btn_ign_in_after(void *fixture)
{
	ARG_UNUSED(fixture);

	get_time_mock = NULL;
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

ZTEST(btn_ign_in, test_btn_ign_asserted_mid_press_keeps_press_active)
{
	/* Press starts with BTN_IGN deasserted and is reported immediately. */
	deassert_btn_ign();
	power_button_simulate_press(TEST_SHORT_PRESS_MS);
	zassert_equal(1, power_button_is_pressed(),
		      "Power button should be pressed when BTN_IGN is low");
	zassert_equal(1, press_count, "Expected one press event");
	zassert_equal(0, release_count, "Expected no release event yet");

	/*
	 * Asserting BTN_IGN and re-evaluating while still held must not clear
	 * the already-reported press or drop its release.
	 */
	assert_btn_ign();
	power_button_simulate_press(TEST_SHORT_PRESS_MS);
	zassert_equal(1, power_button_is_pressed(),
		      "Already-reported press should remain pressed");
	zassert_equal(1, press_count, "Expected no duplicate press event");
	zassert_equal(0, release_count, "Expected no release event yet");

	/* Releasing delivers the release event normally. */
	k_sleep(K_MSEC(TEST_RELEASE_WAIT_MS));
	zassert_equal(0, power_button_is_pressed(),
		      "Power button should be released");
	zassert_equal(1, release_count, "Expected one release event");
}

ZTEST(btn_ign_in, test_btn_ign_set_held_past_timeout_resets_on_release)
{
	assert_btn_ign();

	/* Hold past the ignore window until reported. */
	power_button_simulate_press(TEST_LONG_PRESS_MS);
	zassert_equal(0, power_button_is_pressed(),
		      "Power button should be ignored after 0s");
	k_sleep(K_MSEC(TEST_BEFORE_TIMEOUT_MS));
	zassert_equal(0, power_button_is_pressed(),
		      "Power button should be ignored before timeout");
	k_sleep(K_MSEC(TEST_AFTER_TIMEOUT_STEP_MS));
	zassert_equal(1, power_button_is_pressed(),
		      "Power button should be reported after timeout");
	zassert_equal(1, press_count, "Expected one press event");

	/* Re-evaluating while still held must not clear the press. */
	power_button_simulate_press(TEST_SHORT_PRESS_MS);
	zassert_equal(1, power_button_is_pressed(),
		      "Power button should remain pressed while held");
	zassert_equal(1, press_count, "Expected no duplicate press event");
	zassert_equal(0, release_count, "Expected no release event yet");

	/* Release and verify the next press gets a fresh ignore window. */
	k_sleep(K_MSEC(TEST_RELEASE_WAIT_MS));
	zassert_equal(0, power_button_is_pressed(),
		      "Power button should be released");
	zassert_equal(1, release_count, "Expected one release event");

	power_button_simulate_press(TEST_LONG_PRESS_MS);
	zassert_equal(0, power_button_is_pressed(),
		      "Next press should be ignored after release");
	k_sleep(K_MSEC(TEST_BEFORE_TIMEOUT_MS));
	zassert_equal(0, power_button_is_pressed(),
		      "Next press should still be ignored before timeout");
	k_sleep(K_MSEC(TEST_AFTER_TIMEOUT_STEP_MS));
	zassert_equal(1, power_button_is_pressed(),
		      "Next press should be reported after timeout");
	zassert_equal(2, press_count, "Expected second press event");
}

ZTEST(btn_ign_in, test_btn_ign_set_outside_s0)
{
	static const int non_s0_states[] = {
		CHIPSET_STATE_STANDBY,
		CHIPSET_STATE_SUSPEND,
		CHIPSET_STATE_SOFT_OFF,
		CHIPSET_STATE_HARD_OFF,
	};

	assert_btn_ign();

	for (size_t i = 0; i < ARRAY_SIZE(non_s0_states); i++) {
		current_chipset_state = non_s0_states[i];
		power_button_simulate_press(TEST_SHORT_PRESS_MS);
		zassert_equal(
			1, power_button_is_pressed(),
			"Power button should not be ignored in state 0x%x",
			non_s0_states[i]);
		k_sleep(K_MSEC(TEST_RELEASE_WAIT_MS));
		zassert_equal(0, power_button_is_pressed(),
			      "Power button should be released in state 0x%x",
			      non_s0_states[i]);
	}
}

ZTEST(btn_ign_in, test_btn_ign_set_non_s0_resets_timer)
{
	assert_btn_ign();

	/* Start the ignore timer in S0. */
	current_chipset_state = CHIPSET_STATE_ON;
	power_button_simulate_press(TEST_LONG_PRESS_MS);
	zassert_equal(0, power_button_is_pressed(),
		      "Power button should be ignored in S0");
	k_sleep(K_MSEC(TEST_BEFORE_TIMEOUT_MS));
	zassert_equal(0, power_button_is_pressed(),
		      "Power button should still be ignored before timeout");

	/* Outside S0, the press is reported immediately and resets timer. */
	current_chipset_state = CHIPSET_STATE_SUSPEND;
	power_button_simulate_press(TEST_SHORT_PRESS_MS);
	zassert_equal(1, power_button_is_pressed(),
		      "Power button should not be ignored in S3");
	zassert_equal(1, press_count, "Expected one press event in S3");
	k_sleep(K_MSEC(TEST_RELEASE_WAIT_MS));
	zassert_equal(0, power_button_is_pressed(),
		      "Power button should be released in S3");
	zassert_equal(1, release_count, "Expected one release event in S3");

	/* Returning to S0 starts a fresh ignore window. */
	current_chipset_state = CHIPSET_STATE_ON;
	power_button_simulate_press(TEST_LONG_PRESS_MS);
	zassert_equal(0, power_button_is_pressed(),
		      "Power button should be ignored again in S0");
	k_sleep(K_MSEC(TEST_BEFORE_TIMEOUT_MS));
	zassert_equal(0, power_button_is_pressed(),
		      "Power button should be ignored for a full window");
	k_sleep(K_MSEC(TEST_AFTER_TIMEOUT_STEP_MS));
	zassert_equal(1, power_button_is_pressed(),
		      "Power button should not be ignored after timeout");
	zassert_equal(2, press_count,
		      "Expected second press event after timeout");
}

ZTEST(btn_ign_in, test_btn_ign_set_s3_press_held_into_s0)
{
	assert_btn_ign();

	/* Press starts in S3 and is reported immediately. */
	current_chipset_state = CHIPSET_STATE_SUSPEND;
	power_button_simulate_press(TEST_SHORT_PRESS_MS);
	zassert_equal(1, power_button_is_pressed(),
		      "Power button should not be ignored in S3");
	zassert_equal(1, press_count, "Expected one press event in S3");
	zassert_equal(0, release_count, "Expected no release event yet");

	/*
	 * Transitioning to S0 and re-evaluating while still held (e.g. a
	 * contact bounce) must keep the press active so release is not lost.
	 */
	current_chipset_state = CHIPSET_STATE_ON;
	power_button_simulate_press(TEST_SHORT_PRESS_MS);
	zassert_equal(1, power_button_is_pressed(),
		      "Already-reported press should stay pressed in S0");
	zassert_equal(1, press_count, "Expected no duplicate press event");
	zassert_equal(0, release_count, "Expected no release event yet");

	/* Releasing in S0 delivers the release event normally. */
	k_sleep(K_MSEC(TEST_RELEASE_WAIT_MS));
	zassert_equal(0, power_button_is_pressed(),
		      "Power button should be released in S0");
	zassert_equal(1, release_count, "Expected one release event in S0");

	/* A subsequent press in S0 gets a fresh ignore window. */
	power_button_simulate_press(TEST_LONG_PRESS_MS);
	zassert_equal(0, power_button_is_pressed(),
		      "Next press in S0 should be ignored");
	k_sleep(K_MSEC(TEST_BEFORE_TIMEOUT_MS));
	zassert_equal(
		0, power_button_is_pressed(),
		"Next press in S0 should still be ignored before timeout");
	k_sleep(K_MSEC(TEST_AFTER_TIMEOUT_STEP_MS));
	zassert_equal(1, power_button_is_pressed(),
		      "Next press in S0 should not be ignored after timeout");
	zassert_equal(2, press_count,
		      "Expected second press event after timeout");
}

ZTEST(btn_ign_in, test_btn_ign_resets_timer_on_expiry)
{
	extern int debounced_power_pressed;

	assert_btn_ign();

	/* Hold past the ignore window until the press is reported. */
	power_button_simulate_press(TEST_LONG_PRESS_MS);
	zassert_equal(0, power_button_is_pressed(),
		      "Power button should be ignored after 0s");
	k_sleep(K_MSEC(TEST_BEFORE_TIMEOUT_MS));
	zassert_equal(0, power_button_is_pressed(),
		      "Power button should be ignored before timeout");
	k_sleep(K_MSEC(TEST_AFTER_TIMEOUT_STEP_MS));
	zassert_equal(1, power_button_is_pressed(),
		      "Power button should be reported after timeout");

	/*
	 * Clear debounced_power_pressed without running
	 * btn_ign_in_get_remaining_time(0), matching paths such as
	 * eat_next_release under CONFIG_PLATFORM_EC_POWER_BUTTON_KEYBOARD.
	 */
	debounced_power_pressed = 0;

	/* A subsequent press must still start a fresh ignore window. */
	power_button_simulate_press(TEST_LONG_PRESS_MS);
	zassert_equal(0, power_button_is_pressed(),
		      "Next press should be ignored after expiry");
	k_sleep(K_MSEC(TEST_BEFORE_TIMEOUT_MS));
	zassert_equal(0, power_button_is_pressed(),
		      "Next press should still be ignored before timeout");
	k_sleep(K_MSEC(TEST_AFTER_TIMEOUT_STEP_MS));
	zassert_equal(1, power_button_is_pressed(),
		      "Next press should be reported after timeout");
}

ZTEST(btn_ign_in, test_btn_ign_resets_timer_at_exact_expiry)
{
	extern int debounced_power_pressed;
	const uint64_t delay_us =
		CONFIG_PLATFORM_EC_BTN_IGN_IN_DELAY_MS * USEC_PER_MSEC;
	/* Static so get_time_mock stays valid until btn_ign_in_after(). */
	static timestamp_t fake_time;

	/* Non-zero start time so ign_start_time.val != 0 while armed. */
	fake_time.val = USEC_PER_MSEC;
	get_time_mock = &fake_time;
	assert_btn_ign();

	power_button_simulate_press(TEST_SHORT_PRESS_MS);
	zassert_equal(0, power_button_is_pressed(),
		      "Power button should be ignored at window start");

	/* 1 us before expiry (ignore_us == 1): still ignored and armed. */
	fake_time.val += delay_us - 1;
	power_button_simulate_press(TEST_SHORT_PRESS_MS);
	zassert_equal(0, power_button_is_pressed(),
		      "Power button should stay ignored 1 us before expiry");

	/* Exact expiry (ignore_us == 0): reported and start time cleared. */
	fake_time.val += 1;
	power_button_simulate_press(TEST_SHORT_PRESS_MS);
	zassert_equal(1, power_button_is_pressed(),
		      "Power button should be reported at exact expiry");

	debounced_power_pressed = 0;

	/* Next press must start a fresh ignore window after exact expiry. */
	power_button_simulate_press(TEST_SHORT_PRESS_MS);
	zassert_equal(0, power_button_is_pressed(),
		      "Next press should be ignored after exact expiry");

	fake_time.val += delay_us - 1;
	power_button_simulate_press(TEST_SHORT_PRESS_MS);
	zassert_equal(0, power_button_is_pressed(),
		      "Next press should stay ignored 1 us before expiry");

	fake_time.val += 1;
	power_button_simulate_press(TEST_SHORT_PRESS_MS);
	zassert_equal(1, power_button_is_pressed(),
		      "Next press should be reported at exact expiry");
}

ZTEST_SUITE(btn_ign_in, NULL, NULL, btn_ign_in_before, btn_ign_in_after, NULL);
