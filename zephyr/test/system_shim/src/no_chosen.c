/* Copyright 2022 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "console.h"
#include "fakes.h"
#include "system.h"

#include <zephyr/shell/shell.h>
#include <zephyr/ztest.h>

ZTEST(system, test_fail_get_bbram_no_device)
{
	zassert_equal(EC_ERROR_INVAL, system_get_bbram(0, NULL));
}

ZTEST(system, test_fail_set_scratchpad)
{
	zassert_equal(-EC_ERROR_INVAL, system_set_scratchpad(0));
	zassert_equal(-EIO, shell_execute_cmd(get_ec_shell(), "scratchpad 0"));
}

ZTEST(system, test_fail_get_scratchpad)
{
	const uint32_t sentinel = 0xdeadbeef;
	uint32_t scratch_read = sentinel;

	zassert_equal(-EC_ERROR_INVAL, system_get_scratchpad(&scratch_read));
	zassert_equal(scratch_read, sentinel);
	zassert_equal(-EIO, shell_execute_cmd(get_ec_shell(), "scratchpad"));
}
