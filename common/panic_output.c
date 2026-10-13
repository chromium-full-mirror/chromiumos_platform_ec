/* Copyright 2013 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "builtin/assert.h"
#include "common.h"
#include "console.h"
#include "cpu.h"
#include "hooks.h"
#include "host_command.h"
#include "panic.h"
#include "printf.h"
#include "software_panic.h"
#include "sysjump.h"
#include "system.h"
#include "task.h"
#include "test_util.h"
#include "timer.h"
#include "uart.h"
#include "usb_console.h"
#include "util.h"
#ifdef CONFIG_PLATFORM_EC_HOSTCMD_CRASH
#include "write_protect.h"
#endif

#include <zephyr/logging/log_ctrl.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/minmax.h>

#include <stdalign.h>

/*
 * For host tests, use a static area for panic and jump data.
 */
#if defined(CONFIG_BOARD_NATIVE_POSIX) || defined(CONFIG_BOARD_NATIVE_SIM)
#undef PANIC_DATA_PTR
#define PANIC_DATA_PTR                                        \
	((struct panic_data *)(mock_end_of_ram_data +         \
			       sizeof(mock_end_of_ram_data) - \
			       sizeof(struct panic_data)))
#endif
/* Panic data goes at the end of RAM. */
static struct panic_data *const pdata_ptr = PANIC_DATA_PTR;

/* Common SW Panic reasons strings */
const char *const panic_sw_reasons[] = {
	"PANIC_SW_DIV_ZERO",	  "PANIC_SW_STACK_OVERFLOW",
	"PANIC_SW_PD_CRASH",	  "PANIC_SW_ASSERT",
	"PANIC_SW_WATCHDOG",	  "PANIC_SW_RNG",
	"PANIC_SW_PMIC_FAULT",	  "PANIC_SW_EXIT",
	"PANIC_SW_WATCHDOG_WARN", "PANIC_SW_WATCHDOG_HARD"
};

/**
 * Check an interrupt vector as being a valid software panic
 * @param reason	Reason for panic
 * @return 0 if not a valid software panic reason, otherwise non-zero.
 */
int panic_sw_reason_is_valid(uint32_t reason)
{
	return (reason >= PANIC_SW_BASE &&
		(reason - PANIC_SW_BASE) < ARRAY_SIZE(panic_sw_reasons));
}

/**
 * Add a character directly to the UART buffer.
 *
 * @param context	Context; ignored.
 * @param c		Character to write.
 * @return 0 if the character was transmitted, 1 if it was dropped.
 */
#ifndef CONFIG_DEBUG_PRINTF
static int panic_txchar(void *context, int c)
{
	if (c == '\n')
		panic_txchar(context, '\r');

	/* Wait for space in transmit FIFO */
	while (!uart_tx_ready())
		;

	/* Write the character directly to the transmit FIFO */
	uart_write_char(c);

	return 0;
}

void panic_puts(const char *outstr)
{
#if defined(CONFIG_USB_CONSOLE) || defined(CONFIG_USB_CONSOLE_STREAM)
	/*
	 * Send the message to the USB console
	 * on platforms which support it.
	 */
	usb_puts(outstr);
#endif

	/* Don't write to uart before it's initialized */
	if (!uart_init_done())
		return;

	/* Flush the output buffer */
	uart_flush_output();

	/* Put all characters in the output buffer */
	while (*outstr) {
		/* Send the message to the UART console */
		panic_txchar(NULL, *outstr);
		++outstr;
	}

	/* Flush the transmit FIFO */
	uart_tx_flush();
}

void panic_printf(const char *format, ...)
{
	va_list args;

	/* Don't write to uart before it's initialized */
	if (!uart_init_done())
		return;

	/* Flush the output buffer */
	uart_flush_output();

	va_start(args, format);
	/* Send the message to the UART console */
	vfnprintf(panic_txchar, NULL, format, args);
#if defined(CONFIG_USB_CONSOLE) || defined(CONFIG_USB_CONSOLE_STREAM)
	/* Send the message to the USB console on platforms which support it. */
	usb_vprintf(format, args);
#endif

	va_end(args);

	/* Flush the transmit FIFO */
	uart_tx_flush();
}
#endif

BUILD_ASSERT(!IS_ENABLED(CONFIG_RESET_ON_FATAL_ERROR));

/**
 * Display a message and reboot
 */
