/* Copyright 2014 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

/* Watchdog driver */

#include "clock.h"
#include "common.h"
#include "console.h"
#include "gpio.h"
#include "hooks.h"
#include "hwtimer_chip.h"
#include "registers.h"
#include "system_chip.h"
#include "task.h"
#include "timer.h"
#include "util.h"
#include "watchdog.h"

/* WDCNT value for watchdog period */
#define WDCNT_VALUE \
	((CONFIG_WATCHDOG_PERIOD_MS * INT_32K_CLOCK) / (1024 * 1000))

void watchdog_init_warning_timer(void)
{
	/* init watchdog timer first */
	init_hw_timer(ITIM_WDG_NO, ITIM_SOURCE_CLOCK_32K);

	/*
	 * prescaler to TIMER_TICK
	 * Ttick_unit = (PRE_8+1) * T32k
	 * PRE_8 = (Ttick_unit/T32K) - 1
	 * Unit: 1 msec
	 */
	NPCX_ITPRE(ITIM_WDG_NO) =
		DIV_ROUND_NEAREST(1000 * INT_32K_CLOCK, SECOND) - 1;

	/* Event module disable */
	CLEAR_BIT(NPCX_ITCTS(ITIM_WDG_NO), NPCX_ITCTS_ITEN);
	/* ITIM count down : event expired */
	NPCX_ITCNT(ITIM_WDG_NO) = CONFIG_AUX_TIMER_PERIOD_MS;
	/* Event module enable */
	SET_BIT(NPCX_ITCTS(ITIM_WDG_NO), NPCX_ITCTS_ITEN);
	/* Clear pending interrupt before enabling */
	task_clear_pending_irq(ITIM_INT(ITIM_WDG_NO));
	/* Enable interrupt of ITIM */
	task_enable_irq(ITIM_INT(ITIM_WDG_NO));
}

static volatile timestamp_t last_watchdog_touch;
void watchdog_stop_and_unlock(void)
{
	/*
	 * Ensure we have waited at least 3 watchdog ticks since touching WD
	 * timer. 3 / (32768 / 1024) HZ = 93.75ms
	 */
	while (time_since32(last_watchdog_touch) < (100 * MSEC))
		continue;

	NPCX_WDSDM = 0x87;
	NPCX_WDSDM = 0x61;
	NPCX_WDSDM = 0x63;

	/* Wait for WD to stop running */
	while (IS_BIT_SET(NPCX_T0CSR, NPCX_T0CSR_WD_RUN))
		;
}

static void touch_watchdog_count(void)
{
	NPCX_WDSDM = 0x5C;
	last_watchdog_touch = get_time();
}

enum wdg_reload_state {
	WDG_RELOAD_IDLE,
	WDG_RELOAD_DISABLING,
	WDG_RELOAD_ENABLING,
};

static volatile enum wdg_reload_state wdg_reload_state;
static volatile uint32_t wdg_reload_gen;

void __keep watchdog_check(uint32_t excep_lr, uint32_t excep_sp)
{
#ifdef CONFIG_TASK_PROFILING
	/*
	 * Perform IRQ profiling accounting. This is normally done by
	 * DECLARE_IRQ(), but we are not using that for ITIM_WDG_NO.
	 */
	task_start_irq_handler((void *)excep_lr);
#endif

	/* Clear timeout status for event */
	SET_BIT(NPCX_ITCTS(ITIM_WDG_NO), NPCX_ITCTS_TO_STS);

	/* Print panic info */
	watchdog_trace(excep_lr, excep_sp);
}

/* ISR for watchdog warning naked will keep SP & LR */
void IRQ_HANDLER(ITIM_INT(ITIM_WDG_NO))(void) __attribute__((naked));
void IRQ_HANDLER(ITIM_INT(ITIM_WDG_NO))(void)
{
	/* Naked call so we can extract raw LR and SP */
	asm volatile("mov r0, lr\n"
		     "mov r1, sp\n"
		     /* Must push registers in pairs to keep 64-bit aligned
		      * stack for ARM EABI.  This also conveninently saves
		      * R0=LR so we can pass it to task_resched_if_needed. */
		     "push {r0, lr}\n"
		     "bl watchdog_check\n"
		     "pop {r0, lr}\n"
		     "b task_resched_if_needed\n");
}
const struct irq_priority __keep IRQ_PRIORITY(ITIM_INT(ITIM_WDG_NO))
	__attribute__((section(".rodata.irqprio"))) = { ITIM_INT(ITIM_WDG_NO),
							0 };
/* put the watchdog at the highest priority */

