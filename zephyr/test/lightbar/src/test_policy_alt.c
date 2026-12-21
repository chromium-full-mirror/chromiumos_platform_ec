/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "charge_state.h"
#include "chipset.h"
#include "drivers/led.h"
#include "drivers/lightbar_policy_alt.h"
#include "extpower.h"
#include "hooks.h"
#include "led_common.h"
#include "led_lightbar.h"
#include "system.h"

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#define TEST_TIMER_MARGIN_MS 50
#define TEST_WORK_SETTLE_MS 10
#define TEST_CHARGE_HALF_PCT 500
#define TEST_DIAG_POLICY LED_ALT_POLICY_DIAG_BASE
#define TEST_DIAG_DURATION_MS 200

static int mock_extpower;
static int mock_chipset_state;
static int mock_display_charge;
static int mock_jumped_to_image;
static struct charge_state_data mock_charge_status;

int __weak extpower_is_present(void)
{
	return mock_extpower;
}

int chipset_in_state(int state_mask)
{
	return (mock_chipset_state & state_mask) != 0;
}

int charge_get_display_charge(void)
{
	return mock_display_charge;
}

struct charge_state_data *charge_get_status(void)
{
	return &mock_charge_status;
}

int system_jumped_to_this_image(void)
{
	return mock_jumped_to_image;
}

void __weak reset_policy_patterns(enum ec_led_id led_id)
{
	ARG_UNUSED(led_id);
}

void led_set_custom_patterns(struct custom_led_patterns_t *p)
{
	ARG_UNUSED(p);
}

static void boot_to_s0_normal(void)
{
	mock_extpower = 1;
	mock_chipset_state = CHIPSET_STATE_ON;
	mock_display_charge = TEST_CHARGE_HALF_PCT;
	mock_charge_status.batt.is_present = BP_YES;
	hook_notify(HOOK_CHIPSET_STARTUP);
	hook_notify(HOOK_CHIPSET_RESUME);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_LOGO_AC);
	k_sleep(K_MSEC(LED_ANIMATION_LOGO_AC_MS + TEST_TIMER_MARGIN_MS));
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_NORMAL);
}

static void policy_alt_before(void *fixture)
{
	ARG_UNUSED(fixture);

	mock_extpower = 1;
	mock_chipset_state = CHIPSET_STATE_ON;
	mock_display_charge = TEST_CHARGE_HALF_PCT;
	mock_jumped_to_image = 0;
	mock_charge_status.batt.is_present = BP_YES;

	lb_set_diag_policy(LED_ALT_POLICY_NORMAL, 0);
	lb_set_takeover(false);
	lb_control_value_process(LB_CONTROL_IDLE_ENABLE);
	lb_control_value_process(LB_CONTROL_BATTERY_SAVER_DISABLE);
	hook_notify(HOOK_CHIPSET_SHUTDOWN);
	lb_set_diag_policy(LED_ALT_POLICY_NORMAL, 0);
}

ZTEST(lightbar_policy_alt, test_aborted_suspend_ignores_resume)
{
	boot_to_s0_normal();

	/*
	 * An aborted s2idle can fire HOOK_CHIPSET_RESUME and
	 * LB_CONTROL_REAL_RESUME without HOOK_CHIPSET_SUSPEND; both must be
	 * ignored while already awake in S0.
	 */
	hook_notify(HOOK_CHIPSET_RESUME);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_NORMAL);
	zassert_false(lb_is_ec_busy());

	lb_control_value_process(LB_CONTROL_REAL_RESUME);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_NORMAL);
	zassert_false(lb_is_ec_busy());

	/* Same redundant signals during takeover remain no-ops. */
	lb_control_value_process(LB_CONTROL_TAKEOVER_ENABLE);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_IDLE_DISABLED);

	hook_notify(HOOK_CHIPSET_RESUME);
	lb_control_value_process(LB_CONTROL_REAL_RESUME);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_IDLE_DISABLED);

	lb_control_value_process(LB_CONTROL_TAKEOVER_RELEASE);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_NORMAL);

	/*
	 * Suspend during takeover clears is_real_resume so releasing takeover
	 * without a subsequent real resume stays in IDLE_DISABLED.
	 */
	lb_control_value_process(LB_CONTROL_TAKEOVER_ENABLE);
	hook_notify(HOOK_CHIPSET_SUSPEND);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_IDLE_DISABLED);
	lb_control_value_process(LB_CONTROL_TAKEOVER_RELEASE);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_IDLE_DISABLED);

	/*
	 * Re-entering takeover, receiving LB_CONTROL_REAL_RESUME, and then
	 * releasing takeover restores NORMAL.
	 */
	lb_control_value_process(LB_CONTROL_TAKEOVER_ENABLE);
	hook_notify(HOOK_CHIPSET_RESUME);
	lb_control_value_process(LB_CONTROL_REAL_RESUME);
	lb_control_value_process(LB_CONTROL_TAKEOVER_RELEASE);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_NORMAL);
}

