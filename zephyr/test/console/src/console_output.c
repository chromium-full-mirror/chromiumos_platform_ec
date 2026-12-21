/* Copyright 2024 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "common.h"
#include "console.h"
#include "ec_app_main.h"
#include "uart.h"
#include "zephyr/kernel.h"

#include <zephyr/drivers/serial/uart_emul.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/interrupt_util.h>
#include <zephyr/irq.h>
#include <zephyr/logging/log.h>
#include <zephyr/shell/shell.h>
#include <zephyr/shell/shell_backend.h>
#include <zephyr/shell/shell_uart.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

LOG_MODULE_REGISTER(test_console_out, LOG_LEVEL_DBG);

#define EMUL_UART_NODE DT_NODELABEL(euart0)
#define EMUL_UART_RX_FIFO_SIZE DT_PROP(EMUL_UART_NODE, rx_fifo_size)
#define EMUL_UART_TX_FIFO_SIZE DT_PROP(EMUL_UART_NODE, tx_fifo_size)

#define SAMPLE_DATA_SIZE MIN(EMUL_UART_RX_FIFO_SIZE, EMUL_UART_TX_FIFO_SIZE) - 1

#ifdef CONFIG_SHELL_BACKEND_SERIAL_API_INTERRUPT_DRIVEN
#define SHELL_SLEEP() k_sleep(K_MSEC(5))
#else
#define SHELL_SLEEP()
#endif

struct console_output_fixture {
	const struct device *dev;
};

static void *setup(void)
{
	static struct console_output_fixture fixture = {
		.dev = DEVICE_DT_GET(EMUL_UART_NODE),
	};

	zassert_not_null(fixture.dev);

	return &fixture;
}

static void before(void *f)
{
	struct console_output_fixture *fixture = f;

	uart_emul_flush_tx_data(fixture->dev);

	uart_irq_tx_enable(fixture->dev);
	uart_irq_rx_enable(fixture->dev);

	zassert_ok(uart_err_check(fixture->dev));

	console_channel_enable("system");
	console_channel_enable("zephyr_log");
}

static void after(void *f)
{
	struct console_output_fixture *fixture = f;

	uart_emul_callback_tx_data_ready_set(fixture->dev, NULL, NULL);
	if (!shell_ready(get_ec_shell())) {
		uart_shell_start();
		zassert_true(WAIT_FOR(shell_ready(get_ec_shell()),
				      100 * USEC_PER_MSEC, k_msleep(1)));
	}
}

ZTEST_SUITE(console_output, NULL, setup, before, after, NULL);

static const char *cputs_message = "cputs() test output";
static const char *cprints_message = "cprints() test output";
static const char *cprintf_message = "cprintf() test output";

/**
 * @brief Test non-shell output from the legacy EC.
 */
ZTEST_F(console_output, test_legacy_debug_output)
{
	uint8_t tx_content[SAMPLE_DATA_SIZE];
	uint32_t tx_bytes;

	/* All legacy output is sent to the shell backend which inserts
	 * a prompt and other control characters.
	 * Just look for our substring in the output.
	 */
	uart_emul_flush_tx_data(fixture->dev);
	memset(tx_content, 0, sizeof(tx_content));
	cputs(CC_SYSTEM, cputs_message);
	SHELL_SLEEP();
	tx_bytes = uart_emul_get_tx_data(fixture->dev, tx_content,
					 sizeof(tx_content));
	zassert_true(tx_bytes >= strlen(cputs_message));
	zassert_not_null(strstr((char *)tx_content, cputs_message));

	uart_emul_flush_tx_data(fixture->dev);
	memset(tx_content, 0, sizeof(tx_content));
	cprints(CC_SYSTEM, "%s", cprints_message);
	SHELL_SLEEP();
	tx_bytes = uart_emul_get_tx_data(fixture->dev, tx_content,
					 sizeof(tx_content));
	zassert_true(tx_bytes >= strlen(cprints_message));
	zassert_not_null(strstr((char *)tx_content, cprints_message));

	uart_emul_flush_tx_data(fixture->dev);
	memset(tx_content, 0, sizeof(tx_content));
	cprintf(CC_SYSTEM, "%s", cprintf_message);
	SHELL_SLEEP();
	tx_bytes = uart_emul_get_tx_data(fixture->dev, tx_content,
					 sizeof(tx_content));
	zassert_true(tx_bytes >= strlen(cprintf_message));
	zassert_not_null(strstr((char *)tx_content, cprintf_message));

	/* Filter out CC_SYSTEM, no output should be generated. */
	uart_emul_flush_tx_data(fixture->dev);
	memset(tx_content, 0, sizeof(tx_content));

	console_channel_disable("system");
	cputs(CC_SYSTEM, cputs_message);
	cprints(CC_SYSTEM, "%s", cprints_message);
	cprintf(CC_SYSTEM, "%s", cprintf_message);
	tx_bytes = uart_emul_get_tx_data(fixture->dev, tx_content,
					 sizeof(tx_content));
	zassert_equal(tx_bytes, 0);
}

