/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

/* MiraMEMS DA618G triaxial accelerometer driver for ChromeOS Zephyr EC */

#include "accelgyro.h"
#include "common.h"
#include "driver/accel_da618.h"
#include "hwtimer.h"
#include "i2c.h"
#include "math_util.h"
#include "motion_sense.h"
#include "motion_sense_fifo.h"
#include "task.h"
#include "util.h"

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/__assert.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/minmax.h>
#include <zephyr/sys/util.h>

LOG_MODULE_REGISTER(accel_da618, LOG_LEVEL_INF);

/* Read up to 10 6-byte XYZ frames (60 bytes) per I2C burst */
#define DA618_FIFO_CHUNK_FRAMES 10
#define DA618_FIFO_BUFFER_SIZE (DA618_FIFO_CHUNK_FRAMES * DA618_XYZ_DATA_LEN)
#define DA618_MAX_IRQ_LOOPS 32
#define DA618_CALIB_SAMPLES 8
/*
 * At 100 Hz (10 ms period), wait just under one period to move past the prior
 * sample, then poll every 2 ms across >2 periods so a short non-latched
 * new_data_int pulse (DS_da618G Sec. 4.3.1 & 4.3.4) is not stepped over.
 */
#define DA618_CALIB_SAMPLE_DELAY_MS 8
#define DA618_CALIB_POLL_DELAY_MS 2
#define DA618_CALIB_POLL_RETRIES 12

#ifdef DA618_INT_EVENT
static inline bool da618_is_int_node(const struct motion_sensor_t *s)
{
	return (s - motion_sensors) == DA618_INT_SENSOR_ID;
}
#endif

static inline struct da618_drv_data *
da618_get_drv_data(const struct motion_sensor_t *s)
{
	return s->drv_data;
}

static inline int da618_read8(const struct motion_sensor_t *s, int reg,
			      int *val)
{
	return i2c_read8(s->port, s->i2c_spi_addr_flags, reg, val);
}

static inline int da618_write8(const struct motion_sensor_t *s, int reg,
			       int val)
{
	return i2c_write8(s->port, s->i2c_spi_addr_flags, reg, val);
}

static inline int da618_read_block(const struct motion_sensor_t *s, int reg,
				   uint8_t *buf, size_t len)
{
	return i2c_read_block(s->port, s->i2c_spi_addr_flags, reg, buf, len);
}

#ifdef DA618_INT_EVENT
static inline int da618_fifo_clear_stream(const struct motion_sensor_t *s)
{
	/*
	 * DS_da618G Table 53 (FIFO_CTRL, 0x14): Stream mode (10b), flush
	 * queued samples (FIFO_clr = 1), 1-sample watermark.
	 */
	return da618_write8(s, DA618_REG_FIFO_CTRL,
			    DA618_FIFO_MODE_STREAM | DA618_FIFO_CLR | 1);
}
#endif

static void da618_normalize(const struct motion_sensor_t *s, intv3_t v,
			    const uint8_t raw[DA618_XYZ_DATA_LEN], int range,
			    const int16_t *offset)
{
	/*
	 * DS_da618G Sec. 4.2.2 & Tables 24-29 (ACC_*_LSB/MSB, 0x02-0x07):
	 * Each axis is a 16-bit signed two's complement, left-justified,
	 * little-endian value (LSB at even address, MSB at odd address).
	 * With 16-bit resolution (Table 45, Resolution[1:0] = 00), full scale
	 * +/-range g maps directly to signed 16-bit counts (+/-2^15).
	 */
	for (uint8_t i = X; i <= Z; i++) {
		v[i] = (int16_t)sys_get_le16(&raw[i * 2]);
	}

	if (s->rot_standard_ref != NULL) {
		rotate(v, *s->rot_standard_ref, v);
	}

	if (offset != NULL && range > 0) {
		/*
		 * DS_da618G Sec. 4.2.3 & Sec. 7: DA618G has no user-writable
		 * offset registers (factory OTP only), so calibration offsets
		 * are applied in software.
		 *
		 * EC motion-sense offsets use 1/1024 g (2^-10 g) units
		 * (ec_commands.h), while DA618G 16-bit sensitivity is
		 * So = 2^15 / range LSB/g (DS_da618G Table 2: 16384, 8192,
		 * 4096, 2048 LSB/g for +/-2, 4, 8, 16 g):
		 *   counts = offset * (1 / 2^10) * (2^15 / range)
		 *          = (offset * 32) / range
		 */
		for (uint8_t i = X; i <= Z; i++) {
			int32_t adjusted =
				v[i] + (((int32_t)offset[i] * 32) / range);

			v[i] = clamp(adjusted, INT16_MIN, INT16_MAX);
		}
	}
}

