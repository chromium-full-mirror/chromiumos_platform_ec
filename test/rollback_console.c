/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "console.h"
#include "flash.h"
#include "rollback.h"
#include "rollback_private.h"
#include "system.h"
#include "test_util.h"
#include "util.h"

static int is_locked;
static int is_restricted;

int system_is_locked(void)
{
	return is_locked;
}

int console_is_restricted(void)
{
	return is_restricted;
}

int system_unsafe_to_overwrite(uint32_t offset, uint32_t size)
{
	return 0;
}

/*
 * Copy cmd into a mutable stack buffer before invoking
 * test_send_console_command(), which modifies its input string in place.
 */
static enum ec_error_list send_console_cmd(const char *cmd)
{
	char buf[CONFIG_CONSOLE_INPUT_LINE_SIZE];

	strzcpy(buf, cmd, sizeof(buf));
	return test_send_console_command(buf);
}

static int setup_rollback_flash(void)
{
	const struct rollback_data init_data = {
		.id = 0,
		.rollback_min_version = 0,
		.secret = { 0 },
		.cookie = CROS_EC_ROLLBACK_COOKIE,
	};

	is_locked = 0;
	is_restricted = 0;

	TEST_EQ(crec_flash_erase(CONFIG_ROLLBACK_OFF, CONFIG_ROLLBACK_SIZE),
		EC_SUCCESS, "%d");
	TEST_EQ(crec_flash_write(CONFIG_ROLLBACK_OFF, sizeof(init_data),
				 (const char *)&init_data),
		EC_SUCCESS, "%d");
	return EC_SUCCESS;
}

test_static int test_rollbackupdate_gating(void)
{
	TEST_EQ(setup_rollback_flash(), EC_SUCCESS, "%d");

	/* Locked without console restriction (non-FPMCU boards). */
	is_locked = 1;
	is_restricted = 0;
	TEST_EQ(send_console_cmd("rollbackupdate 1"), EC_ERROR_ACCESS_DENIED,
		"%d");
	TEST_EQ(send_console_cmd("rollbackupdate -1"), EC_ERROR_ACCESS_DENIED,
		"%d");
	TEST_EQ(send_console_cmd("rollbackupdate"), EC_ERROR_ACCESS_DENIED,
		"%d");
	TEST_EQ(rollback_get_minimum_version(), 0, "%d");

	/* Restricted console flag path (FPMCU boards). */
	is_locked = 0;
	is_restricted = 1;
	TEST_EQ(send_console_cmd("rollbackupdate 1"), EC_ERROR_ACCESS_DENIED,
		"%d");
	TEST_EQ(send_console_cmd("rollbackupdate"), EC_ERROR_ACCESS_DENIED,
		"%d");
	TEST_EQ(rollback_get_minimum_version(), 0, "%d");

	/* Unlocked and unrestricted succeeds and updates version. */
	is_locked = 0;
	is_restricted = 0;
	TEST_EQ(send_console_cmd("rollbackupdate 1"), EC_SUCCESS, "%d");
	TEST_EQ(rollback_get_minimum_version(), 1, "%d");

	return EC_SUCCESS;
}

test_static int test_rollbackaddent_gating(void)
{
	uint8_t secret[CONFIG_ROLLBACK_SECRET_SIZE];

	TEST_EQ(setup_rollback_flash(), EC_SUCCESS, "%d");

	/* Locked without console restriction (non-FPMCU boards). */
	is_locked = 1;
	is_restricted = 0;
	TEST_EQ(send_console_cmd("rollbackaddent testdata"),
		EC_ERROR_ACCESS_DENIED, "%d");
	TEST_EQ(send_console_cmd("rollbackaddent"), EC_ERROR_ACCESS_DENIED,
		"%d");
	TEST_EQ(rollback_get_secret(secret), EC_ERROR_UNKNOWN, "%d");

	/* Restricted console flag path (FPMCU boards). */
	is_locked = 0;
	is_restricted = 1;
	TEST_EQ(send_console_cmd("rollbackaddent testdata"),
		EC_ERROR_ACCESS_DENIED, "%d");
	TEST_EQ(send_console_cmd("rollbackaddent"), EC_ERROR_ACCESS_DENIED,
		"%d");
	TEST_EQ(rollback_get_secret(secret), EC_ERROR_UNKNOWN, "%d");

	/* Unlocked and unrestricted succeeds and writes non-trivial secret. */
	is_locked = 0;
	is_restricted = 0;
	TEST_EQ(send_console_cmd("rollbackaddent testdata"), EC_SUCCESS, "%d");
	TEST_EQ(rollback_get_secret(secret), EC_SUCCESS, "%d");

	return EC_SUCCESS;
}

void run_test(int argc, const char **argv)
{
	test_reset();
	RUN_TEST(test_rollbackupdate_gating);
	RUN_TEST(test_rollbackaddent_gating);
	test_print_result();
}
