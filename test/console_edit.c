/* Copyright 2013 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 *
 * Test console editing and history.
 */

#include "common.h"
#include "console.h"
#include "ec_commands.h"
#include "hooks.h"
#include "host_command.h"
#include "link_defs.h"
#include "test_util.h"
#include "timer.h"
#include "uart.h"
#include "util.h"

static int cmd_1_call_cnt;
static int cmd_2_call_cnt;

static int command_test_1(int argc, const char **argv)
{
	cmd_1_call_cnt++;
	return EC_SUCCESS;
}
DECLARE_CONSOLE_COMMAND(test1, command_test_1, NULL, NULL);

static int command_test_2(int argc, const char **argv)
{
	cmd_2_call_cnt++;
	return EC_SUCCESS;
}
DECLARE_CONSOLE_COMMAND(test2, command_test_2, NULL, NULL);

/*****************************************************************************/
/* Test utilities */

enum arrow_key_t {
	ARROW_UP = 0,
	ARROW_DOWN,
	ARROW_RIGHT,
	ARROW_LEFT,
};

static void arrow_key(enum arrow_key_t k, int repeat)
{
	static char seq[4] = { 0x1B, '[', 0, 0 };
	seq[2] = 'A' + k;
	while (repeat--)
		UART_INJECT(seq);
}

static void delete_key(void)
{
	UART_INJECT("\x1b[3~");
}

static void home_key(void)
{
	UART_INJECT("\x1b[1~");
}

static void end_key(void)
{
	UART_INJECT("\x1bOF");
}

static void ctrl_key(char c)
{
	static char seq[2] = { 0, 0 };
	seq[0] = c - '@';
	UART_INJECT(seq);
}

/*
 * Helper function to compare multiline strings. When comparing, CR's are
 * ignored.
 */
static int compare_multiline_string(const char *s1, const char *s2)
{
	do {
		while (*s1 == '\r')
			++s1;
		while (*s2 == '\r')
			++s2;
		if (*s1 != *s2)
			return 1;
		if (*s1 == 0 && *s2 == 0)
			break;
		++s1;
		++s2;
	} while (1);

	return 0;
}

/*****************************************************************************/
/* Tests */

static int test_backspace(void)
{
	cmd_1_call_cnt = 0;
	UART_INJECT("testx\b1\n");
	crec_msleep(30);
	TEST_ASSERT(cmd_1_call_cnt == 1);
	return EC_SUCCESS;
}

static int test_insert_char(void)
{
	cmd_1_call_cnt = 0;
	UART_INJECT("tet1");
	arrow_key(ARROW_LEFT, 2);
	UART_INJECT("s\n");
	crec_msleep(30);
	TEST_ASSERT(cmd_1_call_cnt == 1);
	return EC_SUCCESS;
}

static int test_delete_char(void)
{
	cmd_1_call_cnt = 0;
	UART_INJECT("testt1");
	arrow_key(ARROW_LEFT, 1);
	UART_INJECT("\b\n");
	crec_msleep(30);
	TEST_ASSERT(cmd_1_call_cnt == 1);
	return EC_SUCCESS;
}

static int test_insert_delete_char(void)
{
	cmd_1_call_cnt = 0;
	UART_INJECT("txet1");
	arrow_key(ARROW_LEFT, 4);
	delete_key();
	arrow_key(ARROW_RIGHT, 1);
	UART_INJECT("s\n");
	crec_msleep(30);
	TEST_ASSERT(cmd_1_call_cnt == 1);
	return EC_SUCCESS;
}

static int test_home_end_key(void)
{
	cmd_1_call_cnt = 0;
	UART_INJECT("est");
	home_key();
	UART_INJECT("t");
	end_key();
	UART_INJECT("1\n");
	crec_msleep(30);
	TEST_ASSERT(cmd_1_call_cnt == 1);
	return EC_SUCCESS;
}