static const char *cputs_system_message = "cputs(CC_SYSTEM) test output";

/* Verify that filtering Zephyr log messages still allows legacy
 * EC output through.
 */
ZTEST_F(console_output, test_legacy_output_with_log_filtered)
{
	uint8_t tx_content[SAMPLE_DATA_SIZE];
	uint32_t tx_bytes;

	/* Disable all legacy channels to simulate how FAFT is typically run. */
	zassert_ok(shell_execute_cmd(get_ec_shell(), "chan 0"));
	k_sleep(K_MSEC(1));

	/* Enable just the CC_SYSTEM channel. */
	console_channel_enable("system");

	uart_emul_flush_tx_data(fixture->dev);
	memset(tx_content, 0, sizeof(tx_content));
	cputs(CC_SYSTEM, cputs_system_message);
	SHELL_SLEEP();
	tx_bytes = uart_emul_get_tx_data(fixture->dev, tx_content,
					 sizeof(tx_content));
	zassert_true(tx_bytes >= strlen(cputs_system_message));
	zassert_not_null(strstr((char *)tx_content, cputs_system_message));

	zassert_ok(shell_execute_cmd(get_ec_shell(), "chan restore"));
	k_sleep(K_MSEC(1));
}

ZTEST_F(console_output, test_legacy_shell_output)
{
	uint8_t tx_content[SAMPLE_DATA_SIZE];
	uint32_t tx_bytes;

	/* Disable "all" legacy channels.  The CC_COMMAND channel
	 * Should remain enabled.
	 */
	zassert_ok(shell_execute_cmd(get_ec_shell(), "chan 0"));
	k_sleep(K_MSEC(1));

	/* The shell backend inserts a prompt and other control characters.
	 * Just look for our substring in the output.
	 */
	uart_emul_flush_tx_data(fixture->dev);
	memset(tx_content, 0, sizeof(tx_content));
	cputs(CC_COMMAND, cputs_message);
	SHELL_SLEEP();
	tx_bytes = uart_emul_get_tx_data(fixture->dev, tx_content,
					 sizeof(tx_content));
	zassert_true(tx_bytes >= strlen(cputs_message));
	zassert_not_null(strstr((char *)tx_content, cputs_message));

	/* Test cprints() to the shell. */
	uart_emul_flush_tx_data(fixture->dev);
	memset(tx_content, 0, sizeof(tx_content));
	cprints(CC_COMMAND, "%s", cprints_message);
	SHELL_SLEEP();
	tx_bytes = uart_emul_get_tx_data(fixture->dev, tx_content,
					 sizeof(tx_content));
	zassert_true(tx_bytes >= strlen(cprints_message));
	zassert_not_null(strstr((char *)tx_content, cprints_message));

	/* Test cprintf() to the shell. */
	uart_emul_flush_tx_data(fixture->dev);
	memset(tx_content, 0, sizeof(tx_content));
	cprintf(CC_COMMAND, "%s", cprintf_message);
	SHELL_SLEEP();
	tx_bytes = uart_emul_get_tx_data(fixture->dev, tx_content,
					 sizeof(tx_content));
	zassert_true(tx_bytes >= strlen(cprintf_message));
	zassert_not_null(strstr((char *)tx_content, cprintf_message));

	zassert_ok(shell_execute_cmd(get_ec_shell(), "chan restore"));
	k_sleep(K_MSEC(1));
}

static const char *log_raw_message = "LOG_RAW test output";
static const char *log_err_message = "LOG_ERR test output";
static const char *log_inf_message = "LOG_INF test output";
static const char *log_dbg_message = "LOG_DBG test output";