ZTEST(lightbar_policy_alt, test_real_suspend_dark_and_real_resume)
{
	boot_to_s0_normal();

	/* Real suspend plays SUSPEND and settles to IDLE_DISABLED. */
	hook_notify(HOOK_CHIPSET_SUSPEND);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_SUSPEND);
	k_sleep(K_MSEC(LED_ANIMATION_SUSPEND_MS + TEST_TIMER_MARGIN_MS));
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_IDLE_DISABLED);

	/*
	 * Dark resume followed by immediate suspend cancels RESUME_DEBOUNCE
	 * without playing SUSPEND.
	 */
	hook_notify(HOOK_CHIPSET_RESUME);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_RESUME_DEBOUNCE);
	hook_notify(HOOK_CHIPSET_SUSPEND);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_IDLE_DISABLED);

	/* Dark resume enters RESUME_DEBOUNCE and expires to IDLE_DISABLED. */
	hook_notify(HOOK_CHIPSET_RESUME);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_RESUME_DEBOUNCE);
	k_sleep(K_MSEC(LED_ANIMATION_RESUME_DEBOUNCE_MS +
		       TEST_TIMER_MARGIN_MS));
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_IDLE_DISABLED);

	/* Real wake from dark resume plays LOGO_AC on AC. */
	lb_control_value_process(LB_CONTROL_REAL_RESUME);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_LOGO_AC);
	k_sleep(K_MSEC(LED_ANIMATION_LOGO_AC_MS + TEST_TIMER_MARGIN_MS));
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_NORMAL);

	/* Real wake on battery plays LOGO_BATTERY. */
	hook_notify(HOOK_CHIPSET_SUSPEND);
	k_sleep(K_MSEC(LED_ANIMATION_SUSPEND_MS + TEST_TIMER_MARGIN_MS));
	mock_extpower = 0;
	hook_notify(HOOK_CHIPSET_RESUME);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_RESUME_DEBOUNCE);
	lb_control_value_process(LB_CONTROL_REAL_RESUME);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_LOGO_BATTERY);
	k_sleep(K_MSEC(LED_ANIMATION_LOGO_BATTERY_MS + TEST_TIMER_MARGIN_MS));
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_NORMAL);

	/*
	 * If LB_CONTROL_REAL_RESUME arrives before HOOK_CHIPSET_RESUME with no
	 * battery present, HOOK_CHIPSET_RESUME must not enter RESUME_DEBOUNCE.
	 */
	hook_notify(HOOK_CHIPSET_SUSPEND);
	k_sleep(K_MSEC(LED_ANIMATION_SUSPEND_MS + TEST_TIMER_MARGIN_MS));
	mock_charge_status.batt.is_present = BP_NO;
	lb_control_value_process(LB_CONTROL_REAL_RESUME);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_NORMAL);
	hook_notify(HOOK_CHIPSET_RESUME);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_NORMAL);
}

