/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

/*
 * hekla custom fan control: single fan, rpm closed loop, 8-level fan curve
 * from fan.dtsi.  The CBI UFSC thermal-fan bit selects the table
 * (0 = dantehorus, 1 = nero; nero reuses the dantehorus table until its
 * parameters are provided).
 *
 * The level is de-bounced with a 5 s hold in both directions, and the rpm
 * target is ramped with the rate locked when a transition starts:
 *   difference <=  500 rpm ->  50 rpm/s
 *   difference <=  800 rpm -> 100 rpm/s
 *   difference <= 1000 rpm -> 150 rpm/s
 *   difference  > 1000 rpm -> 200 rpm/s
 */

#include "chipset.h"
#include "common.h"
#include "console.h"
#include "cros_cbi.h"
#include "fan.h"
#include "hooks.h"
#include "temp_sensor/temp_sensor.h"
#include "thermal.h"
#include "util.h"

#define CPRINTS(format, args...) cprints(CC_THERMAL, format, ##args)

#define TEMP_PCORE TEMP_SENSOR_ID(DT_NODELABEL(temp_pcore))
#define TEMP_VCCGT TEMP_SENSOR_ID(DT_NODELABEL(temp_vccgt))

BUILD_ASSERT(TEMP_PCORE == 3 && TEMP_VCCGT == 4,
	     "fan table order doesn't match named-temp-sensors");

/* The sensor doesn't take part in this trigger/release point */
#define TEMP_UNUSED 0xff

/* Ignore samples outside this range (sensor read failure leaves garbage) */
#define TEMP_VALID_MIN (-40)
#define TEMP_VALID_MAX 125

/*
 * Thermal spec de-bounce: the fan must keep asking for the same direction for
 * this many 1s samples before the new level is applied.  Only the direction is
 * latched, so a temperature ramp that keeps raising the target does not restart
 * the counter (that would delay the fan for many seconds while it is heating
 * up); a single level change behaves exactly the same.
 */
#define FAN_TRIP_DWELL_COUNT 5
#define FAN_RELEASE_DWELL_COUNT 5

/*
 * Table width comes from the dtsi rows: only the sensor columns the table
 * actually uses are listed there (up to TSR4, index 4), so trailing sensors
 * need no 0xff padding.  All rows must have the same width, enforced below.
 */
#define FAN_TABLE_WIDTH                                                    \
	DT_PROP_LEN(DT_CHILD(DT_NODELABEL(fan_steps_dantehorus), level_0), \
		    temp_on)

BUILD_ASSERT(FAN_TABLE_WIDTH > TEMP_VCCGT,
	     "fan table must cover temp_pcore and temp_vccgt");

struct fan_step {
	uint8_t on[FAN_TABLE_WIDTH];
	uint8_t off[FAN_TABLE_WIDTH];
	/* Fan speed target per fan, rpm */
	uint16_t rpm[FAN_CH_COUNT];
};

#define FAN_TABLE_ENTRY(nd)                     \
	{                                       \
		.on = DT_PROP(nd, temp_on),     \
		.off = DT_PROP(nd, temp_off),   \
		.rpm = DT_PROP(nd, rpm_target), \
	},

/* Dantehorus: CBI UFSC oem-1bit-field-0 (dword 3 bit 31) = 0, the default */
static const struct fan_step fan_steps_dantehorus[] = { DT_FOREACH_CHILD(
	DT_NODELABEL(fan_steps_dantehorus), FAN_TABLE_ENTRY) };

BUILD_ASSERT(ARRAY_SIZE(fan_steps_dantehorus) > 1,
	     "fan table must have at least two levels");

#define ASSERT_ROW_WIDTH(nd)                                               \
	BUILD_ASSERT(DT_PROP_LEN(nd, temp_on) == FAN_TABLE_WIDTH &&        \
			     DT_PROP_LEN(nd, temp_off) == FAN_TABLE_WIDTH, \
		     "all fan table rows must have the same width");