ZTEST_F(console_output, test_log_output)
{
	uint8_t tx_content[SAMPLE_DATA_SIZE];
	uint32_t tx_bytes;

	/* We expect an exact match with LOG_RAW() output. */
	uart_emul_flush_tx_data(fixture->dev);
	memset(tx_content, 0, sizeof(tx_content));
	LOG_RAW("%s", log_raw_message);
	tx_bytes = uart_emul_get_tx_data(fixture->dev, tx_content,
					 sizeof(tx_content));
	zassert_equal(tx_bytes, strlen(log_raw_message));
	zassert_mem_equal(tx_content, log_raw_message, strlen(tx_content));

	/* LOG_ERR prepends the output, so an exact match isn't possible. */
	uart_emul_flush_tx_data(fixture->dev);
	memset(tx_content, 0, sizeof(tx_content));
	LOG_ERR("%s", log_err_message);
	tx_bytes = uart_emul_get_tx_data(fixture->dev, tx_content,
					 sizeof(tx_content));
	zassert_true(tx_bytes >= strlen(log_err_message));
	zassert_not_null(strstr((char *)tx_content, log_err_message));

	/* LOG_INF prepends the output, so an exact match isn't possible. */
	uart_emul_flush_tx_data(fixture->dev);
	memset(tx_content, 0, sizeof(tx_content));
	LOG_INF("%s", log_inf_message);
	tx_bytes = uart_emul_get_tx_data(fixture->dev, tx_content,
					 sizeof(tx_content));
	zassert_true(tx_bytes >= strlen(log_inf_message));
	zassert_not_null(strstr((char *)tx_content, log_inf_message));

	/* LOG_DBG prepends the output, so an exact match isn't possible. */
	uart_emul_flush_tx_data(fixture->dev);
	memset(tx_content, 0, sizeof(tx_content));
	LOG_DBG("%s", log_dbg_message);
	tx_bytes = uart_emul_get_tx_data(fixture->dev, tx_content,
					 sizeof(tx_content));
	zassert_true(tx_bytes >= strlen(log_dbg_message));
	zassert_not_null(strstr((char *)tx_content, log_dbg_message));

	/* Filter out CC_ZEPHYR_LOG, no output should be generated. */
	console_channel_disable("zephyr_log");
	LOG_RAW("%s", log_raw_message);
	LOG_ERR("%s", log_err_message);
	LOG_INF("%s", log_inf_message);
	LOG_DBG("%s", log_dbg_message);
	tx_bytes = uart_emul_get_tx_data(fixture->dev, tx_content,
					 sizeof(tx_content));
	zassert_equal(tx_bytes, 0);
}

static const char *shell_message = "Zephyr shell test output";

ZTEST_F(console_output, test_shell_output)
{
	uint8_t tx_content[SAMPLE_DATA_SIZE];
	uint32_t tx_bytes;
	const struct shell *ec_sh;

	/* Disable "all" legacy channels.  Output from the shell subsystem
	 * should remain enabled.
	 */
	ec_sh = get_ec_shell();
	zassert_ok(shell_execute_cmd(ec_sh, "chan 0"));
	k_sleep(K_MSEC(1));

	uart_emul_flush_tx_data(fixture->dev);
	memset(tx_content, 0, sizeof(tx_content));
	shell_fprintf(ec_sh, SHELL_NORMAL, "%s", shell_message);
	k_sleep(K_MSEC(1));

	/* The shell backend inserts a prompt and other control characters.
	 * Just look for our substring in the output.
	 */
	tx_bytes = uart_emul_get_tx_data(fixture->dev, tx_content,
					 sizeof(tx_content));
	zassert_true(tx_bytes >= strlen(shell_message));
	zassert_not_null(strstr((char *)tx_content, shell_message));

	zassert_ok(shell_execute_cmd(get_ec_shell(), "chan restore"));
	k_sleep(K_MSEC(1));
}

ZTEST_F(console_output, test_cmd_chan_reset)
{
	zassert_ok(shell_execute_cmd(get_ec_shell(), "chan 0"));
	zassert_false(console_channel_is_disabled(CC_COMMAND));
	zassert_true(console_channel_is_disabled(CC_SYSTEM));
	zassert_true(console_channel_is_disabled(CC_CHARGER));

	zassert_ok(shell_execute_cmd(get_ec_shell(), "chan reset"));
	zassert_false(console_channel_is_disabled(CC_COMMAND));
	zassert_false(console_channel_is_disabled(CC_SYSTEM));
	zassert_false(console_channel_is_disabled(CC_CHARGER));
}