void panic_reboot(void)
{
	/*
	 * Lock interrupts to disable preemption and force synchronous output.
	 */
	unsigned int key = irq_lock();

	/*
	 * Flush any remaining deferred log messages before printing the reboot
	 * banner. LOG_PANIC() is idempotent if already called earlier.
	 */
	LOG_PANIC();
	panic_puts("\n\nRebooting...\n");
	system_reset(0);

	if (IS_ENABLED(CONFIG_ZTEST))
		irq_unlock(key);
}

test_mockable struct panic_data *panic_get_data(void)
{
	BUILD_ASSERT(sizeof(struct panic_data) <= CONFIG_PANIC_DATA_SIZE);
	BUILD_ASSERT(alignof(struct panic_data) == 4,
		     "struct panic_data must be 4-byte aligned");
#if !defined(CONFIG_BOARD_NATIVE_POSIX) && !defined(CONFIG_BOARD_NATIVE_SIM)
	BUILD_ASSERT((CONFIG_PANIC_DATA_BASE % 4) == 0,
		     "CONFIG_PANIC_DATA_BASE must be 4-byte aligned");
	BUILD_ASSERT(CONFIG_PANIC_DATA_BASE >= CONFIG_RAM_BASE,
		     "CONFIG_PANIC_DATA_BASE underflows RAM base address");
#endif

	if (pdata_ptr->magic != PANIC_DATA_MAGIC ||
	    pdata_ptr->struct_size != CONFIG_PANIC_DATA_SIZE)
		return NULL;

	return pdata_ptr;
}

test_mockable uint8_t *get_panic_data_flags(void)
{
	uintptr_t start = get_panic_data_start();

	if (!start)
		return NULL;

	return &((struct panic_data *)start)->flags;
}

bool panic_data_is_new(void)
{
	const uint8_t *flags = get_panic_data_flags();

	return flags && !(*flags & PANIC_DATA_FLAG_OLD_HOSTCMD);
}

test_export_static uint32_t get_panic_data_size(void)
{
	BUILD_ASSERT(CONFIG_PANIC_DATA_SIZE >= PANIC_DATA_MIN_SIZE);
	BUILD_ASSERT((CONFIG_PANIC_DATA_SIZE % 4) == 0);

	if (pdata_ptr->magic != PANIC_DATA_MAGIC)
		return 0;

	/*
	 * struct_size must be 4-byte aligned because it is subtracted from
	 * the 4-byte-aligned end of RAM to locate panic_data and jump_data,
	 * both of which contain 32-bit fields requiring 4-byte alignment.
	 */
	if (pdata_ptr->struct_size < PANIC_DATA_MIN_SIZE ||
	    pdata_ptr->struct_size > PANIC_DATA_MAX_SIZE ||
	    (pdata_ptr->struct_size % 4) != 0)
		return 0;

	return pdata_ptr->struct_size;
}

/*
 * Returns pointer to beginning of panic data.
 * Please note that it is not safe to interpret this
 * pointer as panic_data structure.
 */
uintptr_t get_panic_data_start(void)
{
	uint32_t size = get_panic_data_size();

	if (!size)
		return 0;

	return (uintptr_t)pdata_ptr + CONFIG_PANIC_DATA_SIZE - size;
}

/*
 * Returns pointer to panic_data structure that can be safely written.
 * Please note that this function can move jump data and jump tags.
 * It can also delete panic data from previous boot, so this function
 * should be used when we are sure that we don't need it.
 */
#if defined(CONFIG_BOARD_NATIVE_POSIX) || defined(CONFIG_BOARD_NATIVE_SIM)
struct panic_data *test_get_panic_data_pointer(void)
{
	return pdata_ptr;
}
#endif

__overridable uint32_t get_panic_stack_pointer(const struct panic_data *pdata)
{
	/* Not Implemented */
	return 0;
}

