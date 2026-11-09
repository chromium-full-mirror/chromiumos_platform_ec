/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

/**
 * @file
 * @brief Ocelot bianco board-specific AP power sequence tests.
 *
 * These tests exercise code paths in bianco/src/board_power.c that are not
 * covered by the generic ap_pwrseq test suite.
 */

#include "gpio_signal.h"
#include "power_signals.h"
#include "test_state.h"

#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

/* Include this header last as it will override NULL in the state defines
 * with a valid value avoiding incorrect expansion of NULL in the test context.
 */
#include <ap_power/ap_pwrseq_sm.h>

/* Declared in bianco/src/board_power.c and compiled into the test binary when
 * CONFIG_TEST_AP_POWER_BIANCO=y.
 */
extern int board_ap_power_action_g3_entry(void *data);

/* Time for the G3 handler to finish its 30 ms minimum power down delay. */
#define G3_SHUTDOWN_SETTLE_MS 100

static void set_power_signals_on(void)
{
	power_signal_set(PWR_PCH_PWROK, 1);
	power_signal_set(PWR_EC_PCH_SYS_PWROK, 1);
	power_signal_set(PWR_EC_PCH_RSMRST, 0);
	power_signal_set(PWR_EN_PP5000_A, 1);
}

static void check_power_signals_off(void)
{
	zassert_equal(0, power_signal_get(PWR_PCH_PWROK),
		      "PWR_PCH_PWROK should be de-asserted");
	zassert_equal(0, power_signal_get(PWR_EC_PCH_SYS_PWROK),
		      "PWR_EC_PCH_SYS_PWROK should be de-asserted");
	zassert_equal(1, power_signal_get(PWR_EC_PCH_RSMRST),
		      "PWR_EC_PCH_RSMRST should be asserted");
	zassert_equal(0, power_signal_get(PWR_EN_PP5000_A),
		      "PWR_EN_PP5000_A should be disabled");
}

/**
 * @brief Test that entering G3 sequences the power off signals.
 *
 * Entering G3 de-asserts PWR_PCH_PWROK and PWR_EC_PCH_SYS_PWROK, asserts
 * PWR_EC_PCH_RSMRST, disables PWR_EN_PP5000_A, and waits for
 * PWR_RSMRST_PWRGD to go low.
 */
ZTEST(ap_pwrseq_bianco_board, test_g3_entry_powers_off)
{
	set_power_signals_on();

	zassert_equal(0, board_ap_power_action_g3_entry(NULL));

	check_power_signals_off();
}

/**
 * @brief Test that entering G3 gives up waiting when RSMRST_PWRGD stays high.
 *
 * The normal emulator brings RSMRST_PWRGD low shortly after the primary rail
 * is turned off, so the timeout path (and its LOG_WRN) is never reached in
 * ordinary runs. Drive RSMRST_PWRGD high through the GPIO emulator so the
 * 50 ms wait loop has to expire.
 */
ZTEST(ap_pwrseq_bianco_board, test_g3_entry_rsmrst_timeout)
{
	const struct gpio_dt_spec rsmrst =
		GPIO_DT_SPEC_GET(DT_NODELABEL(pwr_rsmrst_pwrgd), gpios);
	int64_t start;
	int64_t elapsed_ms;

	set_power_signals_on();

	/* Hold RSMRST_PWRGD high, as if the regulator never dropped it. */
	gpio_emul_input_set(rsmrst.port, rsmrst.pin, 1);

	start = k_uptime_get();
	zassert_equal(0, board_ap_power_action_g3_entry(NULL));
	elapsed_ms = k_uptime_get() - start;

	/* 50 ms timeout loop followed by the 30 ms minimum power down delay. */
	zassert_true(elapsed_ms >= 80, "Returned after only %lld ms",
		     elapsed_ms);
	check_power_signals_off();

	/* Restore RSMRST_PWRGD to its de-asserted state for later tests. */
	gpio_emul_input_set(rsmrst.port, rsmrst.pin, 0);
}

/**
 * @brief Test the G3 state handling of the power startup event.
 *
 * A startup event must enable PWR_EN_PP5000_A.
 */
ZTEST(ap_pwrseq_bianco_board, test_g3_run_startup_enables_rails)
{
	const struct device *dev = ap_pwrseq_get_instance();

	/* Start in G3 state */
	ap_pwrseq_start(dev, AP_POWER_STATE_G3);

	/* Ensure PP5000_A starts disabled */
	power_signal_set(PWR_EN_PP5000_A, 0);

	/* Post a power startup event */
	ap_pwrseq_post_event(dev, AP_PWRSEQ_EVENT_POWER_STARTUP);

	/* Give time for event processing */
	k_msleep(10);

	zassert_equal(1, power_signal_get(PWR_EN_PP5000_A),
		      "PWR_EN_PP5000_A should be enabled after power startup");
}

/**
 * @brief Test the G3 state handling of the power shutdown event.
 *
 * A shutdown event while in G3 must power everything off again.
 */
ZTEST(ap_pwrseq_bianco_board, test_g3_run_shutdown_powers_off)
{
	const struct device *dev = ap_pwrseq_get_instance();

	/* Start in G3 state */
	ap_pwrseq_start(dev, AP_POWER_STATE_G3);
	k_msleep(G3_SHUTDOWN_SETTLE_MS);

	set_power_signals_on();

	ap_pwrseq_post_event(dev, AP_PWRSEQ_EVENT_POWER_SHUTDOWN);

	/* Give time for the shutdown sequence, including its fixed delays. */
	k_msleep(G3_SHUTDOWN_SETTLE_MS);

	check_power_signals_off();
}

ZTEST_SUITE(ap_pwrseq_bianco_board, ap_power_predicate_post_main, NULL, NULL,
	    NULL, NULL);

/* Tests that run the power sequence up to S0 require a board-level S0 state
 * handler to assert PWR_PCH_PWROK, which the generic ap_pwrseq framework does
 * not provide for this board. Use 0 instead of NULL for entry/exit: the
 * nested macro expansion in AP_POWER_APP_STATE_DEFINE pre-expands NULL to
 * ((void*)0) in the test include context, which breaks ## token pasting.
 * 0 is a valid null pointer constant for the handler type and avoids this.
 */
static int board_ap_power_action_s0_run(void *data)
{
	power_signal_set(PWR_PCH_PWROK, 1);
	return 0;
}

AP_POWER_APP_STATE_DEFINE(S0, NULL, board_ap_power_action_s0_run, NULL);
