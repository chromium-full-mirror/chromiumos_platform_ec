/* Copyright 2022 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "console.h"
#include "ec_commands.h"
#include "flash.h"
#include "host_command.h"
#include "test/drivers/test_state.h"
#include "uart.h"

#include <zephyr/kernel.h>
#include <zephyr/shell/shell_dummy.h>
#include <zephyr/ztest.h>

ZTEST(host_cmd_host_commands, test_get_command_versions__v1)
{
	struct ec_response_get_cmd_versions response;
	struct ec_params_get_cmd_versions_v1 params = {
		.cmd = EC_CMD_GET_CMD_VERSIONS
	};
	int rv;

	rv = ec_cmd_get_cmd_versions_v1(NULL, &params, &response);

	zassert_ok(rv, "Got %d", rv);
	zassert_equal(EC_VER_MASK(0) | EC_VER_MASK(1), response.version_mask);
}

ZTEST(host_cmd_host_commands, test_get_command_versions__invalid_cmd)
{
	struct ec_response_get_cmd_versions response;
	struct ec_params_get_cmd_versions_v1 params = {
		/* Host command doesn't exist */
		.cmd = UINT16_MAX,
	};
	int rv;

	rv = ec_cmd_get_cmd_versions_v1(NULL, &params, &response);

	zassert_equal(EC_RES_INVALID_PARAM, rv, "Got %d", rv);
}

ZTEST(host_cmd_host_commands, test_get_comms_status)
{
	struct ec_response_get_comms_status response;
	int rv;

	rv = ec_cmd_get_comms_status(NULL, &response);

	zassert_ok(rv, "Got %d", rv);

	/* Unit test host commands are processed synchronously, so always expect
	 * the EC to be not busy processing another.
	 */
	zassert_false(response.flags);
}

#ifndef CONFIG_EC_HOST_CMD
ZTEST(host_cmd_host_commands, test_resend_response)
{
	struct host_cmd_handler_args args =
		(struct host_cmd_handler_args)BUILD_HOST_COMMAND_SIMPLE(
			EC_CMD_RESEND_RESPONSE, 0);
	int rv;

	rv = host_command_process(&args);
	zassert_ok(rv);

	/* The way we trigger host commands in tests doesn't cause results to
	 * get saved (it happens outside of host_command_process), so we cannot
	 * verify the resent response itself.
	 *
	 * TODO: test at least one host command through the ESPI interface.
	 */
}

#else
ZTEST(host_cmd_host_commands, test_resend_response)
{
	struct host_cmd_handler_args args =
		(struct host_cmd_handler_args)BUILD_HOST_COMMAND_SIMPLE(
			EC_CMD_RESEND_RESPONSE, 0);
	int rv;

	/* Send invalid erase parameters not to corrupt flash */
	struct ec_params_flash_erase erase_params = {
		.offset = 0x10000,
		.size = 0,
	};

	struct host_cmd_handler_args erase_args =
		BUILD_HOST_COMMAND_PARAMS(EC_CMD_FLASH_ERASE, 0, erase_params);

	rv = host_command_process(&erase_args);

	zassert_equal(EC_RES_IN_PROGRESS, rv);

	/* Give time for handler that returns IN_PROGRESS to execute. It runs
	 * in sysworkq
	 */
	k_sleep(K_MSEC(100));
	/* Expect error because of incorrect parameters - size = 0 */
	rv = host_command_process(&args);
	zassert_equal(EC_RES_ERROR, rv);

	rv = host_command_process(&args);
	zassert_equal(EC_RES_UNAVAILABLE, rv);
}

#define TEST_FLASH_ERASE_OFFSET 0x10000

static K_SEM_DEFINE(sysworkq_block_started, 0, 1);
static K_SEM_DEFINE(sysworkq_block_release, 0, 1);

static void block_sysworkq_handler(struct k_work *work)
{
	k_sem_give(&sysworkq_block_started);
	k_sem_take(&sysworkq_block_release, K_SECONDS(5));
}

static K_WORK_DEFINE(sysworkq_block_work, block_sysworkq_handler);

static void block_sysworkq(void)
{
	k_sem_reset(&sysworkq_block_started);
	k_sem_reset(&sysworkq_block_release);
	zassert_true(k_work_submit(&sysworkq_block_work) >= 0);
	zassert_ok(k_sem_take(&sysworkq_block_started, K_SECONDS(1)));
}