DT_FOREACH_CHILD(DT_NODELABEL(fan_steps_dantehorus), ASSERT_ROW_WIDTH);

/* Active table, selected from the UFSC oem-1bit-field-0 bit */
static const struct fan_step *fan_steps;
static int fan_num_levels;
static bool fan_config_selected;

static void fan_select_config(void)
{
	fan_config_selected = true;

	/*
	 * Nero has no dedicated table yet, so both configurations use the
	 * dantehorus table until the nero parameters are provided.
	 */
	fan_steps = fan_steps_dantehorus;
	fan_num_levels = ARRAY_SIZE(fan_steps_dantehorus);

	if (cros_cbi_ufsc_check_match(
		    CBI_UFSC_VALUE_ID(DT_NODELABEL(ufsc_ec_thermal_14inch))))
		CPRINTS("fan config: dantehorus (UFSC oem bit31 = 0)");
	else
		CPRINTS("fan config: nero (UFSC oem bit31 = 1), "
			"using dantehorus table");
}

/*
 * Speed ramp: the fan is moved toward the table target at a rate selected by
 * the size of the transition and locked when the transition starts.
 * The fan control hook runs at 1 Hz, so one step per second is one rpm/s.
 */
#define FAN_RAMP_RATE_50 50
#define FAN_RAMP_RATE_100 100
#define FAN_RAMP_RATE_150 150
#define FAN_RAMP_RATE_200 200

/* Starting speed of the fan; it spins up to this speed before ramping to the
 * table target.  Kept in sync with the DTS rpm-start value.
 */
#define FAN_START_RPM DT_PROP(DT_PATH(fans, fan_0), rpm_start)

/* Current level and the pending (de-bounced) level change */
static int current_level;
static int pending_dir;
static int pending_count;
static bool first_sample = true;

/* Speed ramp state */
static int ramp_rpm;
static int ramp_target;
static int ramp_rate;
/* First sample after boot/resume applies the table result without ramping */
static bool ramp_sync = true;

static bool temp_is_valid(int temp_c)
{
	return temp_c >= TEMP_VALID_MIN && temp_c <= TEMP_VALID_MAX;
}

/* Rate locked for a transition of the given rpm difference */
static int fan_ramp_rate(int delta)
{
	if (delta <= 500)
		return FAN_RAMP_RATE_50;

	if (delta <= 800)
		return FAN_RAMP_RATE_100;

	if (delta <= 1000)
		return FAN_RAMP_RATE_150;

	return FAN_RAMP_RATE_200;
}

/* Move the commanded rpm toward the target without overshooting it */
static int fan_ramp_step(int from, int to, int step)
{
	if (from < to)
		return (from + step < to) ? from + step : to;

	return (from - step > to) ? from - step : to;
}

/* Step up when any used sensor reaches this level's trigger point */
static bool fan_should_step_up(int level, const int *temp)
{
	for (int i = 0; i < FAN_TABLE_WIDTH; i++) {
		int trigger = fan_steps[level].on[i];
		int reading = temp[i];

		/* Fail safe: a failed sample counts as hot */
		if (trigger != TEMP_UNUSED &&
		    (!temp_is_valid(reading) || reading >= trigger))
			return true;
	}

	return false;
}

/* Every used sensor must be below its release point to step down */
static bool fan_should_step_down(int level, const int *temp)
{
	for (int i = 0; i < FAN_TABLE_WIDTH; i++) {
		int release = fan_steps[level].off[i];
		int reading = temp[i];

		/* A failed sample blocks the step down, never reduce cooling */
		if (release != TEMP_UNUSED &&
		    (!temp_is_valid(reading) || reading >= release))
			return false;
	}

	return true;
}

/*
 * Jump straight to the level the table asks for instead of walking one level
 * per sample: the table is a threshold table, so at 58 C the fan belongs at
 * the highest level immediately, not several seconds later.  Inside the
 * hysteresis band neither loop moves, so the current level is kept.
 */
