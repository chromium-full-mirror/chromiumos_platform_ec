/* Copyright 2022 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "builtin/assert.h"
#include "console.h"
#include "ec_commands.h"
#include "host_command.h"
#include "panic.h"
#include "test/drivers/test_mocks.h"
#include "test/drivers/test_state.h"

#include <setjmp.h>

#include <zephyr/drivers/gpio.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/minmax.h>
#include <zephyr/ztest.h>

FAKE_VOID_FUNC(command_crash_nested_enable, const enum ec_crash_type *, size_t);
FAKE_VOID_FUNC(command_crash_nested_disable);

static enum ec_crash_type captured_nested_types[EC_CRASH_MAX_NESTED];
static size_t captured_nested_count;

static void capture_nested_enable(const enum ec_crash_type *types, size_t count)
{
	captured_nested_count = min(count, ARRAY_SIZE(captured_nested_types));
	memcpy(captured_nested_types, types,
	       captured_nested_count * sizeof(captured_nested_types[0]));
}

/*
 * Simulate a non-returning EC reset using setjmp/longjmp. EXPECT_NO_RETURN()
 * saves the calling context before running the shell command, and the custom
 * system_reset() fake clears the shell command-context flag, unlocks
 * interrupts, and unwinds back to EXPECT_NO_RETURN() via longjmp().
 */
static jmp_buf reset_jmp;

static void system_reset_longjmp(int flags)
{
	ARG_UNUSED(flags);
	get_ec_shell()->ctx->ctx.flags.cmd_ctx = 0;
	irq_unlock(0);
	longjmp(reset_jmp, 1);
}

#define EXPECT_NO_RETURN(stmt)                                     \
	do {                                                       \
		if (setjmp(reset_jmp) == 0) {                      \
			stmt;                                      \
			zassert_unreachable("Expected no return"); \
		}                                                  \
	} while (0)

ZTEST_USER(console_cmd_crash, test_no_args)
{
	int rv = shell_execute_cmd(get_ec_shell(), "crash");

	zassert_equal(-EINVAL, rv, "Expected %d, but got %d", -EINVAL, rv);
	zassert_equal(0, command_crash_nested_enable_fake.call_count);
	zassert_equal(0, command_crash_nested_disable_fake.call_count);
}

ZTEST_USER(console_cmd_crash, test_bad_arg)
{
	int rv;

	rv = shell_execute_cmd(get_ec_shell(), "crash foo");

	zassert_equal(-EINVAL, rv, NULL);
	zassert_equal(0, command_crash_nested_enable_fake.call_count);
	zassert_equal(1, command_crash_nested_disable_fake.call_count);
}

ZTEST_USER(console_cmd_crash, test_assert)
{
	EXPECT_NO_RETURN(shell_execute_cmd(get_ec_shell(), "crash assert"));

	zassert_equal(1, system_reset_fake.call_count);
	zassert_equal(0, command_crash_nested_enable_fake.call_count);
	zassert_equal(0, command_crash_nested_disable_fake.call_count);
}

ZTEST_USER(console_cmd_crash, test_assert_assert)
{
	EXPECT_NO_RETURN(
		shell_execute_cmd(get_ec_shell(), "crash assert assert"));

	zassert_equal(1, system_reset_fake.call_count);
	zassert_equal(1, command_crash_nested_enable_fake.call_count);
	zassert_equal(1, captured_nested_count);
	zassert_equal(EC_CRASH_ASSERT, captured_nested_types[0]);
	zassert_equal(0, command_crash_nested_disable_fake.call_count);
}

#ifdef CONFIG_PLATFORM_EC_HOSTCMD_CRASH
static void set_wp(bool asserted)
{
	const struct gpio_dt_spec *wp = GPIO_DT_FROM_NODELABEL(gpio_wp_l);

	zassert_ok(gpio_pin_set_dt(wp, asserted));
}

