/* Copyright 2025 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "console.h"
#include "panic.h"
#include "panic_log.h"
#include "preserved_ring_buf.h"
#include "util.h"

#include <zephyr/irq.h>
#include <zephyr/shell/shell.h>

/* Panic log defaults to frozen */
test_export_static bool panic_log_frozen = true;
test_export_static bool panic_log_initialized = false;

/* Update if the schema of the panic log changes */
#define PANIC_LOG_VERSION 1

/* Declare preserved ring buffer */
DECLARE_PRESERVED_RING_BUF(uint8_t, panic_log, CONFIG_PANIC_LOG_SIZE,
			   PANIC_LOG_VERSION);

/* Basic access functions */
test_export_static uint32_t panic_log_len(void)
{
	return preserved_ring_buf_len(panic_log);
}

test_export_static uint32_t panic_log_capacity(void)
{
	return preserved_ring_buf_capacity(panic_log);
}

test_export_static uint32_t panic_log_version(void)
{
	return preserved_ring_buf_version(panic_log);
}

test_export_static bool panic_log_is_valid(void)
{
	return preserved_ring_buf_verify(panic_log);
}

test_export_static char panic_log_read(uint32_t offset)
{
	return preserved_ring_buf_read(panic_log, offset);
}

/* Returns the panic log freeze state before applying the requested freeze state
 */
test_export_static bool panic_log_freeze(bool freeze)
{
	bool orig_frozen = panic_log_frozen;
	panic_log_frozen = freeze;
	return orig_frozen;
}

/* Resets the panic log and defaults to frozen */
test_export_static void panic_log_reset(void)
{
	panic_log_frozen = true;
	preserved_ring_buf_reset(panic_log);
}

test_export_static void panic_log_init(void)
{
	bool freeze;
	/* Initialize may only run once */
	if (panic_log_initialized)
		return;
	panic_log_initialized = true;

	if (!panic_log_is_valid()) {
		if (IS_ENABLED(CONFIG_PANIC_LOG_DEBUG))
			ccprintf(
				"Panic log is invalid, resetting and unfreezing panic log\n");
		panic_log_reset();
		freeze = false;
	} else if (panic_data_is_new()) {
		if (IS_ENABLED(CONFIG_PANIC_LOG_DEBUG))
			ccprintf(
				"New panic detected, keeping panic log frozen\n");
		freeze = true;
	} else {
		if (IS_ENABLED(CONFIG_PANIC_LOG_DEBUG))
			ccprintf("No new panic, unfreezing panic log\n");
		freeze = false;
	}
	panic_log_freeze(freeze);
}
DECLARE_HOOK(HOOK_INIT_EARLY, panic_log_init, HOOK_PRIO_DEFAULT - 1);

/* Write a character to the panic log. Character will be dropped if panic log is
 * frozen. */
void panic_log_write_char(const char c)
{
	unsigned int key = irq_lock();

	if (!panic_log_frozen)
		preserved_ring_buf_write(panic_log, c);

	irq_unlock(key);
}

/* Write a string to the panic log. String will be dropped if panic log is
 * frozen. */
void panic_log_write_str(const char *str, const size_t size)
{
	unsigned int key = irq_lock();

	if (!panic_log_frozen) {
		for (size_t i = 0; i < size; i++)
			preserved_ring_buf_write(panic_log, str[i]);
	}

	irq_unlock(key);
}

/* Returns the current state of panic log, before applying any requested changes
 */
static enum ec_host_cmd_status
host_command_get_panic_log_info(struct ec_host_cmd_handler_args *args)
{
	struct ec_response_panic_log_info *r = args->output_buf;
	const struct ec_params_panic_log_info *p = args->input_buf;

	if (p->freeze && p->unfreeze)
		return EC_HOST_CMD_INVALID_PARAM;

	/* Freeze before while reading */
	bool orig_frozen = panic_log_freeze(true);
	r->frozen = orig_frozen;
	r->version = panic_log_version();
	r->capacity = panic_log_capacity();
	r->valid = panic_log_is_valid();
	r->length = panic_log_len();
	args->output_buf_size = sizeof(*r);

	if (p->reset)
		panic_log_reset();

	if (p->freeze)
		panic_log_freeze(true);
	else if (p->unfreeze)
		panic_log_freeze(false);
	else
		/* Restore original frozen state if no change requested */
		panic_log_freeze(orig_frozen);

	return EC_HOST_CMD_SUCCESS;
}
EC_HOST_CMD_HANDLER(EC_CMD_PANIC_LOG_INFO, host_command_get_panic_log_info,
		    EC_VER_MASK(0), struct ec_params_panic_log_info,
		    struct ec_response_panic_log_info);