test_mockable struct panic_data *get_panic_data_write(void)
{
	/*
	 * Pointer to panic_data structure. It may not point to
	 * the beginning of structure, but accessing struct_size
	 * and magic is safe because it is always placed at the
	 * end of RAM.
	 */
	struct panic_data *const pdata_ptr = PANIC_DATA_PTR;
	struct jump_data *jdata_ptr;
	uintptr_t jdata_end;
	uint8_t *src, *dst;
	size_t move_size;
	int delta;

	/*
	 * If panic data exists, jump data and jump tags should be moved
	 * by the difference between size of panic_data structure and size of
	 * structure that is present in memory.
	 *
	 * If panic data doesn't exist, create space for one.
	 */
	delta = CONFIG_PANIC_DATA_SIZE - get_panic_data_size();

	/* If delta is 0, there is no need to move anything */
	if (delta == 0)
		return pdata_ptr;

	/*
	 * Expecting get_panic_data_start() will return a pointer to
	 * the beginning of panic data, or NULL if no panic data available
	 */
	jdata_end = get_panic_data_start();
	if (!jdata_end)
		jdata_end = CONFIG_RAM_BASE + CONFIG_RAM_SIZE;

	jdata_ptr = (struct jump_data *)(jdata_end - sizeof(struct jump_data));

	/* If no valid jump_data exists, skip the move and jump to
	 * initialization. */
	if ((jdata_ptr->magic != JUMP_DATA_MAGIC &&
	     !system_jumped_to_this_image()) ||
	    jdata_ptr->version < 1) {
		goto init_pdata;
	}

	/* Calculate total size to move (header + version-specific tags). */
	if (jdata_ptr->version == 1)
		move_size = JUMP_DATA_SIZE_V1;
	else if (jdata_ptr->version == 2)
		move_size = JUMP_DATA_SIZE_V2 + jdata_ptr->jump_tag_total;
	else
		move_size = jdata_ptr->struct_size + jdata_ptr->jump_tag_total;

	/* Check if there's enough space for jump tags after move */
	if (jdata_ptr->version >= 2 &&
	    (uintptr_t)jdata_end - move_size < JUMP_DATA_MIN_ADDRESS) {
		/* Not enough room for jump tags, clear tags.
		 * TODO(b/251190975): This failure should be reported
		 * in the panic data structure for more visibility.
		 */
		/* LCOV_EXCL_START - JUMP_DATA_MIN_ADDRESS is 0 in test builds
		 * and we cannot go negative by subtracting unsigned ints.
		 */
		move_size -= jdata_ptr->jump_tag_total;
		jdata_ptr->jump_tag_total = 0;
		/* LCOV_EXCL_STOP */
	}

	/* If even the jump_data struct doesn't fit, drop all jump data. */
	if ((uintptr_t)jdata_end - move_size < JUMP_DATA_MIN_ADDRESS)
		goto init_pdata;

	/* Shift the jump block so it remains adjacent to the new panic_data. */
	src = (uint8_t *)jdata_end - move_size;
	dst = src - delta;
	memmove(dst, src, move_size);

	/*
	 * Now we are sure that there is enough space for current
	 * panic_data structure.
	 */
init_pdata:
	memset(pdata_ptr, 0, CONFIG_PANIC_DATA_SIZE);
	pdata_ptr->struct_size = CONFIG_PANIC_DATA_SIZE;

	return pdata_ptr;
}

#if defined(CONFIG_CMD_CRASH) || defined(CONFIG_PLATFORM_EC_HOSTCMD_CRASH)
/*
 * Disable infinite recursion warning, since we're intentionally doing that
 * here.
 */
DISABLE_CLANG_WARNING("-Winfinite-recursion")
#if __GNUC__ >= 12
DISABLE_GCC_WARNING("-Winfinite-recursion")
#endif
static void stack_overflow_recurse(int n)
{
	panic_printf("+%d", n);

	/*
	 * Force task context switch, since that's where we do stack overflow
	 * checking.
	 */
	k_msleep(10);

	stack_overflow_recurse(n + 1);

	/*
	 * Do work after the recursion, or else the compiler uses tail-chaining
	 * and we don't actually consume additional stack.
	 */
	panic_printf("-%d", n);
}
ENABLE_CLANG_WARNING("-Winfinite-recursion")
#if __GNUC__ >= 12
ENABLE_GCC_WARNING("-Winfinite-recursion")
#endif