/*
 * DS_da618G Sec. 8.13, Table 47 (MODE_ODR, 0x10):
 * ODR[3:0] encodes a binary power-of-two ladder starting at 0x0b (1600 Hz)
 * and halving each step down to 0x00 (1600 / 2^11 = 0.78125 Hz, listed as
 * 0.8 Hz nominal; 0x01 is 1600 / 2^10 = 1.5625 Hz, listed as 1.6 Hz nominal):
 *   odr_mhz = ceil(1600000 / 2^(0x0b - reg))
 * Rounding up yields 782 mHz (reg 0x00) and 1563 mHz (reg 0x01), while
 * 0x02..0x0b (3125..1600000 mHz) are exact, so da618_odr_to_reg() round-trips
 * every valid register value cleanly.
 */
static int da618_reg_to_odr(uint8_t reg)
{
	return DIV_ROUND_UP(1600000, BIT(DA618_ODR_1600HZ - reg));
}

/*
 * Invert the DS_da618G Table 47 ODR[3:0] ladder (0x00..0x0b):
 *   odr_mhz = 1600000 / 2^(11 - reg)  =>  2^reg = (odr_mhz << 11) / 1600000
 *   reg     = floor(log2((odr_mhz << 11) / 1600000)) = __fls(scaled)
 *
 * Clamp the lower bound to 782 mHz (da618_reg_to_odr(0x00)) so scaled >= 1
 * (__fls(0) is undefined) and maps to ODR[3:0] = 0x00. Clamp the upper bound
 * to 1600000 mHz (1600 Hz) so scaled <= 2^11 (ODR[3:0] = 0x0b), avoiding
 * reserved encodings 0x0c..0x0f.
 */
static uint8_t da618_odr_to_reg(uint32_t odr)
{
	uint32_t clamped = clamp(odr, 782U, 1600000U);
	uint32_t scaled = (clamped << 11) / 1600000U;

	return __fls(scaled);
}

static int da618_set_range(struct motion_sensor_t *s, int range, int rnd)
{
	/*
	 * DS_da618G Table 2 & Sec. 8.12, Table 45 (RESOLUTION_RANGE, 0x0f):
	 * FS[1:0] selects power-of-two full-scale ranges +/-2^(fs_reg + 1) g:
	 *   00: +/-2g, 01: +/-4g, 10: +/-8g, 11: +/-16g
	 *
	 * With clamped in [2, 16], __fls(clamped) = floor(log2(clamped)) is in
	 * [1, 4], so fs_reg = __fls(clamped) - 1 selects the largest range
	 * <= clamped (2 << fs_reg). If rnd is set and new_range < clamped,
	 * step up one power of two (bounded at +/-16g since new_range == 16
	 * when clamped == 16).
	 */
	int clamped = clamp(range, DA618_MIN_RANGE, DA618_MAX_RANGE);
	uint8_t fs_reg = __fls(clamped) - 1;
	int new_range = DA618_MIN_RANGE << fs_reg;
	int ret;

	if (rnd && new_range < clamped) {
		fs_reg++;
		new_range <<= 1;
	}

	k_mutex_lock(s->mutex, K_FOREVER);

	ret = da618_write8(s, DA618_REG_RESOLUTION_RANGE,
			   DA618_RES_RANGE_DEFAULT | fs_reg);
	if (ret != EC_SUCCESS) {
		goto out_unlock;
	}
	s->current_range = new_range;

#ifdef DA618_INT_EVENT
	if (da618_get_drv_data(s)->fifo_enabled) {
		/* Flush stale FIFO samples captured under the previous range */
		ret = da618_fifo_clear_stream(s);
	}
#endif

out_unlock:
	k_mutex_unlock(s->mutex);
	return ret;
}

