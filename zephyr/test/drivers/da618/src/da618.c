/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "accelgyro.h"
#include "common.h"
#include "console.h"
#include "driver/accel_da618.h"
#include "emul/emul_common_i2c.h"
#include "emul/emul_da618.h"
#include "motion_sense.h"
#include "motion_sense_fifo.h"
#include "task.h"
#include "test/drivers/test_state.h"

#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/shell/shell_dummy.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#define EMUL EMUL_DT_GET(DT_NODELABEL(da618_emul))
#define SENSOR da618_emul_get_sensor_data(EMUL)

#define FORCED_EMUL EMUL_DT_GET(DT_NODELABEL(da618_forced_emul))
#define FORCED_SENSOR da618_emul_get_sensor_data(FORCED_EMUL)

static void da618_test_before(void *fixture)
{
	struct da618_drv_data *drv_data = SENSOR->drv_data;
	struct da618_drv_data *forced_data = FORCED_SENSOR->drv_data;

	ARG_UNUSED(fixture);

	SENSOR->chip = MOTIONSENSE_CHIP_DA618;
	SENSOR->state = SENSOR_NOT_INITIALIZED;
	SENSOR->current_range = 0;
	SENSOR->collection_rate = 0;
	SENSOR->oversampling_ratio = 0;
	SENSOR->flags &= ~MOTIONSENSE_FLAG_IN_SPOOF_MODE;
	memset(SENSOR->raw_xyz, 0, sizeof(SENSOR->raw_xyz));
	memset(drv_data, 0, sizeof(*drv_data));

	FORCED_SENSOR->chip = MOTIONSENSE_CHIP_DA618;
	FORCED_SENSOR->state = SENSOR_NOT_INITIALIZED;
	FORCED_SENSOR->current_range = 0;
	FORCED_SENSOR->collection_rate = 0;
	FORCED_SENSOR->oversampling_ratio = 0;
	memset(FORCED_SENSOR->config, 0, sizeof(FORCED_SENSOR->config));
	memset(FORCED_SENSOR->raw_xyz, 0, sizeof(FORCED_SENSOR->raw_xyz));
	memset(forced_data, 0, sizeof(*forced_data));
}

ZTEST_SUITE(da618, drivers_predicate_post_main, NULL, da618_test_before, NULL,
	    NULL);

static int read_wrong_chip_id(const struct emul *target, int reg, uint8_t *val,
			      int bytes, void *data)
{
	ARG_UNUSED(target);
	ARG_UNUSED(bytes);
	ARG_UNUSED(data);

	if (reg == DA618_REG_CHIP_ID) {
		*val = 0x12;
		return 0;
	}
	return 1;
}

