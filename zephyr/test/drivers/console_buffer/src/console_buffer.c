/* Copyright 2022 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "builtin/stdio.h"
#include "console.h"
#include "ec_commands.h"
#include "host_command.h"
#include "lpc.h"
#include "power.h"
#include "test/drivers/test_state.h"
#include "uart.h"

#include <zephyr/irq_offload.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell_dummy.h>
#include <zephyr/ztest.h>

ZTEST_USER(console, test_printf_overflow)
{
	char buffer[10];

	zassert_equal(-EC_ERROR_OVERFLOW,
		      crec_snprintf(buffer, 4, "1234567890"), NULL);
	zassert_equal(0, strcmp(buffer, "123"), "got '%s'", buffer);
	zassert_equal(-EC_ERROR_OVERFLOW,
		      crec_snprintf(buffer, 4, "%%%%%%%%%%"), NULL);
	zassert_equal(0, strcmp(buffer, "%%%"), "got '%s'", buffer);
}

/* This test is identical to test_buf_notify_null in
 * test/console_edit.c. Please keep them in sync to verify that
 * uart_console_read_buffer works identically in legacy EC and zephyr.
 */
ZTEST_USER(console, test_buf_notify_null)
{
	char buffer[100];
	uint16_t write_count;
	size_t consumed_count;

	/* Flush the console buffer and any dropped logs message. */
	zassert_ok(uart_console_read_buffer_init(), NULL);
	zassert_ok(uart_console_read_buffer(CONSOLE_READ_RECENT, buffer,
					    sizeof(buffer), &write_count),
		   NULL);
	zassert_ok(uart_console_read_buffer_init(), NULL);

	/* Write a nul char to the buffer. */
	consumed_count = console_buf_notify_chars("ab\0c", 4);

	/* Check if all bytes were consumed by console buffer */
	zassert_equal(consumed_count, 4, "got %d", consumed_count);

	/* Check if the nul is present in the buffer. */
	zassert_ok(uart_console_read_buffer_init(), NULL);
	zassert_ok(uart_console_read_buffer(CONSOLE_READ_RECENT, buffer,
					    sizeof(buffer), &write_count),
		   NULL);
	zassert_equal(0, strncmp(buffer, "abc", 4), "got '%s'", buffer);
	zassert_equal(write_count, 4, "got %d", write_count);
}

#ifdef CONFIG_PLATFORM_EC_HOSTCMD_CONSOLE_DROPPED_LOGS
ZTEST_USER(console, test_buf_dropped_logs)
{
	char buffer[200];
	uint16_t write_count;
	const char *msg = "1234567890\n";
	size_t msg_len = strlen(msg);
	const uint32_t expected_overflow = 5;

	/* Flush console buffer and clear dropped log counters */
	zassert_ok(uart_console_read_buffer_init(), NULL);
	zassert_ok(uart_console_read_buffer(CONSOLE_READ_RECENT, buffer,
					    sizeof(buffer), &write_count),
		   NULL);

	/* Take a snapshot to set previous_snapshot_idx */
	zassert_ok(uart_console_read_buffer_init(), NULL);

	/* Overflow console_buf beyond
	 * CONFIG_PLATFORM_EC_HOSTCMD_CONSOLE_BUF_SIZE */
	for (size_t i = 0;
	     i < (CONFIG_PLATFORM_EC_HOSTCMD_CONSOLE_BUF_SIZE / msg_len) +
			 expected_overflow;
	     i++) {
		console_buf_notify_chars(msg, msg_len);
	}

	/* Read recent logs and check for dropped log message header */
	zassert_ok(uart_console_read_buffer(CONSOLE_READ_RECENT, buffer,
					    sizeof(buffer), &write_count),
		   NULL);

	uint32_t total_drops = 0;
	uint32_t drops_isr = 0;
	uint32_t drops_mutex = 0;
	uint32_t drops_overflow = 0;

	int parsed = sscanf(
		buffer, "Dropped %u logs (ISR: %u, Mutex: %u, Overflow: %u)",
		&total_drops, &drops_isr, &drops_mutex, &drops_overflow);
	zassert_equal(parsed, 4,
		      "sscanf failed to parse dropped logs header from '%s'",
		      buffer);
	zassert_equal(drops_isr, 0, "expected drops_isr == 0, got %u",
		      drops_isr);
	zassert_equal(drops_mutex, 0, "expected drops_mutex == 0, got %u",
		      drops_mutex);
	zassert_equal(drops_overflow, expected_overflow,
		      "expected drops_overflow == %u, got %u",
		      expected_overflow, drops_overflow);

	zassert_equal(total_drops, drops_isr + drops_mutex + drops_overflow,
		      "total_drops mismatch: %u != %u + %u + %u", total_drops,
		      drops_isr, drops_mutex, drops_overflow);
}

