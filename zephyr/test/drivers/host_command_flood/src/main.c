/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "test/drivers/test_state.h"

#include <string.h>

#include <zephyr/irq_offload.h>
#include <zephyr/kernel.h>
#include <zephyr/mgmt/ec_host_cmd/ec_host_cmd.h>
#include <zephyr/ztest.h>

#define CUSTOM_COMMAND_ID 0x8888
#define INITIAL_RESET_SLEEP_MS 10
#define FLOOD_COMMAND_COUNT 255
#define EXACT_PERIOD_COMMAND_COUNT 250
#define RESET_COMMAND_COUNT 130
#define FLOOD_BUSY_WAIT_US 2000
#define SPACED_BUSY_WAIT_US 4000
#define EXPECTED_RECESS_MS 20

static bool is_hc_thread_suspended(k_tid_t thread)
{
	char state_str[32];

	k_thread_state_str(thread, state_str, sizeof(state_str));
	return strstr(state_str, "suspended") != NULL;
}

static void invoke_user_cb_in_isr(const void *param)
{
	const struct ec_host_cmd *hc = ec_host_cmd_get_hc();
	const struct ec_host_cmd_rx_ctx *rx_ctx = param;

	zassert_true(k_is_in_isr());
	zassert_not_null(hc->user_cb);
	hc->user_cb(rx_ctx, hc->user_data);
}

static int run_cmd_burst(int count, int busy_wait_us, bool reset_first)
{
	const struct ec_host_cmd *hc = ec_host_cmd_get_hc();
	struct ec_host_cmd_request_header hdr = {
		.prtcl_ver = 3,
		.cmd_id = CUSTOM_COMMAND_ID,
	};
	struct ec_host_cmd_rx_ctx rx_ctx = {
		.buf = (uint8_t *)&hdr,
		.len = sizeof(hdr),
	};
	int recess_count = 0;

	zassert_not_null(hc->user_cb);
	zassert_not_null(hc->thread);

	if (reset_first) {
		/* Ensure t_now - t_last > 3ms so t_recess resets to t_now. */
		k_msleep(INITIAL_RESET_SLEEP_MS);
		hc->user_cb(&rx_ctx, hc->user_data);
		zassert_false(is_hc_thread_suspended(hc->thread));
	}

	for (int i = 0; i < count; i++) {
		k_busy_wait(busy_wait_us);
		hc->user_cb(&rx_ctx, hc->user_data);
		if (is_hc_thread_suspended(hc->thread)) {
			recess_count++;
			/*
			 * Wait for the one-shot recess timer to expire and
			 * resume hc->thread before the next host command.
			 */
			k_msleep(EXPECTED_RECESS_MS + 5);
			zassert_false(is_hc_thread_suspended(hc->thread));
		}
	}

	return recess_count;
}

ZTEST_SUITE(host_cmd_flood, drivers_predicate_post_main, NULL, NULL, NULL,
	    NULL);

ZTEST(host_cmd_flood, test_host_command_flood)
{
	/*
	 * Simulate back-to-back host commands spaced 2ms apart (<= 3ms
	 * MIN_REST). Total busy-wait (510ms) exceeds the 500ms period and must
	 * trigger one 20ms recess suspending and resuming hc->thread.
	 */
	int recess_count =
		run_cmd_burst(FLOOD_COMMAND_COUNT, FLOOD_BUSY_WAIT_US, true);

	zassert_equal(recess_count, 1,
		      "Expected exactly one %dms rate-limit recess, got %d",
		      EXPECTED_RECESS_MS, recess_count);
}

ZTEST(host_cmd_flood, test_host_command_flood_reset)
{
	/*
	 * Space commands by 4ms (> 3ms MIN_REST) for 520ms total so t_recess
	 * resets on every command and no rate-limit recess is triggered.
	 */
	int recess_count =
		run_cmd_burst(RESET_COMMAND_COUNT, SPACED_BUSY_WAIT_US, true);

	zassert_equal(recess_count, 0,
		      "Expected 0 rate-limit recesses when spaced >3ms, got %d",
		      recess_count);
}

ZTEST(host_cmd_flood, test_host_command_flood_boundary)
{
	/*
	 * Exactly 500ms (250 * 2ms) of sustained commands must NOT trigger a
	 * recess because the check is strictly `t_now - t_recess > 500`.
	 */
	int recess_count = run_cmd_burst(EXACT_PERIOD_COMMAND_COUNT,
					 FLOOD_BUSY_WAIT_US, true);

	zassert_equal(recess_count, 0,
		      "Expected 0 recesses at exact 500ms boundary, got %d",
		      recess_count);

	/* Advancing 2ms past 500ms (502ms > 500ms) must trigger 1 recess. */
	recess_count += run_cmd_burst(1, FLOOD_BUSY_WAIT_US, false);
	zassert_equal(recess_count, 1,
		      "Expected 1 recess immediately past 500ms boundary");
}

ZTEST(host_cmd_flood, test_host_command_flood_isr)
{
	const struct ec_host_cmd *hc = ec_host_cmd_get_hc();
	struct ec_host_cmd_request_header hdr = {
		.prtcl_ver = 3,
		.cmd_id = CUSTOM_COMMAND_ID,
	};
	struct ec_host_cmd_rx_ctx rx_ctx = {
		.buf = (uint8_t *)&hdr,
		.len = sizeof(hdr),
	};

	zassert_not_null(hc->thread);

	/* Ensure we start from a clean rate-limiting state (>3ms rest). */
	k_msleep(INITIAL_RESET_SLEEP_MS);
	irq_offload(invoke_user_cb_in_isr, &rx_ctx);

	/*
	 * Simulate ISR-context host command flood (>500ms). Verify it does not
	 * panic in ISR context, suspends the dedicated host command thread
	 * during the recess, and resumes it once the recess timer expires.
	 */
	for (int i = 0; i < FLOOD_COMMAND_COUNT; i++) {
		k_busy_wait(FLOOD_BUSY_WAIT_US);
		irq_offload(invoke_user_cb_in_isr, &rx_ctx);
	}

	zassert_true(is_hc_thread_suspended(hc->thread),
		     "Expected host command thread to be suspended");

	/* Allow the 20ms recess timer to expire and resume hc->thread. */
	k_msleep(EXPECTED_RECESS_MS + 10);
	zassert_false(is_hc_thread_suspended(hc->thread),
		      "Expected host command thread to be resumed");
}
