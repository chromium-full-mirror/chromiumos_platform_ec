/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "common.h"
#include "console.h"
#include "uart.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/util.h>

#define HANDOFF_MAX_PAYLOAD 112
#define HANDOFF_REQ_TIMEOUT_MS 2000
#define HANDOFF_PROMPT_SETTLE_MS 20

#define TX_SAT_LINES 24
#define RX_RACE_LINES 12
#define BURST_LINE_LEN 64

BUILD_ASSERT(6 < CONFIG_SHELL_THREAD_PRIORITY,
	     "handoff threads must preempt shell_thread");
BUILD_ASSERT(TX_SAT_LINES *BURST_LINE_LEN >
		     CONFIG_SHELL_BACKEND_SERIAL_TX_RING_BUFFER_SIZE,
	     "TX saturation buffer must exceed shell TX ring buffer");
BUILD_ASSERT(RX_RACE_LINES *(BURST_LINE_LEN + 1) <
		     CONFIG_SHELL_BACKEND_SERIAL_TX_RING_BUFFER_SIZE,
	     "RX race buffer must fit inside shell TX ring buffer");

enum handoff_mode {
	HANDOFF_MODE_BASIC = 0,
	HANDOFF_MODE_TX_SAT,
	HANDOFF_MODE_RX_RACE,
	HANDOFF_MODE_PRE_STOPPED,
	HANDOFF_MODE_OVERFLOW,
	HANDOFF_MODE_IDLE,
};

static const uint8_t ready_tag[4] = { 0xEC, 0xA5, 0x5A, 0xC3 };

static K_SEM_DEFINE(worker_sem, 0, 1);
static K_SEM_DEFINE(tx_sat_start_sem, 0, 1);
static K_SEM_DEFINE(tx_sat_done_sem, 0, 1);

static atomic_t worker_busy = ATOMIC_INIT(0);
static atomic_t poison_count = ATOMIC_INIT(0);
static enum handoff_mode req_mode;

static char burst_buf[TX_SAT_LINES * BURST_LINE_LEN + 1];

static void fill_lines(int count)
{
	size_t off = 0;

	for (int i = 0; i < count; i++) {
		int n = snprintf(
			burst_buf + off, sizeof(burst_buf) - off,
			"LINE:%02d:0123456789abcdef0123456789abcdef0123456789abcdef0123456\n",
			i);
		if (n > 0) {
			off += (size_t)n;
		}
	}
}

static void send_ready_tag(void)
{
	uart_put_raw((const char *)ready_tag, sizeof(ready_tag));
	uart_flush_output();
}

static int read_raw_bytes(uint8_t *buf, size_t len, int64_t deadline_ms)
{
	size_t pos = 0;

	while (pos < len) {
		int c = uart_getc();

		if (c >= 0) {
			buf[pos++] = (uint8_t)c;
			continue;
		}
		if (k_uptime_get() >= deadline_ms) {
			return -ETIMEDOUT;
		}
		k_msleep(1);
	}

	return 0;
}

static void echo_inverted_raw(void)
{
	uint8_t buf[HANDOFF_MAX_PAYLOAD];
	int64_t deadline = k_uptime_get() + HANDOFF_REQ_TIMEOUT_MS;
	uint8_t len;

	if (read_raw_bytes(&len, 1, deadline) < 0 || len == 0 ||
	    len > HANDOFF_MAX_PAYLOAD) {
		return;
	}

	if (read_raw_bytes(buf, len, deadline) < 0) {
		return;
	}

	for (size_t i = 0; i < len; i++) {
		buf[i] = (uint8_t)~buf[i];
	}

	uart_put_raw((const char *)buf, len);
	uart_flush_output();
}

static void tx_sat_thread_fn(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	while (true) {
		k_sem_take(&tx_sat_start_sem, K_FOREVER);
		cputs(CC_SYSTEM, burst_buf);
		k_sem_give(&tx_sat_done_sem);
	}
}

K_THREAD_DEFINE(tx_sat_thread, 1024, tx_sat_thread_fn, NULL, NULL, NULL, 6, 0,
		0);

