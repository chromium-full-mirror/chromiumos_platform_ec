/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "gpio_signal.h"

#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/ztest.h>

#include <ap_power/ap_power.h>
#include <ap_power/ap_power_events.h>

/*
 * Include the source directly so the static SYS_INIT handler and the event
 * handler can be called from the tests.
 */
#include "../../../program/ocelot/bianco/src/suspend_resume.c"

struct bianco_suspend_resume_fixture {
	const struct gpio_dt_spec *amp_mute_odl;
};

static void *bianco_suspend_resume_setup(void)
{
	static struct bianco_suspend_resume_fixture fixture;

	fixture.amp_mute_odl = GPIO_DT_FROM_NODELABEL(gpio_amp_mute_odl);

	return &fixture;
}

static void bianco_suspend_resume_before(void *data)
{
	struct bianco_suspend_resume_fixture *fixture = data;

	/* Start with the amplifier muted (AMP_MUTE_ODL asserted). */
	zassert_ok(gpio_pin_set_dt(fixture->amp_mute_odl, 0));
}

static void bianco_suspend_resume_after(void *data)
{
	struct bianco_suspend_resume_fixture *fixture = data;

	/* Don't leak a faked "not ready" port into the next test. */
	fixture->amp_mute_odl->port->state->initialized = true;
}

ZTEST_SUITE(bianco_suspend_resume, NULL, bianco_suspend_resume_setup,
	    bianco_suspend_resume_before, bianco_suspend_resume_after, NULL);

static int amp_mute_odl_level(struct bianco_suspend_resume_fixture *fixture)
{
	/* The GPIO emulator reports the physical level of the pin. */
	return gpio_emul_output_get(fixture->amp_mute_odl->port,
				    fixture->amp_mute_odl->pin);
}

ZTEST_F(bianco_suspend_resume, test_pre_init_deasserts_amp_mute)
{
	ap_power_ev_send_callbacks(AP_POWER_PRE_INIT);

	zassert_equal(amp_mute_odl_level(fixture), 1);
}

ZTEST_F(bianco_suspend_resume, test_startup_deasserts_amp_mute)
{
	ap_power_ev_send_callbacks(AP_POWER_STARTUP);

	zassert_equal(amp_mute_odl_level(fixture), 1);
}

ZTEST_F(bianco_suspend_resume, test_hard_off_asserts_amp_mute)
{
	zassert_ok(gpio_pin_set_dt(fixture->amp_mute_odl, 1));

	ap_power_ev_send_callbacks(AP_POWER_HARD_OFF);

	zassert_equal(amp_mute_odl_level(fixture), 0);
}

ZTEST_F(bianco_suspend_resume, test_power_cycle)
{
	ap_power_ev_send_callbacks(AP_POWER_STARTUP);
	zassert_equal(amp_mute_odl_level(fixture), 1);

	ap_power_ev_send_callbacks(AP_POWER_HARD_OFF);
	zassert_equal(amp_mute_odl_level(fixture), 0);
}

ZTEST_F(bianco_suspend_resume, test_other_events_are_ignored)
{
	struct ap_power_ev_data data = { .event = AP_POWER_RESUME };

	/* Not part of the registered mask; call the handler directly. */
	zassert_ok(gpio_pin_set_dt(fixture->amp_mute_odl, 0));
	bianco_power_event_handler(NULL, data);
	zassert_equal(amp_mute_odl_level(fixture), 0);

	zassert_ok(gpio_pin_set_dt(fixture->amp_mute_odl, 1));
	bianco_power_event_handler(NULL, data);
	zassert_equal(amp_mute_odl_level(fixture), 1);
}

ZTEST_F(bianco_suspend_resume, test_init_gpio_ready)
{
	zassert_ok(init_suspend_resume());
}

ZTEST_F(bianco_suspend_resume, test_init_gpio_not_ready)
{
	fixture->amp_mute_odl->port->state->initialized = false;

	zassert_equal(init_suspend_resume(), -EINVAL);
}