static int trigger_crash(enum ec_crash_type type)
{
	switch (type) {
	case EC_CRASH_ASSERT:
		if (!IS_ENABLED(CONFIG_ASSERT)) {
			panic_printf("Asserts are disabled\n");
			return -EINVAL;
		}
		ASSERT(0);
		break;
	case EC_CRASH_DIVZERO: {
		volatile int one = 1;
		volatile int zero = 0;

		cflush();
		panic_printf("%08x", one / zero);
		break;
	}
	case EC_CRASH_UDIVZERO: {
		volatile unsigned int one = 1;
		volatile int zero = 0;

		cflush();
		panic_printf("%08x", one / zero);
		break;
	}
	case EC_CRASH_STACK:
		stack_overflow_recurse(1);
		break;
	case EC_CRASH_UNALIGNED: {
		volatile intptr_t unaligned_ptr = 0xcdef;

		cflush();
		panic_printf("%08x", *(volatile int *)unaligned_ptr);
		break;
	}
	case EC_CRASH_WATCHDOG:
		while (1) {
/* Yield on native posix to avoid locking up the simulated sys clock */
#ifdef CONFIG_ARCH_POSIX
			k_cpu_idle();
#endif
		}
		break;
	case EC_CRASH_HANG: {
		uint32_t lock_key = irq_lock();

		while (1) {
/* Yield on native posix to avoid locking up the simulated sys clock */
#ifdef CONFIG_ARCH_POSIX
			k_cpu_idle();
#endif
		}

		/* Unreachable, but included for consistency */
		irq_unlock(lock_key);
		break;
	}
	case EC_CRASH_NULL: {
		volatile uintptr_t null_ptr = 0x0;

		cflush();
		panic_printf("%08x\n", *(volatile unsigned int *)null_ptr);
		break;
	}
	case EC_CRASH_OOPS:
		k_oops();
		break;
	default:
		return -EINVAL;
	}

	/* Everything crashes, so shouldn't get back here */
	return -EFAULT;
}

#ifdef CONFIG_CMD_CRASH_NESTED
static bool command_crash_nested_enabled;
static size_t command_crash_nested_count;
static size_t command_crash_nested_index;
static enum ec_crash_type command_crash_nested_queue[EC_CRASH_MAX_NESTED];

test_mockable_static void
command_crash_nested_enable(const enum ec_crash_type *types, size_t count)
{
	size_t n = min(count, ARRAY_SIZE(command_crash_nested_queue));

	memcpy(command_crash_nested_queue, types,
	       n * sizeof(command_crash_nested_queue[0]));
	command_crash_nested_count = n;
	command_crash_nested_index = 0;
	command_crash_nested_enabled = (n > 0);
}

test_mockable_static void command_crash_nested_disable(void)
{
	command_crash_nested_enabled = false;
	command_crash_nested_count = 0;
	command_crash_nested_index = 0;
}

/*
 * Called from the panic handler.
 * Triggers a nested crash when enabled.
 */
int command_crash_nested_handler(void)
{
	enum ec_crash_type type;

	if (!command_crash_nested_enabled ||
	    command_crash_nested_index >= command_crash_nested_count)
		return 0;

	type = command_crash_nested_queue[command_crash_nested_index++];
	if (command_crash_nested_index >= command_crash_nested_count)
		command_crash_nested_enabled = false;

	return trigger_crash(type);
}
#endif /* CONFIG_CMD_CRASH_NESTED */

#ifdef CONFIG_CMD_CRASH
static const char *const crash_type_names[] = {
	[EC_CRASH_ASSERT] = "assert",	    [EC_CRASH_DIVZERO] = "divzero",
	[EC_CRASH_UDIVZERO] = "udivzero",   [EC_CRASH_STACK] = "stack",
	[EC_CRASH_UNALIGNED] = "unaligned", [EC_CRASH_WATCHDOG] = "watchdog",
	[EC_CRASH_HANG] = "hang",	    [EC_CRASH_NULL] = "null",
	[EC_CRASH_OOPS] = "oops",
};
BUILD_ASSERT(ARRAY_SIZE(crash_type_names) == EC_CRASH_COUNT);

static enum ec_crash_type parse_crash_type(const char *name)
{
	for (size_t i = 0; i < ARRAY_SIZE(crash_type_names); i++) {
		if (!strcasecmp(name, crash_type_names[i]))
			return (enum ec_crash_type)i;
	}

	return EC_CRASH_COUNT;
}

/*****************************************************************************/
/* Console commands */
static int command_crash(const struct shell *sh, size_t argc, const char **argv)
{
	enum ec_crash_type primary;
	int rv;

	ARG_UNUSED(sh);

	if (argc < 2)
		return -EINVAL;

	if (argc > 2) {
#ifdef CONFIG_CMD_CRASH_NESTED
		enum ec_crash_type nested[EC_CRASH_MAX_NESTED];
		size_t nested_count = argc - 2;

		if (nested_count > EC_CRASH_MAX_NESTED)
			return -EINVAL;

		for (size_t i = 0; i < nested_count; i++)
			nested[i] = parse_crash_type(argv[i + 2]);

		command_crash_nested_enable(nested, nested_count);
#else
		return -EINVAL;
#endif
	}

	primary = parse_crash_type(argv[1]);
	rv = trigger_crash(primary);

	/* Disable nested crash on error */
#ifdef CONFIG_CMD_CRASH_NESTED
	command_crash_nested_disable();
#endif

	return rv;
}