ZTEST(console_cmd_crash, test_host_cmd_crash_wp_asserted)
{
	struct ec_params_crash valid_params = {
		.type = EC_CRASH_ASSERT,
	};
	struct ec_params_crash invalid_params = {
		.type = EC_CRASH_COUNT,
	};
	struct host_cmd_handler_args valid_args =
		BUILD_HOST_COMMAND_PARAMS(EC_CMD_CRASH, 0, valid_params);
	struct host_cmd_handler_args invalid_args =
		BUILD_HOST_COMMAND_PARAMS(EC_CMD_CRASH, 0, invalid_params);

	set_wp(true);

	zassert_equal(EC_RES_ACCESS_DENIED, host_command_process(&valid_args));
	zassert_equal(EC_RES_ACCESS_DENIED,
		      host_command_process(&invalid_args));
	zassert_equal(0, system_reset_fake.call_count);
}

ZTEST(console_cmd_crash, test_host_cmd_crash_truncated)
{
	struct host_cmd_handler_args args =
		BUILD_HOST_COMMAND_SIMPLE(EC_CMD_CRASH, 0);

	zassert_equal(EC_RES_REQUEST_TRUNCATED, host_command_process(&args));
	zassert_equal(0, system_reset_fake.call_count);
}

ZTEST(console_cmd_crash, test_host_cmd_crash_invalid_type)
{
	struct ec_params_crash params = {
		.type = EC_CRASH_COUNT,
	};
	struct host_cmd_handler_args args =
		BUILD_HOST_COMMAND_PARAMS(EC_CMD_CRASH, 0, params);

	zassert_equal(EC_RES_INVALID_PARAM, host_command_process(&args));
	zassert_equal(0, system_reset_fake.call_count);
}

ZTEST(console_cmd_crash, test_host_cmd_crash_invalid_nested_type)
{
	uint8_t params[] = { EC_CRASH_ASSERT, EC_CRASH_COUNT };
	struct host_cmd_handler_args args =
		BUILD_HOST_COMMAND_PARAMS(EC_CMD_CRASH, 0, params);

	zassert_equal(EC_RES_INVALID_PARAM, host_command_process(&args));
	zassert_equal(0, system_reset_fake.call_count);
}

ZTEST(console_cmd_crash, test_host_cmd_crash_too_many_nested)
{
	uint8_t params[1 + EC_CRASH_MAX_NESTED + 1];
	struct host_cmd_handler_args args =
		BUILD_HOST_COMMAND_PARAMS(EC_CMD_CRASH, 0, params);

	memset(params, EC_CRASH_ASSERT, sizeof(params));
	zassert_equal(EC_RES_INVALID_PARAM, host_command_process(&args));
	zassert_equal(0, system_reset_fake.call_count);
}

ZTEST(console_cmd_crash, test_host_cmd_crash_assert)
{
	struct ec_params_crash params = {
		.type = EC_CRASH_ASSERT,
	};
	struct host_cmd_handler_args args =
		BUILD_HOST_COMMAND_PARAMS(EC_CMD_CRASH, 0, params);

	zassert_equal(EC_RES_SUCCESS, host_command_process(&args));
	zassert_equal(0, system_reset_fake.call_count);

	EXPECT_NO_RETURN(test_run_deferred_crash());
	zassert_equal(1, system_reset_fake.call_count);
	zassert_equal(0, command_crash_nested_enable_fake.call_count);
	zassert_equal(0, command_crash_nested_disable_fake.call_count);
}

ZTEST(console_cmd_crash, test_host_cmd_crash_nested)
{
	uint8_t params[] = { EC_CRASH_ASSERT, EC_CRASH_DIVZERO };
	struct host_cmd_handler_args args =
		BUILD_HOST_COMMAND_PARAMS(EC_CMD_CRASH, 0, params);

	zassert_equal(EC_RES_SUCCESS, host_command_process(&args));
	zassert_equal(0, system_reset_fake.call_count);

	EXPECT_NO_RETURN(test_run_deferred_crash());
	zassert_equal(1, system_reset_fake.call_count);
	zassert_equal(1, command_crash_nested_enable_fake.call_count);
	zassert_equal(1, captured_nested_count);
	zassert_equal(EC_CRASH_DIVZERO, captured_nested_types[0]);
	zassert_equal(0, command_crash_nested_disable_fake.call_count);
}