static void wait_for_in_progress_end(void)
{
	zassert_true(WAIT_FOR(ec_host_cmd_send_in_progress_ended(),
			      USEC_PER_SEC, k_msleep(10)));
}

static void release_sysworkq_and_wait_in_progress(void)
{
	struct k_work_sync sync;

	k_sem_give(&sysworkq_block_release);
	k_work_flush(&sysworkq_block_work, &sync);
	wait_for_in_progress_end();
}

static enum ec_host_cmd_status noop_in_progress_cb(void *user_data)
{
	return EC_HOST_CMD_SUCCESS;
}

ZTEST(host_cmd_host_commands, test_flash_erase_busy_while_in_progress)
{
	const uint32_t sector_a = TEST_FLASH_ERASE_OFFSET;
	const uint32_t sector_b =
		TEST_FLASH_ERASE_OFFSET + CONFIG_FLASH_ERASE_SIZE;
	const char sentinel[CONFIG_FLASH_WRITE_SIZE] = { 0x5a };
	struct host_cmd_handler_args resend_args =
		(struct host_cmd_handler_args)BUILD_HOST_COMMAND_SIMPLE(
			EC_CMD_RESEND_RESPONSE, 0);
	struct ec_params_flash_erase first_params = {
		.offset = sector_a,
		.size = CONFIG_FLASH_ERASE_SIZE,
	};
	/*
	 * Use a distinct sector and size = 0 so overwriting either offset or
	 * size of the pending erase is detected.
	 */
	struct ec_params_flash_erase overlapping_params = {
		.offset = sector_b,
		.size = 0,
	};
	struct ec_params_flash_erase second_params = {
		.offset = sector_b,
		.size = CONFIG_FLASH_ERASE_SIZE,
	};
	struct ec_response_get_comms_status status_resp;
	int rv_first;
	int rv_status;
	int rv_second;

	zassert_ok(crec_flash_erase(sector_a, 2 * CONFIG_FLASH_ERASE_SIZE));
	zassert_ok(crec_flash_write(sector_a, sizeof(sentinel), sentinel));
	zassert_ok(crec_flash_write(sector_b, sizeof(sentinel), sentinel));

	/* Hold sysworkq so the first erase stays pending across the second. */
	block_sysworkq();

	rv_first = ec_cmd_flash_erase(NULL, &first_params);
	rv_status = ec_cmd_get_comms_status(NULL, &status_resp);
	rv_second = ec_cmd_flash_erase(NULL, &overlapping_params);

	release_sysworkq_and_wait_in_progress();

	zassert_equal(EC_RES_IN_PROGRESS, rv_first);
	zassert_ok(rv_status);
	zassert_equal(EC_COMMS_STATUS_PROCESSING, status_resp.flags);
	zassert_equal(EC_RES_BUSY, rv_second);

	/* The first request's parameters must not have been overwritten. */
	zassert_equal(EC_RES_SUCCESS, host_command_process(&resend_args));
	zassert_true(crec_flash_is_erased(sector_a, CONFIG_FLASH_ERASE_SIZE));
	zassert_false(crec_flash_is_erased(sector_b, CONFIG_FLASH_ERASE_SIZE));

	/* Once finished, a subsequent valid erase is accepted and succeeds. */
	zassert_equal(EC_RES_IN_PROGRESS,
		      ec_cmd_flash_erase(NULL, &second_params));
	wait_for_in_progress_end();
	zassert_equal(EC_RES_SUCCESS, host_command_process(&resend_args));
	zassert_true(crec_flash_is_erased(sector_b, CONFIG_FLASH_ERASE_SIZE));
}

ZTEST(host_cmd_host_commands, test_flash_erase_busy_while_other_cmd_in_progress)
{
	struct host_cmd_handler_args resend_args =
		(struct host_cmd_handler_args)BUILD_HOST_COMMAND_SIMPLE(
			EC_CMD_RESEND_RESPONSE, 0);
	struct ec_params_flash_erase erase_params = {
		.offset = TEST_FLASH_ERASE_OFFSET,
		.size = 0,
	};
	enum ec_host_cmd_status start_status;
	int rv_erase;

	block_sysworkq();

	start_status = ec_host_cmd_send_in_progress_continue(
		noop_in_progress_cb, NULL);
	rv_erase = ec_cmd_flash_erase(NULL, &erase_params);

	release_sysworkq_and_wait_in_progress();

	zassert_equal(EC_HOST_CMD_SUCCESS, start_status);
	zassert_equal(EC_RES_BUSY, rv_erase);
	zassert_equal(EC_RES_SUCCESS, host_command_process(&resend_args));
}
#endif