SHELL_CMD_ARG_REGISTER(crash, NULL,
		       "Crash the system (for testing)."
#ifdef CONFIG_CMD_CRASH_NESTED
		       " Repeat argument for nested crashes."
#endif /* CONFIG_CMD_CRASH_NESTED */
		       "\nUsage: crash [assert | divzero | udivzero | stack"
		       " | unaligned | watchdog | hang | null | oops]",
		       command_crash, 1, 1 + EC_CRASH_MAX_NESTED);

#ifdef TEST_BUILD
int test_command_crash(int argc, const char **argv)
{
	return command_crash(get_ec_shell(), argc, argv);
}
#endif /* TEST_BUILD*/
#endif /* CONFIG_CMD_CRASH */

#ifdef CONFIG_PLATFORM_EC_HOSTCMD_CRASH
static enum ec_crash_type pending_crashes[1 + EC_CRASH_MAX_NESTED];
static size_t pending_crash_count;

static void deferred_crash(void)
{
	enum ec_crash_type crashes[1 + EC_CRASH_MAX_NESTED];
	size_t count;
	unsigned int key;

	key = irq_lock();
	count = pending_crash_count;
	if (count > 0) {
		memcpy(crashes, pending_crashes, count * sizeof(crashes[0]));
		pending_crash_count = 0;
	}
	irq_unlock(key);

	if (count == 0)
		return;

#ifdef CONFIG_CMD_CRASH_NESTED
	if (count > 1)
		command_crash_nested_enable(&crashes[1], count - 1);
#endif

	trigger_crash(crashes[0]);

#ifdef CONFIG_CMD_CRASH_NESTED
	command_crash_nested_disable();
#endif
}
DECLARE_DEFERRED(deferred_crash);

#ifdef TEST_BUILD
void test_run_deferred_crash(void)
{
	hook_call_deferred(&deferred_crash_data, -1);
	deferred_crash();
}

void test_cancel_deferred_crash(void)
{
	unsigned int key = irq_lock();

	pending_crash_count = 0;
	irq_unlock(key);
	hook_call_deferred(&deferred_crash_data, -1);
}
#endif /* TEST_BUILD */

static bool crash_type_is_valid(uint8_t type)
{
	if (type >= EC_CRASH_COUNT)
		return false;

	if (type == EC_CRASH_ASSERT && !IS_ENABLED(CONFIG_ASSERT))
		return false;

	return true;
}

static enum ec_host_cmd_status
host_command_crash(struct ec_host_cmd_handler_args *args)
{
	const struct ec_params_crash *p = args->input_buf;
	size_t nested_count;
	unsigned int key;

	if (write_protect_is_asserted())
		return EC_HOST_CMD_ACCESS_DENIED;

	/*
	 * CONFIG_EC_HOST_CMD enforces min_rqt_size = sizeof(*p) via
	 * EC_HOST_CMD_HANDLER_REQ_ONLY, but the legacy hostcmd shim does not.
	 */
	if (args->input_buf_size < sizeof(*p))
		return EC_HOST_CMD_REQUEST_TRUNCATED;

	nested_count = args->input_buf_size - sizeof(*p);

	if (nested_count > 0 && !IS_ENABLED(CONFIG_CMD_CRASH_NESTED))
		return EC_HOST_CMD_INVALID_PARAM;

	if (nested_count > EC_CRASH_MAX_NESTED)
		return EC_HOST_CMD_INVALID_PARAM;

	if (!crash_type_is_valid(p->type))
		return EC_HOST_CMD_INVALID_PARAM;

	for (size_t i = 0; i < nested_count; i++) {
		if (!crash_type_is_valid(p->nested_types[i]))
			return EC_HOST_CMD_INVALID_PARAM;
	}

	key = irq_lock();
	if (pending_crash_count != 0) {
		irq_unlock(key);
		return EC_HOST_CMD_BUSY;
	}
	pending_crashes[0] = (enum ec_crash_type)p->type;
	for (size_t i = 0; i < nested_count; i++)
		pending_crashes[1 + i] = (enum ec_crash_type)p->nested_types[i];
	pending_crash_count = 1 + nested_count;
	irq_unlock(key);

	/*
	 * Delay the crash slightly to allow the EC to finish transmitting the
	 * host command response before the system goes down.
	 */
	hook_call_deferred(&deferred_crash_data, 50 * MSEC);

	return EC_HOST_CMD_SUCCESS;
}
EC_HOST_CMD_HANDLER_REQ_ONLY(EC_CMD_CRASH, host_command_crash, EC_VER_MASK(0),
			     struct ec_params_crash);
