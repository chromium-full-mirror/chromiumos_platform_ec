/* Copyright 2023 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "clock.h"
#include "common.h"

#ifdef CONFIG_SOC_SERIES_STM32H7X
#include <zephyr/drivers/clock_control/stm32_clock_control.h>
#include <zephyr/drivers/timer/system_timer.h>
#include <zephyr/kernel.h>
#include <zephyr/pm/policy.h>

#include <stm32_ll_pwr.h>
#include <stm32_ll_rcc.h>
#include <stm32_ll_utils.h>

#define PLL_DIV_M DT_PROP(DT_NODELABEL(pll), div_m)
#define PLL_MUL_N DT_PROP(DT_NODELABEL(pll), mul_n)
#define PLL_DIV_P DT_PROP(DT_NODELABEL(pll), div_p)

#define HSI_FREQ ((1ULL * STM32_HSI_FREQ) / (STM32_HSI_DIVISOR))

#define REF_CK_FREQ ((HSI_FREQ) / (PLL_DIV_M))
#define VCO_CK_FREQ ((REF_CK_FREQ) * (PLL_MUL_N))
#define PLL_FREQ ((VCO_CK_FREQ) / (PLL_DIV_P))

#define VCOH_MIN_FREQ \
	DT_PROP_BY_IDX(STM32_CLOCK_CONTROL_NODE, st_vcoh_frequency_range, 0)
#define VCOH_MAX_FREQ \
	DT_PROP_BY_IDX(STM32_CLOCK_CONTROL_NODE, st_vcoh_frequency_range, 1)

BUILD_ASSERT(DT_NODE_HAS_PROP(DT_NODELABEL(pll), div_p),
	     "PLL's div_p must be defined: pll1_p_ck powers SYSCLK");

BUILD_ASSERT(DT_SAME_NODE(DT_CLOCKS_CTLR(DT_NODELABEL(pll)),
			  DT_NODELABEL(clk_hsi)),
	     "Only HSI is supported as PLL1 clock source");

BUILD_ASSERT(
	!DT_NODE_HAS_PROP(DT_NODELABEL(pll), fracn),
	"Fractional mode requires different VCO CK calculation and is unsupported!");

BUILD_ASSERT(
	IN_RANGE(REF_CK_FREQ, MHZ(8), MHZ(16)),
	"Input reference clock must fall in 8-16 MHz range to fit wide-range VCO, VCOH");

BUILD_ASSERT(
	IN_RANGE(VCO_CK_FREQ, VCOH_MIN_FREQ, VCOH_MAX_FREQ),
	"VCO CK must fall in the VCOH range configured by the rcc node in dts");

#define RCC_AHB_DIV_(v) LL_RCC_AHB_DIV_##v
#define RCC_AHB_PRESCALER(v) RCC_AHB_DIV_(v)

#define PLL_RCC_AHB_DIV_2 2

static K_SEM_DEFINE(fast_cpu_lock, 1, 1);

static void disable_unused_pll_outputs(void)
{
	/*
	 * RM0433 Rev. 8, Sec 8.5.5, Note:
	 * "To insure an optimal behavior of the PLL when one of the
	 * post-divider (DIVP, DIVQ or DIVR) is not used, the application shall
	 * set the enable bit (DIVyEN) as well as the corresponding post-divider
	 * bits (DIVP, DIVQ or DIVR) to ‘0’. If the above rules are not
	 * respected, the PLL output frequency is not guaranteed."
	 */
	LL_RCC_PLL1Q_Disable();
	LL_RCC_PLL1_SetQ(1);
	LL_RCC_PLL1R_Disable();
	LL_RCC_PLL1_SetR(1);

	LL_RCC_PLL2P_Disable();
	LL_RCC_PLL2Q_Disable();
	LL_RCC_PLL2R_Disable();

	LL_RCC_PLL3P_Disable();
	LL_RCC_PLL3Q_Disable();
	LL_RCC_PLL3R_Disable();
}

static void configure_pll1(void)
{
	LL_RCC_PLL1_SetM(PLL_DIV_M);

	LL_RCC_PLL1_SetVCOInputRange(LL_RCC_PLLINPUTRANGE_8_16);
	LL_RCC_PLL1_SetVCOOutputRange(LL_RCC_PLLVCORANGE_WIDE);

	LL_RCC_PLL1_SetN(PLL_MUL_N);

	LL_RCC_PLL1_SetP(PLL_DIV_P);
	LL_RCC_PLL1P_Enable();
}

static void pll_enable(void)
{
	/* Ensure the PLL is disabled before writing its registers */
	LL_RCC_PLL1_Disable();
	while (LL_RCC_PLL1_IsReady() != 0U) {
	}

	/*
	 * RM0433 Rev. 8, Sec 8.7.12:
	 * Reset value of RCC_PLLCFGR is 0x01FF0000, which makes all PLL outputs
	 * enabled by default.
	 *
	 * When no PLLs are enabled in dts, the upstream clock control driver
	 * handles that reset value by setting the PLL source to none, gating
	 * the input clock to the PLLs. However, since the PLL source is set to
	 * HSI below, all unused PLL outputs need to be disabled manually to
	 * prevent them from wasting power.
	 */
	disable_unused_pll_outputs();

	/*
	 * RM0433 Rev. 8, Sec. 8.5.7:
	 * "The content of the RCC registers is not altered except for PLL1ON,
	 * PLL2ON, PLL3ON, HSEON and HSI48ON which are set to ‘0’."
	 *
	 * It _should_ be enough to configure the registers below once but since
	 * the clock control driver initializes on every wake-up, set them
	 * unconditionally to remove any implicit dependencies on the upstream
	 * implementation of that init function.
	 */
	LL_RCC_PLL_SetSource(LL_RCC_PLLSOURCE_HSI);
	configure_pll1();

	LL_RCC_PLL1_Enable();
	while (LL_RCC_PLL1_IsReady() != 1U) {
	}
}