ZTEST(host_cmd_host_commands, test_get_proto_version)
{
	struct ec_response_proto_version response;
	int rv;

	struct host_cmd_handler_args args =
		BUILD_HOST_COMMAND_RESPONSE(EC_CMD_PROTO_VERSION, 0, response);

	rv = host_command_process(&args);

	zassert_ok(rv, "Got %d", rv);
	zassert_equal(args.response_size, sizeof(response));
	zassert_equal(EC_PROTO_VERSION, response.version);
}

ZTEST(host_cmd_host_commands, test_hello)
{
	struct ec_response_hello response;
	struct ec_params_hello params;
	int rv;
	uint32_t params_to_test[] = { 0x0, 0xaaaaaaaa, 0xffffffff };
	struct host_cmd_handler_args args =
		BUILD_HOST_COMMAND(EC_CMD_HELLO, 0, response, params);

	for (int i = 0; i < ARRAY_SIZE(params_to_test); i++) {
		params.in_data = params_to_test[i];

		rv = host_command_process(&args);

		zassert_ok(rv, "Got %d, in_data: %x", rv, params_to_test[i]);
		zassert_equal(args.response_size, sizeof(response));
		zassert_equal(params_to_test[i] + 0x01020304, response.out_data,
			      "in_data: %x", params_to_test[i]);
	}
}

