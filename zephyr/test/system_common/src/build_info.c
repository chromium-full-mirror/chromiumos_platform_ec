/* Copyright 2022 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "console.h"
#include "host_command.h"
#include "system.h"

#include <string.h>

#include <zephyr/device.h>
#include <zephyr/fff.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/shell/shell_dummy.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest_assert.h>
#include <zephyr/ztest_test.h>

ZTEST_SUITE(host_cmd_get_build_info, NULL, NULL, NULL, NULL, NULL);

FAKE_VALUE_FUNC(const char *, system_get_build_info);

ZTEST(host_cmd_get_build_info, test_get_build_info)
{
	int ret;
	char resp[1024];
	struct host_cmd_handler_args args =
		BUILD_HOST_COMMAND_RESPONSE(EC_CMD_GET_BUILD_INFO, 0, resp);

	RESET_FAKE(system_get_build_info);
	system_get_build_info_fake.return_val = "i-am-a-version";

	ret = host_command_process(&args);

	zassert_equal(ret, EC_SUCCESS, "Unexpected return value: %d", ret);
	zassert_equal(args.response_size,
		      strlen(system_get_build_info_fake.return_val) + 1);
	zassert_equal(strcmp(resp, "i-am-a-version"), 0,
		      "Unexpected response: %s", resp);
	zassert_equal(system_get_build_info_fake.call_count, 1,
		      "Unexpected call count: %d",
		      system_get_build_info_fake.call_count);
}

ZTEST(host_cmd_get_build_info, test_get_build_info_truncated)
{
	int ret;
	char resp[8];
	struct host_cmd_handler_args args =
		BUILD_HOST_COMMAND_RESPONSE(EC_CMD_GET_BUILD_INFO, 0, resp);

	RESET_FAKE(system_get_build_info);
	system_get_build_info_fake.return_val = "i-am-a-long-version";

	ret = host_command_process(&args);

	zassert_equal(ret, EC_SUCCESS, "Unexpected return value: %d", ret);
	zassert_equal(args.response_size, sizeof(resp));
	zassert_equal(strcmp(resp, "i-am-a-"), 0, "Unexpected response: %s",
		      resp);
	zassert_equal(system_get_build_info_fake.call_count, 1,
		      "Unexpected call count: %d",
		      system_get_build_info_fake.call_count);
}

static void *console_cmd_version_setup(void)
{
	/* Wait for the shell thread to initialize the shell backend. */
	zassert_true(
		WAIT_FOR(shell_ready(get_ec_shell()), 1000000, k_msleep(1)));

	return NULL;
}

static void console_cmd_version_before(void *fixture)
{
	ARG_UNUSED(fixture);
	RESET_FAKE(system_get_build_info);
}

ZTEST_SUITE(console_cmd_version_build_info, NULL, console_cmd_version_setup,
	    console_cmd_version_before, NULL, NULL);

static void expect_version_build_line(const char *build_info)
{
	static const char prefix[] = "Build:\t";
	const struct shell *sh = get_ec_shell();
	const char *out;
	const char *build_line;
	size_t out_size;
	size_t len = strlen(build_info);

	system_get_build_info_fake.return_val = build_info;
	shell_backend_dummy_clear_output(sh);

	zassert_ok(shell_execute_cmd(sh, "version"));

	out = shell_backend_dummy_get_output(sh, &out_size);
	zassert_not_null(out);
	zassert_true(out_size > 0);
	zassert_true(out_size < CONFIG_SHELL_BACKEND_DUMMY_BUF_SIZE - 1,
		     "Shell output saturated buffer: %zu", out_size);

	build_line = strstr(out, prefix);
	zassert_not_null(build_line, "Missing '%s' in (%zu bytes):\n%s", prefix,
			 out_size, out);

	build_line += strlen(prefix);
	zassert_equal(strncmp(build_line, build_info, len), 0,
		      "Build info mismatch in:\n%s", build_line);
	zassert_equal(strncmp(build_line + len, "\r\n", 2), 0,
		      "Expected CRLF after build info in:\n%s", build_line);
	zassert_is_null(strstr(build_line, "\n\t\t"),
			"Unexpected wrapped Build line in:\n%s", build_line);
	zassert_equal(system_get_build_info_fake.call_count, 1,
		      "Unexpected call count: %d",
		      system_get_build_info_fake.call_count);
}

ZTEST(console_cmd_version_build_info, test_version_build_info)
{
	expect_version_build_line(
		"test-board-1.0.0 2026-12-01 12:00:00 user@buildhost");
}

ZTEST(console_cmd_version_build_info, test_version_build_info_long_unwrapped)
{
	static const char long_build_info[] =
		"cr50_v1.1.4979-0061603+ private-cr51:v0.0.66-bd9a0fe "
		"tpm2:v0.0.259-2b123456 component-a:v1.2.3-abcdef01 "
		"component-b:v2.3.4-12345678 component-c:v3.4.5-deadbeef "
		"2026-12-01 12:00:00 builder@buildhost end-marker-123";

	BUILD_ASSERT(sizeof(long_build_info) - 1 >
		     CONFIG_SHELL_PRINTF_BUFF_SIZE);

	expect_version_build_line(long_build_info);
}

ZTEST(console_cmd_version_build_info, test_version_build_info_empty)
{
	expect_version_build_line("");
}
