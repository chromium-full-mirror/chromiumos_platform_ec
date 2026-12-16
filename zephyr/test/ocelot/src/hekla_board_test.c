/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "chipset.h"
#include "gpio.h"
#include "hooks.h"
#include "system.h"

#include <errno.h>

#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/drivers/pinctrl.h>
#include <zephyr/fff.h>
#include <zephyr/ztest.h>

FAKE_VALUE_FUNC(int, lid_is_open);
FAKE_VALUE_FUNC(int, chipset_in_state, int);
FAKE_VALUE_FUNC(int, pinctrl_configure_pins, const pinctrl_soc_pin_t *, uint8_t,
		uintptr_t);

static const pinctrl_soc_pin_t expected_uart_sleep_pins[] = {
	DT_DEP_ORD(DT_NODELABEL(uart_rx_sleep_gpio113)),
	DT_DEP_ORD(DT_NODELABEL(uart_tx_sleep_gpio114)),
};

ZTEST(hekla_board, test_backlight_follows_lid_and_chipset)
{
	const struct gpio_dt_spec *bl = GPIO_DT_FROM_NODELABEL(gpio_ec_edp_bl);

	/* Lid open and chipset running: backlight on. */
	lid_is_open_fake.return_val = 1;
	chipset_in_state_fake.return_val = 0;
	hook_notify(HOOK_LID_CHANGE);
	zassert_equal(gpio_emul_output_get(bl->port, bl->pin), 1);
	zassert_equal(lid_is_open_fake.call_count, 1);
	zassert_equal(chipset_in_state_fake.call_count, 1);

	/* Chipset off: backlight off. */
	chipset_in_state_fake.return_val = CHIPSET_STATE_ANY_OFF;
	hook_notify(HOOK_LID_CHANGE);
	zassert_equal(gpio_emul_output_get(bl->port, bl->pin), 0);

	/* Lid closed: backlight off. */
	lid_is_open_fake.return_val = 0;
	chipset_in_state_fake.return_val = 0;
	hook_notify(HOOK_LID_CHANGE);
	zassert_equal(gpio_emul_output_get(bl->port, bl->pin), 0);
}

ZTEST(hekla_board, test_hibernate_late_applies_uart_sleep_pinctrl)
{
	board_hibernate_late();

	zassert_equal(pinctrl_configure_pins_fake.call_count, 1);
	zassert_equal(pinctrl_configure_pins_fake.arg1_val,
		      ARRAY_SIZE(expected_uart_sleep_pins));
	zassert_mem_equal(pinctrl_configure_pins_fake.arg0_val,
			  expected_uart_sleep_pins,
			  sizeof(expected_uart_sleep_pins));
}

ZTEST(hekla_board, test_hibernate_late_handles_pinctrl_error)
{
	pinctrl_configure_pins_fake.return_val = -EIO;

	board_hibernate_late();

	zassert_equal(pinctrl_configure_pins_fake.call_count, 1);
}

static void hekla_board_before(void *fixture)
{
	ARG_UNUSED(fixture);

	RESET_FAKE(lid_is_open);
	RESET_FAKE(chipset_in_state);
	RESET_FAKE(pinctrl_configure_pins);
	lid_is_open_fake.return_val = 1;
	chipset_in_state_fake.return_val = 0;
	pinctrl_configure_pins_fake.return_val = 0;
}

ZTEST_SUITE(hekla_board, NULL, NULL, hekla_board_before, NULL, NULL);
