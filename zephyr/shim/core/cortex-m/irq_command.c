/* Copyright 2022 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "console.h"

#ifdef CONFIG_CPU_CORTEX_M
#include <cmsis_core.h>
#else
#ifndef CONFIG_NUM_IRQS
#define CONFIG_NUM_IRQS 32
#endif
uint32_t __get_IPSR(void);
#endif

/* IRQ counters */
int irq_count[CONFIG_NUM_IRQS];

void sys_trace_isr_enter_user(void)
{
	/* read the exception number */
	uint32_t irq = __get_IPSR() - 16;

	__ASSERT(irq < CONFIG_NUM_IRQS, "Invalid IRQ number");

	irq_count[irq]++;
}

static int command_irq(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	for (int i = 0; i < CONFIG_NUM_IRQS; i++) {
		if (irq_count[i])
			shell_print(sh, "  IRQ %d: %d", i, irq_count[i]);
	}

	return 0;
}
SHELL_CMD_REGISTER(irq, NULL, "List irq counters", command_irq);