/*
 * A read too small for the dropped logs message leaves it pending, and the
 * next read finishes the partially read line before inserting it.
 */
ZTEST_USER(console, test_buf_dropped_logs_partial_read)
{
	char buffer[200];
	uint16_t write_count;
	const char *msg = "1234567890\n";
	size_t msg_len = strlen(msg);
	uint32_t total_drops = 0;
	uint32_t drops_isr = 0;
	uint32_t drops_mutex = 0;
	uint32_t drops_overflow = 0;

	/* Flush console buffer and clear dropped log counters */
	zassert_ok(uart_console_read_buffer_init(), NULL);
	zassert_ok(uart_console_read_buffer(CONSOLE_READ_RECENT, buffer,
					    sizeof(buffer), &write_count),
		   NULL);
	zassert_ok(uart_console_read_buffer_init(), NULL);

	/* Overflow console_buf to record dropped logs */
	for (size_t i = 0;
	     i < (CONFIG_PLATFORM_EC_HOSTCMD_CONSOLE_BUF_SIZE / msg_len) + 5;
	     i++) {
		console_buf_notify_chars(msg, msg_len);
	}
	zassert_ok(uart_console_read_buffer_init(), NULL);

	/* The message doesn't fit, so only log data is returned. */
	zassert_ok(uart_console_read_buffer(CONSOLE_READ_RECENT, buffer, 20,
					    &write_count),
		   NULL);
	zassert_equal(write_count, 20, "got %d", write_count);
	zassert_equal(0, strcmp(buffer, "1234567890\n12345678"), "got '%s'",
		      buffer);

	/* The rest of the line comes first, then the message. */
	zassert_ok(uart_console_read_buffer(CONSOLE_READ_RECENT, buffer,
					    sizeof(buffer), &write_count),
		   NULL);
	zassert_equal(0, strncmp(buffer, "90\nDropped ", 11), "got '%s'",
		      buffer);
	zassert_equal(sscanf(buffer + 3,
			     "Dropped %u logs (ISR: %u, Mutex: %u, "
			     "Overflow: %u)",
			     &total_drops, &drops_isr, &drops_mutex,
			     &drops_overflow),
		      4, "got '%s'", buffer);
	zassert_true(drops_overflow > 0, "got %u", drops_overflow);
	zassert_equal(total_drops, drops_overflow, "got %u", total_drops);
}

#ifdef CONFIG_TEST_CONSOLE_BUFFER_OVERRIDE_FORMAT
typedef void (*dropped_logs_hook_t)(void);

static dropped_logs_hook_t dropped_logs_hook_cb;
static int dropped_logs_hook_ret;

int format_dropped_logs_msg(char *dest, size_t dest_size, uint32_t drops_isr,
			    uint32_t drops_mutex, uint32_t drops_overflow)
{
	uint32_t total_drops = drops_isr + drops_mutex + drops_overflow;
	int ret =
		snprintf(dest, dest_size,
			 "Dropped %u logs (ISR: %u, Mutex: %u, Overflow: %u)\n",
			 total_drops, drops_isr, drops_mutex, drops_overflow);

	if (dropped_logs_hook_cb != NULL) {
		dropped_logs_hook_t cb = dropped_logs_hook_cb;

		dropped_logs_hook_cb = NULL;
		cb();
	}

	if (dropped_logs_hook_ret != 0) {
		ret = dropped_logs_hook_ret;
		dropped_logs_hook_ret = 0;
	}

	return ret;
}