ZTEST(lightbar_policy_alt, test_suspend_during_ac_or_diag_clears_real_resume)
{
	boot_to_s0_normal();

	/*
	 * Suspend during an active AC animation does not clobber it, but
	 * clears is_real_resume so expiry lands in IDLE_DISABLED and the next
	 * real resume still plays the wake logo.
	 */
	hook_notify(HOOK_AC_CHANGE);
	k_sleep(K_MSEC(TEST_WORK_SETTLE_MS));
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_AC_PLUG_S0);

	hook_notify(HOOK_CHIPSET_SUSPEND);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_AC_PLUG_S0);
	k_sleep(K_MSEC(LED_ANIMATION_PLUG_MS + TEST_TIMER_MARGIN_MS));
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_IDLE_DISABLED);

	/* Dark resume stays suppressed until LB_CONTROL_REAL_RESUME. */
	hook_notify(HOOK_CHIPSET_RESUME);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_RESUME_DEBOUNCE);
	lb_control_value_process(LB_CONTROL_REAL_RESUME);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_LOGO_AC);
	k_sleep(K_MSEC(LED_ANIMATION_LOGO_AC_MS + TEST_TIMER_MARGIN_MS));
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_NORMAL);

	/* Same guarantee when suspend occurs during a diagnostic animation. */
	lb_set_diag_policy(TEST_DIAG_POLICY, TEST_DIAG_DURATION_MS);
	zassert_equal(board_led_alt_policy(), TEST_DIAG_POLICY);

	hook_notify(HOOK_CHIPSET_SUSPEND);
	zassert_equal(board_led_alt_policy(), TEST_DIAG_POLICY);
	k_sleep(K_MSEC(TEST_DIAG_DURATION_MS + TEST_TIMER_MARGIN_MS));
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_IDLE_DISABLED);

	hook_notify(HOOK_CHIPSET_RESUME);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_RESUME_DEBOUNCE);
	lb_control_value_process(LB_CONTROL_REAL_RESUME);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_LOGO_AC);
	k_sleep(K_MSEC(LED_ANIMATION_LOGO_AC_MS + TEST_TIMER_MARGIN_MS));
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_NORMAL);
}

ZTEST(lightbar_policy_alt, test_shutdown_from_s0_clears_real_resume)
{
	boot_to_s0_normal();

	/* Forced shutdown directly from S0 clears is_real_resume. */
	hook_notify(HOOK_CHIPSET_SHUTDOWN);
	hook_notify(HOOK_CHIPSET_RESUME);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_RESUME_DEBOUNCE);
	lb_control_value_process(LB_CONTROL_REAL_RESUME);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_LOGO_AC);
	k_sleep(K_MSEC(LED_ANIMATION_LOGO_AC_MS + TEST_TIMER_MARGIN_MS));
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_NORMAL);

	/* Forced shutdown during takeover exits to IDLE_DISABLED. */
	lb_set_takeover(true);
	zassert_true(lb_is_takeover_active());
	hook_notify(HOOK_CHIPSET_SHUTDOWN);
	zassert_false(lb_is_takeover_active());
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_IDLE_DISABLED);
}

ZTEST(lightbar_policy_alt, test_sysjump_init_in_s0)
{
	/* Cold boot in S0 does not set is_real_resume. */
	mock_jumped_to_image = 0;
	mock_chipset_state = CHIPSET_STATE_ON;
	hook_notify(HOOK_INIT);
	hook_notify(HOOK_CHIPSET_RESUME);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_RESUME_DEBOUNCE);
	lb_set_diag_policy(LED_ALT_POLICY_NORMAL, 0);

	/* Sysjump while AP is off does not set is_real_resume. */
	mock_jumped_to_image = 1;
	mock_chipset_state = CHIPSET_STATE_HARD_OFF;
	hook_notify(HOOK_INIT);
	hook_notify(HOOK_CHIPSET_RESUME);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_RESUME_DEBOUNCE);
	lb_set_diag_policy(LED_ALT_POLICY_NORMAL, 0);

	/* Sysjump while AP is already in S0 sets is_real_resume = true. */
	mock_jumped_to_image = 1;
	mock_chipset_state = CHIPSET_STATE_ON;
	hook_notify(HOOK_INIT);
	hook_notify(HOOK_CHIPSET_RESUME);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_NORMAL);
	lb_control_value_process(LB_CONTROL_REAL_RESUME);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_NORMAL);

	/* Subsequent suspend plays SUSPEND because is_real_resume was set. */
	hook_notify(HOOK_CHIPSET_SUSPEND);
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_SUSPEND);
	k_sleep(K_MSEC(LED_ANIMATION_SUSPEND_MS + TEST_TIMER_MARGIN_MS));
	zassert_equal(board_led_alt_policy(), LED_ALT_POLICY_IDLE_DISABLED);
}

ZTEST_SUITE(lightbar_policy_alt, NULL, NULL, policy_alt_before, NULL, NULL);
