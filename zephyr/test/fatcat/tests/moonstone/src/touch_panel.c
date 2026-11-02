/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "config.h"
#include "gpio/gpio_int.h"
#include "hooks.h"
#include "lid_switch.h"

#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <ap_power/ap_power.h>
#include <ap_power/ap_power_events.h>

#define LID_DEBOUNCE_MS (CONFIG_LID_DEBOUNCE_US / USEC_PER_MSEC)
#define TEST_LID_DEBOUNCE_MS (LID_DEBOUNCE_MS + 2)
#define TEST_TOUCH_ENABLE_WAIT_MS 15
#define TEST_RESET_SETTLE_MS 20

/**
 * Drive the emulated lid-open GPIO input and verify no emulator error occurs.
 *
 * @param open True to assert GPIO_LID_OPEN high, false for low.
 */
static void set_lid_open(bool open)
{
	const struct gpio_dt_spec *lid_open =
		GPIO_DT_FROM_NODELABEL(gpio_lid_open);

	zassert_ok(gpio_emul_input_set(lid_open->port, lid_open->pin, open));
}

/**
 * Drive the emulated SoC eDP backlight-enable GPIO input.
 *
 * @param enable True to assert gpio_soc_edp_bl_en high, false for low.
 */
static void set_bl_en(bool enable)
{
	const struct gpio_dt_spec *bl_en =
		GPIO_DT_FROM_NODELABEL(gpio_soc_edp_bl_en);

	zassert_ok(gpio_emul_input_set(bl_en->port, bl_en->pin, enable));
}

/**
 * Read the emulated EC touch-enable GPIO output state.
 *
 * @return Current output pin level (0 or 1).
 */
static int get_touch_en(void)
{
	const struct gpio_dt_spec *touch_en =
		GPIO_DT_FROM_NODELABEL(gpio_ec_touch_en);

	return gpio_emul_output_get(touch_en->port, touch_en->pin);
}

static int touch_en_at_default_lid_hook = -1;
static bool hold_before_touch_lid_hook;
static int touch_en_before_touch_lid_hook = -1;

/**
 * Record gpio_ec_touch_en at HOOK_PRIO_DEFAULT during HOOK_LID_CHANGE to verify
 * moonstone's HOOK_PRIO_PRE_DEFAULT handler clears touch enable beforehand.
 */
static void record_touch_en_at_default_lid_prio(void)
{
	touch_en_at_default_lid_hook = get_touch_en();
}
DECLARE_HOOK(HOOK_LID_CHANGE, record_touch_en_at_default_lid_prio,
	     HOOK_PRIO_DEFAULT);

/**
 * When armed by a test, hold HOOK_LID_CHANGE after lid_switch_close() clears
 * debounced_lid_open and before touch_lid_change() (HOOK_PRIO_PRE_DEFAULT)
 * stops touch_enable_timer so the timer expires in that race window.
 */
static void hold_lid_close_before_touch_hook(void)
{
	if (!hold_before_touch_lid_hook || lid_is_open()) {
		return;
	}

	hold_before_touch_lid_hook = false;
	k_sleep(K_MSEC(TEST_TOUCH_ENABLE_WAIT_MS));
	touch_en_before_touch_lid_hook = get_touch_en();
}
DECLARE_HOOK(HOOK_LID_CHANGE, hold_lid_close_before_touch_hook,
	     HOOK_PRIO_FIRST);

/**
 * Restore interrupt configuration and reset lid, backlight, and touch GPIOs
 * to a clean closed/disabled baseline.
 *
 * @param run_init_hook True to execute HOOK_INIT handlers after resetting
 *                      inputs.
 */