static int da618_get_resolution(const struct motion_sensor_t *s)
{
	ARG_UNUSED(s);

	return DA618_RESOLUTION;
}

static int da618_set_data_rate(const struct motion_sensor_t *s, int rate,
			       int rnd)
{
	struct da618_drv_data *data = da618_get_drv_data(s);
	int ret;

	k_mutex_lock(s->mutex, K_FOREVER);

	if (rate <= 0) {
		ret = da618_write8(s, DA618_REG_MODE_AXIS, DA618_PWR_OFF);
		if (ret != EC_SUCCESS) {
			goto out_unlock;
		}
		data->base.odr = 0;
#ifdef DA618_INT_EVENT
		if (data->fifo_enabled) {
			/*
			 * Discard unread pre-suspend frames so they are not
			 * tagged with the next wake-up IRQ timestamp.
			 */
			ret = da618_fifo_clear_stream(s);
		}
#endif
		goto out_unlock;
	}

	uint8_t odr_reg = da618_odr_to_reg((uint32_t)rate);

	if (rnd && da618_reg_to_odr(odr_reg) < rate &&
	    odr_reg < DA618_ODR_1600HZ) {
		odr_reg++;
	}

	ret = da618_write8(s, DA618_REG_MODE_ODR, DA618_PERF_MODE | odr_reg);
	if (ret != EC_SUCCESS) {
		goto out_unlock;
	}

	if (data->base.odr == 0) {
		ret = da618_write8(s, DA618_REG_MODE_AXIS, 0x00);
		if (ret != EC_SUCCESS) {
			goto out_unlock;
		}
		k_msleep(DA618_WAKEUP_DELAY_MS);
	}

	data->base.odr = da618_reg_to_odr(odr_reg);

out_unlock:
	k_mutex_unlock(s->mutex);
	return ret;
}

static int da618_get_data_rate(const struct motion_sensor_t *s)
{
	const struct da618_drv_data *data = da618_get_drv_data(s);

	return data->base.odr;
}

static int da618_set_offset(const struct motion_sensor_t *s,
			    const int16_t *offset, int16_t temp)
{
	struct da618_drv_data *data = da618_get_drv_data(s);

	ARG_UNUSED(temp);

	k_mutex_lock(s->mutex, K_FOREVER);
	data->offset[X] = offset[X];
	data->offset[Y] = offset[Y];
	data->offset[Z] = offset[Z];
	k_mutex_unlock(s->mutex);

	return EC_SUCCESS;
}

static int da618_get_offset(const struct motion_sensor_t *s, int16_t *offset,
			    int16_t *temp)
{
	const struct da618_drv_data *data = da618_get_drv_data(s);

	k_mutex_lock(s->mutex, K_FOREVER);
	offset[X] = data->offset[X];
	offset[Y] = data->offset[Y];
	offset[Z] = data->offset[Z];
	k_mutex_unlock(s->mutex);

	*temp = (int16_t)EC_MOTION_SENSE_INVALID_CALIB_TEMP;
	return EC_SUCCESS;
}

static int da618_wait_and_read_raw(const struct motion_sensor_t *s, intv3_t v)
{
	uint8_t raw[DA618_XYZ_DATA_LEN];
	int status = 0;
	int ret;

	k_msleep(DA618_CALIB_SAMPLE_DELAY_MS);
	for (uint8_t tries = 0; tries < DA618_CALIB_POLL_RETRIES; tries++) {
		if (tries > 0) {
			k_msleep(DA618_CALIB_POLL_DELAY_MS);
		}
		ret = da618_read8(s, DA618_REG_MOTION_FLAG2, &status);
		if (ret != EC_SUCCESS) {
			return ret;
		}
		if (status & DA618_NEW_DATA_INT) {
			break;
		}
	}

	if (!(status & DA618_NEW_DATA_INT)) {
		return EC_ERROR_TIMEOUT;
	}

	ret = da618_read_block(s, DA618_REG_ACC_X_LSB, raw, sizeof(raw));
	if (ret != EC_SUCCESS) {
		return ret;
	}

	da618_normalize(s, v, raw, 0, NULL);
	return EC_SUCCESS;
}