#define TEST_IRQ_LINE_1 27
#define TEST_IRQ_LINE_2 28
#define TEST_IRQ_LINE_3 29

#define TEST_IRQ_PRIO 2

enum output_type {
	OUTPUT_CPUTS,
	OUTPUT_CPRINTS,
	OUTPUT_CPRINTF,
};

static const char *isr_cputs = "cputs from ISR";
static const char *isr_cprints = "cprints from ISR";
static const char *isr_cprintf = "cprintf from ISR";

static bool cputs_isr_called;
static bool cprints_isr_called;
static bool cprintf_isr_called;

void test_isr(const void *param)
{
	enum output_type type = (enum output_type)param;

	switch (type) {
	case OUTPUT_CPUTS:
		cputs_isr_called = true;
		cputs(CC_SYSTEM, isr_cputs);
		break;
	case OUTPUT_CPRINTS:
		cprints_isr_called = true;
		cprints(CC_SYSTEM, "%s", isr_cprints);
		break;
	case OUTPUT_CPRINTF:
		cprintf_isr_called = true;
		cprintf(CC_SYSTEM, "%s", isr_cprintf);
		break;
	}
}

ZTEST_F(console_output, test_isr_output)
{
	uint8_t tx_content[SAMPLE_DATA_SIZE];
	uint32_t tx_bytes;

	IRQ_CONNECT(TEST_IRQ_LINE_1, TEST_IRQ_PRIO, test_isr,
		    (void *)OUTPUT_CPUTS, 0);
	IRQ_CONNECT(TEST_IRQ_LINE_2, TEST_IRQ_PRIO, test_isr,
		    (void *)OUTPUT_CPRINTS, 0);
	IRQ_CONNECT(TEST_IRQ_LINE_3, TEST_IRQ_PRIO, test_isr,
		    (void *)OUTPUT_CPRINTF, 0);

	irq_enable(TEST_IRQ_LINE_1);
	irq_enable(TEST_IRQ_LINE_2);
	irq_enable(TEST_IRQ_LINE_3);

	SHELL_SLEEP();
	uart_emul_flush_tx_data(fixture->dev);

	trigger_irq(TEST_IRQ_LINE_1);
	zassert_true(cputs_isr_called);
	SHELL_SLEEP();

	tx_bytes = uart_emul_get_tx_data(fixture->dev, tx_content,
					 sizeof(tx_content));

	if (IS_ENABLED(CONFIG_PLATFORM_EC_ISR_CONSOLE_OUTPUT)) {
		/*
		 * Verify that "[ISR]" prefix appears before the message
		 * payload. Note: Channel names/timestamps may be inserted
		 * between
		 * "[ISR]" and the payload, so compare pointer positions
		 * rather than checking for a contiguous substring.
		 */
		char *isr_prefix = strstr((char *)tx_content, "[ISR]");
		char *msg_ptr = strstr((char *)tx_content, isr_cputs);

		zassert_true(tx_bytes >= strlen(isr_cputs));
		zassert_not_null(isr_prefix);
		zassert_not_null(msg_ptr);
		zassert_true(isr_prefix < msg_ptr);
	} else {
		zassert_true(tx_bytes == 0);
	}

	uart_emul_flush_tx_data(fixture->dev);
	trigger_irq(TEST_IRQ_LINE_2);
	zassert_true(cprints_isr_called);
	SHELL_SLEEP();

	tx_bytes = uart_emul_get_tx_data(fixture->dev, tx_content,
					 sizeof(tx_content));

	if (IS_ENABLED(CONFIG_PLATFORM_EC_ISR_CONSOLE_OUTPUT)) {
		char *isr_prefix = strstr((char *)tx_content, "[ISR]");
		char *msg_ptr = strstr((char *)tx_content, isr_cprints);

		zassert_true(tx_bytes >= strlen(isr_cprints));
		zassert_not_null(isr_prefix);
		zassert_not_null(msg_ptr);
		zassert_true(isr_prefix < msg_ptr);
	} else {
		zassert_true(tx_bytes == 0);
	}

	uart_emul_flush_tx_data(fixture->dev);
	trigger_irq(TEST_IRQ_LINE_3);
	zassert_true(cprintf_isr_called);
	SHELL_SLEEP();

	tx_bytes = uart_emul_get_tx_data(fixture->dev, tx_content,
					 sizeof(tx_content));

	if (IS_ENABLED(CONFIG_PLATFORM_EC_ISR_CONSOLE_OUTPUT)) {
		char *isr_prefix = strstr((char *)tx_content, "[ISR]");
		char *msg_ptr = strstr((char *)tx_content, isr_cprintf);

		zassert_true(tx_bytes >= strlen(isr_cprintf));
		zassert_not_null(isr_prefix);
		zassert_not_null(msg_ptr);
		zassert_true(isr_prefix < msg_ptr);
	} else {
		zassert_true(tx_bytes == 0);
	}
}

