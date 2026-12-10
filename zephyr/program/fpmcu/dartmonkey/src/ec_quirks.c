/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "system.h"

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/clock_control/stm32_clock_control.h>
#include <zephyr/drivers/reset.h>
#include <zephyr/drivers/timer/system_timer.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>

#include <cmsis_core.h>
#include <stm32h7xx_ll_tim.h>

#define RESET_PERIPHERAL(idx) \
	reset_line_toggle_dt(&(struct reset_dt_spec)RESET_DT_SPEC_GET(idx));

#define TIMER2_NODE DT_NODELABEL(timers2)

#define LPTIM1_IS_SYSTEM_TIMER                                      \
	COND_CODE_1(DT_HAS_CHOSEN(zephyr_system_timer),             \
		    (DT_SAME_NODE(DT_NODELABEL(lptim1),             \
				  DT_CHOSEN(zephyr_system_timer))), \
		    (0))

void chip_pre_system_jump(void)
{
	/* Reset timers and UARTs to the defaults. */
	DT_FOREACH_STATUS_OKAY(st_stm32_timers, RESET_PERIPHERAL);
	DT_FOREACH_STATUS_OKAY(st_stm32_uart, RESET_PERIPHERAL);

	/*
	 * Disable system clock because it's unused in EC.
	 */
#if LPTIM1_IS_SYSTEM_TIMER
	/* LPTIM1 */
	RESET_PERIPHERAL(DT_NODELABEL(lptim1));
#else
	/* Cortex-M Systick */
	sys_clock_disable();
#endif

	/*
	 * Legacy EC only uses PRIMASK for interrupt masking and does not
	 * clear BASEPRI in its reset handler. Mask PRIMASK and clear
	 * BASEPRI before jumping so Legacy EC enters init.S with
	 * PRIMASK=1 and BASEPRI=0.
	 */
	__disable_irq();
	__set_BASEPRI(0);
	__DSB();
	__ISB();

	/*
	 * Clean and disable caches before jumping to Legacy EC, which expects
	 * caches to be disabled on entry (matching Legacy EC's
	 * cpu_disable_caches() sysjump hook).
	 */
#if defined(CONFIG_DCACHE)
	SCB_DisableDCache();
#endif
#if defined(CONFIG_ICACHE)
	SCB_DisableICache();
#endif
}

/*
 * Old FPMCU RO (EC based) uses TIM2 to measure system uptime and schedule
 * tasks. Zephyr uses different counter for these purposes, so disable it.
 */
static int disable_tim2(void)
{
	struct stm32_pclken pclken = { .bus = DT_CLOCKS_CELL(TIMER2_NODE, bus),
				       .enr = DT_CLOCKS_CELL(TIMER2_NODE,
							     bits) };
	LL_TIM_DisableCounter((TIM_TypeDef *)(DT_REG_ADDR(TIMER2_NODE)));
	irq_disable(DT_IRQN(TIMER2_NODE));

	clock_control_off(DEVICE_DT_GET(STM32_CLOCK_CONTROL_NODE),
			  (clock_control_subsys_t)&pclken);

	return 0;
}
SYS_INIT(disable_tim2, POST_KERNEL, CONFIG_APPLICATION_INIT_PRIORITY);
