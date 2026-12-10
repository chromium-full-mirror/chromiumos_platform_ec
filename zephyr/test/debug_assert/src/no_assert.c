/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "builtin/assert.h"
#include "common.h"
#include "panic.h"
#include "system.h"

#include <errno.h>

#include <zephyr/shell/shell.h>
#include <zephyr/ztest.h>

ZTEST(debug_assert_disabled, test_assert_macros_disabled)
{
	__ASSERT(false, "Test false assert");
	__ASSERT_NO_MSG(false);
	ASSERT(false);
	assert(false);
	zassert_is_null(panic_get_data());
}

ZTEST(debug_assert_disabled, test_crash_cmd_assert_disabled)
{
	const struct shell *ec_shell = get_ec_shell();

	zassert_equal(-EINVAL, shell_execute_cmd(ec_shell, "crash assert"));
	zassert_is_null(panic_get_data());
	zassert_equal(-EINVAL,
		      shell_execute_cmd(ec_shell, "crash assert assert"));
	zassert_is_null(panic_get_data());
}

ZTEST_SUITE(debug_assert_disabled, NULL, NULL, NULL, NULL, NULL);
