/* Copyright 2013 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

/* Chipset common code for Chrome EC */

#include "chipset.h"
#include "common.h"
#include "ec_commands.h"
#include "host_command.h"
#include "system.h"

#include <stddef.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/util.h>

LOG_MODULE_REGISTER(chipset, LOG_LEVEL_INF);

/*****************************************************************************/
/* Console commands */

#ifdef CONFIG_PLATFORM_EC_CONSOLE_CMD_POWER_AP
static int command_apreset(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	/* Force the chipset to reset */
	shell_print(sh, "Issuing AP reset...");
	chipset_reset(CHIPSET_RESET_CONSOLE_CMD);
	return 0;
}
SHELL_CMD_ARG_REGISTER(apreset, NULL, "Issue AP reset", command_apreset, 1, 0);

static int command_apshutdown(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	/*
	 * TODO: Fix the problem that CHIPSET_SHUTDOWN_CONSOLE_CMD is
	 * overwritten by CHIPSET_SHUTDOWN_POWERFAIL (in intel_x86.c).
	 */
	if (IS_ENABLED(CONFIG_PLATFORM_EC_POWER_BUTTON_INIT_IDLE)) {
		chip_save_reset_flags(chip_read_reset_flags() |
				      EC_RESET_FLAG_AP_IDLE);
		system_set_reset_flags(EC_RESET_FLAG_AP_IDLE);
		LOG_INF("Saved AP_IDLE flag");
	}

	shell_print(sh, "Forcing AP shutdown...");
	chipset_force_shutdown(CHIPSET_SHUTDOWN_CONSOLE_CMD);
	return 0;
}
SHELL_CMD_ARG_REGISTER(apshutdown, NULL, "Force AP shutdown",
		       command_apshutdown, 1, 0);

#endif

#ifdef CONFIG_PLATFORM_EC_HOSTCMD_AP_SHUTDOWN
static enum ec_host_cmd_status
host_command_apshutdown(struct ec_host_cmd_handler_args *args)
{
	ARG_UNUSED(args);

	/* AP can issue this host command to shutdown itself. */
	if (IS_ENABLED(CONFIG_PLATFORM_EC_POWER_BUTTON_INIT_IDLE)) {
		chip_save_reset_flags(chip_read_reset_flags() |
				      EC_RESET_FLAG_AP_IDLE);
		system_set_reset_flags(EC_RESET_FLAG_AP_IDLE);
	}

	/* Force the chipset to shutdown */
	chipset_force_shutdown(CHIPSET_SHUTDOWN_HOST_CMD);
	return EC_HOST_CMD_SUCCESS;
}
EC_HOST_CMD_HANDLER_UNBOUND(EC_CMD_AP_SHUTDOWN, host_command_apshutdown,
			    EC_VER_MASK(0));

#endif

#ifdef CONFIG_PLATFORM_EC_HOSTCMD_AP_RESET
static enum ec_host_cmd_status
host_command_apreset(struct ec_host_cmd_handler_args *args)
{
	ARG_UNUSED(args);

	/* Force the chipset to reset */
	chipset_reset(CHIPSET_RESET_HOST_CMD);
	return EC_HOST_CMD_SUCCESS;
}
EC_HOST_CMD_HANDLER_UNBOUND(EC_CMD_AP_RESET, host_command_apreset,
			    EC_VER_MASK(0));
#endif

#if defined(CONFIG_PLATFORM_EC_HOSTCMD_AP_RESET_SCHEDULED) && \
	!defined(CONFIG_PLATFORM_EC_POWERSEQ_QC_EXP)
static void ap_reset_deferred(struct k_work *work)
{
	ARG_UNUSED(work);

	chipset_reset(CHIPSET_RESET_HOST_CMD);
}
static K_WORK_DELAYABLE_DEFINE(ap_reset_work, ap_reset_deferred);

static enum ec_host_cmd_status
host_command_apreset_scheduled(struct ec_host_cmd_handler_args *args)
{
	const struct ec_params_ap_reset_scheduled *p = args->input_buf;

	if (p->delay_ms == 0) {
		k_work_cancel_delayable(&ap_reset_work);
		/* Reset immediately */
		chipset_reset(CHIPSET_RESET_HOST_CMD);
		return EC_HOST_CMD_SUCCESS;
	}

	/* Schedule reset */
	if (k_work_reschedule(&ap_reset_work, K_MSEC(p->delay_ms)) < 0) {
		return EC_HOST_CMD_ERROR;
	}

	return EC_HOST_CMD_SUCCESS;
}
EC_HOST_CMD_HANDLER_REQ_ONLY(EC_CMD_AP_RESET_SCHEDULED,
			     host_command_apreset_scheduled, EC_VER_MASK(0),
			     struct ec_params_ap_reset_scheduled);
#endif

__attribute__((weak)) int chipset_is_offmode_charging_wake(void)
{
	return 0;
}