static void concurrent_read_hook(void)
{
	char inner_buf[256] = { 0 };
	uint16_t write_count = 0;
	int reads = 0;

	do {
		zassert_ok(uart_console_read_buffer(
				   CONSOLE_READ_NEXT, inner_buf,
				   sizeof(inner_buf), &write_count),
			   NULL);
		if (write_count > 0) {
			zassert_is_null(strstr(inner_buf, "Dropped "),
					"inner read unexpectedly saw drops: "
					"'%s'",
					inner_buf);
		}
	} while (write_count > 0 && ++reads < 100);

	zassert_true(reads > 0);
	zassert_equal(write_count, 0, "inner read did not drain buffer");
}

/*
 * A concurrent reader calling uart_console_read_buffer() while another
 * reader is inside format_dropped_logs_msg() must not double-consume or
 * underflow dropped_logs_overflow.
 */
ZTEST_USER(console, test_buf_dropped_logs_concurrent_read)
{
	char buffer[200] = { 0 };
	uint16_t write_count = 0;
	const char *msg = "1234567890\n";
	size_t msg_len = strlen(msg);
	const char *dropped = NULL;
	uint32_t total_drops = 0;
	uint32_t drops_isr = 0;
	uint32_t drops_mutex = 0;
	uint32_t drops_overflow = 0;

	/* Flush console buffer and clear dropped log counters */
	zassert_ok(uart_console_read_buffer_init(), NULL);
	zassert_ok(uart_console_read_buffer(CONSOLE_READ_RECENT, buffer,
					    sizeof(buffer), &write_count),
		   NULL);
	zassert_ok(uart_console_read_buffer_init(), NULL);

	for (size_t i = 0;
	     i < (CONFIG_PLATFORM_EC_HOSTCMD_CONSOLE_BUF_SIZE / msg_len) + 5;
	     i++) {
		console_buf_notify_chars(msg, msg_len);
	}
	zassert_ok(uart_console_read_buffer_init(), NULL);

	dropped_logs_hook_cb = concurrent_read_hook;
	zassert_ok(uart_console_read_buffer(CONSOLE_READ_RECENT, buffer,
					    sizeof(buffer), &write_count),
		   NULL);

	dropped = strstr(buffer, "Dropped ");
	zassert_not_null(dropped, "expected dropped header in '%s'", buffer);
	zassert_equal(sscanf(dropped,
			     "Dropped %u logs (ISR: %u, Mutex: %u, "
			     "Overflow: %u)",
			     &total_drops, &drops_isr, &drops_mutex,
			     &drops_overflow),
		      4, "got '%s'", buffer);
	zassert_equal(drops_isr, 0, "got %u", drops_isr);
	zassert_equal(drops_mutex, 0, "got %u", drops_mutex);
	zassert_equal(drops_overflow, 5, "got %u", drops_overflow);
	zassert_equal(total_drops, 5, "got %u", total_drops);

	console_buf_notify_chars("after\n", 6);
	zassert_ok(uart_console_read_buffer_init(), NULL);
	zassert_ok(uart_console_read_buffer(CONSOLE_READ_RECENT, buffer,
					    sizeof(buffer), &write_count),
		   NULL);
	zassert_equal(0, strcmp(buffer, "after\n"), "got '%s'", buffer);
}

static void restore_race_hook(void)
{
	const char *msg = "1234567890\n";
	size_t msg_len = strlen(msg);

	for (size_t i = 0; i < 2; i++) {
		console_buf_notify_chars(msg, msg_len);
	}
}

/*
 * When a read cannot fit the formatted dropped logs message, restoring the
 * claimed drops must preserve concurrent overflows added during formatting.
 */