static int da618_perform_calib(struct motion_sensor_t *s, int enable)
{
	struct da618_drv_data *data = da618_get_drv_data(s);
	int saved_odr, saved_axis, saved_fifo, saved_int_set2;
	int64_t sum_delta[3] = { 0, 0, 0 };
	int16_t new_offset[3] = { 0, 0, 0 };
	bool restore_failed = false;
	intv3_t target;
	int ret;

	if (!enable) {
		return EC_SUCCESS;
	}

	k_mutex_lock(s->mutex, K_FOREVER);

	if (s->current_range <= 0) {
		ret = EC_ERROR_INVAL;
		goto out_unlock;
	}

	/*
	 * DS_da618G Sec. 2.1 Table 2 (Sensitivity So) & Sec. 4.1.2 (Zero-g
	 * level): on a flat horizontal surface, ideal output is (0g, 0g, +1g).
	 * At 16-bit resolution over +/-current_range g, +1g is
	 * So = 2^15 / current_range counts (16384, 8192, 4096, 2048 LSB/g for
	 * +/-2, 4, 8, 16 g).
	 */
	target[X] = 0;
	target[Y] = 0;
	target[Z] = BIT(15) / s->current_range;

	ret = da618_read8(s, DA618_REG_MODE_ODR, &saved_odr);
	if (ret != EC_SUCCESS) {
		goto out_unlock;
	}
	ret = da618_read8(s, DA618_REG_MODE_AXIS, &saved_axis);
	if (ret != EC_SUCCESS) {
		goto out_unlock;
	}
	ret = da618_read8(s, DA618_REG_FIFO_CTRL, &saved_fifo);
	if (ret != EC_SUCCESS) {
		goto out_unlock;
	}
	ret = da618_read8(s, DA618_REG_INT_SET2, &saved_int_set2);
	if (ret != EC_SUCCESS) {
		goto out_unlock;
	}

	ret = da618_write8(s, DA618_REG_FIFO_CTRL,
			   DA618_FIFO_MODE_BYPASS | DA618_FIFO_CLR);
	if (ret != EC_SUCCESS) {
		goto out_restore;
	}
	ret = da618_write8(s, DA618_REG_INT_SET2,
			   saved_int_set2 | DA618_INT_NEW_DATA_EN);
	if (ret != EC_SUCCESS) {
		goto out_restore;
	}
	ret = da618_write8(s, DA618_REG_MODE_ODR,
			   DA618_PERF_MODE | DA618_ODR_100HZ);
	if (ret != EC_SUCCESS) {
		goto out_restore;
	}
	ret = da618_write8(s, DA618_REG_MODE_AXIS, 0x00);
	if (ret != EC_SUCCESS) {
		goto out_restore;
	}
	k_msleep(DA618_WAKEUP_DELAY_MS);

	/* Discard the first post-wakeup sample (i == 0) before averaging. */
	for (uint8_t i = 0; i <= DA618_CALIB_SAMPLES; i++) {
		intv3_t sample;

		ret = da618_wait_and_read_raw(s, sample);
		if (ret != EC_SUCCESS) {
			goto out_restore;
		}
		if (i == 0) {
			continue;
		}
		sum_delta[X] += sample[X] - target[X];
		sum_delta[Y] += sample[Y] - target[Y];
		sum_delta[Z] += sample[Z] - target[Z];
	}

	/*
	 * Convert the mean calibration error (sum_delta / N, in raw 16-bit
	 * counts) into EC 1/1024 g (2^-10 g) offset units -- the inverse of
	 * da618_normalize():
	 *   offset = -(mean_err / So) * 2^10
	 *          = -((sum_delta / N) / (2^15 / range)) * 2^10
	 *          = -(sum_delta * range) / (N << 5)
	 * Negated because da618_normalize() adds the stored offset to samples.
	 */
	for (uint8_t i = X; i <= Z; i++) {
		int64_t off = -round_divide(sum_delta[i] * s->current_range,
					    DA618_CALIB_SAMPLES << 5);

		new_offset[i] = clamp(off, INT16_MIN, INT16_MAX);
	}

out_restore:
	if ((saved_fifo & DA618_FIFO_MODE_MASK) != DA618_FIFO_MODE_BYPASS) {
		saved_fifo |= DA618_FIFO_CLR;
	}
	/*
	 * Attempt all register restores unconditionally. Log restore errors
	 * without overriding an earlier calibration failure return code.
	 */
	restore_failed |= da618_write8(s, DA618_REG_INT_SET2, saved_int_set2) !=
			  EC_SUCCESS;
	restore_failed |= da618_write8(s, DA618_REG_MODE_ODR, saved_odr) !=
			  EC_SUCCESS;
	restore_failed |= da618_write8(s, DA618_REG_MODE_AXIS, saved_axis) !=
			  EC_SUCCESS;
	restore_failed |= da618_write8(s, DA618_REG_FIFO_CTRL, saved_fifo) !=
			  EC_SUCCESS;
	if (restore_failed) {
		LOG_ERR("%s: failed to restore regs after calib", s->name);
		if (ret == EC_SUCCESS) {
			ret = EC_ERROR_HW_INTERNAL;
		}
	}
	if (ret == EC_SUCCESS) {
		memcpy(data->offset, new_offset, sizeof(data->offset));
	}

out_unlock:
	k_mutex_unlock(s->mutex);
	return ret;
}