static void reset_touch_panel_state(bool run_init_hook)
{
	const struct gpio_dt_spec *bl_en =
		GPIO_DT_FROM_NODELABEL(gpio_soc_edp_bl_en);
	const struct gpio_int_config *lid_int =
		GPIO_INT_FROM_NODELABEL(int_lid_open);

	hold_before_touch_lid_hook = false;
	zassert_ok(gpio_pin_interrupt_configure_dt(bl_en, GPIO_INT_EDGE_BOTH));
	set_bl_en(false);

	/*
	 * If debounced_lid_open is high (including after
	 * enable_lid_detect(false) while the emulated pin was low), sync the
	 * emulated pin high with the lid interrupt disabled so driving it low
	 * below always generates a real falling edge to clear
	 * debounced_lid_open.
	 */
	if (lid_is_open()) {
		zassert_ok(gpio_disable_dt_interrupt(lid_int));
		set_lid_open(true);
	}
	zassert_ok(gpio_enable_dt_interrupt(lid_int));
	set_lid_open(false);

	if (run_init_hook) {
		hook_notify(HOOK_INIT);
	}

	k_sleep(K_MSEC(TEST_LID_DEBOUNCE_MS + TEST_RESET_SETTLE_MS));
	zassert_equal(get_touch_en(), 0);
	zassert_false(lid_is_open());
}

/**
 * Bring both lid switch and backlight enable active and wait for touch enable
 * to assert.
 */
static void enable_touch_with_lid_and_bl(void)
{
	set_lid_open(true);
	set_bl_en(true);
	k_sleep(K_MSEC(TEST_LID_DEBOUNCE_MS + TEST_TOUCH_ENABLE_WAIT_MS));
	zassert_true(lid_is_open());
	zassert_equal(get_touch_en(), 1);
}

/**
 * Per-test setup fixture ensuring interrupts and initial states are clean.
 *
 * @param fixture Unused Ztest fixture pointer.
 */
static void touch_panel_before(void *fixture)
{
	ARG_UNUSED(fixture);

	touch_en_at_default_lid_hook = -1;
	touch_en_before_touch_lid_hook = -1;
	reset_touch_panel_state(true);
}

/**
 * Per-test teardown fixture restoring interrupts and returning outputs to 0.
 *
 * @param fixture Unused Ztest fixture pointer.
 */
static void touch_panel_after(void *fixture)
{
	ARG_UNUSED(fixture);

	reset_touch_panel_state(false);
}

ZTEST_SUITE(moonstone_touch_panel, NULL, NULL, touch_panel_before,
	    touch_panel_after, NULL);

/**
 * Verify HOOK_INIT syncs touch enable only after lid_init() runs
 * (HOOK_PRIO_INIT_LID before HOOK_PRIO_POST_LID), and still enforces the 10 ms
 * touch enable sequencing delay.
 */
ZTEST(moonstone_touch_panel, test_init_with_open_lid_and_bl_enables_touch)
{
	const struct gpio_dt_spec *bl_en =
		GPIO_DT_FROM_NODELABEL(gpio_soc_edp_bl_en);

	zassert_ok(gpio_disable_dt_interrupt(
		GPIO_INT_FROM_NODELABEL(int_lid_open)));
	zassert_ok(gpio_pin_interrupt_configure_dt(bl_en, GPIO_INT_DISABLE));

	set_lid_open(true);
	set_bl_en(true);
	zassert_false(lid_is_open());
	zassert_equal(get_touch_en(), 0);

	hook_notify(HOOK_INIT);
	zassert_true(lid_is_open());
	zassert_equal(get_touch_en(), 0);

	k_sleep(K_MSEC(5));
	zassert_equal(get_touch_en(), 0);

	k_sleep(K_MSEC(TEST_TOUCH_ENABLE_WAIT_MS));
	zassert_equal(get_touch_en(), 1);
}

/**
 * Verify opening the lid while backlight enable is low keeps touch disabled,
 * and asserting backlight enable afterward enables touch only after 10 ms.
 */
ZTEST(moonstone_touch_panel, test_lid_open_with_backlight_off_stays_disabled)
{
	set_lid_open(true);
	k_sleep(K_MSEC(TEST_LID_DEBOUNCE_MS + TEST_TOUCH_ENABLE_WAIT_MS));
	zassert_true(lid_is_open());
	zassert_equal(get_touch_en(), 0);

	set_bl_en(true);
	zassert_equal(get_touch_en(), 0);

	k_sleep(K_MSEC(5));
	zassert_equal(get_touch_en(), 0);

	k_sleep(K_MSEC(TEST_TOUCH_ENABLE_WAIT_MS));
	zassert_equal(get_touch_en(), 1);
}

