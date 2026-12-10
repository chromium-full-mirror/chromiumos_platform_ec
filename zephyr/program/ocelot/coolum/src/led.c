/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "chipset.h"
#include "hooks.h"
#include "led_common.h"
#include "led_onoff_states.h"
#include "lid_switch.h"
#include "util.h"

#include <zephyr/drivers/pwm.h>

#include <ap_power/ap_power.h>

/* Power LED is driven by PWM2 channel 0 on GPA2 */
static const struct pwm_dt_spec power_led_pwm =
	PWM_DT_SPEC_GET(DT_NODELABEL(pwm_power_led));

static void power_led_update(void)
{
	bool lid_closed_in_suspend =
		!lid_is_open() && chipset_in_state(CHIPSET_STATE_ANY_SUSPEND);

	if (lid_closed_in_suspend) {
		/* Stop the policy engine and force the LED off */
		led_auto_control(EC_LED_ID_POWER_LED, 0);
		pwm_set_pulse_dt(&power_led_pwm, 0);
	} else {
		led_auto_control(EC_LED_ID_POWER_LED, 1);
	}
}

static void power_led_change(void)
{
	power_led_update();
}
DECLARE_HOOK(HOOK_LID_CHANGE, power_led_change, HOOK_PRIO_DEFAULT);
DECLARE_HOOK(HOOK_CHIPSET_SUSPEND, power_led_change, HOOK_PRIO_DEFAULT);
DECLARE_HOOK(HOOK_CHIPSET_RESUME, power_led_change, HOOK_PRIO_DEFAULT);