ZTEST(da618, test_init)
{
	/* Interrupt-mode sensor initializes, resets to suspend, and sets IRQ */
	da618_emul_set_accel_enabled(EMUL, true);
	zassert_ok(da618_accel_drv.init(SENSOR));
	zassert_false(da618_emul_is_accel_enabled(EMUL));
	zassert_equal(da618_emul_get_range(EMUL), 4);
	zassert_true(da618_emul_is_fifo_enabled(EMUL));
	zassert_equal(da618_emul_peek_reg(EMUL, DA618_REG_INT_CONFIG),
		      DA618_INT1_ACTIVE_LOW);
	zassert_equal(da618_emul_peek_reg(EMUL, DA618_REG_INT_MAP2),
		      DA618_INT1_MAP_FIFO_FULL | DA618_INT1_MAP_WATERMARK);
	zassert_equal(da618_emul_peek_reg(EMUL, DA618_REG_INT_SET0),
		      DA618_INT_WATERMARK_EN | DA618_INT_FIFO_FULL_EN);

	/* Forced-mode sensor skips FIFO / interrupt setup */
	zassert_ok(da618_accel_drv.init(FORCED_SENSOR));
	zassert_false(da618_emul_is_fifo_enabled(FORCED_EMUL));
	zassert_equal(da618_emul_get_range(FORCED_EMUL), 2);

	/* Mismatched chip enum fails immediately */
	SENSOR->chip = MOTIONSENSE_CHIP_BMA422;
	zassert_equal(da618_accel_drv.init(SENSOR), EC_ERROR_HW_INTERNAL);
	SENSOR->chip = MOTIONSENSE_CHIP_DA618;

	/* Unexpected CHIP_ID register fails */
	i2c_common_emul_set_read_func(da618_emul_get_i2c(EMUL),
				      read_wrong_chip_id, NULL);
	zassert_equal(da618_accel_drv.init(SENSOR), EC_ERROR_HW_INTERNAL);
	i2c_common_emul_set_read_func(da618_emul_get_i2c(EMUL), NULL, NULL);

	/* I2C read/write failures at each init step propagate cleanly */
	i2c_common_emul_set_read_fail_reg(da618_emul_get_i2c(EMUL),
					  DA618_REG_CHIP_ID);
	zassert_not_equal(da618_accel_drv.init(SENSOR), EC_SUCCESS);
	i2c_common_emul_set_read_fail_reg(da618_emul_get_i2c(EMUL),
					  I2C_COMMON_EMUL_NO_FAIL_REG);

	const int fail_regs[] = {
		DA618_REG_SPI_CONFIG, DA618_REG_RESOLUTION_RANGE,
		DA618_REG_MODE_AXIS,  DA618_REG_INT_CONFIG,
		DA618_REG_INT_LATCH,  DA618_REG_FIFO_CTRL,
		DA618_REG_INT_MAP2,   DA618_REG_INT_SET0,
	};

	for (size_t i = 0; i < ARRAY_SIZE(fail_regs); i++) {
		i2c_common_emul_set_write_fail_reg(da618_emul_get_i2c(EMUL),
						   fail_regs[i]);
		zassert_not_equal(da618_accel_drv.init(SENSOR), EC_SUCCESS,
				  "expected failure on reg %#x", fail_regs[i]);
		if (fail_regs[i] == DA618_REG_INT_MAP2 ||
		    fail_regs[i] == DA618_REG_INT_SET0) {
			zassert_false(da618_emul_is_fifo_enabled(EMUL));
		}
	}
}

ZTEST(da618, test_range_and_resolution)
{
	uint8_t stale_frame[DA618_XYZ_DATA_LEN] = { 0 };
	uint32_t evt = DA618_INT_EVENT;

	zassert_ok(da618_accel_drv.init(SENSOR));
	zassert_equal(da618_accel_drv.get_resolution(SENSOR), 16);

	/* Exact & clamped ranges, flushing queued Stream FIFO frames */
	zassert_ok(da618_accel_drv.set_range(SENSOR, 1, 0));
	zassert_equal(da618_emul_get_range(EMUL), 2);

	da618_emul_set_fifo_data(EMUL, stale_frame, sizeof(stale_frame));
	zassert_ok(da618_accel_drv.set_range(SENSOR, 8, 0));
	zassert_equal(da618_emul_get_range(EMUL), 8);
	zassert_equal(da618_accel_drv.irq_handler(SENSOR, &evt),
		      EC_ERROR_NOT_HANDLED);

	zassert_ok(da618_accel_drv.set_range(SENSOR, 32, 1));
	zassert_equal(da618_emul_get_range(EMUL), 16);

	/* Rounding up vs rounding down */
	zassert_ok(da618_accel_drv.set_range(FORCED_SENSOR, 3, 0));
	zassert_equal(da618_emul_get_range(FORCED_EMUL), 2);

	zassert_ok(da618_accel_drv.set_range(FORCED_SENSOR, 3, 1));
	zassert_equal(da618_emul_get_range(FORCED_EMUL), 4);

	/* I2C error propagation (RESOLUTION_RANGE written before FIFO_CTRL) */
	i2c_common_emul_set_write_fail_reg(da618_emul_get_i2c(EMUL),
					   DA618_REG_RESOLUTION_RANGE);
	zassert_not_equal(da618_accel_drv.set_range(SENSOR, 4, 0), EC_SUCCESS);
	zassert_equal(SENSOR->current_range, 16);

	i2c_common_emul_set_write_fail_reg(da618_emul_get_i2c(EMUL),
					   DA618_REG_FIFO_CTRL);
	zassert_not_equal(da618_accel_drv.set_range(SENSOR, 4, 0), EC_SUCCESS);
	zassert_equal(SENSOR->current_range, 4);

	/* Range update keeps FIFO in Bypass after interrupts are disabled */
	i2c_common_emul_set_write_fail_reg(da618_emul_get_i2c(EMUL),
					   I2C_COMMON_EMUL_NO_FAIL_REG);
	zassert_ok(da618_accel_drv.enable_interrupt(SENSOR, false));
	zassert_ok(da618_accel_drv.set_range(SENSOR, 8, 0));
	zassert_false(da618_emul_is_fifo_enabled(EMUL));
}

