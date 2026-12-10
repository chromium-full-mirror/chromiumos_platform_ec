/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "chipset.h"

#include <stddef.h>

#include <zephyr/shell/shell.h>

static int cmd_powerinfo(const struct shell *sh, size_t argc, char **argv)
{
	struct chipset_power_info info;
	int err;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	err = chipset_get_power_info(&info);
	if (err < 0) {
		shell_error(sh, "Failed to get power info: %d", err);
		return err;
	}

	shell_print(sh, "power state %d = %s, in 0x%04x", info.state,
		    info.state_name ? info.state_name : "unknown",
		    info.in_signals);
	return 0;
}

SHELL_CMD_ARG_REGISTER(powerinfo, NULL, "Show current power state",
		       cmd_powerinfo, 1, 0);
