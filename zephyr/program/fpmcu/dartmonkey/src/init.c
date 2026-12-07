/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "init.h"

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/pinctrl.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <common.h>
#include <gpio_signal.h>

LOG_MODULE_REGISTER(dartmonkey_init, LOG_LEVEL_INF);

PINCTRL_DT_DEV_CONFIG_DECLARE(DT_NODELABEL(spi4));
PINCTRL_DT_STATE_PINS_DEFINE(DT_PATH(zephyr_user), spi4_prod_default);
#ifdef CONFIG_PINCTRL_KEEP_SLEEP_STATE
PINCTRL_DT_STATE_PINS_DEFINE(DT_PATH(zephyr_user), spi4_prod_sleep);
#endif

static const struct pinctrl_state spi4_prod_states[] = {
	PINCTRL_DT_STATE_INIT(spi4_prod_default, PINCTRL_STATE_DEFAULT),
#ifdef CONFIG_PINCTRL_KEEP_SLEEP_STATE
	PINCTRL_DT_STATE_INIT(spi4_prod_sleep, PINCTRL_STATE_SLEEP),
#endif
};

#define DIV_HIGHSIDE_SETTLE_TIME_US 5

test_export_static bool checked_is_prod;
test_export_static bool is_board_prod = true;

bool is_board_prod_hw(void)
{
	if (checked_is_prod) {
		return is_board_prod;
	}

	checked_is_prod = true;

	const struct gpio_dt_spec *spi_sel = GPIO_DT_FROM_NODELABEL(fp_spi_sel);
	const struct gpio_dt_spec *highside =
		GPIO_DT_FROM_NODELABEL(div_highside);
	int ret;

	if (!gpio_is_ready_dt(spi_sel)) {
		LOG_ERR("SPI SEL GPIO device not ready");
		return is_board_prod;
	}

	if (!gpio_is_ready_dt(highside)) {
		LOG_ERR("DIV HIGHSIDE GPIO device not ready");
		return is_board_prod;
	}

	ret = gpio_pin_configure_dt(spi_sel, GPIO_INPUT | GPIO_PULL_UP);
	if (ret < 0) {
		return is_board_prod;
	}

	ret = gpio_pin_configure_dt(highside, GPIO_OUTPUT_HIGH);
	if (ret < 0) {
		gpio_pin_configure_dt(spi_sel, GPIO_DISCONNECTED);
		return is_board_prod;
	}

	k_busy_wait(DIV_HIGHSIDE_SETTLE_TIME_US);

	ret = gpio_pin_get_dt(spi_sel);

	/* Clean up: put spi_sel and highside in analog mode */
	gpio_pin_configure_dt(spi_sel, GPIO_DISCONNECTED);
	gpio_pin_configure_dt(highside, GPIO_DISCONNECTED);

	if (ret < 0) {
		LOG_ERR("SPI SEL GPIO could not be read");
		return is_board_prod;
	}

	/* PE1 == 0 -> Dev board, PE1 == 1 -> Production Hardware */
	is_board_prod = (bool)ret;
	LOG_INF("Detected hardware: %s",
		is_board_prod ? "Production" : "Dev board");

	return is_board_prod;
}

test_export_static int init_spi_select(void)
{
	int ret;

	if (!is_board_prod_hw()) {
		/*
		 * Default devicetree states are already for dev hardware
		 * (PE11-PE14). Disconnect production SPI4 pins (PE2, PE4-PE6)
		 * to analog mode in case early factory EC RO (v2.0.2887)
		 * configured them before sysjumping to RW.
		 */
		static const struct gpio_dt_spec spi4_prod_gpios[] = {
			DT_FOREACH_PROP_ELEM_SEP(DT_PATH(zephyr_user),
						 spi4_prod_gpios,
						 GPIO_DT_SPEC_GET_BY_IDX, (, ))
		};

		for (size_t i = 0; i < ARRAY_SIZE(spi4_prod_gpios); i++) {
			gpio_pin_configure_dt(&spi4_prod_gpios[i],
					      GPIO_DISCONNECTED);
		}

		return 0;
	}

	ret = pinctrl_update_states(
		PINCTRL_DT_DEV_CONFIG_GET(DT_NODELABEL(spi4)), spi4_prod_states,
		ARRAY_SIZE(spi4_prod_states));
	if (ret < 0) {
		LOG_ERR("Failed to update SPI4 pinctrl states: %d", ret);
	}

	return ret;
}
SYS_INIT(init_spi_select, POST_KERNEL, SPI_SELECT_INIT_PRIORITY);

BUILD_ASSERT(SPI_SELECT_INIT_PRIORITY > CONFIG_GPIO_INIT_PRIORITY,
	     "SPI select must initialize after GPIO controller drivers");
BUILD_ASSERT(SPI_SELECT_INIT_PRIORITY < CONFIG_SPI_INIT_PRIORITY,
	     "SPI select must initialize before SPI drivers");
BUILD_ASSERT(DT_PROP(DT_NODELABEL(fp_spi_sel), no_auto_init),
	     "fp_spi_sel must set no-auto-init to stay disconnected");
BUILD_ASSERT(DT_PROP(DT_NODELABEL(div_highside), no_auto_init),
	     "div_highside must set no-auto-init to stay disconnected");