ZTEST(da618, test_data_rate)
{
	zassert_ok(da618_accel_drv.init(SENSOR));

	/* Below minimum clamps to ceil(0.78125 Hz) = 782 mHz and wakes sensor
	 */
	zassert_ok(da618_accel_drv.set_data_rate(SENSOR, 200, 0));
	zassert_true(da618_emul_is_accel_enabled(EMUL));
	zassert_equal(da618_accel_drv.get_data_rate(SENSOR), 782);
	zassert_equal(da618_emul_get_odr(EMUL), 782);

	/* Round-trip fractional lowest ODRs: 0x00 (782 mHz) and 0x01 (1563 mHz)
	 */
	zassert_ok(da618_accel_drv.set_data_rate(SENSOR, 782, 0));
	zassert_equal(da618_accel_drv.get_data_rate(SENSOR), 782);
	zassert_equal(da618_emul_get_odr(EMUL), 782);

	zassert_ok(da618_accel_drv.set_data_rate(SENSOR, 1563, 0));
	zassert_equal(da618_accel_drv.get_data_rate(SENSOR), 1563);
	zassert_equal(da618_emul_get_odr(EMUL), 1563);

	zassert_ok(da618_accel_drv.set_data_rate(SENSOR, 1562, 0));
	zassert_equal(da618_accel_drv.get_data_rate(SENSOR), 782);
	zassert_equal(da618_emul_get_odr(EMUL), 782);

	zassert_ok(da618_accel_drv.set_data_rate(SENSOR, 1562, 1));
	zassert_equal(da618_accel_drv.get_data_rate(SENSOR), 1563);
	zassert_equal(da618_emul_get_odr(EMUL), 1563);

	/* Changing rate while already active skips redundant wakeup write */
	zassert_ok(da618_accel_drv.set_data_rate(SENSOR, 160000, 0));
	zassert_equal(da618_accel_drv.get_data_rate(SENSOR), 100000);
	zassert_equal(da618_emul_get_odr(EMUL), 100000);

	zassert_ok(da618_accel_drv.set_data_rate(SENSOR, 160000, 1));
	zassert_equal(da618_accel_drv.get_data_rate(SENSOR), 200000);
	zassert_equal(da618_emul_get_odr(EMUL), 200000);

	/* Above maximum clamps to 1600 Hz even with roundup=1 */
	zassert_ok(da618_accel_drv.set_data_rate(SENSOR, 4000000, 1));
	zassert_equal(da618_accel_drv.get_data_rate(SENSOR), 1600000);
	zassert_equal(da618_emul_get_odr(EMUL), 1600000);

	/* Zero rate suspends the sensor and flushes queued FIFO frames */
	uint8_t stale_frame[DA618_XYZ_DATA_LEN] = { 0 };
	uint32_t evt = DA618_INT_EVENT;

	da618_emul_set_fifo_data(EMUL, stale_frame, sizeof(stale_frame));
	zassert_ok(da618_accel_drv.set_data_rate(SENSOR, 0, 0));
	zassert_false(da618_emul_is_accel_enabled(EMUL));
	zassert_equal(da618_accel_drv.get_data_rate(SENSOR), 0);
	zassert_equal(da618_accel_drv.irq_handler(SENSOR, &evt),
		      EC_ERROR_NOT_HANDLED);

	/* I2C error handling on wake, ODR change, and suspend */
	i2c_common_emul_set_write_fail_reg(da618_emul_get_i2c(EMUL),
					   DA618_REG_MODE_AXIS);
	zassert_not_equal(da618_accel_drv.set_data_rate(SENSOR, 100000, 0),
			  EC_SUCCESS);
	zassert_equal(da618_accel_drv.get_data_rate(SENSOR), 0);

	i2c_common_emul_set_write_fail_reg(da618_emul_get_i2c(EMUL),
					   DA618_REG_MODE_ODR);
	zassert_not_equal(da618_accel_drv.set_data_rate(SENSOR, 100000, 0),
			  EC_SUCCESS);
	i2c_common_emul_set_write_fail_reg(da618_emul_get_i2c(EMUL),
					   I2C_COMMON_EMUL_NO_FAIL_REG);

	zassert_ok(da618_accel_drv.set_data_rate(SENSOR, 100000, 0));
	i2c_common_emul_set_write_fail_reg(da618_emul_get_i2c(EMUL),
					   DA618_REG_MODE_AXIS);
	zassert_not_equal(da618_accel_drv.set_data_rate(SENSOR, 0, 0),
			  EC_SUCCESS);
	zassert_equal(da618_accel_drv.get_data_rate(SENSOR), 100000);

	i2c_common_emul_set_write_fail_reg(da618_emul_get_i2c(EMUL),
					   DA618_REG_FIFO_CTRL);
	zassert_not_equal(da618_accel_drv.set_data_rate(SENSOR, 0, 0),
			  EC_SUCCESS);
	zassert_equal(da618_accel_drv.get_data_rate(SENSOR), 0);

	/* Suspend keeps FIFO in Bypass after interrupts are disabled */
	i2c_common_emul_set_write_fail_reg(da618_emul_get_i2c(EMUL),
					   I2C_COMMON_EMUL_NO_FAIL_REG);
	zassert_ok(da618_accel_drv.enable_interrupt(SENSOR, false));
	zassert_ok(da618_accel_drv.set_data_rate(SENSOR, 100000, 0));
	zassert_ok(da618_accel_drv.set_data_rate(SENSOR, 0, 0));
	zassert_false(da618_emul_is_fifo_enabled(EMUL));
}