ZTEST(host_cmd_host_commands, test_ap_fw_state)
{
	const struct shell *shell_zephyr = get_ec_shell();
	struct ec_response_get_cmd_versions ver_resp;
	struct ec_params_get_cmd_versions_v1 ver_params = {
		.cmd = EC_CMD_AP_FW_STATE,
	};
	struct ec_params_ap_fw_state params = { 0 };
	struct ec_params_ap_fw_state_v1 params_v1 = { 0 };
	struct host_cmd_handler_args args =
		BUILD_HOST_COMMAND_PARAMS(EC_CMD_AP_FW_STATE, 0, params);
	struct host_cmd_handler_args args_v1 =
		BUILD_HOST_COMMAND_PARAMS(EC_CMD_AP_FW_STATE, 1, params_v1);
	struct host_cmd_handler_args truncated_v0 = {
		.command = EC_CMD_AP_FW_STATE,
		.version = 0,
		.params = &params,
		.params_size = sizeof(params) - 1,
	};
	struct host_cmd_handler_args truncated_v1_hdr = {
		.command = EC_CMD_AP_FW_STATE,
		.version = 1,
		.params = &params_v1,
		.params_size =
			offsetof(struct ec_params_ap_fw_state_v1, words) - 1,
	};
	struct host_cmd_handler_args truncated_v1_words = {
		.command = EC_CMD_AP_FW_STATE,
		.version = 1,
		.params = &params_v1,
		.params_size =
			offsetof(struct ec_params_ap_fw_state_v1, words) +
			2 * sizeof(uint32_t) - 1,
	};
	struct host_cmd_handler_args exact_v1_words = {
		.command = EC_CMD_AP_FW_STATE,
		.version = 1,
		.params = &params_v1,
		.params_size =
			offsetof(struct ec_params_ap_fw_state_v1, words) +
			2 * sizeof(uint32_t),
	};
	const char *outbuffer;
	size_t buffer_size;
	int rv;

	/* Verify v0 and v1 are both advertised */
	rv = ec_cmd_get_cmd_versions_v1(NULL, &ver_params, &ver_resp);
	zassert_ok(rv, "Got %d", rv);
	zassert_equal(EC_VER_MASK(0) | EC_VER_MASK(1), ver_resp.version_mask);

	/* Flush the console buffer before we start. */
	zassert_ok(shell_execute_cmd(shell_zephyr, "apfwscreens clear"));
	shell_backend_dummy_clear_output(shell_zephyr);

	/* Test 0: Verify console command shows no state initially */
	zassert_ok(shell_execute_cmd(shell_zephyr, "apfwscreens"));
	outbuffer = shell_backend_dummy_get_output(shell_zephyr, &buffer_size);
	zassert_true(strstr(outbuffer, "No AP fw state") != NULL,
		     "Initial state not empty: %s", outbuffer);

	/* Test 1: Save first v0 state */
	params.state = 0x12345678;
	rv = host_command_process(&args);
	zassert_ok(rv, "Got %d", rv);

	outbuffer = shell_backend_dummy_get_output(shell_zephyr, &buffer_size);
	zassert_true(strstr(outbuffer, "AP_FW 12345678") != NULL,
		     "Invalid console output %s", outbuffer);

	/* Test 2: Verify console command shows it */
	shell_backend_dummy_clear_output(shell_zephyr);
	zassert_ok(shell_execute_cmd(shell_zephyr, "apfwscreens"));
	outbuffer = shell_backend_dummy_get_output(shell_zephyr, &buffer_size);
	zassert_true(strstr(outbuffer, "AP_FW 12345678") != NULL,
		     "Console command output missing state: %s", outbuffer);

	/* Test 3: Rejected requests emit no output and preserve prior state */
	shell_backend_dummy_clear_output(shell_zephyr);
	zassert_equal(EC_RES_REQUEST_TRUNCATED,
		      host_command_process(&truncated_v0));
	zassert_equal(EC_RES_REQUEST_TRUNCATED,
		      host_command_process(&truncated_v1_hdr));

	params_v1.len = 0;
	zassert_equal(EC_RES_INVALID_PARAM, host_command_process(&args_v1));

	params_v1.len = EC_AP_FW_STATE_MAX_WORDS + 1;
	zassert_equal(EC_RES_INVALID_PARAM, host_command_process(&args_v1));

	params_v1.len = 2;
	zassert_equal(EC_RES_REQUEST_TRUNCATED,
		      host_command_process(&truncated_v1_words));

	outbuffer = shell_backend_dummy_get_output(shell_zephyr, &buffer_size);
	zassert_true(strstr(outbuffer, "AP_FW") == NULL,
		     "Rejected requests printed output: %s", outbuffer);
	zassert_ok(shell_execute_cmd(shell_zephyr, "apfwscreens"));
	outbuffer = shell_backend_dummy_get_output(shell_zephyr, &buffer_size);
	zassert_true(strstr(outbuffer, "AP_FW 12345678") != NULL,
		     "Rejected requests overwrote prior state: %s", outbuffer);

	/* Test 4: Save v1 state with 2 words via ec_cmd_ap_fw_state_v1() */
	shell_backend_dummy_clear_output(shell_zephyr);
	params_v1.len = 2;
	params_v1.words[0] = 0x200;
	params_v1.words[1] = 0x10;
	params_v1.words[2] = 0xdeadbeef; /* beyond len, must not be printed */
	rv = ec_cmd_ap_fw_state_v1(NULL, &params_v1);
	zassert_ok(rv, "Got %d", rv);

	outbuffer = shell_backend_dummy_get_output(shell_zephyr, &buffer_size);
	zassert_true(strstr(outbuffer, "AP_FW 200 10\r\n") != NULL ||
			     strstr(outbuffer, "AP_FW 200 10\n") != NULL,
		     "Invalid v1 console output %s", outbuffer);
	zassert_true(strstr(outbuffer, "deadbeef") == NULL,
		     "Printed word beyond len: %s", outbuffer);

	/* Verify console command shows v1 state */
	shell_backend_dummy_clear_output(shell_zephyr);
	zassert_ok(shell_execute_cmd(shell_zephyr, "apfwscreens"));
	outbuffer = shell_backend_dummy_get_output(shell_zephyr, &buffer_size);
	zassert_true(strstr(outbuffer, "AP_FW 200 10") != NULL,
		     "Console command output missing v1 state: %s", outbuffer);
	zassert_true(strstr(outbuffer, "deadbeef") == NULL,
		     "apfwscreens printed word beyond len: %s", outbuffer);

	/* Test 5: Compact variable-length v1 payload (exact size 4 + 4*len) */
	shell_backend_dummy_clear_output(shell_zephyr);
	params_v1.len = 2;
	params_v1.words[0] = 0x300;
	params_v1.words[1] = 0;
	rv = host_command_process(&exact_v1_words);
	zassert_ok(rv, "Got %d", rv);

	outbuffer = shell_backend_dummy_get_output(shell_zephyr, &buffer_size);
	zassert_true(strstr(outbuffer, "AP_FW 300 0\r\n") != NULL ||
			     strstr(outbuffer, "AP_FW 300 0\n") != NULL,
		     "Invalid compact v1 console output %s", outbuffer);

	/* Test 6: Max-width 8-word v1 payload exercises full buffer boundary */
	shell_backend_dummy_clear_output(shell_zephyr);
	params_v1.len = EC_AP_FW_STATE_MAX_WORDS;
	params_v1.words[0] = 0x10000000;
	params_v1.words[1] = 0x20000001;
	params_v1.words[2] = 0x30000002;
	params_v1.words[3] = 0x40000003;
	params_v1.words[4] = 0x50000004;
	params_v1.words[5] = 0x60000005;
	params_v1.words[6] = 0xabcdef01;
	params_v1.words[7] = 0xffffffff;
	rv = host_command_process(&args_v1);
	zassert_ok(rv, "Got %d", rv);

	outbuffer = shell_backend_dummy_get_output(shell_zephyr, &buffer_size);
	zassert_true(strstr(outbuffer,
			    "AP_FW 10000000 20000001 30000002 40000003 "
			    "50000004 60000005 abcdef01 ffffffff") != NULL,
		     "Invalid v1 max-width console output %s", outbuffer);

	shell_backend_dummy_clear_output(shell_zephyr);
	zassert_ok(shell_execute_cmd(shell_zephyr, "apfwscreens"));
	outbuffer = shell_backend_dummy_get_output(shell_zephyr, &buffer_size);
	zassert_true(strstr(outbuffer,
			    "AP_FW 10000000 20000001 30000002 40000003 "
			    "50000004 60000005 abcdef01 ffffffff") != NULL,
		     "Console output missing max-width state: %s", outbuffer);

	/* Test 7: Clear after v1 resets state */
	zassert_ok(shell_execute_cmd(shell_zephyr, "apfwscreens clear"));
	shell_backend_dummy_clear_output(shell_zephyr);
	zassert_ok(shell_execute_cmd(shell_zephyr, "apfwscreens"));
	outbuffer = shell_backend_dummy_get_output(shell_zephyr, &buffer_size);
	zassert_true(strstr(outbuffer, "No AP fw state") != NULL,
		     "Buffer not empty after v1 clear: %s", outbuffer);

	/* Test 8: Save v0 state after v1 (should clear extra words) */
	params_v1.len = 2;
	params_v1.words[0] = 0x200;
	params_v1.words[1] = 0x10;
	rv = host_command_process(&args_v1);
	zassert_ok(rv, "Got %d", rv);
	shell_backend_dummy_clear_output(shell_zephyr);
	params.state = 0x87654321;
	rv = host_command_process(&args);
	zassert_ok(rv, "Got %d", rv);

	/* Verify console command shows new v0 state without extra words */
	shell_backend_dummy_clear_output(shell_zephyr);
	zassert_ok(shell_execute_cmd(shell_zephyr, "apfwscreens"));
	outbuffer = shell_backend_dummy_get_output(shell_zephyr, &buffer_size);
	zassert_true(strstr(outbuffer, "AP_FW 87654321") != NULL,
		     "Console command output missing new state: %s", outbuffer);
	zassert_true(strstr(outbuffer, "AP_FW 87654321 ") == NULL,
		     "Unexpected extra words after v0 state: %s", outbuffer);

	/* Test 9: v0 state 0 is stored and reported until cleared */
	shell_backend_dummy_clear_output(shell_zephyr);
	params.state = 0;
	rv = host_command_process(&args);
	zassert_ok(rv, "Got %d", rv);
	shell_backend_dummy_clear_output(shell_zephyr);
	zassert_ok(shell_execute_cmd(shell_zephyr, "apfwscreens"));
	outbuffer = shell_backend_dummy_get_output(shell_zephyr, &buffer_size);
	zassert_true(strstr(outbuffer, "AP_FW 0") != NULL,
		     "Console command output missing v0 zero state: %s",
		     outbuffer);

	/* Test 10: Clear buffer (silent) */
	zassert_ok(shell_execute_cmd(shell_zephyr, "apfwscreens clear"));
	shell_backend_dummy_clear_output(shell_zephyr);
	/* Verify it's empty now */
	zassert_ok(shell_execute_cmd(shell_zephyr, "apfwscreens"));
	outbuffer = shell_backend_dummy_get_output(shell_zephyr, &buffer_size);
	zassert_true(strstr(outbuffer, "No AP fw state") != NULL,
		     "Buffer not empty after clear! Output: %s", outbuffer);
}