static int test_ctrl_k(void)
{
	cmd_1_call_cnt = 0;
	UART_INJECT("test123");
	arrow_key(ARROW_LEFT, 2);
	ctrl_key('K');
	UART_INJECT("\n");
	crec_msleep(30);
	TEST_ASSERT(cmd_1_call_cnt == 1);
	return EC_SUCCESS;
}

static int test_history_up(void)
{
	cmd_1_call_cnt = 0;
	UART_INJECT("test1\n");
	crec_msleep(30);
	arrow_key(ARROW_UP, 1);
	UART_INJECT("\n");
	crec_msleep(30);
	TEST_ASSERT(cmd_1_call_cnt == 2);
	return EC_SUCCESS;
}

static int test_history_up_up(void)
{
	cmd_1_call_cnt = 0;
	cmd_2_call_cnt = 0;
	UART_INJECT("test1\n");
	crec_msleep(30);
	UART_INJECT("test2\n");
	crec_msleep(30);
	arrow_key(ARROW_UP, 2);
	UART_INJECT("\n");
	crec_msleep(30);
	TEST_ASSERT(cmd_1_call_cnt == 2 && cmd_2_call_cnt == 1);
	return EC_SUCCESS;
}

static int test_history_up_up_down(void)
{
	cmd_1_call_cnt = 0;
	cmd_2_call_cnt = 0;
	UART_INJECT("test1\n");
	crec_msleep(30);
	UART_INJECT("test2\n");
	crec_msleep(30);
	arrow_key(ARROW_UP, 2);
	arrow_key(ARROW_DOWN, 1);
	UART_INJECT("\n");
	crec_msleep(30);
	TEST_ASSERT(cmd_1_call_cnt == 1 && cmd_2_call_cnt == 2);
	return EC_SUCCESS;
}

static int test_history_edit(void)
{
	cmd_1_call_cnt = 0;
	cmd_2_call_cnt = 0;
	UART_INJECT("test1\n");
	crec_msleep(30);
	arrow_key(ARROW_UP, 1);
	UART_INJECT("\b2\n");
	crec_msleep(30);
	TEST_ASSERT(cmd_1_call_cnt == 1 && cmd_2_call_cnt == 1);
	return EC_SUCCESS;
}

static int test_history_stash(void)
{
	cmd_1_call_cnt = 0;
	cmd_2_call_cnt = 0;
	UART_INJECT("test1\n");
	crec_msleep(30);
	UART_INJECT("test");
	arrow_key(ARROW_UP, 1);
	arrow_key(ARROW_DOWN, 1);
	UART_INJECT("2\n");
	crec_msleep(30);
	TEST_ASSERT(cmd_1_call_cnt == 1 && cmd_2_call_cnt == 1);
	return EC_SUCCESS;
}

static int test_history_list(void)
{
	const char *exp_output = "history\n" /* Input command */
				 "test3\n" /* Output 4 last commands */
				 "test4\n"
				 "test5\n"
				 "history\n"
				 "> ";

	UART_INJECT("test1\n");
	UART_INJECT("test2\n");
	UART_INJECT("test3\n");
	UART_INJECT("test4\n");
	UART_INJECT("test5\n");
	crec_msleep(30);
	test_capture_console(1);
	UART_INJECT("history\n");
	crec_msleep(30);
	test_capture_console(0);
	TEST_ASSERT(compare_multiline_string(test_get_captured_console(),
					     exp_output) == 0);

	return EC_SUCCESS;
}

static int test_output_channel(void)
{
	UART_INJECT("chan save\n");
	crec_msleep(30);
	UART_INJECT("chan 0\n");
	crec_msleep(30);
	test_capture_console(1);
	cprintf(CC_SYSTEM, "shouldn't see this\n");
	cputs(CC_TASK, "shouldn't see this either\n");
	cflush();
	test_capture_console(0);
	TEST_ASSERT(compare_multiline_string(test_get_captured_console(), "") ==
		    0);
	UART_INJECT("chan restore\n");
	crec_msleep(30);
	test_capture_console(1);
	cprintf(CC_SYSTEM, "see me\n");
	cputs(CC_TASK, "me as well\n");
	cflush();
	test_capture_console(0);
	TEST_ASSERT(compare_multiline_string(test_get_captured_console(),
					     "see me\nme as well\n") == 0);

	return EC_SUCCESS;
}