ZTEST(da618, test_read_rotation_and_calib)
{
	intv3_t v;
	int16_t offsets[3] = { 100, -200, 50 };
	int16_t read_offsets[3] = { 0 };
	int16_t temp = 0;

	/* Reject read and calibration while current_range is uninitialized */
	zassert_equal(da618_accel_drv.read(FORCED_SENSOR, v), EC_ERROR_INVAL);
	zassert_equal(da618_accel_drv.perform_calib(FORCED_SENSOR, 1),
		      EC_ERROR_INVAL);

	/* Forced sensor uses <0 -1 0; 1 0 0; 0 0 -1> rotation at ±2g */
	zassert_ok(da618_accel_drv.init(FORCED_SENSOR));
	zassert_ok(da618_accel_drv.set_data_rate(FORCED_SENSOR, 100000, 0));
	da618_emul_set_raw_xyz(FORCED_EMUL, 1000, -2000, -16384);

	zassert_ok(da618_accel_drv.read(FORCED_SENSOR, v));
	zassert_equal(v[X], -2000);
	zassert_equal(v[Y], -1000);
	zassert_equal(v[Z], 16384);

	/* Software offset get/set, scaling ((offset * 32) / 2), and clamping */
	zassert_ok(da618_accel_drv.set_offset(FORCED_SENSOR, offsets, 0));
	zassert_ok(
		da618_accel_drv.get_offset(FORCED_SENSOR, read_offsets, &temp));
	zassert_equal(read_offsets[X], 100);
	zassert_equal(read_offsets[Y], -200);
	zassert_equal(read_offsets[Z], 50);
	zassert_equal(temp, (int16_t)EC_MOTION_SENSE_INVALID_CALIB_TEMP);

	zassert_ok(da618_accel_drv.read(FORCED_SENSOR, v));
	zassert_equal(v[X], -400);
	zassert_equal(v[Y], -4200);
	zassert_equal(v[Z], 17184);

	int16_t clamp_offsets[3] = { -2000, 0, 2000 };

	zassert_ok(da618_accel_drv.set_offset(FORCED_SENSOR, clamp_offsets, 0));
	zassert_ok(da618_accel_drv.read(FORCED_SENSOR, v));
	zassert_equal(v[X], INT16_MIN);
	zassert_equal(v[Y], -1000);
	zassert_equal(v[Z], INT16_MAX);

	/* Perform calibration converges reading to (0, 0, +1g = 16384) */
	zassert_ok(da618_accel_drv.perform_calib(FORCED_SENSOR, 0));
	da618_emul_set_raw_xyz(FORCED_EMUL, 320, -640, -16000);
	zassert_ok(da618_accel_drv.perform_calib(FORCED_SENSOR, 1));
	zassert_equal(da618_emul_peek_reg(FORCED_EMUL, DA618_REG_INT_SET2), 0);
	zassert_ok(da618_accel_drv.read(FORCED_SENSOR, v));
	zassert_within(v[X], 0, 16);
	zassert_within(v[Y], 0, 16);
	zassert_within(v[Z], 16384, 16);

	/* Interrupt-mode calibration restores Stream mode with FIFO cleared */
	uint8_t stale_frame[DA618_XYZ_DATA_LEN] = { 0 };
	uint32_t evt = DA618_INT_EVENT;

	zassert_ok(da618_accel_drv.init(SENSOR));
	da618_emul_set_raw_xyz(EMUL, 0, 0, 8192);
	da618_emul_set_fifo_data(EMUL, stale_frame, sizeof(stale_frame));
	zassert_ok(da618_accel_drv.perform_calib(SENSOR, 1));
	zassert_true(da618_emul_is_fifo_enabled(EMUL));
	zassert_equal(da618_emul_peek_reg(EMUL, DA618_REG_INT_SET2), 0);
	zassert_equal(da618_accel_drv.irq_handler(SENSOR, &evt),
		      EC_ERROR_NOT_HANDLED);

	/* Timeout when new_data_int never asserts */
	da618_emul_set_data_ready(FORCED_EMUL, false);
	zassert_equal(da618_accel_drv.perform_calib(FORCED_SENSOR, 1),
		      EC_ERROR_TIMEOUT);
	da618_emul_set_data_ready(FORCED_EMUL, true);

	/* I2C read/write failures in read() and perform_calib() */
	i2c_common_emul_set_read_fail_reg(da618_emul_get_i2c(FORCED_EMUL),
					  DA618_REG_ACC_X_LSB);
	zassert_not_equal(da618_accel_drv.read(FORCED_SENSOR, v), EC_SUCCESS);
	zassert_not_equal(da618_accel_drv.perform_calib(FORCED_SENSOR, 1),
			  EC_SUCCESS);

	const int calib_read_fail_regs[] = {
		DA618_REG_MODE_ODR, DA618_REG_MODE_AXIS,    DA618_REG_FIFO_CTRL,
		DA618_REG_INT_SET2, DA618_REG_MOTION_FLAG2,
	};

	for (size_t i = 0; i < ARRAY_SIZE(calib_read_fail_regs); i++) {
		i2c_common_emul_set_read_fail_reg(
			da618_emul_get_i2c(FORCED_EMUL),
			calib_read_fail_regs[i]);
		zassert_not_equal(da618_accel_drv.perform_calib(FORCED_SENSOR,
								1),
				  EC_SUCCESS);
	}
	i2c_common_emul_set_read_fail_reg(da618_emul_get_i2c(FORCED_EMUL),
					  I2C_COMMON_EMUL_NO_FAIL_REG);

	const int calib_write_fail_regs[] = {
		DA618_REG_FIFO_CTRL,
		DA618_REG_INT_SET2,
		DA618_REG_MODE_ODR,
		DA618_REG_MODE_AXIS,
	};

	for (size_t i = 0; i < ARRAY_SIZE(calib_write_fail_regs); i++) {
		i2c_common_emul_set_write_fail_reg(
			da618_emul_get_i2c(FORCED_EMUL),
			calib_write_fail_regs[i]);
		zassert_not_equal(da618_accel_drv.perform_calib(FORCED_SENSOR,
								1),
				  EC_SUCCESS);
	}
}

