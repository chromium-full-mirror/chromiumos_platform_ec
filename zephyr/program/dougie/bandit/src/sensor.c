/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "cros_cbi.h"
#include "driver/accel_bma4xx.h"
#include "driver/accel_da618.h"
#include "driver/accel_lis2dw12_public.h"
#include "gpio_signal.h"
#include "hooks.h"
#include "motionsense_sensors.h"

static void (*active_base_irq)(enum gpio_signal) = da618_interrupt;

void motion_interrupt(enum gpio_signal signal)
{
	active_base_irq(signal);
}

static void bandit_sensor_init(void)
{
	if (cros_cbi_ufsc_check_match(
		    CBI_UFSC_VALUE_ID(DT_NODELABEL(ufsc_base_sensor_bma422)))) {
		active_base_irq = bma4xx_interrupt;
	} else if (cros_cbi_ufsc_check_match(CBI_UFSC_VALUE_ID(
			   DT_NODELABEL(ufsc_base_sensor_lis2dw12)))) {
		active_base_irq = lis2dw12_interrupt;
	} else {
		active_base_irq = da618_interrupt;
	}

	motion_sensors_check_ufsc();
}
DECLARE_HOOK(HOOK_INIT, bandit_sensor_init, HOOK_PRIO_POST_I2C);
