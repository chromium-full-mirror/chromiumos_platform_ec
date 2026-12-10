/* Copyright 2023 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "chipset.h"
#include "hooks.h"
#include "system.h"

#include <zephyr/device.h>
#include <zephyr/logging/log.h>
#include <zephyr/shell/shell_dummy.h>
#include <zephyr/ztest_assert.h>
#include <zephyr/ztest_test.h>

LOG_MODULE_REGISTER(test);

static int state_seen_in_suspend_hook;
static int state_seen_in_resume_hook;

static void test_suspend_hook(void)
{
	state_seen_in_suspend_hook =
		chipset_in_state(CHIPSET_STATE_ON | CHIPSET_STATE_ANY_SUSPEND);
}
DECLARE_HOOK(HOOK_CHIPSET_SUSPEND, test_suspend_hook, HOOK_PRIO_DEFAULT);

static void test_resume_hook(void)
{
	state_seen_in_resume_hook =
		chipset_in_state(CHIPSET_STATE_ON | CHIPSET_STATE_ANY_SUSPEND);
}
DECLARE_HOOK(HOOK_CHIPSET_RESUME, test_resume_hook, HOOK_PRIO_DEFAULT);

static void ish_system_before(void *f)
{
	ARG_UNUSED(f);
	hook_notify(HOOK_CHIPSET_RESUME);
	state_seen_in_suspend_hook = -1;
	state_seen_in_resume_hook = -1;
}

ZTEST_SUITE(system, NULL, NULL, ish_system_before, NULL, NULL);

ZTEST(system, test_chipset_in_state)
{
	zassert_equal(CHIPSET_STATE_ON, chipset_in_state(CHIPSET_STATE_ON));
	zassert_equal(0, chipset_in_state(CHIPSET_STATE_SUSPEND));
	zassert_equal(0, chipset_in_state(CHIPSET_STATE_ANY_OFF));
	zassert_equal(CHIPSET_STATE_ON,
		      chipset_in_state(CHIPSET_STATE_ON |
				       CHIPSET_STATE_SUSPEND));

	hook_notify(HOOK_CHIPSET_SUSPEND);
	/* Default-priority hooks must already observe CHIPSET_STATE_SUSPEND. */
	zassert_equal(CHIPSET_STATE_SUSPEND, state_seen_in_suspend_hook);
	zassert_equal(0, chipset_in_state(CHIPSET_STATE_ON));
	zassert_equal(CHIPSET_STATE_SUSPEND,
		      chipset_in_state(CHIPSET_STATE_SUSPEND));
	zassert_equal(CHIPSET_STATE_SUSPEND,
		      chipset_in_state(CHIPSET_STATE_ANY_SUSPEND));
	zassert_equal(0, chipset_in_state(CHIPSET_STATE_ANY_OFF));

	hook_notify(HOOK_CHIPSET_RESUME);
	/* Default-priority hooks must already observe CHIPSET_STATE_ON. */
	zassert_equal(CHIPSET_STATE_ON, state_seen_in_resume_hook);
	zassert_equal(CHIPSET_STATE_ON, chipset_in_state(CHIPSET_STATE_ON));
	zassert_equal(0, chipset_in_state(CHIPSET_STATE_SUSPEND));
}

ZTEST(system, test_bbram_get)
{
	zassert_equal(EC_ERROR_UNIMPLEMENTED,
		      system_get_bbram(SYSTEM_BBRAM_IDX_TRY_SLOT, NULL));
}

ZTEST(system, test_bbram_set)
{
	zassert_equal(EC_ERROR_UNIMPLEMENTED,
		      system_set_bbram(SYSTEM_BBRAM_IDX_TRY_SLOT, 0));
}

ZTEST(system, test_save_read_chip_reset_flags)
{
	chip_save_reset_flags(0);
	zassert_equal(chip_read_reset_flags(), EC_RESET_FLAG_POWER_ON);
}

ZTEST(system, test_set_get_scratchpad)
{
	const struct shell *sh = get_ec_shell();
	uint32_t set_value = 0x1234;
	uint32_t read_value;

	zassert_equal(EC_ERROR_UNIMPLEMENTED, system_set_scratchpad(set_value));
	zassert_equal(EC_ERROR_UNIMPLEMENTED,
		      system_get_scratchpad(&read_value));
	zassert_equal(-EIO, shell_execute_cmd(sh, "scratchpad 0x1234"));
	zassert_equal(-EIO, shell_execute_cmd(sh, "scratchpad"));
}

ZTEST(system, test_ish_system_get_chip_values)
{
	/* Vendor */
	zassert_mem_equal(system_get_chip_vendor(), "Intel", sizeof("Intel"));

	/* Name */
	zassert_mem_equal(system_get_chip_name(), "Intel x86",
			  sizeof("Intel x86"));

	/* Revision */
	zassert_mem_equal(system_get_chip_revision(), "", sizeof(""));
}