static int da618_read(const struct motion_sensor_t *s, intv3_t v)
{
	const struct da618_drv_data *data = da618_get_drv_data(s);
	uint8_t raw[DA618_XYZ_DATA_LEN];
	int ret;

	k_mutex_lock(s->mutex, K_FOREVER);
	if (s->current_range <= 0) {
		ret = EC_ERROR_INVAL;
		goto out_unlock;
	}

	if (data->fifo_enabled) {
		/*
		 * DS_da618G Sec. 5.1.5: reading 0x02..0x07 while FIFO mode is
		 * active pops queued FIFO samples; return the last drained
		 * normalized reading instead of stealing from the host stream.
		 */
		if (v != s->raw_xyz) {
			memcpy(v, s->raw_xyz, sizeof(intv3_t));
		}
		ret = EC_SUCCESS;
	} else {
		ret = da618_read_block(s, DA618_REG_ACC_X_LSB, raw,
				       sizeof(raw));
		if (ret == EC_SUCCESS) {
			da618_normalize(s, v, raw, s->current_range,
					data->offset);
		}
	}

out_unlock:
	k_mutex_unlock(s->mutex);

	return ret;
}

#ifdef DA618_INT_EVENT
static atomic_t last_irq_timestamp;

static int da618_enable_interrupt(const struct motion_sensor_t *s, bool enable)
{
	struct da618_drv_data *data = da618_get_drv_data(s);
	int ret;

	if (!da618_is_int_node(s)) {
		return EC_ERROR_NOT_HANDLED;
	}

	k_mutex_lock(s->mutex, K_FOREVER);

	if (enable) {
		ret = da618_fifo_clear_stream(s);
		if (ret != EC_SUCCESS) {
			goto out_unlock;
		}
		data->fifo_enabled = true;

		ret = da618_write8(s, DA618_REG_INT_MAP2,
				   DA618_INT1_MAP_FIFO_FULL |
					   DA618_INT1_MAP_WATERMARK);
		if (ret != EC_SUCCESS) {
			goto out_disable_fifo;
		}

		ret = da618_write8(s, DA618_REG_INT_SET0,
				   DA618_INT_WATERMARK_EN |
					   DA618_INT_FIFO_FULL_EN);
		if (ret != EC_SUCCESS) {
			goto out_disable_fifo;
		}
	} else {
		ret = da618_write8(s, DA618_REG_INT_SET0, 0x00);
		if (ret != EC_SUCCESS) {
			goto out_unlock;
		}

		ret = da618_write8(s, DA618_REG_INT_MAP2, 0x00);
		if (ret != EC_SUCCESS) {
			goto out_unlock;
		}

		ret = da618_write8(s, DA618_REG_FIFO_CTRL,
				   DA618_FIFO_MODE_BYPASS | DA618_FIFO_CLR);
		if (ret != EC_SUCCESS) {
			goto out_unlock;
		}
		data->fifo_enabled = false;
	}

	k_mutex_unlock(s->mutex);
	return EC_SUCCESS;

out_disable_fifo:
	if (da618_write8(s, DA618_REG_FIFO_CTRL,
			 DA618_FIFO_MODE_BYPASS | DA618_FIFO_CLR) ==
	    EC_SUCCESS) {
		data->fifo_enabled = false;
	}

out_unlock:
	k_mutex_unlock(s->mutex);
	return ret;
}