static enum ec_host_cmd_status
host_command_read_panic_log(struct ec_host_cmd_handler_args *args)
{
	const struct ec_params_panic_log_read *p = args->input_buf;
	char *response = args->output_buf;
	uint32_t offset = p->offset;
	uint32_t length = panic_log_len();

	if (offset >= length)
		return EC_HOST_CMD_INVALID_PARAM;

	while (offset < length &&
	       args->output_buf_size < args->output_buf_max) {
		response[args->output_buf_size++] = panic_log_read(offset++);
	}

	return EC_HOST_CMD_SUCCESS;
}
EC_HOST_CMD_HANDLER_REQ_ONLY(EC_CMD_PANIC_LOG_READ, host_command_read_panic_log,
			     EC_VER_MASK(0), struct ec_params_panic_log_read);

#if defined(CONFIG_PANIC_LOG_DEBUG)

test_export_static void panic_log_corrupt(void)
{
	panic_log->properties->checksum = -1;
}

static int command_panic_log(const struct shell *sh, size_t argc,
			     const char **argv)
{
	if ((argc == 1) || (argc == 2 && !strcasecmp(argv[1], "info"))) {
		bool orig_frozen = panic_log_freeze(true);
		shell_print(sh, "Valid: %d", panic_log_is_valid());
		shell_print(sh, "Frozen: %d", orig_frozen);
		shell_print(sh, "Length: %d", panic_log_len());
		shell_print(sh, "Capacity: %d", panic_log_capacity());
		shell_print(sh, "Version: %d", panic_log_version());
		panic_log_freeze(orig_frozen);
	} else if (argc == 2 && !strcasecmp(argv[1], "dump")) {
		bool orig_frozen = panic_log_freeze(true);
		char dump_buffer[16];
		panic_printf("=== Panic Log Start ===\n");
		for (int i = 0; i < panic_log_len();) {
			int j = 0;
			for (; j < ARRAY_SIZE(dump_buffer) - 1 &&
			       i < panic_log_len();
			     j++, i++)
				dump_buffer[j] = panic_log_read(i);
			dump_buffer[j] = '\0';
			/*
			 * Using panic_printf to dump for two reasons:
			 * 1) Avoid dumping panic log back into panic log, since
			 * panic_printf does not go to panic log. 2) Avoid being
			 * re-tokenized if CONFIG_PIGWEED_LOG_TOKENIZED_LIB is
			 * enabled
			 */
			panic_printf("%s", dump_buffer);
		}
		panic_log_freeze(orig_frozen);
		panic_printf("\n=== Panic Log End ===\n");
	} else if (argc == 2 && !strcasecmp(argv[1], "reset")) {
		bool orig_frozen = panic_log_freeze(true);
		panic_log_reset();
		panic_log_freeze(orig_frozen);
		shell_print(sh, "Panic log reset, currently %s",
			    orig_frozen ? "frozen" : "unfrozen");
	} else if (argc == 2 && !strcasecmp(argv[1], "freeze")) {
		bool orig_frozen = panic_log_freeze(true);
		if (orig_frozen) {
			shell_print(sh, "Panic log already frozen");
		} else {
			shell_print(sh, "Panic log frozen");
		}
	} else if (argc == 2 && !strcasecmp(argv[1], "unfreeze")) {
		bool orig_frozen = panic_log_freeze(false);
		if (!orig_frozen) {
			shell_print(sh, "Panic log already unfrozen");
		} else {
			shell_print(sh, "Panic log unfrozen");
		}
	} else if (argc == 2 && !strcasecmp(argv[1], "corrupt")) {
		panic_log_corrupt();
		shell_print(sh, "Panic log corrupted");
	} else {
		return -EINVAL;
	}
	return 0;
}
SHELL_CMD_ARG_REGISTER(
	paniclog, NULL,
	"Panic log\n"
	"Usage: paniclog [info | dump | reset | freeze | unfreeze | corrupt]",
	command_panic_log, 1, 1);

#endif /* CONFIG_PANIC_LOG_DEBUG */