/**
 * Verify asserting backlight enable while the lid is closed keeps touch
 * disabled, and opening the lid subsequently enables touch after the 10 ms
 * sequencing delay rather than immediately upon lid debounce.
 */
ZTEST(moonstone_touch_panel,
      test_lid_open_with_backlight_on_enables_after_delay)
{
	set_bl_en(true);
	k_sleep(K_MSEC(TEST_TOUCH_ENABLE_WAIT_MS));
	zassert_equal(get_touch_en(), 0);

	set_lid_open(true);
	k_sleep(K_MSEC(TEST_LID_DEBOUNCE_MS));
	zassert_true(lid_is_open());
	zassert_equal(get_touch_en(), 0);

	k_sleep(K_MSEC(5));
	zassert_equal(get_touch_en(), 0);

	k_sleep(K_MSEC(TEST_TOUCH_ENABLE_WAIT_MS));
	zassert_equal(get_touch_en(), 1);
}

/**
 * Verify closing the lid clears touch enable synchronously on HOOK_LID_CHANGE
 * before HOOK_PRIO_DEFAULT handlers run, and cancels an in-flight 10 ms enable
 * timer scheduled before debounce ends.
 */
ZTEST(moonstone_touch_panel,
      test_lid_close_disables_immediately_and_cancels_pending)
{
	const struct gpio_dt_spec *bl_en =
		GPIO_DT_FROM_NODELABEL(gpio_soc_edp_bl_en);
	int touch_en;

	/* Synchronously disable an already enabled touch panel on lid close. */
	enable_touch_with_lid_and_bl();

	touch_en_at_default_lid_hook = -1;
	set_lid_open(false);
	k_sleep(K_MSEC(TEST_LID_DEBOUNCE_MS));
	zassert_false(lid_is_open());
	zassert_equal(touch_en_at_default_lid_hook, 0);
	zassert_equal(get_touch_en(), 0);

	/*
	 * Start with lid open and backlight off, begin closing the lid at
	 * t = 0, then assert bl_en 2 ms before lid debounce expires so the
	 * 10 ms touch enable timer (due at t = LID_DEBOUNCE_MS + 8 ms) is
	 * still in flight when HOOK_LID_CHANGE fires at t = LID_DEBOUNCE_MS.
	 */
	set_bl_en(false);
	set_lid_open(true);
	k_sleep(K_MSEC(TEST_LID_DEBOUNCE_MS));
	zassert_true(lid_is_open());
	zassert_equal(get_touch_en(), 0);

	set_lid_open(false);
	k_sleep(K_MSEC(LID_DEBOUNCE_MS - 2));
	zassert_true(lid_is_open());
	set_bl_en(true);
	zassert_equal(get_touch_en(), 0);

	/*
	 * Wait for lid debounce to complete while the original 10 ms timer
	 * would still have ~6 ms remaining if touch_lid_change() had not
	 * stopped it.
	 */
	k_sleep(K_MSEC(4));
	zassert_false(lid_is_open());
	zassert_equal(get_touch_en(), 0);

	/*
	 * Restore lid_is_open() and bl_en high without firing
	 * soc_edp_bl_interrupt() or restarting the timer on HOOK_LID_CHANGE.
	 * If touch_lid_change() failed to stop the original timer, its expiry
	 * will see both high and assert gpio_ec_touch_en.
	 */
	zassert_ok(gpio_pin_interrupt_configure_dt(bl_en, GPIO_INT_DISABLE));
	set_bl_en(false);
	enable_lid_detect(false);
	zassert_true(lid_is_open());
	set_bl_en(true);

	k_sleep(K_MSEC(TEST_TOUCH_ENABLE_WAIT_MS));
	touch_en = get_touch_en();

	/*
	 * Resync gpio_lid_open high before re-enabling lid detection so
	 * teardown drives a clean falling edge to closed even on failure.
	 */
	set_lid_open(true);
	enable_lid_detect(true);
	zassert_equal(touch_en, 0);
}