/* This test is identical to console::buf_notify_null in
 * zephyr/test/drivers/default/src/console.c. Please keep them in sync to
 * verify that uart_console_read_buffer works identically in legacy EC and
 * zephyr.
 */
static int test_buf_notify_null(void)
{
	char buffer[100];
	uint16_t write_count = 0;

	/* Flush the console buffer before we start. */
	TEST_ASSERT(uart_console_read_buffer_init() == 0);

	/* Write a nul char to the buffer. */
	cprintf(CC_SYSTEM, "ab%cc", 0);
	cflush();

	/* Check if the nul is present in the buffer. */
	TEST_ASSERT(uart_console_read_buffer_init() == 0);
	TEST_ASSERT(uart_console_read_buffer(CONSOLE_READ_RECENT, buffer,
					     sizeof(buffer),
					     &write_count) == 0);
	TEST_ASSERT(strncmp(buffer, "abc", 4) == 0);
	TEST_EQ(write_count, 4, "%d");

	return EC_SUCCESS;
}

/*
 * b/485895088: EC_CMD_CONSOLE_READ passes &args0.response_size as write_count.
 * If an overlapping host command arrives, host_packet_receive() zeroes
 * args0.response_size from ISR context while the copy loop is running. The
 * loop must keep its own count, otherwise dest keeps advancing past dest_size
 * and overwrites the globals behind the host command buffer (pkt0 on NPCX).
 *
 * Model the mid-copy reset deterministically: alias write_count onto dest[300]
 * so that copying "\x01\x01" there rewrites the counter to 0x0101 while dest
 * keeps advancing.
 */
static int test_console_read_write_count_reset_mid_copy(void)
{
	enum {
		DEST_SIZE = 320,
		ALIAS_OFFSET = 300,
		CANARY_SIZE = 64,
		CANARY_BYTE = 0x5a,
		SRC_LEN = 400,
	};
	static uint8_t buf[DEST_SIZE + CANARY_SIZE] __aligned(4);
	static char src[SRC_LEN + 1];
	uint16_t *write_count = (uint16_t *)&buf[ALIAS_OFFSET];

	memset(src, 'x', SRC_LEN);
	src[ALIAS_OFFSET] = 0x01;
	src[ALIAS_OFFSET + 1] = 0x01;
	src[SRC_LEN] = '\0';

	memset(buf, 0, DEST_SIZE);
	memset(buf + DEST_SIZE, CANARY_BYTE, CANARY_SIZE);

	cflush();
	TEST_ASSERT(uart_console_read_buffer_init() == 0);
	cputs(CC_SYSTEM, src);
	cflush();
	TEST_ASSERT(uart_console_read_buffer_init() == 0);

	TEST_ASSERT(uart_console_read_buffer(CONSOLE_READ_RECENT, (char *)buf,
					     DEST_SIZE, write_count) == 0);

	TEST_ASSERT_MEMSET(buf + DEST_SIZE, CANARY_BYTE, CANARY_SIZE);
	TEST_EQ(*write_count, DEST_SIZE, "%d");

	return EC_SUCCESS;
}

static const char *large_string =
	"This is a very long string, it will cause a buffer flush at "
	"some point while printing to the shell. Long long text. Blah "
	"blah. Long long text. Blah blah. Long long text. Blah blah."
	"This is a very long string, it will cause a buffer flush at "
	"some point while printing to the shell. Long long text. Blah "
	"blah. Long long text. Blah blah. Long long text. Blah blah."
	"This is a very long string, it will cause a buffer flush at "
	"some point while printing to the shell. Long long text. Blah "
	"blah. Long long text. Blah blah. Long long text. Blah blah.";
