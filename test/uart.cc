/* Copyright 2023 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

/** @brief Test functions declared in uart.h
 *
 */

#include "common.h"
#include "console.h"
#include "task.h"
#include "test_util.h"
#include "timer.h"
#include "uart.h"

#include <stddef.h>

test_static int test_uart_buffer_used(void)
{
	int32_t pre_test_buffer_used;
	int32_t delta_buffer_used;

	/* There's no direct way to verify the output character, but we can
	 * track the bytes written and */
	pre_test_buffer_used = uart_buffer_used();
	uart_tx_char_raw(NULL, (int)'a');
	delta_buffer_used = uart_buffer_used() - pre_test_buffer_used;
	TEST_EQ(delta_buffer_used, 1, "%d");

	uart_flush_output();
	TEST_EQ(uart_buffer_used(), 0, "%d");

	return EC_SUCCESS;
}

test_static int test_uart_buffer_empty(void)
{
	/* We don't know the state of the buffer now, so write a char and verify
	 * !empty */
	uart_tx_char_raw(NULL, (int)'a');
	TEST_ASSERT(!uart_buffer_empty());

	/* Now flush and ensure it is empty */
	uart_flush_output();
	TEST_ASSERT(uart_buffer_empty());

	return EC_SUCCESS;
}

test_static int test_uart_tx_char_raw_preserves_irq_state(void)
{
	int i;
	int rv;
	int used;
	int used_after_flush;
	bool full;
	bool irq_enabled;

	uart_flush_output();
	/*
	 * Busy-wait (without yielding to lower-priority tasks such as fp_task)
	 * for any trailing TX-complete (TC) interrupt to finish and disarm
	 * before filling tx_buf with interrupts enabled.
	 */
	udelay(500);
	TEST_ASSERT(is_interrupt_enabled());

	/* Enabled-IRQ normal and overflow paths leave IRQs enabled. */
	for (i = 0; i < CONFIG_UART_TX_BUF_SIZE - 1; i++) {
		int c = ((i & 63) == 63 || i == CONFIG_UART_TX_BUF_SIZE - 2) ?
				'\n' :
				'x';

		rv = uart_tx_char_raw(NULL, c);
		if (rv != 0 || !is_interrupt_enabled()) {
			irq_enabled = is_interrupt_enabled();
			if (!irq_enabled)
				interrupt_enable();
			uart_flush_output();
			ccputs("\n");
			uart_flush_output();
			TEST_ASSERT(rv == 0);
			TEST_ASSERT(irq_enabled);
		}
	}
	rv = uart_tx_char_raw(NULL, (int)'y');
	used = uart_buffer_used();
	full = uart_buffer_full();
	irq_enabled = is_interrupt_enabled();
	if (!irq_enabled)
		interrupt_enable();
	uart_flush_output();
	used_after_flush = uart_buffer_used();
	ccputs("\n");
	uart_flush_output();
	TEST_EQ(rv, 1, "%d");
	TEST_ASSERT(full);
	TEST_ASSERT(irq_enabled);
	TEST_EQ(used, CONFIG_UART_TX_BUF_SIZE - 1, "%d");
	TEST_EQ(used_after_flush, 0, "%d");

	/* Drain TEST_EQ pass logs before disabling interrupts. */
	uart_flush_output();

	/* Disabled-IRQ normal and overflow paths preserve disabled IRQs. */
	interrupt_disable();
	for (i = 0; i < CONFIG_UART_TX_BUF_SIZE - 1; i++) {
		int c = ((i & 63) == 63 || i == CONFIG_UART_TX_BUF_SIZE - 2) ?
				'\n' :
				'x';

		rv = uart_tx_char_raw(NULL, c);
		if (rv != 0 || is_interrupt_enabled()) {
			interrupt_enable();
			uart_flush_output();
			ccputs("\n");
			uart_flush_output();
			TEST_ASSERT(rv == 0);
			TEST_ASSERT(0);
		}
	}

	rv = uart_tx_char_raw(NULL, (int)'y');
	used = uart_buffer_used();
	full = uart_buffer_full();
	irq_enabled = is_interrupt_enabled();
	interrupt_enable();
	uart_flush_output();
	used_after_flush = uart_buffer_used();
	ccputs("\n");
	uart_flush_output();

	TEST_EQ(rv, 1, "%d");
	TEST_ASSERT(full);
	TEST_ASSERT(!irq_enabled);
	TEST_EQ(used, CONFIG_UART_TX_BUF_SIZE - 1, "%d");
	TEST_EQ(used_after_flush, 0, "%d");

	return EC_SUCCESS;
}

void run_test(int argc, const char **argv)
{
	test_reset();

	RUN_TEST(test_uart_buffer_used);
	RUN_TEST(test_uart_buffer_empty);
	RUN_TEST(test_uart_tx_char_raw_preserves_irq_state);

	test_print_result();
}