ZTEST_F(console_output, test_console_panic)
{
	const struct shell *ec_sh = get_ec_shell();
	struct shell_uart_common *sh_uart =
		(struct shell_uart_common *)ec_sh->iface->ctx;

	zassert_false(sh_uart->blocking_tx);
	zephyr_console_panic();
	zassert_true(sh_uart->blocking_tx);

	(void)ec_sh->iface->api->enable(ec_sh->iface, false);
}

ZTEST_F(console_output, test_no_yield_output)
{
	uint8_t tx_content[SAMPLE_DATA_SIZE] = { 0 };
	uint32_t tx_bytes;
	unsigned int key;

	uart_emul_flush_tx_data(fixture->dev);

	key = irq_lock();
	zassert_false(k_is_in_isr());
	zassert_false(k_can_yield());
	cputs(CC_SYSTEM, cputs_message);
	irq_unlock(key);

	tx_bytes = uart_emul_get_tx_data(fixture->dev, tx_content,
					 sizeof(tx_content));
	zassert_true(tx_bytes >= strlen(cputs_message));
	zassert_not_null(strstr((char *)tx_content, cputs_message));
}

#define TX_BLOCKING_MSG_SIZE                                                 \
	COND_CODE_1(CONFIG_SHELL_BACKEND_SERIAL_API_INTERRUPT_DRIVEN,        \
		    (CONFIG_SHELL_BACKEND_SERIAL_TX_RING_BUFFER_SIZE + 256), \
		    (1))

static K_THREAD_STACK_DEFINE(shell_tx_writer_stack, 2048);

static void shell_stop_tx_ready_cb(const struct device *dev, size_t size,
				   void *user_data)
{
	ARG_UNUSED(size);
	ARG_UNUSED(user_data);

	uart_emul_flush_tx_data(dev);
}

static void shell_tx_writer_entry(void *msg, void *p2, void *p3)
{
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	cputs(CC_SYSTEM, msg);
}

ZTEST_F(console_output, test_shell_stop_while_tx_blocked)
{
	static struct k_thread writer_thread;
	static char msg[TX_BLOCKING_MSG_SIZE];

	if (!IS_ENABLED(CONFIG_SHELL_BACKEND_SERIAL_API_INTERRUPT_DRIVEN)) {
		ztest_test_skip();
	}

	BUILD_ASSERT(CONFIG_ZTEST_THREAD_PRIORITY <
			     CONFIG_UART_EMUL_WORK_Q_PRIORITY,
		     "Ztest and writer must preempt uart_emul_work_q");

	SHELL_SLEEP();
	memset(msg, 'a', sizeof(msg) - 1);
	msg[sizeof(msg) - 1] = '\0';

	uart_emul_callback_tx_data_ready_set(fixture->dev,
					     shell_stop_tx_ready_cb, NULL);

	k_thread_create(&writer_thread, shell_tx_writer_stack,
			K_THREAD_STACK_SIZEOF(shell_tx_writer_stack),
			shell_tx_writer_entry, msg, NULL, NULL,
			k_thread_priority_get(k_current_get()), 0, K_NO_WAIT);
	/* Let writer fill tx_ringbuf and block before uart_emul_work_q runs. */
	k_yield();

	zassert_ok(uart_shell_stop());
	zassert_ok(k_thread_join(&writer_thread, K_SECONDS(1)));
}

