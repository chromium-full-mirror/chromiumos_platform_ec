/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "battery.h"
#include "charge_manager.h"
#include "charge_state.h"
#include "charger.h"
#include "chipset.h"
#include "console.h"
#include "driver/charger/isl923x.h"
#include "extpower.h"
#include "gpio.h"
#include "hooks.h"
#include "i2c.h"
#include "util.h"

#include <zephyr/drivers/gpio.h>

#define CPRINTS(format, args...) cprints(CC_THERMAL, format, ##args)

/* Battery 1st-level SW OCP is 13.15A (min): assert at 95%, release at 80%. */
#define PROCHOT_ASSERT_CURRENT_MA 12490
#define PROCHOT_RELEASE_CURRENT_MA 10520
#define PROCHOT_AVG_SAMPLES 5
#define PROCHOT_SAMPLE_MS 500

#define DC_PROCHOT_REG_VALUE 0x1B00

#define AC_PROCHOT_RATE_NUM 27
#define AC_PROCHOT_RATE_DEN 20
#define AC_PROCHOT_RETRY_MS 500

static int sample_buf[PROCHOT_AVG_SAMPLES];
static int sample_sum;
static uint8_t sample_idx;
static uint8_t sample_cnt;

static bool prochot_asserted;

static uint8_t ac_retry_cnt;
static int ac_prochot_ma = -1;

static void set_prochot(bool assert)
{
	if (assert == prochot_asserted)
		return;

	gpio_pin_set_dt(GPIO_DT_FROM_NODELABEL(gpio_prochot_odl),
			assert ? 0 : 1);
	prochot_asserted = assert;
	CPRINTS("%s prochot", assert ? "Assert" : "Release");
}

static void dc_prochot_init_register(void)
{
	int rv;

	rv = i2c_write16(chg_chips[CHARGER_SOLO].i2c_port,
			 chg_chips[CHARGER_SOLO].i2c_addr_flags,
			 ISL923X_REG_PROCHOT_DC, DC_PROCHOT_REG_VALUE);
	if (rv)
		CPRINTS("Failed to set DC prochot register");
}

DECLARE_HOOK(HOOK_INIT, dc_prochot_init_register, HOOK_PRIO_DEFAULT);

static void reset_samples(void)
{
	sample_sum = 0;
	sample_idx = 0;
	sample_cnt = 0;
}

static void add_sample(int current_ma)
{
	if (sample_cnt == PROCHOT_AVG_SAMPLES)
		sample_sum -= sample_buf[sample_idx];
	else
		sample_cnt++;

	sample_buf[sample_idx] = current_ma;
	sample_sum += current_ma;
	sample_idx = (sample_idx + 1) % PROCHOT_AVG_SAMPLES;
}

static void update_dc_prochot(void);
DECLARE_DEFERRED(update_dc_prochot);

static void update_dc_prochot(void)
{
	const struct batt_params *batt = charger_current_battery_params();
	int avg_ma;

	if (!chipset_in_state(CHIPSET_STATE_ON) || extpower_is_present() ||
	    batt->is_present != BP_YES) {
		reset_samples();
		set_prochot(false);
	} else if (batt->flags & BATT_FLAG_BAD_CURRENT) {
		reset_samples();
	} else {
		add_sample(-batt->current);

		if (sample_cnt == PROCHOT_AVG_SAMPLES) {
			avg_ma = sample_sum / PROCHOT_AVG_SAMPLES;

			if (!prochot_asserted &&
			    avg_ma >= PROCHOT_ASSERT_CURRENT_MA)
				set_prochot(true);
			else if (prochot_asserted &&
				 avg_ma < PROCHOT_RELEASE_CURRENT_MA)
				set_prochot(false);
		}
	}

	hook_call_deferred(&update_dc_prochot_data,
			   PROCHOT_SAMPLE_MS * USEC_PER_MSEC);
}

static void start_dc_prochot(void)
{
	hook_call_deferred(&update_dc_prochot_data,
			   PROCHOT_SAMPLE_MS * USEC_PER_MSEC);
}
DECLARE_HOOK(HOOK_CHIPSET_STARTUP, start_dc_prochot, HOOK_PRIO_DEFAULT);
DECLARE_HOOK(HOOK_CHIPSET_RESUME, start_dc_prochot, HOOK_PRIO_DEFAULT);

static void stop_dc_prochot(void)
{
	reset_samples();
	set_prochot(false);
	hook_call_deferred(&update_dc_prochot_data, -1);
}
DECLARE_HOOK(HOOK_CHIPSET_SUSPEND, stop_dc_prochot, HOOK_PRIO_DEFAULT);
DECLARE_HOOK(HOOK_CHIPSET_SHUTDOWN, stop_dc_prochot, HOOK_PRIO_DEFAULT);

static void update_ac_prochot(void);
DECLARE_DEFERRED(update_ac_prochot);

static int ac_prochot_adapter_current_ma(int port)
{
	int cur_ma = charge_manager_get_pd_current_uncapped();
	int adapter_mw;

	if (cur_ma <= 0)
		cur_ma = charge_manager_get_available_current(
			charge_manager_get_supplier(), port);
	if (cur_ma <= 0)
		return 0;

	adapter_mw =
		(cur_ma / 10) * (charge_manager_get_charger_voltage() / 100);
	if (adapter_mw >= 65000)
		return 3250;
	if (adapter_mw < 15000)
		return 0;

	return cur_ma;
}

static void update_ac_prochot(void)
{
	int port = charge_manager_get_active_charge_port();
	int cur_ma;
	int prochot_ma;

	if (port == CHARGE_PORT_NONE) {
		if (!extpower_is_present()) {
			ac_retry_cnt = 0;
			return;
		}

		if (ac_retry_cnt < 10) {
			ac_retry_cnt++;
			hook_call_deferred(&update_ac_prochot_data,
					   AC_PROCHOT_RETRY_MS * USEC_PER_MSEC);
		}
		return;
	}

	cur_ma = ac_prochot_adapter_current_ma(port);
	if (cur_ma <= 0)
		return;

	ac_retry_cnt = 0;

	prochot_ma = cur_ma * AC_PROCHOT_RATE_NUM / AC_PROCHOT_RATE_DEN;

	if (prochot_ma > ISL923X_AC_PROCHOT_CURRENT_MAX)
		prochot_ma = ISL923X_AC_PROCHOT_CURRENT_MAX;

	if (prochot_ma == ac_prochot_ma)
		return;
	ac_prochot_ma = prochot_ma;

	CPRINTS("AC prochot %d mA (adapter %d mA)", prochot_ma, cur_ma);
	if (isl923x_set_ac_prochot(CHARGER_SOLO, prochot_ma))
		CPRINTS("Failed to set AC prochot");
}
DECLARE_HOOK(HOOK_POWER_SUPPLY_CHANGE, update_ac_prochot, HOOK_PRIO_DEFAULT);

static void ac_prochot_ac_change(void)
{
	ac_retry_cnt = 0;
	ac_prochot_ma = -1;
	dc_prochot_init_register();
	hook_call_deferred(&update_ac_prochot_data, 100 * USEC_PER_MSEC);
}
DECLARE_HOOK(HOOK_AC_CHANGE, ac_prochot_ac_change, HOOK_PRIO_DEFAULT);

static void ac_prochot_init(void)
{
	hook_call_deferred(&update_ac_prochot_data, 2000 * USEC_PER_MSEC);
}
DECLARE_HOOK(HOOK_INIT, ac_prochot_init, HOOK_PRIO_DEFAULT);