ZTEST(console_cmd_crash, test_host_cmd_crash_max_nested)
{
	uint8_t params[1 + EC_CRASH_MAX_NESTED];
	struct host_cmd_handler_args args =
		BUILD_HOST_COMMAND_PARAMS(EC_CMD_CRASH, 0, params);

	params[0] = EC_CRASH_ASSERT;
	for (size_t i = 0; i < EC_CRASH_MAX_NESTED; i++) {
		params[1 + i] = EC_CRASH_DIVZERO +
				(i % (EC_CRASH_COUNT - EC_CRASH_DIVZERO));
	}

	zassert_equal(EC_RES_SUCCESS, host_command_process(&args));
	zassert_equal(0, system_reset_fake.call_count);

	EXPECT_NO_RETURN(test_run_deferred_crash());
	zassert_equal(1, system_reset_fake.call_count);
	zassert_equal(1, command_crash_nested_enable_fake.call_count);
	zassert_equal(EC_CRASH_MAX_NESTED, captured_nested_count);
	for (size_t i = 0; i < EC_CRASH_MAX_NESTED; i++) {
		zassert_equal(params[1 + i], captured_nested_types[i]);
	}
	zassert_equal(0, command_crash_nested_disable_fake.call_count);
}

ZTEST(console_cmd_crash, test_host_cmd_crash_duplicate)
{
	uint8_t first_params[] = { EC_CRASH_ASSERT, EC_CRASH_DIVZERO };
	uint8_t second_params[] = { EC_CRASH_ASSERT, EC_CRASH_NULL };
	struct host_cmd_handler_args first_args =
		BUILD_HOST_COMMAND_PARAMS(EC_CMD_CRASH, 0, first_params);
	struct host_cmd_handler_args second_args =
		BUILD_HOST_COMMAND_PARAMS(EC_CMD_CRASH, 0, second_params);

	zassert_equal(EC_RES_SUCCESS, host_command_process(&first_args));
	zassert_equal(EC_RES_BUSY, host_command_process(&second_args));
	zassert_equal(0, system_reset_fake.call_count);

	/*
	 * Verify the first crash remains intact and executes with its original
	 * nested payload rather than being overwritten by the rejected call.
	 */
	EXPECT_NO_RETURN(test_run_deferred_crash());
	zassert_equal(1, system_reset_fake.call_count);
	zassert_equal(1, command_crash_nested_enable_fake.call_count);
	zassert_equal(1, captured_nested_count);
	zassert_equal(EC_CRASH_DIVZERO, captured_nested_types[0]);
	zassert_equal(0, command_crash_nested_disable_fake.call_count);
}
#endif /* CONFIG_PLATFORM_EC_HOSTCMD_CRASH */

static void reset(void *data)
{
	ARG_UNUSED(data);

#ifdef CONFIG_PLATFORM_EC_HOSTCMD_CRASH
	set_wp(false);
#endif
	RESET_FAKE(command_crash_nested_enable);
	RESET_FAKE(command_crash_nested_disable);
	captured_nested_count = 0;
	memset(captured_nested_types, 0, sizeof(captured_nested_types));
	command_crash_nested_enable_fake.custom_fake = capture_nested_enable;
	system_reset_fake.custom_fake = system_reset_longjmp;
}

static void after(void *data)
{
	ARG_UNUSED(data);

#ifdef CONFIG_PLATFORM_EC_HOSTCMD_CRASH
	test_cancel_deferred_crash();
	set_wp(true);
#endif
}

ZTEST_SUITE(console_cmd_crash, drivers_predicate_post_main, NULL, reset, after,
	    NULL);