void chip_watchdog_reload(void)
{
	uint32_t key;
	uint32_t start_gen;

	/*
	 * Advance the warning-timer reload cooperatively across tasks and
	 * interrupts so PRIMASK is only held around short state transitions
	 * rather than across the 32 kHz ITEN synchronizer waits, while
	 * preventing a preempting caller from leaving another caller spinning
	 * forever on ITEN.
	 */
	key = irq_lock();
	start_gen = wdg_reload_gen;
	if (wdg_reload_state == WDG_RELOAD_IDLE) {
		/*
		 * Disable warning timer interrupt and ensure NVIC masks it
		 * before irq_unlock() so watchdog_check() cannot RMW ITEN back
		 * to 1 while disabling (ARM AN321 section 4.6).
		 */
		task_disable_irq(ITIM_INT(ITIM_WDG_NO));
		asm volatile("dsb; isb" ::: "memory");
		CLEAR_BIT(NPCX_ITCTS(ITIM_WDG_NO), NPCX_ITCTS_ITEN);
		wdg_reload_state = WDG_RELOAD_DISABLING;
	}
	irq_unlock(key);

	while (wdg_reload_gen == start_gen) {
		if (wdg_reload_state == WDG_RELOAD_DISABLING) {
			if (IS_BIT_SET(NPCX_ITCTS(ITIM_WDG_NO),
				       NPCX_ITCTS_ITEN))
				continue;

			key = irq_lock();
			if (wdg_reload_gen == start_gen &&
			    wdg_reload_state == WDG_RELOAD_DISABLING &&
			    !IS_BIT_SET(NPCX_ITCTS(ITIM_WDG_NO),
					NPCX_ITCTS_ITEN)) {
				/* Reload warning timer count and re-enable */
				NPCX_ITCNT(ITIM_WDG_NO) =
					CONFIG_AUX_TIMER_PERIOD_MS;
				SET_BIT(NPCX_ITCTS(ITIM_WDG_NO),
					NPCX_ITCTS_ITEN);
				wdg_reload_state = WDG_RELOAD_ENABLING;
			}
			irq_unlock(key);
		} else if (wdg_reload_state == WDG_RELOAD_ENABLING) {
			if (!IS_BIT_SET(NPCX_ITCTS(ITIM_WDG_NO),
					NPCX_ITCTS_ITEN))
				continue;

			key = irq_lock();
			if (wdg_reload_gen == start_gen &&
			    wdg_reload_state == WDG_RELOAD_ENABLING &&
			    IS_BIT_SET(NPCX_ITCTS(ITIM_WDG_NO),
				       NPCX_ITCTS_ITEN)) {
#if 1 /* mark this for testing watchdog */
				/* Touch watchdog & reset software counter */
				touch_watchdog_count();
#endif
				wdg_reload_state = WDG_RELOAD_IDLE;
				wdg_reload_gen++;
				/* Clear any pending warning IRQ before
				 * re-enabling */
				task_clear_pending_irq(ITIM_INT(ITIM_WDG_NO));
				task_enable_irq(ITIM_INT(ITIM_WDG_NO));
			}
			irq_unlock(key);
		}
	}
}

int watchdog_init(void)
{
#if SUPPORT_WDG
	const uint32_t pre_wdcnt = WDCNT_VALUE;

	/* Touch watchdog before init if it is already running */
	if (IS_BIT_SET(NPCX_T0CSR, NPCX_T0CSR_WD_RUN))
		touch_watchdog_count();

	/* Keep prescaler ratio timer0 clock to 1:1024 */
	NPCX_TWCP = 0x0A;

	/* Clear watchdog reset status initially*/
	SET_BIT(NPCX_T0CSR, NPCX_T0CSR_WDRST_STS);

	/* Reset TWCFG */
	NPCX_TWCFG = 0;
	/* Watchdog touch by writing 5Ch to WDSDM */
	SET_BIT(NPCX_TWCFG, NPCX_TWCFG_WDSDME);
	/* Select T0IN clock as watchdog prescaler clock */
	SET_BIT(NPCX_TWCFG, NPCX_TWCFG_WDCT0I);
	/* Disable early touch functionality */
	SET_BIT(NPCX_T0CSR, NPCX_T0CSR_TESDIS);

	/*
	 * Calculate and set WDCNT initial reload value and T0OUT timeout
	 * period
	 * When WDCNT counts down to 0: generate watchdog reset
	 */
	if (pre_wdcnt <= 255) {
		/* Keep prescaler ratio watchdog clock to 1:1 */
		NPCX_WDCP = 0;
		NPCX_WDCNT = pre_wdcnt;
	} else {
		uint8_t wdcp;
		uint8_t pre_scal;

		pre_scal = DIV_ROUND_UP(pre_wdcnt, 255);

		/*
		 * Find the smallest power of 2 greater than or equal to the
		 * prescaler
		 */
		wdcp = __fls(pre_scal - 1) + 1;
		pre_scal = 1 << wdcp;

		NPCX_WDCP = wdcp;
		NPCX_WDCNT = pre_wdcnt / pre_scal;
	}

	/* Disable interrupt */
	interrupt_disable();
	/* Reload TWDT0/WDCNT */
	SET_BIT(NPCX_T0CSR, NPCX_T0CSR_RST);
	/* Wait for timer is loaded and restart */
	while (IS_BIT_SET(NPCX_T0CSR, NPCX_T0CSR_RST))
		;
	/* Enable interrupt */
	interrupt_enable();

	/* Init watchdog warning timer */
	watchdog_init_warning_timer();
#endif
	return EC_SUCCESS;
}