ZTEST_USER(console, test_buf_dropped_logs_restore_race)
{
	char small_buf[20] = { 0 };
	char buffer[200] = { 0 };
	uint16_t write_count = 0;
	const char *msg = "1234567890\n";
	size_t msg_len = strlen(msg);
	uint32_t total_drops = 0;
	uint32_t drops_isr = 0;
	uint32_t drops_mutex = 0;
	uint32_t drops_overflow = 0;

	/* Flush console buffer and clear dropped log counters */
	zassert_ok(uart_console_read_buffer_init(), NULL);
	zassert_ok(uart_console_read_buffer(CONSOLE_READ_RECENT, buffer,
					    sizeof(buffer), &write_count),
		   NULL);
	zassert_ok(uart_console_read_buffer_init(), NULL);

	for (size_t i = 0;
	     i < (CONFIG_PLATFORM_EC_HOSTCMD_CONSOLE_BUF_SIZE / msg_len) + 5;
	     i++) {
		console_buf_notify_chars(msg, msg_len);
	}
	zassert_ok(uart_console_read_buffer_init(), NULL);

	dropped_logs_hook_cb = restore_race_hook;
	zassert_ok(uart_console_read_buffer(CONSOLE_READ_RECENT, small_buf,
					    sizeof(small_buf), &write_count),
		   NULL);
	zassert_equal(write_count, sizeof(small_buf), "got %d", write_count);
	zassert_equal(0, strcmp(small_buf, "1234567890\n12345678"), "got '%s'",
		      small_buf);

	zassert_ok(uart_console_read_buffer(CONSOLE_READ_RECENT, buffer,
					    sizeof(buffer), &write_count),
		   NULL);
	zassert_equal(0, strncmp(buffer, "90\nDropped ", 11), "got '%s'",
		      buffer);
	zassert_equal(sscanf(buffer + 3,
			     "Dropped %u logs (ISR: %u, Mutex: %u, "
			     "Overflow: %u)",
			     &total_drops, &drops_isr, &drops_mutex,
			     &drops_overflow),
		      4, "got '%s'", buffer);
	zassert_equal(drops_isr, 0, "got %u", drops_isr);
	zassert_equal(drops_mutex, 0, "got %u", drops_mutex);
	zassert_equal(drops_overflow, 7, "got %u", drops_overflow);
	zassert_equal(total_drops, 7, "got %u", total_drops);
}

/*
 * Formatting errors and message truncation must restore the claimed drops
 * so a subsequent read still reports them.
 */
ZTEST_USER(console, test_buf_dropped_logs_format_error_restore)
{
	char buffer[200] = { 0 };
	uint16_t write_count = 0;
	const char *msg = "1234567890\n";
	size_t msg_len = strlen(msg);
	uint32_t total_drops = 0;
	uint32_t drops_isr = 0;
	uint32_t drops_mutex = 0;
	uint32_t drops_overflow = 0;

	/* Flush console buffer and clear dropped log counters */
	zassert_ok(uart_console_read_buffer_init(), NULL);
	zassert_ok(uart_console_read_buffer(CONSOLE_READ_RECENT, buffer,
					    sizeof(buffer), &write_count),
		   NULL);
	zassert_ok(uart_console_read_buffer_init(), NULL);

	for (size_t i = 0;
	     i < (CONFIG_PLATFORM_EC_HOSTCMD_CONSOLE_BUF_SIZE / msg_len) + 5;
	     i++) {
		console_buf_notify_chars(msg, msg_len);
	}

	dropped_logs_hook_ret = -1;
	zassert_ok(uart_console_read_buffer(CONSOLE_READ_RECENT, buffer,
					    sizeof(buffer), &write_count),
		   NULL);
	zassert_equal(write_count, 0, "got %d", write_count);

	dropped_logs_hook_ret = 128;
	zassert_ok(uart_console_read_buffer(CONSOLE_READ_RECENT, buffer,
					    sizeof(buffer), &write_count),
		   NULL);
	zassert_equal(write_count, 0, "got %d", write_count);

	zassert_ok(uart_console_read_buffer(CONSOLE_READ_RECENT, buffer,
					    sizeof(buffer), &write_count),
		   NULL);
	zassert_equal(sscanf(buffer,
			     "Dropped %u logs (ISR: %u, Mutex: %u, "
			     "Overflow: %u)",
			     &total_drops, &drops_isr, &drops_mutex,
			     &drops_overflow),
		      4, "got '%s'", buffer);
	zassert_equal(drops_isr, 0, "got %u", drops_isr);
	zassert_equal(drops_mutex, 0, "got %u", drops_mutex);
	zassert_equal(drops_overflow, 5, "got %u", drops_overflow);
	zassert_equal(total_drops, 5, "got %u", total_drops);
}
#endif /* CONFIG_TEST_CONSOLE_BUFFER_OVERRIDE_FORMAT */

#endif /* CONFIG_PLATFORM_EC_HOSTCMD_CONSOLE_DROPPED_LOGS */