static int level_after(int level, const int *temp)
{
	int want = level;

	while (want < fan_num_levels - 1 && fan_should_step_up(want, temp))
		want++;

	while (want > 0 && fan_should_step_down(want, temp))
		want--;

	return want;
}

static void apply_level(int level, const int *temp)
{
	if (level != current_level)
		CPRINTS("fan level %d -> %d (pcore %d C, vccgt %d C)",
			current_level, level, temp[TEMP_PCORE],
			temp[TEMP_VCCGT]);

	current_level = level;
	pending_dir = 0;
	pending_count = 0;
}

static int settle_level(const int *temp)
{
	int want = level_after(current_level, temp);
	int dir;
	int dwell;

	/* First sample after boot/resume: apply the table result at once */
	if (first_sample) {
		first_sample = false;
		apply_level(want, temp);
		return current_level;
	}

	dir = (want > current_level) ? 1 : ((want < current_level) ? -1 : 0);

	if (dir == 0) {
		pending_dir = 0;
		pending_count = 0;
		return current_level;
	}

	if (dir != pending_dir) {
		pending_dir = dir;
		pending_count = 0;
	}

	dwell = (dir > 0) ? FAN_TRIP_DWELL_COUNT : FAN_RELEASE_DWELL_COUNT;
	if (++pending_count >= dwell)
		apply_level(want, temp);

	return current_level;
}

static void fan_level_reset(void)
{
	current_level = 0;
	pending_dir = 0;
	pending_count = 0;
	first_sample = true;
	ramp_rpm = 0;
	ramp_target = 0;
	ramp_rate = 0;
	ramp_sync = true;
}
DECLARE_HOOK(HOOK_CHIPSET_RESUME, fan_level_reset, HOOK_PRIO_DEFAULT);
DECLARE_HOOK(HOOK_CHIPSET_RESET, fan_level_reset, HOOK_PRIO_DEFAULT);

void board_override_fan_control(int fan, int *temp)
{
	int target;

	/* Select the fan table from the UFSC bit on the first pass */
	if (!fan_config_selected)
		fan_select_config();

	/*
	 * In common/fan.c pwm_fan_stop() will turn off fan
	 * when chipset suspend or shutdown.
	 */
	if (!chipset_in_state(CHIPSET_STATE_ON)) {
		/* S0ix keeps the last rpm, restart cleanly on the next tick */
		fan_level_reset();
		return;
	}

	fan_set_rpm_mode(fan, 1);

	target = fan_steps[settle_level(temp)].rpm[fan];

	/* FAN OFF: stop at once instead of ramping down */
	if (target == 0) {
		ramp_rpm = 0;
		ramp_target = 0;
		ramp_sync = false;
		fan_set_rpm_target(fan, 0);
		return;
	}

	/* First sample after boot/resume: apply the table result at once */
	if (ramp_sync) {
		ramp_sync = false;
		ramp_rpm = target;
		ramp_target = target;
	}

	/* Lock the rate when a new transition starts.  A stopped fan starts the
	 * transition from 0 rpm, so the rate covers the whole distance.
	 */
	if (target != ramp_target) {
		int delta = target - ramp_rpm;

		if (delta < 0)
			delta = -delta;

		ramp_target = target;
		ramp_rate = fan_ramp_rate(delta);
		CPRINTS("fan ramp %d -> %d rpm (%d rpm/s)", ramp_rpm,
			ramp_target, ramp_rate);
	}

	/*
	 * Spin up to the starting speed before the ramp takes over: ramp_rpm is
	 * read back by fan_ramp_step() below, so from standstill the first
	 * command is FAN_START_RPM plus one step (1800 rpm).
	 */
	if (ramp_rpm == 0)
		ramp_rpm = FAN_START_RPM;

	ramp_rpm = fan_ramp_step(ramp_rpm, ramp_target, ramp_rate);
	fan_set_rpm_target(fan, ramp_rpm);
}