static int stuck_fifo_status_read(const struct emul *target, int reg,
				  uint8_t *val, int bytes, void *data)
{
	ARG_UNUSED(target);
	ARG_UNUSED(bytes);
	ARG_UNUSED(data);

	if (reg == DA618_REG_FIFO_STATUS) {
		*val = 1;
		return 0;
	}
	return 1;
}

static int fail_second_burst_read(const struct emul *target, int reg,
				  uint8_t *val, int bytes, void *data)
{
	int *burst_count = data;

	ARG_UNUSED(target);
	ARG_UNUSED(val);

	if (reg == DA618_REG_ACC_X_LSB && bytes == 0 && ++(*burst_count) >= 2) {
		return -EIO;
	}
	return 1;
}

static size_t
read_sensor_fifo_samples(int sensor_num,
			 struct ec_response_motion_sensor_data *out,
			 size_t max_out)
{
	struct ec_response_motion_sensor_data buf[32];
	uint16_t buf_sz;
	size_t count = 0;
	int n;

	while ((n = motion_sense_fifo_read(sizeof(buf), ARRAY_SIZE(buf), buf,
					   &buf_sz)) > 0) {
		for (int i = 0; i < n; i++) {
			if ((buf[i].flags &
			     MOTIONSENSE_SENSOR_FLAG_TIMESTAMP) ||
			    buf[i].sensor_num != sensor_num) {
				continue;
			}
			if (out != NULL && count < max_out) {
				out[count] = buf[i];
			}
			count++;
		}
	}

	return count;
}