#define TEST_STACK_SIZE 1024
K_THREAD_STACK_DEFINE(extra_test_stack, TEST_STACK_SIZE);
struct k_thread extra_test_thread;
K_SEM_DEFINE(test_sem, 0, 1);

static void extra_test_thread_entry(void *p1, void *p2, void *p3)
{
	while (1) {
		k_sem_take(&test_sem, K_MSEC(100));
	}
}

ZTEST(host_cmd_host_commands, test_thread_info)
{
	k_tid_t tid;
	struct ec_response_thread_info_list list;
	struct host_cmd_handler_args list_args =
		BUILD_HOST_COMMAND_RESPONSE(EC_CMD_THREAD_INFO_LIST, 0, list);
	bool found_idle = false;
	bool found_current = false;
	bool found_test_thread = false;

	/* Create an extra thread */
	tid = k_thread_create(&extra_test_thread, extra_test_stack,
			      TEST_STACK_SIZE, extra_test_thread_entry, NULL,
			      NULL, NULL, 1, K_INHERIT_PERMS, K_NO_WAIT);
	k_thread_name_set(tid, "extra_thread");

	/* Wait for thread to start and sleep */
	k_sleep(K_MSEC(10));

	/* Call list command */
	zassert_equal(EC_RES_SUCCESS, host_command_process(&list_args));
	zassert_true(list.thread_count > 0);

	/* Verify threads */
	for (uint32_t i = 0; i < list.thread_count; i++) {
		struct ec_params_thread_info_detail p;
		struct ec_response_thread_info_detail r;
		struct host_cmd_handler_args detail_args =
			BUILD_HOST_COMMAND(EC_CMD_THREAD_INFO_DETAIL, 0, r, p);

		p.thread_id = list.thread_ids[i];
		zassert_equal(EC_RES_SUCCESS,
			      host_command_process(&detail_args));
		zassert_true(r.timestamp_us > 0, "Timestamp is 0");

		if (r.is_idle) {
			found_idle = true;
		}
		if (r.is_current) {
			found_current = true;
		}

		/* Check that flags are valid and value is != 0 for unchecked
		 * fields */
		if (r.valid_flags & EC_THREAD_INFO_DETAIL_RUNTIME_USAGE_VALID) {
			zassert_true(r.execution_time_us != 0,
				     "Execution time is 0");
		}
		if (r.valid_flags &
		    EC_THREAD_INFO_DETAIL_USAGE_ANALYSIS_VALID) {
			zassert_true(r.window_peak_us != 0, "Window peak is 0");
			zassert_true(r.window_avg_us != 0, "Window avg is 0");
		}
		if (r.valid_flags & EC_THREAD_INFO_DETAIL_PC_VALID) {
			zassert_true(r.pc != 0, "PC is 0");
		}
		if (r.valid_flags & EC_THREAD_INFO_DETAIL_LR_VALID) {
			zassert_true(r.lr != 0, "LR is 0");
		}
		if (r.valid_flags & EC_THREAD_INFO_DETAIL_SP_VALID) {
			zassert_true(r.sp != 0, "SP is 0");
		}

		/* New checks for all threads */
		zassert_true(r.entry_point > 0, "Entry point is 0");
		/* pending_on might be 0 if not blocked, so do not assert it
		 * here */
		/* Check thread_state is not dead */
		zassert_true(!(r.thread_state & 8), "Thread is dead");

		if (p.thread_id == (uint32_t)(uintptr_t)tid) {
			found_test_thread = true;
			/* Verify details of our test thread */
			zassert_true(r.valid_flags &
				     EC_THREAD_INFO_DETAIL_NAME_VALID);
			zassert_str_equal(r.name, "extra_thread");
			zassert_equal(r.prio, 1);
			zassert_equal(r.stack_size, TEST_STACK_SIZE);
			zassert_true(r.valid_flags &
				     EC_THREAD_INFO_DETAIL_STACK_VALID);
			zassert_true(r.stack_max <= r.stack_size);
			zassert_true(r.stack_cur <= r.stack_size);

			zassert_true(r.user_options & K_INHERIT_PERMS,
				     "K_INHERIT_PERMS option not set");
			zassert_true(r.timeout_us > 0, "Timeout is 0");
			zassert_true(r.timeout_us != 0xffffffff,
				     "Timeout is forever");
			zassert_equal(r.pending_on,
				      (uint32_t)(uintptr_t)&test_sem,
				      "Pending on wrong object");

			/* Additional checks for test thread */
			zassert_true(r.thread_state & 2,
				     "Thread is not pending");
		}
	}
	zassert_true(found_idle, "No idle thread found");
	zassert_true(found_current, "No current thread found");
	zassert_true(found_test_thread, "Extra test thread not found in list");

	/* Clean up thread */
	k_thread_abort(tid);
}

ZTEST_SUITE(host_cmd_host_commands, drivers_predicate_post_main, NULL, NULL,
	    NULL, NULL);
