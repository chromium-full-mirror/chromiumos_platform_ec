/* Copyright 2024 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "system.h"

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/clock_control/stm32_clock_control.h>
#include <zephyr/drivers/reset.h>
#include <zephyr/dt-bindings/reset/stm32h7_reset.h>
#include <zephyr/fff.h>
#include <zephyr/ztest.h>

#include <cmsis_core.h>

FAKE_VOID_FUNC(LL_TIM_DisableCounter, void *);
FAKE_VALUE_FUNC(int, stm32_clock_control_off, const struct device *,
		clock_control_subsys_t);
FAKE_VALUE_FUNC(int, stm32_reset_line_toggle, const struct device *, uint32_t);
FAKE_VOID_FUNC(__disable_irq);
FAKE_VOID_FUNC(__set_BASEPRI, uint32_t);
FAKE_VOID_FUNC(__DSB);
FAKE_VOID_FUNC(__ISB);
FAKE_VOID_FUNC(SCB_DisableDCache);
FAKE_VOID_FUNC(SCB_DisableICache);

static struct reset_driver_api stm32_reset_api = {
	.line_toggle = stm32_reset_line_toggle,
};

static struct clock_control_driver_api stm32_clock_control_api = {
	.off = stm32_clock_control_off,
};

DEVICE_DT_DEFINE(DT_NODELABEL(rctl), NULL, NULL, NULL, NULL, PRE_KERNEL_1, 0,
		 &stm32_reset_api);

DEVICE_DT_DEFINE(STM32_CLOCK_CONTROL_NODE, NULL, NULL, NULL, NULL, PRE_KERNEL_1,
		 0, &stm32_clock_control_api);

static void *ec_quirks_setup(void)
{
	RESET_FAKE(stm32_reset_line_toggle);
	RESET_FAKE(__disable_irq);
	RESET_FAKE(__set_BASEPRI);
	RESET_FAKE(__DSB);
	RESET_FAKE(__ISB);
	RESET_FAKE(SCB_DisableDCache);

	return NULL;
}

ZTEST_SUITE(ec_quirks, NULL, ec_quirks_setup, NULL, NULL, NULL);

ZTEST(ec_quirks, test_chip_pre_system_jump)
{
	chip_pre_system_jump();

	zassert_equal(stm32_reset_line_toggle_fake.call_count, 3,
		      "Timers and UARTs should be reset");

	zassert_equal(stm32_reset_line_toggle_fake.arg0_history[0],
		      DEVICE_DT_GET(DT_NODELABEL(rctl)));
	zassert_equal(stm32_reset_line_toggle_fake.arg1_history[0],
		      STM32_RESET(APB1L, 0U),
		      "TIM2 reset line toggle mismatch");

	zassert_equal(stm32_reset_line_toggle_fake.arg0_history[1],
		      DEVICE_DT_GET(DT_NODELABEL(rctl)));
	zassert_equal(stm32_reset_line_toggle_fake.arg1_history[1],
		      STM32_RESET(APB2, 4U),
		      "USART1 reset line toggle mismatch");

	zassert_equal(stm32_reset_line_toggle_fake.arg0_history[2],
		      DEVICE_DT_GET(DT_NODELABEL(rctl)));
	zassert_equal(stm32_reset_line_toggle_fake.arg1_history[2],
		      STM32_RESET(APB1L, 9U),
		      "LPTIM1 reset line toggle mismatch");

	zassert_equal(__disable_irq_fake.call_count, 1);
	zassert_equal(__set_BASEPRI_fake.call_count, 1);
	zassert_equal(__set_BASEPRI_fake.arg0_history[0], 0);
	zassert_equal(__DSB_fake.call_count, 1);
	zassert_equal(__ISB_fake.call_count, 1);
	zassert_equal(SCB_DisableDCache_fake.call_count, 1);
}

ZTEST(ec_quirks, test_tim2)
{
	zassert_equal(LL_TIM_DisableCounter_fake.arg0_history[0],
		      (void *)DT_REG_ADDR(DT_NODELABEL(timers2)));
	zassert_equal(stm32_clock_control_off_fake.arg0_history[0],
		      DEVICE_DT_GET(STM32_CLOCK_CONTROL_NODE));
}