test_mockable void da618_interrupt(enum gpio_signal signal)
{
	ARG_UNUSED(signal);

	atomic_set(&last_irq_timestamp, (atomic_val_t)__hw_clock_source_read());
	task_set_event(TASK_ID_MOTIONSENSE, DA618_INT_EVENT);
}

static void da618_process_fifo_frames(struct motion_sensor_t *s,
				      const uint8_t *buf, size_t num_bytes,
				      int range, const int16_t offset[3],
				      uint32_t timestamp)
{
	intv3_t sample;

	if (num_bytes == 0)
		/* Nothing to do */
		return;

	for (size_t pos = 0; pos < num_bytes; pos += DA618_XYZ_DATA_LEN) {
		const int *v = sample;

		da618_normalize(s, sample, &buf[pos], range, offset);

		if (IS_ENABLED(CONFIG_PLATFORM_EC_ACCEL_SPOOF_MODE) &&
		    (s->flags & MOTIONSENSE_FLAG_IN_SPOOF_MODE)) {
			v = s->spoof_xyz;
		}

		if (IS_ENABLED(CONFIG_PLATFORM_EC_ACCEL_FIFO)) {
			struct ec_response_motion_sensor_data resp = {
				.flags = 0,
				.sensor_num = s - motion_sensors,
				.data = {
					[X] = v[X],
					[Y] = v[Y],
					[Z] = v[Z],
				},
			};

			motion_sense_fifo_stage_data(&resp, s, 3, timestamp);
		} else {
			k_mutex_lock(s->mutex, K_FOREVER);
			memcpy(s->raw_xyz, v, sizeof(s->raw_xyz));
			k_mutex_unlock(s->mutex);
			motion_sense_push_raw_xyz(s);
		}
	}

	if (IS_ENABLED(CONFIG_PLATFORM_EC_ACCEL_FIFO)) {
		k_mutex_lock(s->mutex, K_FOREVER);
		memcpy(s->raw_xyz, sample, sizeof(s->raw_xyz));
		k_mutex_unlock(s->mutex);
	}
}

static int da618_irq_handler(struct motion_sensor_t *s, uint32_t *event)
{
	const struct da618_drv_data *data = da618_get_drv_data(s);
	bool read_any_data = false;
	int ret;

	if (!(*event & DA618_INT_EVENT) || !da618_is_int_node(s)) {
		return EC_ERROR_NOT_HANDLED;
	}

	for (uint8_t iter = 0; iter < DA618_MAX_IRQ_LOOPS; iter++) {
		uint32_t irq_timestamp =
			(uint32_t)atomic_get(&last_irq_timestamp);
		uint8_t fifo_buf[DA618_FIFO_BUFFER_SIZE];
		int16_t offset[3];
		int fifo_status;
		int entries;
		int frames;
		size_t bytes;
		int range;

		k_mutex_lock(s->mutex, K_FOREVER);
		if (!data->fifo_enabled) {
			k_mutex_unlock(s->mutex);
			ret = read_any_data ? EC_SUCCESS : EC_ERROR_NOT_HANDLED;
			goto out;
		}
		ret = da618_read8(s, DA618_REG_FIFO_STATUS, &fifo_status);
		if (ret != EC_SUCCESS) {
			k_mutex_unlock(s->mutex);
			goto out_clear;
		}

		entries = min(fifo_status & DA618_FIFO_ENTRIES_MASK,
			      DA618_FIFO_MAX_ENTRIES);
		if (entries == 0) {
			k_mutex_unlock(s->mutex);
			ret = read_any_data ? EC_SUCCESS : EC_ERROR_NOT_HANDLED;
			goto out;
		}

		frames = min(entries, DA618_FIFO_CHUNK_FRAMES);
		bytes = frames * DA618_XYZ_DATA_LEN;
		ret = da618_read_block(s, DA618_REG_ACC_X_LSB, fifo_buf, bytes);
		range = s->current_range;
		memcpy(offset, data->offset, sizeof(offset));
		k_mutex_unlock(s->mutex);
		if (ret != EC_SUCCESS) {
			goto out_clear;
		}

		da618_process_fifo_frames(s, fifo_buf, bytes, range, offset,
					  irq_timestamp);
		read_any_data = true;
	}

	LOG_ERR("%s: FIFO IRQ stuck", s->name);
	ret = EC_ERROR_HW_INTERNAL;

out_clear:
	/* Best-effort flush so edge-triggered active-low INT1 can deassert. */
	k_mutex_lock(s->mutex, K_FOREVER);
	if (data->fifo_enabled) {
		(void)da618_fifo_clear_stream(s);
	}
	k_mutex_unlock(s->mutex);

out:
	if (read_any_data && IS_ENABLED(CONFIG_PLATFORM_EC_ACCEL_FIFO)) {
		motion_sense_fifo_commit_data();
	}
	return ret;
}
#endif /* DA618_INT_EVENT */