ZTEST(da618, test_fifo_interrupt_and_console)
{
	uint8_t frames[12 * DA618_XYZ_DATA_LEN] = { 0 };
	struct ec_response_motion_sensor_data samples[16];
	int sensor_num = da618_emul_get_sensor_num(EMUL);
	size_t sample_count;
	int burst_count = 0;
	uint32_t evt = DA618_INT_EVENT;
	uint32_t wrong_evt = 0;

	zassert_ok(da618_accel_drv.init(SENSOR));
	zassert_ok(da618_accel_drv.set_data_rate(SENSOR, 100000, 0));
	SENSOR->oversampling_ratio = 1;

	/* Unrelated events, forced-mode sensors, and empty FIFO not handled */
	zassert_equal(da618_accel_drv.irq_handler(SENSOR, &wrong_evt),
		      EC_ERROR_NOT_HANDLED);
	zassert_equal(da618_accel_drv.irq_handler(FORCED_SENSOR, &evt),
		      EC_ERROR_NOT_HANDLED);
	zassert_equal(da618_accel_drv.irq_handler(SENSOR, &evt),
		      EC_ERROR_NOT_HANDLED);

	/* Drain 12 frames (> DA618_FIFO_CHUNK_FRAMES = 10) across 2 bursts */
	for (int i = 0; i < 12; i++) {
		sys_put_le16((uint16_t)(100 + i), &frames[i * 6 + 0]);
		sys_put_le16((uint16_t)(-200 - i), &frames[i * 6 + 2]);
		sys_put_le16((uint16_t)8192, &frames[i * 6 + 4]);
	}
	read_sensor_fifo_samples(sensor_num, NULL, 0);

	da618_emul_set_fifo_data(EMUL, frames, sizeof(frames));
	da618_interrupt(0);
	zassert_ok(da618_accel_drv.irq_handler(SENSOR, &evt));

	sample_count = read_sensor_fifo_samples(sensor_num, samples,
						ARRAY_SIZE(samples));
	zassert_equal(sample_count, 12, "expected 12 samples, got %zu",
		      sample_count);
	for (int i = 0; i < 12; i++) {
		zassert_equal(samples[i].data[X], 100 + i);
		zassert_equal(samples[i].data[Y], -200 - i);
		zassert_equal(samples[i].data[Z], 8192);
	}

	/* Direct read in Stream mode returns last cached sample without popping
	 */
	intv3_t cached;

	da618_emul_set_fifo_data(EMUL, frames, DA618_XYZ_DATA_LEN);
	zassert_ok(da618_accel_drv.read(SENSOR, cached));
	zassert_equal(cached[X], 111);
	zassert_equal(cached[Y], -211);
	zassert_equal(cached[Z], 8192);
	zassert_ok(da618_accel_drv.irq_handler(SENSOR, &evt));

	/* Spoof mode branch during FIFO staging */
	read_sensor_fifo_samples(sensor_num, NULL, 0);
	SENSOR->flags |= MOTIONSENSE_FLAG_IN_SPOOF_MODE;
	SENSOR->spoof_xyz[X] = 111;
	SENSOR->spoof_xyz[Y] = 222;
	SENSOR->spoof_xyz[Z] = 333;
	da618_emul_set_fifo_data(EMUL, frames, DA618_XYZ_DATA_LEN);
	zassert_ok(da618_accel_drv.irq_handler(SENSOR, &evt));
	SENSOR->flags &= ~MOTIONSENSE_FLAG_IN_SPOOF_MODE;

	sample_count = read_sensor_fifo_samples(sensor_num, samples,
						ARRAY_SIZE(samples));
	zassert_equal(sample_count, 1, "expected 1 spoof sample, got %zu",
		      sample_count);
	zassert_equal(samples[0].data[X], 111);
	zassert_equal(samples[0].data[Y], 222);
	zassert_equal(samples[0].data[Z], 333);

	/* Frames staged before a mid-drain burst read error are committed */
	read_sensor_fifo_samples(sensor_num, NULL, 0);
	da618_emul_set_fifo_data(EMUL, frames, sizeof(frames));
	i2c_common_emul_set_read_func(da618_emul_get_i2c(EMUL),
				      fail_second_burst_read, &burst_count);
	zassert_not_equal(da618_accel_drv.irq_handler(SENSOR, &evt),
			  EC_SUCCESS);
	i2c_common_emul_set_read_func(da618_emul_get_i2c(EMUL), NULL, NULL);

	sample_count = read_sensor_fifo_samples(sensor_num, samples,
						ARRAY_SIZE(samples));
	zassert_equal(sample_count, 10,
		      "expected 10 committed samples, got %zu", sample_count);
	for (int i = 0; i < 10; i++) {
		zassert_equal(samples[i].data[X], 100 + i);
		zassert_equal(samples[i].data[Y], -200 - i);
		zassert_equal(samples[i].data[Z], 8192);
	}
	/* Remaining entries were flushed so edge-triggered INT1 can deassert */
	zassert_equal(da618_accel_drv.irq_handler(SENSOR, &evt),
		      EC_ERROR_NOT_HANDLED);

	/* I2C write failure at each disable-interrupt register propagates */
	const int disable_fail_regs[] = {
		DA618_REG_INT_SET0,
		DA618_REG_INT_MAP2,
		DA618_REG_FIFO_CTRL,
	};

	for (size_t i = 0; i < ARRAY_SIZE(disable_fail_regs); i++) {
		i2c_common_emul_set_write_fail_reg(da618_emul_get_i2c(EMUL),
						   disable_fail_regs[i]);
		zassert_not_equal(da618_accel_drv.enable_interrupt(SENSOR,
								   false),
				  EC_SUCCESS);
	}
	i2c_common_emul_set_write_fail_reg(da618_emul_get_i2c(EMUL),
					   I2C_COMMON_EMUL_NO_FAIL_REG);

	/* Disable interrupt switches FIFO to Bypass and masks IRQ outputs */
	zassert_ok(da618_accel_drv.enable_interrupt(SENSOR, false));
	zassert_false(da618_emul_is_fifo_enabled(EMUL));
	zassert_equal(da618_emul_peek_reg(EMUL, DA618_REG_INT_MAP2), 0);
	zassert_equal(da618_emul_peek_reg(EMUL, DA618_REG_INT_SET0), 0);
	zassert_equal(da618_accel_drv.irq_handler(SENSOR, &evt),
		      EC_ERROR_NOT_HANDLED);
	zassert_equal(da618_accel_drv.enable_interrupt(FORCED_SENSOR, true),
		      EC_ERROR_NOT_HANDLED);

	/* Stuck FIFO protection commits drained frames and reports error */
	zassert_ok(da618_accel_drv.enable_interrupt(SENSOR, true));
	read_sensor_fifo_samples(sensor_num, NULL, 0);
	i2c_common_emul_set_read_func(da618_emul_get_i2c(EMUL),
				      stuck_fifo_status_read, NULL);
	zassert_equal(da618_accel_drv.irq_handler(SENSOR, &evt),
		      EC_ERROR_HW_INTERNAL);
	i2c_common_emul_set_read_func(da618_emul_get_i2c(EMUL), NULL, NULL);
	zassert_true(read_sensor_fifo_samples(sensor_num, NULL, 0) > 0);

	/* I2C read errors in irq_handler */
	da618_emul_set_fifo_data(EMUL, frames, DA618_XYZ_DATA_LEN);
	i2c_common_emul_set_read_fail_reg(da618_emul_get_i2c(EMUL),
					  DA618_REG_ACC_X_LSB);
	zassert_not_equal(da618_accel_drv.irq_handler(SENSOR, &evt),
			  EC_SUCCESS);
	i2c_common_emul_set_read_fail_reg(da618_emul_get_i2c(EMUL),
					  DA618_REG_FIFO_STATUS);
	zassert_not_equal(da618_accel_drv.irq_handler(SENSOR, &evt),
			  EC_SUCCESS);
	i2c_common_emul_set_read_fail_reg(da618_emul_get_i2c(EMUL),
					  I2C_COMMON_EMUL_NO_FAIL_REG);

	/* Verify EC console commands work end-to-end with the da618 sensors */
	enum sensor_config cfg = motion_sense_get_ec_config();
	int idx = da618_emul_get_sensor_num(FORCED_EMUL);
	char cmd[32];

	da618_emul_reset(FORCED_EMUL);
	da618_emul_set_raw_xyz(FORCED_EMUL, 0, 0, -8192);

	zassert_ok(shell_execute_cmd(get_ec_shell(), "accelinfo"));
	snprintf(cmd, sizeof(cmd), "accelinit %d", idx);
	zassert_ok(shell_execute_cmd(get_ec_shell(), cmd));
	zassert_equal(da618_emul_get_range(FORCED_EMUL), 2);
	snprintf(cmd, sizeof(cmd), "accelrange %d 4", idx);
	zassert_ok(shell_execute_cmd(get_ec_shell(), cmd));
	zassert_equal(da618_emul_get_range(FORCED_EMUL), 4);
	snprintf(cmd, sizeof(cmd), "accelrate %d 100000", idx);
	zassert_ok(shell_execute_cmd(get_ec_shell(), cmd));
	zassert_equal(BASE_ODR(FORCED_SENSOR->config[cfg].odr), 100000);
	zassert_ok(da618_accel_drv.set_data_rate(FORCED_SENSOR, 100000, 0));
	shell_backend_dummy_clear_output(get_ec_shell());
	snprintf(cmd, sizeof(cmd), "accelread %d", idx);
	zassert_ok(shell_execute_cmd(get_ec_shell(), cmd));

	size_t out_sz = 0;
	const char *out =
		shell_backend_dummy_get_output(get_ec_shell(), &out_sz);

	zassert_not_null(out);
	zassert_not_null(strstr(out, "0     0     8192"), "got output: %s",
			 out);
}