static int test_cprints_overflow(void)
{
	TEST_GE(strlen(large_string), (size_t)CONFIG_UART_TX_BUF_SIZE, "%ld");

	TEST_NE(cprints(CC_SYSTEM, large_string), 0, "%d");

	return EC_SUCCESS;
}

static int test_console_command_section_packing(void)
{
	const uintptr_t cmds_start = (uintptr_t)__cmds;
	const uintptr_t cmds_end = (uintptr_t)__cmds_end;
	const uintptr_t cmd1_addr = (uintptr_t)&__con_cmd_test1;
	const uintptr_t cmd2_addr = (uintptr_t)&__con_cmd_test2;
	char help_cmd[] = "help";

	/*
	 * Verify linker-assembled __cmds entries are packed at
	 * sizeof(struct console_command) stride without extra alignment
	 * padding (e.g., from GCC's DATA_ALIGNMENT on x86_64 host builds
	 * when CONFIG_CONSOLE_COMMAND_FLAGS grows the struct to 40 bytes).
	 */
	TEST_GT(cmds_end, cmds_start, "%" PRIuPTR);
	TEST_GE(cmd1_addr, cmds_start, "%" PRIuPTR);
	TEST_LT(cmd2_addr, cmds_end, "%" PRIuPTR);
	TEST_EQ((size_t)(cmds_end - cmds_start) %
			sizeof(struct console_command),
		(size_t)0, "%zu");
	TEST_EQ((size_t)(cmd1_addr - cmds_start) %
			sizeof(struct console_command),
		(size_t)0, "%zu");
	TEST_EQ((size_t)(cmd2_addr - cmd1_addr), sizeof(struct console_command),
		"%zu");
	TEST_EQ(test_send_console_command(help_cmd), EC_SUCCESS, "%d");

	/*
	 * Also verify adjacent linker-assembled sections stay packed.
	 * Note: for 16-byte structs on x86_64 host, GCC DATA_ALIGNMENT only
	 * adds leading padding when a section starts at 8 mod 16, so these
	 * checks depend on the parity of preceding entries; __mkbp_evt_srcs
	 * is omitted here because CONFIG_MKBP_EVENT is not enabled.
	 */
	TEST_GT((uintptr_t)__hcmds_end, (uintptr_t)__hcmds, "%" PRIuPTR);
	TEST_EQ((size_t)((uintptr_t)__hcmds_end - (uintptr_t)__hcmds) %
			sizeof(struct host_command),
		(size_t)0, "%zu");
	TEST_GT((uintptr_t)__hooks_init_end, (uintptr_t)__hooks_init,
		"%" PRIuPTR);
	TEST_EQ((size_t)((uintptr_t)__hooks_init_end -
			 (uintptr_t)__hooks_init) %
			sizeof(struct hook_data),
		(size_t)0, "%zu");

	return EC_SUCCESS;
}

void run_test(int argc, const char **argv)
{
	test_reset();

	RUN_TEST(test_backspace);
	RUN_TEST(test_insert_char);
	RUN_TEST(test_delete_char);
	RUN_TEST(test_insert_delete_char);
	RUN_TEST(test_home_end_key);
	RUN_TEST(test_ctrl_k);
	RUN_TEST(test_history_up);
	RUN_TEST(test_history_up_up);
	RUN_TEST(test_history_up_up_down);
	RUN_TEST(test_history_edit);
	RUN_TEST(test_history_stash);
	RUN_TEST(test_history_list);
	RUN_TEST(test_output_channel);
	RUN_TEST(test_buf_notify_null);
	RUN_TEST(test_console_read_write_count_reset_mid_copy);
	RUN_TEST(test_cprints_overflow);
	RUN_TEST(test_console_command_section_packing);

	test_print_result();
}