#define SHELL_RX_WAIT_MS                                     \
	COND_CODE_1(CONFIG_SHELL_BACKEND_SERIAL_API_POLLING, \
		    (CONFIG_SHELL_BACKEND_SERIAL_RX_POLL_PERIOD + 10), (5))

ZTEST_F(console_output, test_shell_stop_rx_handoff)
{
	const uint8_t rx_data[] = { 0xec, 0x00 };
	uint8_t tx_content[SAMPLE_DATA_SIZE] = { 0 };
	uint32_t tx_bytes;

	uart_emul_flush_rx_data(fixture->dev);
	zassert_ok(uart_shell_stop());
	uart_emul_flush_tx_data(fixture->dev);

	/* Stopped shell routes UART RX bytes to uart_getc() without echo. */
	zassert_equal(sizeof(rx_data),
		      uart_emul_put_rx_data(fixture->dev, rx_data,
					    sizeof(rx_data)));
	k_sleep(K_MSEC(SHELL_RX_WAIT_MS));
	zassert_equal(0, uart_emul_get_tx_data(fixture->dev, tx_content,
					       sizeof(tx_content)));
	zassert_equal(rx_data[0], uart_getc());
	zassert_equal(rx_data[1], uart_getc());
	zassert_equal(-1, uart_getc());

	/* Restarting hands RX back to shell_uart and restores echo. */
	uart_shell_start();
	k_sleep(K_MSEC(SHELL_RX_WAIT_MS));
	uart_emul_flush_tx_data(fixture->dev);
	zassert_equal(2, uart_emul_put_rx_data(fixture->dev,
					       (const uint8_t *)"hi", 2));
	k_sleep(K_MSEC(SHELL_RX_WAIT_MS));
	zassert_equal(-1, uart_getc());
	tx_bytes = uart_emul_get_tx_data(fixture->dev, tx_content,
					 sizeof(tx_content) - 1);
	zassert_true(tx_bytes >= 2);
	zassert_not_null(strstr((char *)tx_content, "hi"));

	uart_emul_put_rx_data(fixture->dev, (const uint8_t *)"\x15", 1);
	k_sleep(K_MSEC(SHELL_RX_WAIT_MS));
	uart_emul_flush_tx_data(fixture->dev);
}

ZTEST_F(console_output, test_shell_stop_when_stopped)
{
	static const char cmd[] = "chan 0\r\n";

	/*
	 * Put the shell into SHELL_STATE_INITIALIZED so shell_stop() inside
	 * uart_shell_stop() returns -ENOTSUP and skips the pre-uninit flush.
	 */
	zassert_ok(shell_stop(get_ec_shell()));
	zassert_false(shell_ready(get_ec_shell()));
	zassert_equal(sizeof(cmd) - 1,
		      uart_emul_put_rx_data(fixture->dev, (const uint8_t *)cmd,
					    sizeof(cmd) - 1));
	zassert_ok(uart_shell_stop());
	zassert_false(console_channel_is_disabled(CC_SYSTEM));

	uart_emul_flush_rx_data(fixture->dev);
	uart_shell_start();
	k_sleep(K_MSEC(1));
}

ZTEST_F(console_output, test_uart_tx_flush_timeout)
{
	static const uint8_t tx_byte = 'x';
	int64_t start_ms;
	int64_t elapsed_ms;

	if (!IS_ENABLED(CONFIG_UART_INTERRUPT_DRIVEN)) {
		ztest_test_skip();
	}

	uart_emul_callback_tx_data_ready_set(fixture->dev, NULL, NULL);
	uart_emul_flush_tx_data(fixture->dev);

	zassert_equal(1, uart_fifo_fill(fixture->dev, &tx_byte, 1));
	zassert_equal(0, uart_irq_tx_complete(fixture->dev));

	start_ms = k_uptime_get();
	uart_tx_flush();
	elapsed_ms = k_uptime_get() - start_ms;
	zassert_true(elapsed_ms >= 200, "blocked flush took %lld ms",
		     (long long)elapsed_ms);

	uart_emul_flush_tx_data(fixture->dev);
}

void test_main(void)
{
	ec_app_main();

	/* Allow Zephyr defined threads a chance to run. */
	k_sleep(K_MSEC(10));

	/* Run all the suites that depend on main being called */
	ztest_run_test_suites(NULL, false, 1, 1);

	/* Check that every suite ran */
	ztest_verify_all_test_suites_ran();
}
