/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "hooks.h"
#include "init.h"

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/pm/policy.h>

LOG_MODULE_REGISTER(dartmonkey_power, LOG_LEVEL_INF);

static struct k_work slp_event_work;
static struct gpio_callback slp_event_callback;
static struct gpio_callback slp_alt_event_callback;
static const struct gpio_dt_spec *slp_alt;

/** @brief Checks if the AP is active.
 *
 * Falls back to true if any of the input pins' state cannot be read.
 */
static bool is_ap_s0(void)
{
	/*
	 * Behavior:
	 * AP Active  (ex. Intel S0):   SLP_L is 1
	 * AP Suspend (ex. Intel S0ix): SLP_L is 0
	 * The alternative SLP_ALT_L should be pulled high at all the times.
	 *
	 * Legacy Intel behavior:
	 * in S3:   SLP_ALT_L is 0 and SLP_L is X.
	 * in S0ix: SLP_ALT_L is X and SLP_L is 0.
	 * in S0:   SLP_ALT_L is 1 and SLP_L is 1.
	 * in S5/G3, the FP MCU should not be running.
	 */
	int slp_alt_l_state = gpio_pin_get_dt(slp_alt);
	int slp_l_state = gpio_pin_get_dt(GPIO_DT_FROM_NODELABEL(slp_l));

	if (slp_alt_l_state < 0) {
		LOG_ERR("Couldn't read the state of SLP_ALT_L pin!");
		return true;
	}

	if (slp_l_state < 0) {
		LOG_ERR("Couldn't read the state of SLP_L pin!");
		return true;
	}

	return slp_alt_l_state && slp_l_state;
}

static void slp_event_handler(struct k_work *work)
{
	static bool suspend_allowed = true;

	if (is_ap_s0()) { /* AP is S0 */
		if (suspend_allowed) {
			pm_policy_state_lock_get(PM_STATE_SUSPEND_TO_IDLE,
						 PM_ALL_SUBSTATES);
			suspend_allowed = false;
		}
		/* Added for compatibility with CrosEC, even if there are no
		 * consumers for this signal.
		 */
		hook_notify(HOOK_CHIPSET_RESUME);
	} else { /* AP is suspend/S0ix/S3 */
		hook_notify(HOOK_CHIPSET_SUSPEND);
		if (!suspend_allowed) {
			pm_policy_state_lock_put(PM_STATE_SUSPEND_TO_IDLE,
						 PM_ALL_SUBSTATES);
			suspend_allowed = true;
		}
	}
}

static void slp_event_isr(const struct device *port, struct gpio_callback *cb,
			  gpio_port_pins_t pins)
{
	/* Use k_work to call hook_notify */
	k_work_submit(&slp_event_work);
}

static int slp_event_init(void)
{
	const struct gpio_dt_spec *unused_slp_alt;

	if (is_board_prod_hw()) {
		slp_alt = GPIO_DT_FROM_NODELABEL(slp_alt_l);
		unused_slp_alt = GPIO_DT_FROM_NODELABEL(slp_alt_dev_l);
	} else {
		slp_alt = GPIO_DT_FROM_NODELABEL(slp_alt_dev_l);
		unused_slp_alt = GPIO_DT_FROM_NODELABEL(slp_alt_l);
	}

	gpio_pin_configure_dt(slp_alt, GPIO_INPUT);

	/*
	 * Ensure the unused variant's SLP_ALT pin has interrupts disabled and
	 * is placed in analog (disconnected) mode, including after a sysjump
	 * from legacy EC RO which configures PA11 as an input with interrupts.
	 */
	gpio_pin_interrupt_configure_dt(unused_slp_alt, GPIO_INT_DISABLE);
	gpio_pin_configure_dt(unused_slp_alt, GPIO_DISCONNECTED);

	k_work_init(&slp_event_work, slp_event_handler);

	/* Enable and configure interrupts for both sleep pins */
	gpio_init_callback(&slp_event_callback, slp_event_isr,
			   BIT(GPIO_DT_FROM_NODELABEL(slp_l)->pin));
	gpio_add_callback_dt(GPIO_DT_FROM_NODELABEL(slp_l),
			     &slp_event_callback);
	gpio_pin_interrupt_configure_dt(GPIO_DT_FROM_NODELABEL(slp_l),
					GPIO_INT_EDGE_BOTH);

	gpio_init_callback(&slp_alt_event_callback, slp_event_isr,
			   BIT(slp_alt->pin));
	gpio_add_callback_dt(slp_alt, &slp_alt_event_callback);
	gpio_pin_interrupt_configure_dt(slp_alt, GPIO_INT_EDGE_BOTH);

	/* Get init state of the sleep pins */
	k_work_submit(&slp_event_work);

	return 0;
}
SYS_INIT(slp_event_init, POST_KERNEL, CONFIG_APPLICATION_INIT_PRIORITY);

BUILD_ASSERT(DT_PROP(DT_NODELABEL(slp_alt_l), no_auto_init),
	     "slp_alt_l must set no-auto-init to avoid configuring unused pin");
BUILD_ASSERT(
	DT_PROP(DT_NODELABEL(slp_alt_dev_l), no_auto_init),
	"slp_alt_dev_l must set no-auto-init to avoid configuring unused pin");
