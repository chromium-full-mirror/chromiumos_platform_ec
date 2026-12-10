/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "chipset.h"
#include "common.h"
#include "console.h"
#include "fan.h"
#include "temp_sensor/temp_sensor.h"
#include "thermal.h"
#include "timer.h"
#include "util.h"

#define CPRINTS(format, args...) cprints(CC_THERMAL, format, ##args)

#define TEMP_VR TEMP_SENSOR_ID(DT_NODELABEL(temp_sensor_vr))
#define TEMP_CPU TEMP_SENSOR_ID(DT_NODELABEL(temp_sensor_cpu))
#define TEMP_AMBIENT TEMP_SENSOR_ID(DT_NODELABEL(temp_sensor_ambient))

BUILD_ASSERT(TEMP_VR == 2 && TEMP_CPU == 3 && TEMP_AMBIENT == 4,
	     "fan table order doesn't match named-temp-sensors");

/* The sensor doesn't take part in this trigger/release point */
#define TEMP_UNUSED 0xff

/* Ignore samples outside this range (sensor read failure leaves garbage). */
#define TEMP_VALID_MIN (-40)
#define TEMP_VALID_MAX 125

struct fan_step {
	uint8_t on[TEMP_SENSOR_COUNT];
	uint8_t off[TEMP_SENSOR_COUNT];
	/* Fan rpm */
	uint16_t rpm[FAN_CH_COUNT];
};

#define FAN_TABLE_ENTRY(nd)                     \
	{                                       \
		.on = DT_PROP(nd, temp_on),     \
		.off = DT_PROP(nd, temp_off),   \
		.rpm = DT_PROP(nd, rpm_target), \
	},

static const struct fan_step fan_step_table[] = { DT_FOREACH_CHILD(
	DT_NODELABEL(fan_steps), FAN_TABLE_ENTRY) };

#define NUM_FAN_LEVELS ARRAY_SIZE(fan_step_table)

BUILD_ASSERT(NUM_FAN_LEVELS > 1, "fan table must have at least two levels");

static bool temp_is_valid(int t)
{
	return t >= TEMP_VALID_MIN && t <= TEMP_VALID_MAX;
}

/* Any used sensor reaching its trigger point is enough to step up */
static bool fan_should_step_up(int level, const int *temp)
{
	for (int i = 0; i < TEMP_SENSOR_COUNT; i++) {
		int on = fan_step_table[level].on[i];

		/* A failed sample never triggers a step up */
		if (on != TEMP_UNUSED && temp_is_valid(temp[i]) &&
		    temp[i] >= on)
			return true;
	}

	return false;
}

/* Every used sensor must be below its release point to step down */
static bool fan_should_step_down(int level, const int *temp)
{
	for (int i = 0; i < TEMP_SENSOR_COUNT; i++) {
		int off = fan_step_table[level].off[i];

		if (off == TEMP_UNUSED)
			continue;

		/* A failed sample blocks the step down, never reduce cooling */
		if (!temp_is_valid(temp[i]) || temp[i] >= off)
			return false;
	}

	return true;
}

/* Thermal spec de-bounce: a new level must hold for 4 one-second samples. */
#define FAN_DWELL_COUNT 4

/* The table is walked once per second, however many fans ask for a level. */
#define LEVEL_SAMPLE_US USEC_PER_SEC

static int current_level;
static int pending_level = -1;
static int pending_count;
static timestamp_t next_sample;

/*
 * Jump straight to the level the table asks for instead of walking one level
 * per sample: the table is a threshold table, so at 60 C the fan belongs at
 * level 6 immediately, not 6 s later.  Inside the hysteresis band neither
 * loop moves, so the current level is kept.
 */
static int level_after(int level, const int *temp)
{
	int want = level;

	while (want < NUM_FAN_LEVELS - 1 && fan_should_step_up(want, temp))
		want++;

	while (want > 0 && fan_should_step_down(want, temp))
		want--;

	return want;
}

static int fan_table_to_rpm(int fan, int *temp)
{
	timestamp_t now = get_time();
	int want;

	/* Walk the table once per second, no matter how many fans ask. */
	if (!timestamp_expired(next_sample, &now))
		return fan_step_table[current_level].rpm[fan];
	next_sample.val = now.val + LEVEL_SAMPLE_US;

	want = level_after(current_level, temp);

	if (want != pending_level) {
		pending_level = want;
		pending_count = 1;
	} else if (++pending_count >= FAN_DWELL_COUNT) {
		pending_count = 0;

		if (want != current_level) {
			CPRINTS("fan level %d -> %d (C: vr %d, cpu %d, ambient %d)",
				current_level, want, temp[TEMP_VR],
				temp[TEMP_CPU], temp[TEMP_AMBIENT]);
			current_level = want;
		}
	}

	return fan_step_table[current_level].rpm[fan];
}

void board_override_fan_control(int fan, int *temp)
{
	/*
	 * In common/fan.c pwm_fan_stop() will turn off fan
	 * when chipset suspend or shutdown.
	 */
	if (!chipset_in_state(CHIPSET_STATE_ON)) {
		/* Drop the dwell counter so resume does not use stale state. */
		pending_level = -1;
		pending_count = 0;
		next_sample.val = 0;
		return;
	}

	fan_set_rpm_mode(fan, 1);
	fan_set_rpm_target(fan, fan_table_to_rpm(fan, temp));
}
