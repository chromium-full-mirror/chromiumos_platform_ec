/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "charge_state.h"
#include "charger.h"
#include "chipset.h"
#include "cros_board_info.h"
#include "cros_cbi.h"
#include "driver/charger/isl9241.h"
#include "extpower.h"
#include "gpio.h"
#include "hooks.h"
#include "i2c.h"
#include "keyboard_8042_sharedlib.h"
#include "keyboard_config.h"
#include "keyboard_protocol.h"
#include "keyboard_raw.h"
#include "lid_switch.h"
#include "system.h"

#include <zephyr/devicetree.h>
#include <zephyr/drivers/pinctrl.h>

LOG_MODULE_REGISTER(hekla_board, LOG_LEVEL_INF);

PINCTRL_DT_DEFINE(DT_NODELABEL(uart0_wrapper));

// static void kb_layout_init(void)
// {
// 	if (cros_cbi_ufsc_check_match(
// 		    CBI_UFSC_VALUE_ID(DT_NODELABEL(ufsc_kb_canada)))) {
// 		/*
// 		 * Canadian French keyboard (US layout),
// 		 *   \| (key 45):     0x0061->0x61->0x56
// 		 *   r-ctrl (key 64): 0xe014->0x14->0x1d
// 		 * move key45 (row:2,col:7) to key64 (row:3,col:14)
// 		 */
// 		set_scancode_set2(3, 14, get_scancode_set2(2, 7));
// 		LOG_INF("CBI USFC: FW_KB_LAYOUT_US2");
// 	}
// }
// DECLARE_HOOK(HOOK_INIT, kb_layout_init, HOOK_PRIO_POST_FIRST);

static void bl_enable(void)
{
	if (lid_is_open() && !chipset_in_state(CHIPSET_STATE_ANY_OFF)) {
		gpio_pin_set_dt(GPIO_DT_FROM_NODELABEL(gpio_ec_edp_bl), true);
	} else {
		gpio_pin_set_dt(GPIO_DT_FROM_NODELABEL(gpio_ec_edp_bl), false);
	}
}
DECLARE_HOOK(HOOK_LID_CHANGE, bl_enable, HOOK_PRIO_DEFAULT);

/*
 * Called from cros_system_hibernate() with interrupts off, right before
 * sys_poweroff() enters ULPM. Switch the console UART pins to their sleep
 * pinctrl state (GPIO input; TX with weak internal pull-up, Schmitt trigger
 * preserved) so the EC does not drive the UART lines while entering ULPM.
 */
__override void board_hibernate_late(void)
{
	int ret;

	ret = pinctrl_apply_state(
		PINCTRL_DT_DEV_CONFIG_GET(DT_NODELABEL(uart0_wrapper)),
		PINCTRL_STATE_SLEEP);
	if (ret != 0) {
		LOG_ERR("Failed to apply UART sleep pinctrl: %d", ret);
	}
}
