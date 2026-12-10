/* Copyright 2021 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef PLATFORM_EC_ZEPHYR_SHIM_INCLUDE_CPU_H_
#define PLATFORM_EC_ZEPHYR_SHIM_INCLUDE_CPU_H_

/* Do nothing for Zephyr */
static inline void cpu_init(void)
{
}

/*
 * Mask PRIMASK, clear BASEPRI, and synchronize pipelines on ARM Cortex-M.
 * Used before deep-sleep WFI and sysjump booter or target entry.
 */
#define CORTEX_M_DISABLE_IRQ_CLEAR_BASEPRI() \
	do {                                 \
		__disable_irq();             \
		__set_BASEPRI(0);            \
		__DSB();                     \
		__ISB();                     \
	} while (0)

#endif /* PLATFORM_EC_ZEPHYR_SHIM_INCLUDE_CPU_H_ */