/* CONSOLE_READ_NEXT reads the whole buffer across multiple reads. */
ZTEST_USER(console, test_buf_read_next)
{
	static char all[CONFIG_PLATFORM_EC_HOSTCMD_CONSOLE_BUF_SIZE + 200];
	char buffer[100];
	uint16_t write_count;
	size_t total = 0;
	const char *msg = "read_next\n";
	int reads = 0;

	console_buf_notify_chars(msg, strlen(msg));
	zassert_ok(uart_console_read_buffer_init(), NULL);

	do {
		zassert_ok(uart_console_read_buffer(CONSOLE_READ_NEXT, buffer,
						    sizeof(buffer),
						    &write_count),
			   NULL);
		if (write_count == 0)
			break;
		/* Drop the null terminator. */
		zassert_true(total + write_count - 1 < sizeof(all));
		memcpy(all + total, buffer, write_count - 1);
		total += write_count - 1;
	} while (++reads < 1000);

	zassert_true(reads > 0);
	zassert_true(total >= strlen(msg));
	zassert_equal(0, memcmp(all + total - strlen(msg), msg, strlen(msg)),
		      "buffer does not end with '%s'", msg);
}

static void isr_notify_wrapper(const void *arg)
{
	const char *msg = (const char *)arg;

	console_buf_notify_chars(msg, strlen(msg));
}

/* Logs from an ISR must be captured, not dropped. */
ZTEST(console, test_buf_capture_isr)
{
	char buffer[200];
	uint16_t write_count;
	const char *msg = "isr_log\n";

	/* Flush the console buffer before we start. */
	zassert_ok(uart_console_read_buffer_init(), NULL);
	zassert_ok(uart_console_read_buffer(CONSOLE_READ_RECENT, buffer,
					    sizeof(buffer), &write_count),
		   NULL);
	zassert_ok(uart_console_read_buffer_init(), NULL);

	irq_offload(isr_notify_wrapper, (void *)msg);
	irq_offload(isr_notify_wrapper, (void *)msg);

	zassert_ok(uart_console_read_buffer_init(), NULL);
	zassert_ok(uart_console_read_buffer(CONSOLE_READ_RECENT, buffer,
					    sizeof(buffer), &write_count),
		   NULL);
	zassert_equal(0, strcmp(buffer, "isr_log\nisr_log\n"), "got '%s'",
		      buffer);
}

/*
 * Logs written with interrupts locked, e.g. by an assertion raised inside
 * a kernel spinlock, must be captured without blocking (b/566306568).
 */
ZTEST(console, test_buf_capture_irq_locked)
{
	char buffer[200];
	uint16_t write_count;
	unsigned int key;

	/* Flush the console buffer before we start. */
	zassert_ok(uart_console_read_buffer_init(), NULL);
	zassert_ok(uart_console_read_buffer(CONSOLE_READ_RECENT, buffer,
					    sizeof(buffer), &write_count),
		   NULL);
	zassert_ok(uart_console_read_buffer_init(), NULL);

	key = irq_lock();
	console_buf_notify_chars("locked_log\n", 11);
	irq_unlock(key);

	zassert_ok(uart_console_read_buffer_init(), NULL);
	zassert_ok(uart_console_read_buffer(CONSOLE_READ_RECENT, buffer,
					    sizeof(buffer), &write_count),
		   NULL);
	zassert_equal(0, strcmp(buffer, "locked_log\n"), "got '%s'", buffer);
}

