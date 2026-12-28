/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "chipset.h"
#include "hooks.h"
#include "include/power_button.h"
#include "lid_switch.h"
#include "tablet_mode.h"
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
#define TEST_IGNORE_DELAY_US \
	((uint64_t)CONFIG_PLATFORM_EC_BTN_IGN_IN_DELAY_MS * USEC_PER_MSEC)

static int current_chipset_state;
static int next_chipset_state;
static int chipset_transition_after_checks;
static int press_count;
static int release_count;
static timestamp_t fake_time;

int chipset_in_state(int state_mask)
{
	int in_state = (state_mask & current_chipset_state) != 0;

	if (chipset_transition_after_checks > 0 &&
	    --chipset_transition_after_checks == 0) {
		current_chipset_state = next_chipset_state;
	}
	return in_state;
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

static void set_power_button_gpio(bool pressed)
{
	const struct gpio_dt_spec *gp_pwr_btn =
		GPIO_DT_FROM_NODELABEL(gpio_ec_pwr_btn_odl);

	zassert_ok(gpio_emul_input_set_dt(gp_pwr_btn, pressed ? 0 : 1),
		   "Failed to set power button GPIO");
}

#ifdef CONFIG_PLATFORM_EC_POWER_BUTTON_KEYBOARD
extern void power_button_change_deferred(void);

static void set_pb_suppress_en(int level)
{
	const struct gpio_dt_spec *gp_suppress =
		GPIO_DT_FROM_NODELABEL(gpio_pb_suppress_en);

	zassert_ok(gpio_emul_input_set_dt(gp_suppress, level),
		   "Failed to set PB suppress enable GPIO");
}

static void arm_eat_next_release_with_active_ignore_window(void)
{
	/* Arm eat_next_release while the power button is held across suspend.
	 */
	set_power_button_gpio(true);
	zassert_equal(1, power_button_signal_asserted(),
		      "Power button signal should be asserted");
	current_chipset_state = CHIPSET_STATE_SUSPEND;
	hook_notify(HOOK_CHIPSET_SUSPEND);

	/*
	 * Resume while still held with BTN_IGN asserted so
	 * btn_ign_in_get_remaining_time(1) sets ign_start_time != 0 while
	 * eat_next_release stays armed.
	 */
	fake_time.val = USEC_PER_MSEC;
	get_time_mock = &fake_time;
	assert_btn_ign();
	current_chipset_state = CHIPSET_STATE_ON;
	hook_notify(HOOK_CHIPSET_RESUME);
	power_button_change_deferred();
	zassert_equal(0, power_button_is_pressed(),
		      "Power button should be ignored at window start");

	fake_time.val += TEST_IGNORE_DELAY_US - 1;
}

static void assert_fresh_ignore_window(void)
{
	/* Advance past the original window so a stale timestamp would skip. */
	fake_time.val += TEST_IGNORE_DELAY_US;

	set_power_button_gpio(true);
	power_button_change_deferred();
	zassert_equal(0, power_button_is_pressed(),
		      "Next press should be ignored after eat_next_release");

	fake_time.val += TEST_IGNORE_DELAY_US - 1;
	power_button_change_deferred();
	zassert_equal(0, power_button_is_pressed(),
		      "Next press should stay ignored 1 us before expiry");

	fake_time.val += 1;
	power_button_change_deferred();
	zassert_equal(1, power_button_is_pressed(),
		      "Next press should be reported at exact expiry");
}
#endif /* CONFIG_PLATFORM_EC_POWER_BUTTON_KEYBOARD */

static void btn_ign_in_before(void *fixture)
{
	ARG_UNUSED(fixture);

	current_chipset_state = CHIPSET_STATE_ON;
	chipset_transition_after_checks = 0;
	press_count = 0;
	release_count = 0;
	deassert_btn_ign();
#ifdef CONFIG_PLATFORM_EC_POWER_BUTTON_KEYBOARD
	enable_lid_detect(false);
	zassert_true(lid_is_open(), "Lid should be open");
	tablet_reset();
	set_pb_suppress_en(0);
	set_power_button_gpio(false);
#endif
}

static void btn_ign_in_after(void *fixture)
{
	ARG_UNUSED(fixture);

	get_time_mock = NULL;
	chipset_transition_after_checks = 0;
	deassert_btn_ign();
	set_power_button_gpio(false);
	power_button_interrupt(GPIO_POWER_BUTTON_L);
	enable_lid_detect(true);
#ifdef CONFIG_PLATFORM_EC_POWER_BUTTON_KEYBOARD
	tablet_reset();
	set_pb_suppress_en(0);
	current_chipset_state = CHIPSET_STATE_ON;
	hook_notify(HOOK_CHIPSET_RESUME);
	power_button_change_deferred();
#endif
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

	/* Non-zero start time so ign_start_time.val != 0 while armed. */
	fake_time.val = USEC_PER_MSEC;
	get_time_mock = &fake_time;
	assert_btn_ign();

	power_button_simulate_press(TEST_SHORT_PRESS_MS);
	zassert_equal(0, power_button_is_pressed(),
		      "Power button should be ignored at window start");

	/* 1 us before expiry (ignore_us == 1): still ignored and armed. */
	fake_time.val += TEST_IGNORE_DELAY_US - 1;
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

	fake_time.val += TEST_IGNORE_DELAY_US - 1;
	power_button_simulate_press(TEST_SHORT_PRESS_MS);
	zassert_equal(0, power_button_is_pressed(),
		      "Next press should stay ignored 1 us before expiry");

	fake_time.val += 1;
	power_button_simulate_press(TEST_SHORT_PRESS_MS);
	zassert_equal(1, power_button_is_pressed(),
		      "Next press should be reported at exact expiry");
}

static void assert_inactive_hook_cancels_pending_timer(int inactive_state,
						       enum hook_type hook)
{
	assert_btn_ign();
	power_button_simulate_press(TEST_LONG_PRESS_MS);
	zassert_equal(0, power_button_is_pressed(),
		      "Power button should be ignored at window start");

	/* Leave S0 before the ignore window expires while still held. */
	k_sleep(K_MSEC(TEST_BEFORE_TIMEOUT_MS));
	current_chipset_state = inactive_state;
	hook_notify(hook);

	/*
	 * Advance past the original ignore window; the deferred callback must
	 * have been cancelled so no spurious press is reported while inactive.
	 */
	k_sleep(K_MSEC(TEST_AFTER_TIMEOUT_STEP_MS));
	zassert_equal(0, power_button_is_pressed(),
		      "Cancelled ignore timer should not report press");
	zassert_equal(0, press_count,
		      "Expected no spurious press while inactive");

	/*
	 * Resume before the simulated release fires so the fresh window depends
	 * on the hook clearing ign_start_time (not on release).
	 */
	current_chipset_state = CHIPSET_STATE_ON;
	power_button_simulate_press(TEST_LONG_PRESS_MS);
	zassert_equal(0, power_button_is_pressed(),
		      "Next press should be ignored immediately after resume");
	k_sleep(K_MSEC(TEST_BEFORE_TIMEOUT_MS));
	zassert_equal(0, power_button_is_pressed(),
		      "Next press should be ignored after hook reset");
	k_sleep(K_MSEC(TEST_AFTER_TIMEOUT_STEP_MS));
	zassert_equal(1, power_button_is_pressed(),
		      "Next press should be reported after full window");
}

ZTEST(btn_ign_in, test_btn_ign_suspend_cancels_pending_timer)
{
	assert_inactive_hook_cancels_pending_timer(CHIPSET_STATE_SUSPEND,
						   HOOK_CHIPSET_SUSPEND);
}

ZTEST(btn_ign_in, test_btn_ign_shutdown_cancels_pending_timer)
{
	assert_inactive_hook_cancels_pending_timer(CHIPSET_STATE_HARD_OFF,
						   HOOK_CHIPSET_SHUTDOWN);
}

ZTEST(btn_ign_in, test_btn_ign_suspend_preserves_unrelated_debounce)
{
	/* Ensure lid is open so raw_power_button_pressed() reads the GPIO. */
	enable_lid_detect(false);
	zassert_true(lid_is_open(), "Lid should be open");

	/* Queue a normal press debounce with BTN_IGN deasserted. */
	set_power_button_gpio(true);
	power_button_interrupt(GPIO_POWER_BUTTON_L);

	/* Suspend with no active ignore window must not cancel the debounce. */
	current_chipset_state = CHIPSET_STATE_SUSPEND;
	hook_notify(HOOK_CHIPSET_SUSPEND);

	k_sleep(K_MSEC(TEST_TIMER_MARGIN_MS));
	zassert_equal(1, power_button_is_pressed(),
		      "Normal debounce should complete across suspend");
	zassert_equal(1, press_count, "Expected normal press event");
}

ZTEST(btn_ign_in, test_btn_ign_concurrent_s0_exit_cancels_timer)
{
	/*
	 * Transition out of S0 right after should_ignore reads
	 * chipset_in_state(CHIPSET_STATE_ON), before irq_lock() and the
	 * post-unlock re-check.
	 */
	assert_btn_ign();
	next_chipset_state = CHIPSET_STATE_SUSPEND;
	chipset_transition_after_checks =
		IS_ENABLED(CONFIG_PLATFORM_EC_POWER_BUTTON_KEYBOARD) ? 2 : 1;

	power_button_simulate_press(TEST_LONG_PRESS_MS);
	zassert_equal(0, power_button_is_pressed(),
		      "Power button should not be reported on S0 exit");
	zassert_equal(0, press_count, "Expected no spurious press on S0 exit");

	/* Advance past the original ignore window; timer must be cancelled. */
	k_sleep(K_MSEC(TEST_BEFORE_TIMEOUT_MS + TEST_AFTER_TIMEOUT_STEP_MS));
	zassert_equal(0, power_button_is_pressed(),
		      "Cancelled ignore timer should not report press");
	zassert_equal(0, press_count,
		      "Expected no spurious press while inactive");

	/* Resuming before release must start a fresh ignore window. */
	current_chipset_state = CHIPSET_STATE_ON;
	power_button_simulate_press(TEST_LONG_PRESS_MS);
	zassert_equal(0, power_button_is_pressed(),
		      "Next press should be ignored immediately after resume");
	k_sleep(K_MSEC(TEST_BEFORE_TIMEOUT_MS));
	zassert_equal(0, power_button_is_pressed(),
		      "Next press should be ignored for a full window");
	k_sleep(K_MSEC(TEST_AFTER_TIMEOUT_STEP_MS));
	zassert_equal(1, power_button_is_pressed(),
		      "Next press should be reported after full window");
}

#ifdef CONFIG_PLATFORM_EC_POWER_BUTTON_KEYBOARD
ZTEST(btn_ign_in, test_btn_ign_reset_on_eat_next_release_deferred)
{
	arm_eat_next_release_with_active_ignore_window();

	/*
	 * Enable S0 tablet-mode suppression while still held so
	 * update_pb_suppress_state() keeps eat_next_release armed and
	 * power_button_change_deferred() takes its eat_next_release early
	 * return (forcing new_pressed = 0) while ign_start_time is non-zero.
	 */
	tablet_set_mode(1, TABLET_TRIGGER_LID);
	set_pb_suppress_en(1);
	power_button_change_deferred();
	zassert_equal(0, power_button_is_pressed(),
		      "Power button should remain released");
	zassert_equal(0, press_count, "Expected no press event");
	zassert_equal(0, release_count, "Expected no release event");

	/* Clear suppression before checking the next press's ignore window. */
	set_pb_suppress_en(0);
	tablet_set_mode(0, TABLET_TRIGGER_LID);

	assert_fresh_ignore_window();
}

ZTEST(btn_ign_in, test_btn_ign_reset_on_eat_next_release_update_suppress_state)
{
	arm_eat_next_release_with_active_ignore_window();

	/* Release and notify so update_pb_suppress_state() clears it. */
	set_power_button_gpio(false);
	hook_notify(HOOK_CHIPSET_RESUME);
	zassert_equal(0, power_button_is_pressed(),
		      "Power button should remain released");
	zassert_equal(0, press_count, "Expected no press event");
	zassert_equal(0, release_count, "Expected no release event");

	assert_fresh_ignore_window();
}

ZTEST(btn_ign_in, test_eat_next_release_cleared_on_forwarded_press)
{
	/* Start an ignored press in S0, then suspend while held. */
	assert_btn_ign();
	set_power_button_gpio(true);
	zassert_equal(1, power_button_signal_asserted(),
		      "Power button signal should be asserted");
	power_button_change_deferred();
	zassert_equal(0, power_button_is_pressed(),
		      "Power button should be ignored at window start");
	current_chipset_state = CHIPSET_STATE_SUSPEND;
	hook_notify(HOOK_CHIPSET_SUSPEND);

	/*
	 * Simulate a contact bounce while held in suspend: the press is
	 * forwarded and must clear eat_next_release so the matching release is
	 * not swallowed.
	 */
	power_button_change_deferred();
	zassert_equal(1, power_button_is_pressed(),
		      "Bounce press in suspend should be forwarded");
	zassert_equal(1, press_count, "Expected one press event");

	set_power_button_gpio(false);
	power_button_change_deferred();
	zassert_equal(0, power_button_is_pressed(),
		      "Release after forwarded press should clear state");
	zassert_equal(1, release_count,
		      "Release after forwarded press must not be swallowed");
}
#endif /* CONFIG_PLATFORM_EC_POWER_BUTTON_KEYBOARD */

ZTEST_SUITE(btn_ign_in, NULL, NULL, btn_ign_in_before, btn_ign_in_after, NULL);