#endif /* CONFIG_PLATFORM_EC_HOSTCMD_CRASH */
#endif /* CONFIG_CMD_CRASH || CONFIG_PLATFORM_EC_HOSTCMD_CRASH */

static int command_panicinfo(const struct shell *sh, size_t argc,
			     const char **argv)
{
	struct panic_data *const pdata_ptr = panic_get_data();

	if (argc == 2) {
		if (!strcasecmp(argv[1], "clear")) {
			memset(get_panic_data_write(), 0,
			       CONFIG_PANIC_DATA_SIZE);
			shell_print(sh, "Panic info cleared");
			return 0;
		} else {
			return -EINVAL;
		}
	}

	if (pdata_ptr) {
		shell_print(sh, "Saved panic data: 0x%02X %s", pdata_ptr->flags,
			    (pdata_ptr->flags & PANIC_DATA_FLAG_OLD_CONSOLE ?
				     "" :
				     "(NEW)"));

		panic_data_print(pdata_ptr);

		/* Data has now been printed */
		pdata_ptr->flags |= PANIC_DATA_FLAG_OLD_CONSOLE;
	} else {
		shell_print(sh, "No saved panic data available "
				"or panic data can't be safely interpreted.");
	}
	return 0;
}
SHELL_CMD_ARG_REGISTER(panicinfo, NULL,
		       "Print info from a previous panic\n"
		       "Usage: panicinfo [clear]",
		       command_panicinfo, 1, 1);

/*****************************************************************************/
/* Host commands */

static enum ec_host_cmd_status
host_command_panic_info(struct ec_host_cmd_handler_args *args)
{
	uint32_t pdata_size = get_panic_data_size();
	uintptr_t pdata_start = get_panic_data_start();
	uint8_t *flags = get_panic_data_flags();
	uint32_t read_size = pdata_size;
	uintptr_t read_start = pdata_start;
	uint16_t read_offset = 0;
	uint8_t preserve_old_hostcmd_flag = 0;

	if (args->version == 1) {
		if (args->input_buf_size <
		    sizeof(struct ec_params_get_panic_info_v1))
			return EC_HOST_CMD_REQUEST_TRUNCATED;
	} else if (args->version >= 2) {
		if (args->input_buf_size <
		    sizeof(struct ec_params_get_panic_info_v2))
			return EC_HOST_CMD_REQUEST_TRUNCATED;
	}

	if (args->version >= 1) {
		const struct ec_params_get_panic_info_v1 *p1 = args->input_buf;

		preserve_old_hostcmd_flag = p1->preserve_old_hostcmd_flag;
	}

	if (args->version >= 2) {
		const struct ec_params_get_panic_info_v2 *p2 = args->input_buf;

		read_offset = p2->read_offset;
	}

	/* No panic data, just return empty success */
	if (!pdata_start || pdata_size <= 0) {
		args->output_buf_size = 0;
		return EC_HOST_CMD_SUCCESS;
	}

	/* Signal end of data with empty success */
	if (read_offset == pdata_size) {
		args->output_buf_size = 0;
		return EC_HOST_CMD_SUCCESS;
	}

	if (read_offset > pdata_size)
		return EC_HOST_CMD_INVALID_PARAM;

	read_size -= read_offset;
	read_start += read_offset;

	if (read_size > args->output_buf_max) {
		read_size = args->output_buf_max;
		if (args->version < 2) {
			panic_printf("Panic data size %u is too "
				     "large, truncating to %u\n",
				     pdata_size, read_size);
			*flags |= PANIC_DATA_FLAG_TRUNCATED;
		}
	}
	memcpy(args->output_buf, (void *)read_start, read_size);
	args->output_buf_size = read_size;

	if (!preserve_old_hostcmd_flag &&
	    /* For version >= 2, only set flag if last byte has been read */
	    (args->version < 2 || read_offset + read_size == pdata_size)) {
		/* Data has now been returned */
		*flags |= PANIC_DATA_FLAG_OLD_HOSTCMD;
	}

	return EC_HOST_CMD_SUCCESS;
}
EC_HOST_CMD_HANDLER_UNBOUND(EC_CMD_GET_PANIC_INFO, host_command_panic_info,
			    EC_VER_MASK(0) | EC_VER_MASK(1) | EC_VER_MASK(2));