#ifdef CONFIG_PLATFORM_EC_HOSTCMD_CONSOLE_EVENT
ZTEST_USER(console, test_buf_notify_event)
{
	size_t consumed_count;
	uint32_t feature1 = get_feature_flags1();

#ifdef CONFIG_HOSTCMD_X86
	lpc_set_host_event_mask(
		LPC_HOST_EVENT_ALWAYS_REPORT,
		lpc_override_always_report_mask() |
			EC_HOST_EVENT_MASK(EC_HOST_EVENT_CONSOLE_LOGS));
#endif

#ifdef CONFIG_AP_POWER_CONTROL
	/* Force power state S0 */
	power_set_state(POWER_S0);
	test_power_common_state();
	zassert_equal(POWER_S0, power_get_state());
#endif /* CONFIG_AP_POWER_CONTROL */

	/* Make sure the console feature is supported. */
	zassert_true(feature1 &
		     EC_FEATURE_MASK_1(EC_FEATURE_CONSOLE_LOG_EVENT));

	/* Flush the console buffer before we start. */
	zassert_ok(uart_console_read_buffer_init(), NULL);

	/* Make sure console event is cleared. */
	zassert_false(host_is_event_set(EC_HOST_EVENT_CONSOLE_LOGS));

	/* Write a testing string to the buffer. */
	consumed_count = console_buf_notify_chars("test\n", 5);

	/* Check if all bytes were consumed by console buffer */
	zassert_equal(consumed_count, 5, "got %d", consumed_count);

	/* Make sure console event is set. */
	zassert_true(host_is_event_set(EC_HOST_EVENT_CONSOLE_LOGS));
	/* Reinit once again. */
	zassert_ok(uart_console_read_buffer_init(), NULL);
	/* Make sure console event is cleared. */
	zassert_false(host_is_event_set(EC_HOST_EVENT_CONSOLE_LOGS));
}

/*
 * Setting the host event may block, so a log from an ISR must not set it.
 * The next log from a thread must still set it.
 */
ZTEST_USER(console, test_buf_notify_event_isr)
{
#ifdef CONFIG_HOSTCMD_X86
	lpc_set_host_event_mask(
		LPC_HOST_EVENT_ALWAYS_REPORT,
		lpc_override_always_report_mask() |
			EC_HOST_EVENT_MASK(EC_HOST_EVENT_CONSOLE_LOGS));
#endif

#ifdef CONFIG_AP_POWER_CONTROL
	/* Force power state S0 */
	power_set_state(POWER_S0);
	test_power_common_state();
	zassert_equal(POWER_S0, power_get_state());
#endif /* CONFIG_AP_POWER_CONTROL */

	/* Flush the console buffer before we start. */
	zassert_ok(uart_console_read_buffer_init(), NULL);
	zassert_false(host_is_event_set(EC_HOST_EVENT_CONSOLE_LOGS));

	irq_offload(isr_notify_wrapper, (void *)"isr\n");
	zassert_false(host_is_event_set(EC_HOST_EVENT_CONSOLE_LOGS));

	console_buf_notify_chars("thread\n", 7);
	zassert_true(host_is_event_set(EC_HOST_EVENT_CONSOLE_LOGS));

	zassert_ok(uart_console_read_buffer_init(), NULL);
	zassert_false(host_is_event_set(EC_HOST_EVENT_CONSOLE_LOGS));
}
#endif /* CONFIG_PLATFORM_EC_HOSTCMD_CONSOLE_EVENT */

ZTEST_USER(console, test_console_read_buffer_invalid_type)
{
	char buffer[100];
	uint16_t write_count;
	uint8_t invalid_type = CONSOLE_READ_RECENT + 1;

	/* Flush the console buffer before we start. */
	zassert_ok(uart_console_read_buffer_init(), NULL);

	zassert_equal(EC_RES_INVALID_PARAM,
		      uart_console_read_buffer(invalid_type, buffer,
					       sizeof(buffer), &write_count),
		      NULL);
}

ZTEST_USER(console, test_console_read_buffer_size_zero)
{
	char buffer[100];
	uint16_t write_count;

	/* Flush the console buffer before we start. */
	zassert_ok(uart_console_read_buffer_init(), NULL);

	zassert_equal(EC_RES_INVALID_PARAM,
		      uart_console_read_buffer(CONSOLE_READ_RECENT, buffer, 0,
					       &write_count),
		      NULL);
}

ZTEST_USER(console, test_uart_buffer_full)
{
	zassert_false(uart_buffer_full(), NULL);
}

static const char *large_string =
	"This is a very long string, it will cause a buffer flush at "
	"some point while printing to the shell. Long long text. Blah "
	"blah. Long long text. Blah blah. Long long text. Blah blah.";
ZTEST_USER(console, test_shell_fprintf_full)
{
	const struct shell *shell_zephyr = get_ec_shell();
	const char *outbuffer;
	size_t buffer_size;

	zassert_true(strlen(large_string) >=
			     shell_zephyr->fprintf_ctx->buffer_size,
		     "large_string is too short, fix test.");

	shell_backend_dummy_clear_output(shell_zephyr);
	shell_fprintf(shell_zephyr, SHELL_NORMAL, "%s", large_string);

	outbuffer = shell_backend_dummy_get_output(shell_zephyr, &buffer_size);
	zassert_true(strncmp(outbuffer, large_string, strlen(large_string)) ==
			     0,
		     "Invalid console output %s", outbuffer);
}

