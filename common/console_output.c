/* Copyright 2012 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

/* Console output module for Chrome EC */

#include "console.h"
#include "host_command.h"
#include "printf.h"
#include "uart.h"
#include "usb_console.h"
#include "util.h"

#include <stdarg.h>

#include <zephyr/devicetree.h>
#include <zephyr/init.h>
#include <zephyr/shell/shell.h>

/* Default to all channels active */
#ifndef CC_DEFAULT
#define CC_DEFAULT CC_ALL
#endif
static uint32_t channel_mask = CC_DEFAULT;
static uint32_t channel_mask_default = CC_DEFAULT;
static uint32_t channel_mask_saved = CC_DEFAULT;

/*
 * List of channel names;
 *
 * We could try to get clever with #ifdefs or board-specific lists of channel
 * names, so that for example boards without port80 support don't waste binary
 * size on the channel name string for "port80".  Pruning the channel list
 * might also become more important if we have >32 channels - for example, if
 * we decide to replace enum console_channel with enum module_id.
 */
static const char *const channel_names[] = {
#define CONSOLE_CHANNEL(enumeration, string) string,
#include "console_channel.inc"
#undef CONSOLE_CHANNEL
};
BUILD_ASSERT(ARRAY_SIZE(channel_names) == CC_CHANNEL_COUNT);
/* ensure that we are not silently masking additional channels */
BUILD_ASSERT(CC_CHANNEL_COUNT <= 8 * sizeof(uint32_t));

static int console_channel_name_to_index(const char *name)
{
	int i;

	for (i = 0; i < CC_CHANNEL_COUNT; i++) {
		if (!strncasecmp(name, channel_names[i], strlen(name)))
			return i;
	}

	/* Not found */
	return -1;
}

void console_channel_enable(const char *name)
{
	int index = console_channel_name_to_index(name);

	if (index >= 0 && index != CC_COMMAND)
		channel_mask |= CC_MASK(index);
}
void console_channel_disable(const char *name)
{
	int index = console_channel_name_to_index(name);

	if (index >= 0 && index != CC_COMMAND)
		channel_mask &= ~CC_MASK(index);
}

bool console_channel_is_disabled(int channel)
{
	if (!(CC_MASK(channel) & channel_mask))
		return true;
	return false;
}

BUILD_ASSERT(DT_NUM_INST_STATUS_OKAY(ec_console) <= 1,
	     "at most one ec-console compatible node may be present");

#define EC_CONSOLE_NODE DT_COMPAT_GET_ANY_STATUS_OKAY(ec_console)

#if DT_NODE_EXISTS(EC_CONSOLE_NODE)
static int init_ec_console(void)
{
	static const char *const disabled_channels[] =
		DT_PROP(EC_CONSOLE_NODE, disabled);

	for (size_t i = 0; i < ARRAY_SIZE(disabled_channels); i++) {
		console_channel_disable(disabled_channels[i]);
	}
	channel_mask_default = channel_mask;

	return 0;
}
SYS_INIT(init_ec_console, PRE_KERNEL_1,
	 CONFIG_PLATFORM_EC_CONSOLE_INIT_PRIORITY);
#endif /* DT_NODE_EXISTS(EC_CONSOLE_NODE) */

void cflush(void)
{
	uart_flush_output();
}

/*****************************************************************************/
/* Console commands */

/* Set active channels */
static int command_ch(const struct shell *sh, size_t argc, char **argv)
{
	int i;
	char *e;

	/* If one arg, save / restore / reset, or set the mask */
	if (argc == 2) {
		if (strcasecmp(argv[1], "save") == 0) {
			channel_mask_saved = channel_mask;
			return 0;
		} else if (strcasecmp(argv[1], "restore") == 0) {
			channel_mask = channel_mask_saved;
			return 0;
		} else if (strcasecmp(argv[1], "reset") == 0) {
			channel_mask = channel_mask_default;
			return 0;
		} else {
			/* Set the mask */
			int index = console_channel_name_to_index(argv[1]);

			if (index >= 0) {
				if (console_channel_is_disabled(index)) {
					console_channel_enable(argv[1]);
					shell_print(sh, "chan %s enabled",
						    argv[1]);
				} else {
					console_channel_disable(argv[1]);
					shell_print(sh, "chan %s disabled",
						    argv[1]);
				}
			} else {
				int m = strtoi(argv[1], &e, 0);
				if (*e) {
					return -EINVAL;
				}
				/* No disabling the command output channel */
				channel_mask = m | CC_MASK(CC_COMMAND);
			}

			return 0;
		}
	}

	/* Print the list of channels */
	shell_print(sh, " # Mask     E Channel");
	for (i = 0; i < CC_CHANNEL_COUNT; i++) {
		shell_print(sh, "%2d %08x %c %s", i, CC_MASK(i),
			    (channel_mask & CC_MASK(i)) ? '*' : ' ',
			    channel_names[i]);
		cflush();
	}
	return 0;
}
SHELL_CMD_ARG_REGISTER(
	chan, NULL,
	SHELL_HELP("Save, restore, reset, get or set console channel mask",
		   "[ save | restore | reset | <mask> | <name> ]"),
	command_ch, 1, 1);

#ifdef CONFIG_HOSTCMD_CONSOLE_PRINT
static enum ec_host_cmd_status
host_command_console_print(struct ec_host_cmd_handler_args *args)
{
	char *msg = (char *)(uintptr_t)args->input_buf;

	if (args->input_buf_size <= 0)
		return EC_HOST_CMD_INVALID_PARAM;
	/* Ensure message is null terminated */
	msg[args->input_buf_size - 1] = '\0';
	/* No response */
	args->output_buf_size = 0;
	/* Print message to console */
	ccprints("Host: %s", msg);
	return EC_HOST_CMD_SUCCESS;
}
EC_HOST_CMD_HANDLER_UNBOUND(EC_CMD_CONSOLE_PRINT, host_command_console_print,
			    EC_VER_MASK(0));
#endif
