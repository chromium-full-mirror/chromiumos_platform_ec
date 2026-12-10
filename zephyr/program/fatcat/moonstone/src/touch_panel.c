/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */
#include "gpio/gpio.h"
#include "gpio/gpio_int.h"
#include "hooks.h"
#include "lid_switch.h"

#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/irq.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

#include <ap_power/ap_power.h>

LOG_MODULE_REGISTER(moonstone_touch, LOG_LEVEL_INF);

/* touch panel power sequence control */

#define TOUCH_ENABLE_DELAY_MS 10

static atomic_t last_bl_state;

static void touch_log_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	LOG_INF("soc_edp_bl_en: %d", (int)atomic_get(&last_bl_state));
}
static K_WORK_DEFINE(touch_log_work, touch_log_work_handler);

static void touch_enable_expiry(struct k_timer *timer)
{
	unsigned int key = irq_lock();

	ARG_UNUSED(timer);

	if (lid_is_open() &&
	    gpio_pin_get_dt(GPIO_DT_FROM_NODELABEL(gpio_soc_edp_bl_en)) > 0) {
		gpio_pin_set_dt(GPIO_DT_FROM_NODELABEL(gpio_ec_touch_en), 1);
	}

	irq_unlock(key);
}
static K_TIMER_DEFINE(touch_enable_timer, touch_enable_expiry, NULL);

static void touch_disable(void)
{
	unsigned int key = irq_lock();

	k_timer_stop(&touch_enable_timer);
	gpio_pin_set_dt(GPIO_DT_FROM_NODELABEL(gpio_ec_touch_en), 0);

	irq_unlock(key);
}

/* Called on AP S3 -> S5 and S5 -> G3 transitions */
static void touch_enable_event_handler(struct ap_power_ev_callback *cb,
				       struct ap_power_ev_data data)
{
	ARG_UNUSED(cb);
	ARG_UNUSED(data);

	touch_disable();
}
AP_POWER_EVENT_CALLBACK_DEFINE(touch_enable_event_handler, AP_POWER_SHUTDOWN,
			       AP_POWER_HARD_OFF);

static void soc_edp_bl_interrupt(const struct device *device,
				 struct gpio_callback *callback,
				 gpio_port_pins_t pins)
{
	unsigned int key = irq_lock();
	int state;

	ARG_UNUSED(device);
	ARG_UNUSED(callback);
	ARG_UNUSED(pins);

	state = gpio_pin_get_dt(GPIO_DT_FROM_NODELABEL(gpio_soc_edp_bl_en));

	if (state > 0 && lid_is_open()) {
		k_timer_start(&touch_enable_timer,
			      K_MSEC(TOUCH_ENABLE_DELAY_MS), K_NO_WAIT);
	} else {
		touch_disable();
	}

	atomic_set(&last_bl_state, state);
	irq_unlock(key);

	k_work_submit(&touch_log_work);
}

static void touch_lid_change(void)
{
	unsigned int key = irq_lock();

	if (!lid_is_open()) {
		touch_disable();
		irq_unlock(key);
		return;
	}

	if (gpio_pin_get_dt(GPIO_DT_FROM_NODELABEL(gpio_soc_edp_bl_en)) > 0) {
		k_timer_start(&touch_enable_timer,
			      K_MSEC(TOUCH_ENABLE_DELAY_MS), K_NO_WAIT);
	}

	irq_unlock(key);
}
/*
 * Run before common/backlight_lid.c's update_backlight() (HOOK_PRIO_DEFAULT) so
 * gpio_ec_touch_en is cleared before GPIO_ENABLE_BACKLIGHT drops on lid close.
 */
DECLARE_HOOK(HOOK_LID_CHANGE, touch_lid_change, HOOK_PRIO_PRE_DEFAULT);

static void touch_enable_init(void)
{
	static struct gpio_callback cb;
	const struct gpio_dt_spec *const toggle_gpio =
		GPIO_DT_FROM_NODELABEL(gpio_soc_edp_bl_en);
	int rv;

	gpio_init_callback(&cb, soc_edp_bl_interrupt, BIT(toggle_gpio->pin));
	gpio_add_callback(toggle_gpio->port, &cb);

	rv = gpio_pin_interrupt_configure_dt(toggle_gpio, GPIO_INT_EDGE_BOTH);
	__ASSERT(rv == 0,
		 "touch panel interrupt configuration returned error %d", rv);
	/*
	 * Run the touch_panel handler once to ensure output is in sync.
	 * Synchronization against concurrent interrupts is handled internally
	 * by soc_edp_bl_interrupt().
	 */
	soc_edp_bl_interrupt(toggle_gpio->port, &cb, BIT(toggle_gpio->pin));
}
/*
 * Run after common/lid_switch.c's lid_init() (HOOK_PRIO_INIT_LID) so
 * lid_is_open() reflects the initial lid state during output synchronization.
 */
DECLARE_HOOK(HOOK_INIT, touch_enable_init, HOOK_PRIO_POST_LID);