ZTEST_USER(console, test_cprint_too_big)
{
	zassert_true(strlen(large_string) >= CONFIG_SHELL_PRINTF_BUFF_SIZE,
		     "buffer is too short, fix test.");

	zassert_equal(cprintf(CC_COMMAND, "%s", large_string),
		      -EC_ERROR_OVERFLOW, NULL);
	zassert_equal(cputs(CC_COMMAND, large_string), EC_SUCCESS, NULL);
	zassert_equal(cputs(CC_COMMAND, "01234567890123456789012345678\n"),
		      EC_SUCCESS, NULL);
}

ZTEST_USER(console, test_cmd_chan_invalid_mask)
{
	zassert_equal(-EINVAL,
		      shell_execute_cmd(get_ec_shell(), "chan foobar"));
}

ZTEST_USER(console, test_cmd_chan_set)
{
	char cmd[100];

	zassert_true(crec_snprintf(cmd, sizeof(cmd), "chan %d",
				   CC_MASK(CC_ACCEL)) > 0);
	zassert_ok(shell_execute_cmd(get_ec_shell(), cmd));

	zassert_false(console_channel_is_disabled(CC_COMMAND));
	zassert_false(console_channel_is_disabled(CC_ACCEL));
	zassert_true(console_channel_is_disabled(CC_CHARGER));
}

ZTEST_USER(console, test_cmd_chan_by_name)
{
	const char name[] = "charger";
	char cmd[100];

	console_channel_enable(name);

	/* Toggle 'charger' off */
	zassert_true(crec_snprintf(cmd, sizeof(cmd), "chan %s", name) > 0,
		     "Failed to compose chan %s command.", name);
	zassert_ok(shell_execute_cmd(get_ec_shell(), cmd),
		   "Failed to execute chan %s command.", name);
	zassert_true(console_channel_is_disabled(CC_CHARGER),
		     "Failed to enable %s channel.", name);

	/* Toggle 'charger' on */
	zassert_true(crec_snprintf(cmd, sizeof(cmd), "chan %s", name) > 0,
		     "Failed to compose chan %s command.", name);
	zassert_ok(shell_execute_cmd(get_ec_shell(), cmd),
		   "Failed to execute chan %s command.", name);
	zassert_false(console_channel_is_disabled(CC_CHARGER),
		      "Failed to disable %s channel.", name);
}

ZTEST_USER(console, test_cmd_chan_show)
{
	const struct shell *shell_zephyr = get_ec_shell();
	const char *outbuffer;
	size_t buffer_size;
	char cmd[100];

	zassert_true(crec_snprintf(cmd, sizeof(cmd), "chan %d",
				   CC_MASK(CC_ACCEL)) > 0);
	zassert_ok(shell_execute_cmd(get_ec_shell(), cmd));
	shell_backend_dummy_clear_output(shell_zephyr);
	zassert_ok(shell_execute_cmd(get_ec_shell(), "chan"));
	outbuffer = shell_backend_dummy_get_output(shell_zephyr, &buffer_size);

	zassert_true(
		strstr(outbuffer,
		       "\r\n # Mask     E Channel\r\n 0 00000001 * command\r\n"
		       " 1 00000002 * accel\r\n 2 00000004   charger\r\n") !=
			NULL,
		"Invalid console output %s", outbuffer);
}