/**
 * Verify a second rising BL_EN edge while the 10 ms enable timer is already in
 * flight (e.g. a fast low-to-high glitch whose falling edge was missed)
 * restarts the full 10 ms delay window rather than keeping the earlier expiry.
 */
ZTEST(moonstone_touch_panel, test_enable_restart_resets_delay_window)
{
	const struct gpio_dt_spec *bl_en =
		GPIO_DT_FROM_NODELABEL(gpio_soc_edp_bl_en);

	set_lid_open(true);
	k_sleep(K_MSEC(TEST_LID_DEBOUNCE_MS));
	zassert_true(lid_is_open());
	zassert_equal(get_touch_en(), 0);

	/* Arm the initial 10 ms enable timer at t = 0. */
	set_bl_en(true);
	zassert_equal(get_touch_en(), 0);

	/*
	 * At t = 6 ms, simulate a fast low-to-high BL_EN glitch whose falling
	 * edge was missed (so touch_disable() does not run) and only the new
	 * rising edge triggers soc_edp_bl_interrupt().
	 */
	k_sleep(K_MSEC(6));
	zassert_equal(get_touch_en(), 0);
	zassert_ok(gpio_pin_interrupt_configure_dt(bl_en, GPIO_INT_DISABLE));
	set_bl_en(false);
	zassert_ok(gpio_pin_interrupt_configure_dt(bl_en, GPIO_INT_EDGE_BOTH));
	set_bl_en(true);
	zassert_equal(get_touch_en(), 0);

	/*
	 * At t = 12 ms (past the original 10 ms deadline, 6 ms into the
	 * restarted window), touch enable must remain low.
	 */
	k_sleep(K_MSEC(6));
	zassert_equal(get_touch_en(), 0);

	/* After the restarted 10 ms window expires, touch enable asserts. */
	k_sleep(K_MSEC(TEST_TOUCH_ENABLE_WAIT_MS));
	zassert_equal(get_touch_en(), 1);
}

/**
 * Verify a falling edge on backlight enable immediately clears touch enable
 * with zero delay and cancels a short sub-10 ms backlight enable glitch.
 */
ZTEST(moonstone_touch_panel,
      test_backlight_falling_edge_disables_immediately_and_cancels_glitch)
{
	enable_touch_with_lid_and_bl();

	set_bl_en(false);
	zassert_equal(get_touch_en(), 0);

	set_bl_en(true);
	zassert_equal(get_touch_en(), 0);
	k_sleep(K_MSEC(2));
	set_bl_en(false);

	k_sleep(K_MSEC(TEST_TOUCH_ENABLE_WAIT_MS));
	zassert_equal(get_touch_en(), 0);
}

/**
 * Verify touch_enable_expiry() re-checks gpio_soc_edp_bl_en before setting
 * touch enable when backlight dropped without triggering an edge interrupt.
 */
ZTEST(moonstone_touch_panel, test_expiry_aborts_if_bl_low_when_timer_fires)
{
	const struct gpio_dt_spec *bl_en =
		GPIO_DT_FROM_NODELABEL(gpio_soc_edp_bl_en);

	set_lid_open(true);
	k_sleep(K_MSEC(TEST_LID_DEBOUNCE_MS));
	zassert_true(lid_is_open());
	zassert_equal(get_touch_en(), 0);

	set_bl_en(true);
	zassert_equal(get_touch_en(), 0);
	k_sleep(K_MSEC(2));

	zassert_ok(gpio_pin_interrupt_configure_dt(bl_en, GPIO_INT_DISABLE));
	set_bl_en(false);

	k_sleep(K_MSEC(TEST_TOUCH_ENABLE_WAIT_MS));
	zassert_equal(get_touch_en(), 0);
}