test_mockable void clock_enable_module(enum module_id module, int enable)
{
	if (module != MODULE_FAST_CPU) {
		return;
	}

	/*
	 * Lock to prevent preemptions of the sequence of register writes
	 * below and guarantee consistent hardware state.
	 *
	 * Note that it's unnecessary to prevent higher priority threads from
	 * disabling fast CPU mode still needed by lower priority contexts.
	 * This synchronization is handled by ScopedFastCpu class. All calls to
	 * clock_enable_module() are executed from the inside of that class.
	 */
	k_sem_take(&fast_cpu_lock, K_FOREVER);

	if (enable) {
		/*
		 * 1) scale voltage to VOS1
		 * 2) enable PLL1
		 * 3) set AHB prescaler and APB prescalers
		 * 4) increase flash latency
		 * 5) switch SYSCLK to PLL1
		 */

		pm_policy_state_lock_get(PM_STATE_SUSPEND_TO_IDLE,
					 PM_ALL_SUBSTATES);

		/*
		 * Do _not_ lock RCC via a hardware semaphore. It's only needed
		 * on dual-core STM32H7 and Dartmonkey runs on the single-core
		 * STM32H743VI.
		 */

		LL_PWR_SetRegulVoltageScaling(LL_PWR_REGU_VOLTAGE_SCALE1);
		while (LL_PWR_IsActiveFlag_VOS() == 0) {
		}

		/*
		 * Configure and enable PLL1.
		 */
		pll_enable();

		/* Set HPRE to 2 so that the AHB frequency is 200 MHz, the
		 * maximum allowed frequency according to STM32H7 Reference
		 * Manual RM0433, Table 60. */
		LL_RCC_SetAHBPrescaler(RCC_AHB_PRESCALER(PLL_RCC_AHB_DIV_2));

		/* APB prescalers are set to 1, resulting in 200 MHz at VOS1.
		 * According to RM0433, Table 60, the maximum allowed APB
		 * frequency at VOS1 is 120 MHz. Set all APB prescalers to 2.*/
		LL_RCC_SetAPB1Prescaler(LL_RCC_APB1_DIV_2);
		LL_RCC_SetAPB2Prescaler(LL_RCC_APB2_DIV_2);
		LL_RCC_SetAPB3Prescaler(LL_RCC_APB3_DIV_2);
		LL_RCC_SetAPB4Prescaler(LL_RCC_APB4_DIV_2);

		/*
		 * When enabling fast CPU, the clock frequency increases, which
		 * necessitates increasing the number of flash wait states.
		 * Set the flash latency before changing the system clock to
		 * avoid a time window when the flash latency would be too low
		 * for the new, faster clock.
		 */
		LL_SetFlashLatency(PLL_FREQ / PLL_RCC_AHB_DIV_2);

		/* Set PLL1 as System Clock Source */
		LL_RCC_SetSysClkSource(LL_RCC_SYS_CLKSOURCE_PLL1);
		while (LL_RCC_GetSysClkSource() !=
		       LL_RCC_SYS_CLKSOURCE_STATUS_PLL1) {
		}

		LL_SetSystemCoreClock(PLL_FREQ);
	} else {
		/*
		 * 1) switch SYSCLK to HSI
		 * 2) set AHB prescaler and APB prescalers
		 * 3) disable PLL1
		 * 4) scale voltage down to VOS3
		 * 5) decrease flash latency
		 */

		/* Enable HSI if not enabled */
		if (LL_RCC_HSI_IsReady() != 1) {
			/* Enable HSI */
			LL_RCC_HSI_Enable();
			while (LL_RCC_HSI_IsReady() != 1) {
				/* Wait for HSI ready */
			}
		}

		LL_RCC_SetSysClkSource(LL_RCC_SYS_CLKSOURCE_HSI);
		while (LL_RCC_GetSysClkSource() !=
		       LL_RCC_SYS_CLKSOURCE_STATUS_HSI) {
		}

		LL_RCC_SetAHBPrescaler(RCC_AHB_PRESCALER(STM32_HPRE));

		LL_RCC_SetAPB1Prescaler(LL_RCC_APB1_DIV_1);
		LL_RCC_SetAPB2Prescaler(LL_RCC_APB2_DIV_1);
		LL_RCC_SetAPB3Prescaler(LL_RCC_APB3_DIV_1);
		LL_RCC_SetAPB4Prescaler(LL_RCC_APB4_DIV_1);

		LL_RCC_PLL1_Disable();

		LL_PWR_SetRegulVoltageScaling(LL_PWR_REGU_VOLTAGE_SCALE3);
		while (LL_PWR_IsActiveFlag_VOS() == 0) {
		}

		LL_SetFlashLatency(HSI_FREQ / STM32_HPRE);

		LL_SetSystemCoreClock(HSI_FREQ);

		pm_policy_state_lock_put(PM_STATE_SUSPEND_TO_IDLE,
					 PM_ALL_SUBSTATES);
	}

	k_sem_give(&fast_cpu_lock);
}

#else
test_mockable void clock_enable_module(enum module_id module, int enable)
{
}
#endif