static void handoff_worker_fn(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	while (true) {
		bool need_tx_sat_join = false;
		enum handoff_mode mode;

		k_sem_take(&worker_sem, K_FOREVER);
		mode = req_mode;
		k_msleep(HANDOFF_PROMPT_SETTLE_MS);

		if (mode == HANDOFF_MODE_TX_SAT) {
			fill_lines(TX_SAT_LINES);
			k_sem_reset(&tx_sat_done_sem);
			k_sem_give(&tx_sat_start_sem);
			need_tx_sat_join = true;
			k_msleep(10);
		} else if (mode == HANDOFF_MODE_RX_RACE) {
			fill_lines(RX_RACE_LINES);
			cputs(CC_SYSTEM, burst_buf);
		} else if (mode == HANDOFF_MODE_PRE_STOPPED) {
			shell_stop(get_ec_shell());
			printk("PRESTOP_READY\n");
			k_msleep(100);
		}

		if (uart_shell_stop() == 0) {
			if (need_tx_sat_join) {
				k_sem_take(&tx_sat_done_sem, K_SECONDS(2));
			}
			if (mode == HANDOFF_MODE_IDLE) {
				k_msleep(50);
			}

			send_ready_tag();

			if (mode == HANDOFF_MODE_OVERFLOW) {
				k_msleep(150);
				uart_clear_input();
				send_ready_tag();
			} else if (mode == HANDOFF_MODE_IDLE) {
				k_msleep(50);
			}

			echo_inverted_raw();
			uart_shell_start();
		} else if (need_tx_sat_join) {
			k_sem_take(&tx_sat_done_sem, K_SECONDS(2));
		}

		atomic_set(&worker_busy, 0);
	}
}

K_THREAD_DEFINE(handoff_worker, 2048, handoff_worker_fn, NULL, NULL, NULL, 5, 0,
		0);

static int cmd_handoff_run(const struct shell *sh, size_t argc, char **argv)
{
	static const struct {
		const char *name;
		enum handoff_mode mode;
	} modes[] = {
		{ "basic", HANDOFF_MODE_BASIC },
		{ "tx_sat", HANDOFF_MODE_TX_SAT },
		{ "rx_race", HANDOFF_MODE_RX_RACE },
		{ "pre_stopped", HANDOFF_MODE_PRE_STOPPED },
		{ "overflow", HANDOFF_MODE_OVERFLOW },
		{ "idle", HANDOFF_MODE_IDLE },
	};
	enum handoff_mode mode = HANDOFF_MODE_BASIC;
	bool found = false;

	ARG_UNUSED(argc);

	for (size_t i = 0; i < ARRAY_SIZE(modes); i++) {
		if (strcmp(argv[1], modes[i].name) == 0) {
			mode = modes[i].mode;
			found = true;
			break;
		}
	}

	if (!found) {
		shell_error(sh, "Unknown mode: %s", argv[1]);
		return -EINVAL;
	}

	if (!atomic_cas(&worker_busy, 0, 1)) {
		shell_error(sh, "Handoff busy");
		return -EBUSY;
	}

	req_mode = mode;
	k_sem_give(&worker_sem);
	return 0;
}

static int cmd_handoff_poison(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	shell_print(sh, "poison=%ld", (long)(atomic_inc(&poison_count) + 1));
	return 0;
}

static int cmd_handoff_poison_count(const struct shell *sh, size_t argc,
				    char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	shell_print(sh, "poison=%ld", (long)atomic_get(&poison_count));
	return 0;
}

/* clang-format off */
SHELL_STATIC_SUBCMD_SET_CREATE(handoff_cmds,
	SHELL_CMD_ARG(run, NULL, "Run handoff mode (<mode>)",
		      cmd_handoff_run, 2, 0),
	SHELL_CMD_ARG(poison, NULL, "Increment poison counter",
		      cmd_handoff_poison, 1, 0),
	SHELL_CMD_ARG(poison_count, NULL, "Print poison counter",
		      cmd_handoff_poison_count, 1, 0),
	SHELL_SUBCMD_SET_END);
/* clang-format on */

SHELL_CMD_REGISTER(handoff, &handoff_cmds, "Console UART handoff test commands",
		   NULL);
