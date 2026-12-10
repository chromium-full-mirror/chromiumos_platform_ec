/* Copyright 2023 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "ap_power/ap_power_interface.h"
#include "chipset.h"
#include "console.h"
#include "test_state.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/shell/shell.h>
#include <zephyr/shell/shell_dummy.h>
#include <zephyr/ztest.h>

ZTEST(console_cmd_pwrseq, test_cmd_apreset)
{
	zassert_ok(shell_execute_cmd(get_ec_shell(), "apreset"),
		   "apreset console command failed");
}

ZTEST(console_cmd_pwrseq, test_cmd_apshutdown)
{
	zassert_ok(shell_execute_cmd(get_ec_shell(), "apshutdown"),
		   "apshutdown console command failed");
}

ZTEST(console_cmd_pwrseq, test_cmd_powerinfo)
{
	struct chipset_power_info info;
	char expected[64];
	const char *outbuffer;
	size_t buffer_size;

	zassert_equal(ap_power_get_info(NULL), -EINVAL);
	zassert_equal(chipset_get_power_info(NULL), -EINVAL);

	zassert_ok(chipset_get_power_info(&info));
	zassert_not_null(info.state_name);
	snprintf(expected, sizeof(expected), "power state %d = %s, in 0x%04x",
		 info.state, info.state_name, info.in_signals);

	shell_backend_dummy_clear_output(get_ec_shell());
	zassert_ok(shell_execute_cmd(get_ec_shell(), "powerinfo"),
		   "powerinfo console command failed");
	outbuffer =
		shell_backend_dummy_get_output(get_ec_shell(), &buffer_size);
	zassert_not_null(strstr(outbuffer, expected), "Expected '%s' in '%s'",
			 expected, outbuffer);
}

ZTEST_SUITE(console_cmd_pwrseq, ap_power_predicate_post_main, NULL, NULL, NULL,
	    NULL);