static int da618_init(struct motion_sensor_t *s)
{
	struct da618_drv_data *data = da618_get_drv_data(s);
	int chip_id;
	int ret;

	__ASSERT_NO_MSG(s->mutex != NULL);
	__ASSERT_NO_MSG(s->drv_data != NULL);

	if (s->chip != MOTIONSENSE_CHIP_DA618) {
		return EC_ERROR_HW_INTERNAL;
	}

	ret = da618_read8(s, DA618_REG_CHIP_ID, &chip_id);
	if (ret != EC_SUCCESS) {
		return ret;
	}
	if (chip_id != DA618_CHIP_ID) {
		LOG_ERR("%s: unexpected chip ID %#x", s->name, chip_id);
		return EC_ERROR_HW_INTERNAL;
	}

	k_mutex_lock(s->mutex, K_FOREVER);

	ret = da618_write8(s, DA618_REG_SPI_CONFIG, DA618_SOFT_RESET_VAL);
	if (ret != EC_SUCCESS) {
		goto out_unlock;
	}
	k_msleep(DA618_RESET_DELAY_MS);
	data->fifo_enabled = false;

	ret = da618_write8(s, DA618_REG_MODE_AXIS, DA618_PWR_OFF);
	if (ret != EC_SUCCESS) {
		goto out_unlock;
	}
	data->base.odr = 0;

#ifdef DA618_INT_EVENT
	if (da618_is_int_node(s)) {
		ret = da618_write8(s, DA618_REG_INT_CONFIG,
				   DA618_INT1_ACTIVE_LOW);
		if (ret != EC_SUCCESS) {
			goto out_unlock;
		}
		ret = da618_write8(s, DA618_REG_INT_LATCH, 0x00);
		if (ret != EC_SUCCESS) {
			goto out_unlock;
		}
	}
#endif

	k_mutex_unlock(s->mutex);

	ret = sensor_init_done(s);
	if (ret != EC_SUCCESS) {
		return ret;
	}

#ifdef DA618_INT_EVENT
	if (da618_is_int_node(s) && !motion_sensor_in_forced_mode(s)) {
		ret = da618_enable_interrupt(s, true);
		if (ret != EC_SUCCESS) {
			return ret;
		}
	}
#endif

	return EC_SUCCESS;

out_unlock:
	k_mutex_unlock(s->mutex);
	return ret;
}

const struct accelgyro_drv da618_accel_drv = {
	.init = da618_init,
	.read = da618_read,
	.set_range = da618_set_range,
	.get_resolution = da618_get_resolution,
	.set_data_rate = da618_set_data_rate,
	.get_data_rate = da618_get_data_rate,
	.set_offset = da618_set_offset,
	.get_offset = da618_get_offset,
	.perform_calib = da618_perform_calib,
#ifdef DA618_INT_EVENT
	.enable_interrupt = da618_enable_interrupt,
	.interrupt = da618_interrupt,
	.irq_handler = da618_irq_handler,
#endif
};