ZTEST_USER(console, test_cmd_chan_save_restore)
{
	char cmd[100];

	zassert_true(crec_snprintf(cmd, sizeof(cmd), "chan %d",
				   CC_MASK(CC_ACCEL)) > 0);
	zassert_ok(shell_execute_cmd(get_ec_shell(), cmd));

	zassert_false(console_channel_is_disabled(CC_COMMAND));
	zassert_false(console_channel_is_disabled(CC_ACCEL));
	zassert_true(console_channel_is_disabled(CC_CHARGER));

	zassert_ok(shell_execute_cmd(get_ec_shell(), "chan save"));
	zassert_true(crec_snprintf(cmd, sizeof(cmd), "chan %d",
				   CC_MASK(CC_ACCEL) | CC_MASK(CC_CHARGER)) >
		     0);
	zassert_ok(shell_execute_cmd(get_ec_shell(), cmd));

	zassert_false(console_channel_is_disabled(CC_COMMAND));
	zassert_false(console_channel_is_disabled(CC_ACCEL));
	zassert_false(console_channel_is_disabled(CC_CHARGER));

	zassert_ok(shell_execute_cmd(get_ec_shell(), "chan restore"));

	zassert_false(console_channel_is_disabled(CC_COMMAND));
	zassert_false(console_channel_is_disabled(CC_ACCEL));
	zassert_true(console_channel_is_disabled(CC_CHARGER));
}

ZTEST_USER(console, test_cmd_chan_reset)
{
	/* Disable all channels except command, then reset to boot defaults. */
	zassert_ok(shell_execute_cmd(get_ec_shell(), "chan 0"));
	zassert_false(console_channel_is_disabled(CC_COMMAND));
	zassert_true(console_channel_is_disabled(CC_ACCEL));
	zassert_true(console_channel_is_disabled(CC_CHARGER));
	zassert_true(console_channel_is_disabled(CC_EVENTS));
	zassert_true(console_channel_is_disabled(CC_LPC));
	zassert_true(console_channel_is_disabled(CC_HOSTCMD));

	zassert_ok(shell_execute_cmd(get_ec_shell(), "chan reset"));
	zassert_false(console_channel_is_disabled(CC_COMMAND));
	zassert_false(console_channel_is_disabled(CC_ACCEL));
	zassert_false(console_channel_is_disabled(CC_CHARGER));
	zassert_true(console_channel_is_disabled(CC_EVENTS));
	zassert_true(console_channel_is_disabled(CC_LPC));
	zassert_true(console_channel_is_disabled(CC_HOSTCMD));

	/* Enable all channels, then verify reset disables boot-disabled ones.
	 */
	zassert_ok(shell_execute_cmd(get_ec_shell(), "chan 0xffffffff"));
	zassert_false(console_channel_is_disabled(CC_EVENTS));
	zassert_false(console_channel_is_disabled(CC_LPC));
	zassert_false(console_channel_is_disabled(CC_HOSTCMD));

	zassert_ok(shell_execute_cmd(get_ec_shell(), "chan reset"));
	zassert_false(console_channel_is_disabled(CC_COMMAND));
	zassert_false(console_channel_is_disabled(CC_ACCEL));
	zassert_false(console_channel_is_disabled(CC_CHARGER));
	zassert_true(console_channel_is_disabled(CC_EVENTS));
	zassert_true(console_channel_is_disabled(CC_LPC));
	zassert_true(console_channel_is_disabled(CC_HOSTCMD));
}

ZTEST_SUITE(console, drivers_predicate_post_main, NULL, NULL, NULL, NULL);

ZTEST_USER(console_pre, test_cmd_chan_save_restore)
{
	/* These are not mentioned in ec-console in native_sim.overlay. */
	zassert_false(console_channel_is_disabled(CC_COMMAND));
	zassert_false(console_channel_is_disabled(CC_ACCEL));
	zassert_false(console_channel_is_disabled(CC_CHARGER));
	/* These are disabled in ec-console in native_sim.overlay. */
	zassert_true(console_channel_is_disabled(CC_EVENTS));
	zassert_true(console_channel_is_disabled(CC_LPC));
	zassert_true(console_channel_is_disabled(CC_HOSTCMD));

	/* Disable an invalid channel, and verify nothing changed. */
	console_channel_disable("not_a_valid_channel");

	zassert_false(console_channel_is_disabled(CC_COMMAND));
	zassert_false(console_channel_is_disabled(CC_ACCEL));
	zassert_false(console_channel_is_disabled(CC_CHARGER));
	zassert_true(console_channel_is_disabled(CC_EVENTS));
	zassert_true(console_channel_is_disabled(CC_LPC));
	zassert_true(console_channel_is_disabled(CC_HOSTCMD));
}

ZTEST_SUITE(console_pre, drivers_predicate_pre_main, NULL, NULL, NULL, NULL);