/**
 * Verify touch_enable_expiry() re-checks lid_is_open() before setting touch
 * enable if the timer fires after lid_switch_close() clears debounced_lid_open
 * but before touch_lid_change() (HOOK_PRIO_PRE_DEFAULT) cancels the timer.
 */
ZTEST(moonstone_touch_panel, test_expiry_aborts_if_lid_closed_when_timer_fires)
{
	set_lid_open(true);
	k_sleep(K_MSEC(TEST_LID_DEBOUNCE_MS));
	zassert_true(lid_is_open());
	zassert_equal(get_touch_en(), 0);

	/*
	 * Begin closing the lid at t = 0, then assert bl_en 2 ms before lid
	 * debounce expires so the 10 ms touch enable timer is still in flight
	 * when lid_switch_close() clears debounced_lid_open and invokes
	 * HOOK_LID_CHANGE.
	 */
	set_lid_open(false);
	k_sleep(K_MSEC(LID_DEBOUNCE_MS - 2));
	zassert_true(lid_is_open());
	set_bl_en(true);
	zassert_equal(get_touch_en(), 0);

	/*
	 * Hold HOOK_LID_CHANGE at HOOK_PRIO_FIRST so touch_enable_expiry()
	 * fires while lid_is_open() == false and bl_en == 1 before
	 * touch_lid_change() can stop the timer.
	 */
	touch_en_before_touch_lid_hook = -1;
	hold_before_touch_lid_hook = true;

	k_sleep(K_MSEC(TEST_LID_DEBOUNCE_MS + TEST_TOUCH_ENABLE_WAIT_MS));
	zassert_false(hold_before_touch_lid_hook);
	zassert_false(lid_is_open());
	zassert_equal(touch_en_before_touch_lid_hook, 0);
	zassert_equal(get_touch_en(), 0);
}

/**
 * Verify AP_POWER_SHUTDOWN and AP_POWER_HARD_OFF (including combined event
 * masks) disable active touch enable, cancel pending 10 ms delayed enables,
 * and ignore unsubscribed AP power events.
 */
ZTEST(moonstone_touch_panel, test_ap_power_shutdown_and_hard_off)
{
	enable_touch_with_lid_and_bl();

	ap_power_ev_send_callbacks(AP_POWER_PRE_INIT);
	ap_power_ev_send_callbacks(AP_POWER_RESUME);
	ap_power_ev_send_callbacks(AP_POWER_SUSPEND);
	zassert_equal(get_touch_en(), 1);

	ap_power_ev_send_callbacks(AP_POWER_SHUTDOWN);
	zassert_equal(get_touch_en(), 0);

	set_bl_en(false);
	set_bl_en(true);
	k_sleep(K_MSEC(TEST_TOUCH_ENABLE_WAIT_MS));
	zassert_equal(get_touch_en(), 1);

	ap_power_ev_send_callbacks(AP_POWER_HARD_OFF);
	zassert_equal(get_touch_en(), 0);

	set_bl_en(false);
	set_bl_en(true);
	k_sleep(K_MSEC(TEST_TOUCH_ENABLE_WAIT_MS));
	zassert_equal(get_touch_en(), 1);

	ap_power_ev_send_callbacks(AP_POWER_SHUTDOWN | AP_POWER_PRE_INIT);
	zassert_equal(get_touch_en(), 0);

	/* Cancel an in-flight 10 ms delayed enable on AP power-down. */
	set_bl_en(false);
	set_bl_en(true);
	k_sleep(K_MSEC(2));
	zassert_equal(get_touch_en(), 0);

	ap_power_ev_send_callbacks(AP_POWER_SHUTDOWN);
	k_sleep(K_MSEC(TEST_TOUCH_ENABLE_WAIT_MS));
	zassert_equal(get_touch_en(), 0);

	set_bl_en(false);
	set_bl_en(true);
	k_sleep(K_MSEC(2));
	zassert_equal(get_touch_en(), 0);

	ap_power_ev_send_callbacks(AP_POWER_HARD_OFF);
	k_sleep(K_MSEC(TEST_TOUCH_ENABLE_WAIT_MS));
	zassert_equal(get_touch_en(), 0);
}
