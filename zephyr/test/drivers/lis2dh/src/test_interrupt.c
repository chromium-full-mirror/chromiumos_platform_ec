/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "driver/accel_lis2dh.h"

#ifdef ACCEL_LIS2DH_INT_ENABLE

#include "driver/accel_lis2dh_public.h"
#include "emul/emul_common_i2c.h"
#include "emul/emul_lis2dh.h"
#include "hwtimer.h"
#include "motion_sense.h"
#include "motion_sense_fifo.h"
#include "test/drivers/test_state.h"

#include <zephyr/drivers/gpio.h>
#include <zephyr/ztest.h>

#define LIS2DH_NODE DT_NODELABEL(lis2dh_emul)
#define ACC_SENSOR_ID SENSOR_ID(DT_NODELABEL(ms_lis2dh_accel))

static const struct emul *emul = EMUL_DT_GET(LIS2DH_NODE);
static struct motion_sensor_t *acc = &motion_sensors[ACC_SENSOR_ID];

static int count_fifo_src_reads(const struct emul *target, int reg,
				uint8_t *val, int bytes, void *data)
{
	int *reads = data;

	ARG_UNUSED(target);
	ARG_UNUSED(val);
	ARG_UNUSED(bytes);

	if (reg == LIS2DH_FIFO_SRC_ADDR) {
		(*reads)++;
	}
	return 1;
}

struct multi_pass_ctx {
	int fifo_src_reads;
	const int16_t *next_sample;
	uint8_t next_sample_sz;
};

static int inject_second_pass_sample(const struct emul *target, int reg,
				     uint8_t *val, int bytes, void *data)
{
	struct multi_pass_ctx *ctx = data;

	ARG_UNUSED(val);
	ARG_UNUSED(bytes);

	if (reg == LIS2DH_FIFO_SRC_ADDR) {
		ctx->fifo_src_reads++;
		if (ctx->fifo_src_reads == 2) {
			lis2dh_emul_set_fifo_data(target, ctx->next_sample,
						  ctx->next_sample_sz);
		}
	}
	return 1;
}

ZTEST_USER(lis2dh, test_lis2dh__samples_fifo_read)
{
	struct stprivate_data *drvdata = acc->drv_data;
	int16_t fake_sample[] = { 10, 20, 30, 40, 50, 60 };
	uint32_t evt = ACCEL_LIS2DH_INT_EVENT;
	static struct ec_response_motion_sensor_data
		fifo_data[ARRAY_SIZE(fake_sample) / 3 * 2];
	int count;
	uint16_t read_byte_count;
	int i;

	/* Basic initialization works. */
	zassert_ok(lis2dh_drv.init(acc));

	/* Clear out the soft motionsense FIFO */
	motion_sense_fifo_reset();

	/* Set data rate to 10Hz, without this the FIFO will never be enabled */
	acc->config[SENSOR_CONFIG_AP].odr = 10000;
	acc->drv->set_data_rate(acc, 10000, 1);
	acc->oversampling_ratio = 1;

	/* Verify fifo mode is enabled */
	zassert_true(lis2dh_emul_is_fifo_enabled(emul));

	/* Reading requires a range to be set. Use 1 so it has no effect
	 * when scaling samples. Also need to set the sensor resolution
	 * manually.
	 */
	lis2dh_drv.set_range(acc, 1, 0);
	drvdata->resol = LIS2DH_RESOLUTION;

	/*
	 * Samples from the lis2dh are left aligned so shift left by requiired
	 * amount.
	 */
	for (i = 0; i < ARRAY_SIZE(fake_sample); i++) {
		fake_sample[i] <<= (15 - LIS2DH_RESOLUTION);
	}
	/* Add data to the lis2dh emulated fifo */
	lis2dh_emul_set_fifo_data(emul, fake_sample, sizeof(fake_sample));

	/* Run interrupt handler */
	zassert_ok(lis2dh_drv.irq_handler(acc, &evt));

	/* Read data has been queue up in the motion_sense fifo */
	count = motion_sense_fifo_read(sizeof(fifo_data),
				       ARRAY_SIZE(fake_sample) / 3 * 2,
				       fifo_data, &read_byte_count);

	/*
	 * Each accel sample is paired with a timestamp entry so there should be
	 * 2 entries for each 3 samples in the fake_sample array.
	 */
	zassert_equal(count, ARRAY_SIZE(fake_sample) / 3 * 2);

	/*
	 * Validate each set of sensor XYZ samples.
	 * fifo_data[0] -> timestamp, fifo_data[1] -> sensor XYZ sample
	 * fifo_data[2] -> timestamp, fifo_data[3] -> sensor XYZ sample
	 */
	for (i = 0; i < ARRAY_SIZE(fake_sample) / 3; i++) {
		zassert_equal(fifo_data[i * 2].flags,
			      MOTIONSENSE_SENSOR_FLAG_TIMESTAMP);
		zassert_equal(fifo_data[i * 2].sensor_num, ACC_SENSOR_ID);
		zassert_equal(fifo_data[i * 2 + 1].data[X], fake_sample[i * 3]);
		zassert_equal(fifo_data[i * 2 + 1].data[Y],
			      fake_sample[i * 3 + 1]);
		zassert_equal(fifo_data[i * 2 + 1].data[Z],
			      fake_sample[i * 3 + 2]);
	}
}

static void setup_fifo_timestamp_test(void)
{
	struct stprivate_data *drvdata = acc->drv_data;

	zassert_ok(lis2dh_drv.init(acc));
	motion_sense_fifo_reset();

	acc->config[SENSOR_CONFIG_AP].odr = 200000;
	acc->drv->set_data_rate(acc, 200000, 1);
	acc->collection_rate = 5 * USEC_PER_MSEC;
	acc->oversampling_ratio = 1;
	acc->spreading_threshold = 2;
	motion_sense_set_data_period(ACC_SENSOR_ID, acc->collection_rate);

	lis2dh_drv.set_range(acc, 1, 0);
	drvdata->resol = LIS2DH_RESOLUTION;
}

ZTEST_USER(lis2dh, test_lis2dh__samples_fifo_timestamps_three_samples)
{
	int16_t fake_sample[] = { 10, 20, 30, 40, 50, 60, 70, 80, 90 };
	const int num_samples = ARRAY_SIZE(fake_sample) / 3;
	const uint8_t orig_threshold = acc->spreading_threshold;
	uint32_t evt = ACCEL_LIS2DH_INT_EVENT;
	static struct ec_response_motion_sensor_data
		fifo_data[ARRAY_SIZE(fake_sample) / 3 * 2 + 1];
	int count;
	uint16_t read_byte_count;
	uint32_t ts_before;
	uint32_t ts_after;
	uint32_t anchor_ts;
	int i;

	setup_fifo_timestamp_test();

	for (i = 0; i < ARRAY_SIZE(fake_sample); i++) {
		fake_sample[i] <<= (15 - LIS2DH_RESOLUTION);
	}

	/*
	 * Add 3 samples to the emulated FIFO. In hardware, WTM = 1 triggers the
	 * interrupt when the 2nd sample enters the FIFO, and a 3rd sample can
	 * enter before the bottom-half handler drains the FIFO.
	 */
	lis2dh_emul_set_fifo_data(emul, fake_sample, sizeof(fake_sample));
	ts_before = __hw_clock_source_read();
	lis2dh_interrupt(0);
	ts_after = __hw_clock_source_read();

	zassert_ok(lis2dh_drv.irq_handler(acc, &evt));

	count = motion_sense_fifo_read(sizeof(fifo_data), ARRAY_SIZE(fifo_data),
				       fifo_data, &read_byte_count);
	acc->spreading_threshold = orig_threshold;
	motion_sense_set_data_period(ACC_SENSOR_ID, 0);

	zassert_equal(count, num_samples * 2);
	zassert_equal(read_byte_count, num_samples * 2 * sizeof(fifo_data[0]));

	/*
	 * Verify the 2nd sample is anchored at the latched IRQ timestamp, the
	 * 1st sample is 1 period earlier, and the 3rd sample is 1 period later.
	 */
	anchor_ts = fifo_data[2].timestamp;
	zassert_true(anchor_ts >= ts_before && anchor_ts <= ts_after,
		     "anchor_ts=%u not in [%u, %u]", anchor_ts, ts_before,
		     ts_after);
	zassert_equal(fifo_data[0].timestamp, anchor_ts - acc->collection_rate);
	zassert_equal(fifo_data[4].timestamp, anchor_ts + acc->collection_rate);

	for (i = 0; i < num_samples; i++) {
		zassert_equal(fifo_data[i * 2].flags,
			      MOTIONSENSE_SENSOR_FLAG_TIMESTAMP);
		zassert_equal(fifo_data[i * 2].sensor_num, ACC_SENSOR_ID);
		zassert_equal(fifo_data[i * 2 + 1].data[X], fake_sample[i * 3]);
		zassert_equal(fifo_data[i * 2 + 1].data[Y],
			      fake_sample[i * 3 + 1]);
		zassert_equal(fifo_data[i * 2 + 1].data[Z],
			      fake_sample[i * 3 + 2]);
	}
}

ZTEST_USER(lis2dh, test_lis2dh__samples_fifo_timestamps_multi_pass)
{
	int16_t first_pass[] = { 10, 20, 30, 40, 50, 60 };
	int16_t second_pass[] = { 70, 80, 90 };
	const uint8_t orig_threshold = acc->spreading_threshold;
	struct multi_pass_ctx ctx = {
		.fifo_src_reads = 0,
		.next_sample = second_pass,
		.next_sample_sz = sizeof(second_pass),
	};
	uint32_t evt = ACCEL_LIS2DH_INT_EVENT;
	static struct ec_response_motion_sensor_data fifo_data[7];
	int count;
	uint16_t read_byte_count;
	uint32_t ts_before;
	uint32_t ts_after;
	uint32_t anchor_ts;
	int i;

	setup_fifo_timestamp_test();

	for (i = 0; i < ARRAY_SIZE(first_pass); i++) {
		first_pass[i] <<= (15 - LIS2DH_RESOLUTION);
	}
	for (i = 0; i < ARRAY_SIZE(second_pass); i++) {
		second_pass[i] <<= (15 - LIS2DH_RESOLUTION);
	}

	/*
	 * Pass 1 drains 2 samples anchored to sample 2, then a 3rd sample
	 * arrives before Pass 2 re-polls FIFO_SRC_REG.
	 */
	lis2dh_emul_set_fifo_data(emul, first_pass, sizeof(first_pass));
	ts_before = __hw_clock_source_read();
	lis2dh_interrupt(0);
	ts_after = __hw_clock_source_read();

	i2c_common_emul_set_read_func(emul_lis2dh_get_i2c_common_data(emul),
				      inject_second_pass_sample, &ctx);

	zassert_ok(lis2dh_drv.irq_handler(acc, &evt));

	count = motion_sense_fifo_read(sizeof(fifo_data), ARRAY_SIZE(fifo_data),
				       fifo_data, &read_byte_count);
	acc->spreading_threshold = orig_threshold;
	motion_sense_set_data_period(ACC_SENSOR_ID, 0);

	zassert_equal(ctx.fifo_src_reads, 3);
	zassert_equal(count, 6);
	zassert_equal(read_byte_count, 6 * sizeof(fifo_data[0]));

	anchor_ts = fifo_data[2].timestamp;
	zassert_true(anchor_ts >= ts_before && anchor_ts <= ts_after,
		     "anchor_ts=%u not in [%u, %u]", anchor_ts, ts_before,
		     ts_after);
	zassert_equal(fifo_data[0].timestamp, anchor_ts - acc->collection_rate);
	zassert_equal(fifo_data[4].timestamp, anchor_ts + acc->collection_rate);

	for (i = 0; i < 2; i++) {
		zassert_equal(fifo_data[i * 2].flags,
			      MOTIONSENSE_SENSOR_FLAG_TIMESTAMP);
		zassert_equal(fifo_data[i * 2].sensor_num, ACC_SENSOR_ID);
		zassert_equal(fifo_data[i * 2 + 1].data[X], first_pass[i * 3]);
		zassert_equal(fifo_data[i * 2 + 1].data[Y],
			      first_pass[i * 3 + 1]);
		zassert_equal(fifo_data[i * 2 + 1].data[Z],
			      first_pass[i * 3 + 2]);
	}
	zassert_equal(fifo_data[4].flags, MOTIONSENSE_SENSOR_FLAG_TIMESTAMP);
	zassert_equal(fifo_data[4].sensor_num, ACC_SENSOR_ID);
	zassert_equal(fifo_data[5].data[X], second_pass[X]);
	zassert_equal(fifo_data[5].data[Y], second_pass[Y]);
	zassert_equal(fifo_data[5].data[Z], second_pass[Z]);
}

ZTEST_USER(lis2dh, test_lis2dh__samples_fifo_timestamps_single_sample)
{
	int16_t first_pass[] = { 12, 24, 36 };
	int16_t second_pass[] = { 48, 60, 72 };
	const uint8_t orig_threshold = acc->spreading_threshold;
	struct multi_pass_ctx ctx = {
		.fifo_src_reads = 0,
		.next_sample = second_pass,
		.next_sample_sz = sizeof(second_pass),
	};
	uint32_t evt = ACCEL_LIS2DH_INT_EVENT;
	static struct ec_response_motion_sensor_data fifo_data[5];
	int count;
	uint16_t read_byte_count;
	uint32_t ts_before;
	uint32_t ts_after;
	uint32_t anchor_ts;
	int i;

	setup_fifo_timestamp_test();

	for (i = 0; i < ARRAY_SIZE(first_pass); i++) {
		first_pass[i] <<= (15 - LIS2DH_RESOLUTION);
	}
	for (i = 0; i < ARRAY_SIZE(second_pass); i++) {
		second_pass[i] <<= (15 - LIS2DH_RESOLUTION);
	}

	/*
	 * Simulate a non-watermark interrupt (e.g., double-tap) firing when
	 * only 1 sample is in the FIFO, followed by a 2nd sample arriving on
	 * Pass 2. Sample 1 must anchor at irq_ts and sample 2 must step forward
	 * by 1 period rather than duplicating irq_ts.
	 */
	lis2dh_emul_set_fifo_data(emul, first_pass, sizeof(first_pass));
	ts_before = __hw_clock_source_read();
	lis2dh_interrupt(0);
	ts_after = __hw_clock_source_read();

	i2c_common_emul_set_read_func(emul_lis2dh_get_i2c_common_data(emul),
				      inject_second_pass_sample, &ctx);

	zassert_ok(lis2dh_drv.irq_handler(acc, &evt));

	count = motion_sense_fifo_read(sizeof(fifo_data), ARRAY_SIZE(fifo_data),
				       fifo_data, &read_byte_count);
	acc->spreading_threshold = orig_threshold;
	motion_sense_set_data_period(ACC_SENSOR_ID, 0);

	zassert_equal(ctx.fifo_src_reads, 3);
	zassert_equal(count, 4);
	zassert_equal(read_byte_count, 4 * sizeof(fifo_data[0]));

	anchor_ts = fifo_data[0].timestamp;
	zassert_true(anchor_ts >= ts_before && anchor_ts <= ts_after,
		     "anchor_ts=%u not in [%u, %u]", anchor_ts, ts_before,
		     ts_after);
	zassert_equal(fifo_data[2].timestamp, anchor_ts + acc->collection_rate);

	zassert_equal(fifo_data[0].flags, MOTIONSENSE_SENSOR_FLAG_TIMESTAMP);
	zassert_equal(fifo_data[0].sensor_num, ACC_SENSOR_ID);
	zassert_equal(fifo_data[1].data[X], first_pass[X]);
	zassert_equal(fifo_data[1].data[Y], first_pass[Y]);
	zassert_equal(fifo_data[1].data[Z], first_pass[Z]);

	zassert_equal(fifo_data[2].flags, MOTIONSENSE_SENSOR_FLAG_TIMESTAMP);
	zassert_equal(fifo_data[2].sensor_num, ACC_SENSOR_ID);
	zassert_equal(fifo_data[3].data[X], second_pass[X]);
	zassert_equal(fifo_data[3].data[Y], second_pass[Y]);
	zassert_equal(fifo_data[3].data[Z], second_pass[Z]);
}

ZTEST_USER(lis2dh, test_lis2dh__samples_fifo_read_long)
{
	struct stprivate_data *drvdata = acc->drv_data;
	int16_t fake_sample[(FIFO_READ_LEN / OUT_XYZ_SIZE) * 3 + 6];
	const int num_samples = ARRAY_SIZE(fake_sample) / 3;
	uint32_t evt = ACCEL_LIS2DH_INT_EVENT;
	static struct ec_response_motion_sensor_data
		fifo_data[ARRAY_SIZE(fake_sample) / 3 * 2];
	int fifo_src_reads = 0;
	int count;
	uint16_t read_byte_count;
	int i;

	/* Basic initialization works. */
	zassert_ok(lis2dh_drv.init(acc));

	/* Clear out the soft motionsense FIFO */
	motion_sense_fifo_reset();

	/* Set data rate to 10Hz, without this the FIFO will never be enabled */
	acc->config[SENSOR_CONFIG_AP].odr = 10000;
	acc->drv->set_data_rate(acc, 10000, 1);
	acc->oversampling_ratio = 1;
	/* Space the samples so each one gets a distinct timestamp. */
	acc->collection_rate = 100 * USEC_PER_MSEC;

	/* Verify fifo mode is enabled */
	zassert_true(lis2dh_emul_is_fifo_enabled(emul));

	/* Reading requires a range to be set. Use 1 so it has no effect
	 * when scaling samples. Also need to set the sensor resolution
	 * manually.
	 */
	lis2dh_drv.set_range(acc, 1, 0);
	drvdata->resol = LIS2DH_RESOLUTION;

	/*
	 * Create samples of 2, 4, 6, ... 8, 10, 12, ... 14, 16, 18 for 10 XYZ
	 * sample triplets. This will exceed FIFO_READ_LEN;
	 */
	for (i = 0; i < ARRAY_SIZE(fake_sample); i++) {
		fake_sample[i] = ((i + 1) * 2) << (15 - LIS2DH_RESOLUTION);
	}

	/* Add data to the lis2dh emulated fifo */
	lis2dh_emul_set_fifo_data(emul, fake_sample,
				  (uint8_t)(sizeof(fake_sample)));

	i2c_common_emul_set_read_func(emul_lis2dh_get_i2c_common_data(emul),
				      count_fifo_src_reads, &fifo_src_reads);

	/* Run interrupt handler */
	zassert_ok(lis2dh_drv.irq_handler(acc, &evt));

	/*
	 * One read finds the queued samples and one read finds the FIFO
	 * empty, so a single lis2dh_load_fifo() call drained both chunks.
	 */
	zassert_equal(fifo_src_reads, 2);

	/* Read data has been queue up in the motion_sense fifo */
	count = motion_sense_fifo_read(sizeof(fifo_data),
				       ARRAY_SIZE(fake_sample) / 3 * 2,
				       fifo_data, &read_byte_count);

	/*
	 * Each accel sample is paired with a timestamp entry so there should be
	 * 2 entries for each 3 samples in the fake_sample array.
	 */
	zassert_equal(count, ARRAY_SIZE(fake_sample) / 3 * 2);

	/*
	 * Validate each set of sensor XYZ samples.
	 * Verify that all samples across both FIFO chunks are read.
	 */
	for (i = 0; i < num_samples; i++) {
		zassert_equal(fifo_data[i * 2].flags,
			      MOTIONSENSE_SENSOR_FLAG_TIMESTAMP);
		zassert_equal(fifo_data[i * 2].sensor_num, ACC_SENSOR_ID);
		zassert_equal(fifo_data[i * 2].timestamp,
			      fifo_data[(num_samples - 1) * 2].timestamp -
				      acc->collection_rate *
					      (num_samples - 1 - i));
		zassert_equal(fifo_data[i * 2 + 1].data[X], fake_sample[i * 3]);
		zassert_equal(fifo_data[i * 2 + 1].data[Y],
			      fake_sample[i * 3 + 1]);
		zassert_equal(fifo_data[i * 2 + 1].data[Z],
			      fake_sample[i * 3 + 2]);
	}
}

ZTEST_USER(lis2dh, test_lis2dh__samples_fifo_read_fail)
{
	struct stprivate_data *drvdata = acc->drv_data;
	int16_t fake_sample[] = { 10, 20, 30, 40, 50, 60 };
	uint32_t evt = ACCEL_LIS2DH_INT_EVENT;
	struct i2c_common_emul_data *common_data =
		emul_lis2dh_get_i2c_common_data(emul);
	int i;
	int rv;

	/* Basic initialization works. */
	zassert_ok(lis2dh_drv.init(acc));

	/* Clear out the soft motionsense FIFO */
	motion_sense_fifo_reset();

	/* Set data rate to 10Hz, without this the FIFO will never be enabled */
	acc->config[SENSOR_CONFIG_AP].odr = 10000;
	acc->drv->set_data_rate(acc, 10000, 1);
	acc->oversampling_ratio = 1;

	/* Verify fifo mode is enabled */
	zassert_true(lis2dh_emul_is_fifo_enabled(emul));

	/* Reading requires a range to be set. Use 1 so it has no effect
	 * when scaling samples. Also need to set the sensor resolution
	 * manually.
	 */
	lis2dh_drv.set_range(acc, 1, 0);
	drvdata->resol = LIS2DH_RESOLUTION;

	/*
	 * Samples from the lis2dh are left aligned so shift left by requiired
	 * amount.
	 */
	for (i = 0; i < ARRAY_SIZE(fake_sample); i++) {
		fake_sample[i] <<= (15 - LIS2DH_RESOLUTION);
	}
	/* Add data to the lis2dh emulated fifo */
	lis2dh_emul_set_fifo_data(emul, fake_sample, sizeof(fake_sample));

	/* Set incorrect interrupt event */
	evt = 0;
	/* Run interrupt handler */
	rv = lis2dh_drv.irq_handler(acc, &evt);
	zassert_equal(EC_ERROR_NOT_HANDLED, rv);

	/* Set FIFO_SRC_REG read to fail */
	i2c_common_emul_set_read_fail_reg(common_data, LIS2DH_FIFO_SRC_ADDR);
	evt = ACCEL_LIS2DH_INT_EVENT;
	rv = lis2dh_drv.irq_handler(acc, &evt);
	zassert_equal(EC_ERROR_INVAL, rv);
	i2c_common_emul_set_read_fail_reg(common_data,
					  I2C_COMMON_EMUL_NO_FAIL_REG);

	/* Set LIS2DH_OUT_X_L_ADDR read to fail */
	i2c_common_emul_set_read_fail_reg(common_data,
					  0x80 | LIS2DH_OUT_X_L_ADDR);
	rv = lis2dh_drv.irq_handler(acc, &evt);
	zassert_equal(EC_ERROR_INVAL, rv);
}

ZTEST_USER(lis2dh, test_lis2dh__samples_fifo_read_spoof)
{
	struct stprivate_data *drvdata = acc->drv_data;
	int16_t fake_sample[] = { 10, 20, 30, 40, 50, 60 };
	const intv3_t expected_spoof = { 50 << (15 - LIS2DH_RESOLUTION),
					 60 << (15 - LIS2DH_RESOLUTION),
					 70 << (15 - LIS2DH_RESOLUTION) };
	uint32_t evt = ACCEL_LIS2DH_INT_EVENT;
	static struct ec_response_motion_sensor_data
		fifo_data[ARRAY_SIZE(fake_sample) / 3 * 2];
	int count;
	uint16_t read_byte_count;
	int i;

	/* Basic initialization works. */
	zassert_ok(lis2dh_drv.init(acc));

	/* Clear out the soft motionsense FIFO */
	motion_sense_fifo_reset();

	/* Set data rate to 10Hz, without this the FIFO will never be enabled */
	acc->config[SENSOR_CONFIG_AP].odr = 10000;
	acc->drv->set_data_rate(acc, 10000, 1);
	acc->oversampling_ratio = 1;

	/* Verify fifo mode is enabled */
	zassert_true(lis2dh_emul_is_fifo_enabled(emul));

	/* Reading requires a range to be set. Use 1 so it has no effect
	 * when scaling samples. Also need to set the sensor resolution
	 * manually.
	 */
	lis2dh_drv.set_range(acc, 1, 0);
	drvdata->resol = LIS2DH_RESOLUTION;

	/* Enable spoof fifo spoof mode */
	acc->flags |= MOTIONSENSE_FLAG_IN_SPOOF_MODE;

	/* Set values to be spoofed */
	acc->spoof_xyz[X] = expected_spoof[X];
	acc->spoof_xyz[Y] = expected_spoof[Y];
	acc->spoof_xyz[Z] = expected_spoof[Z];

	/*
	 * Samples from the lis2dh are left aligned so shift left by requiired
	 * amount.
	 */
	for (i = 0; i < ARRAY_SIZE(fake_sample); i++) {
		fake_sample[i] <<= (15 - LIS2DH_RESOLUTION);
	}
	/* Add data to the lis2dh emulated fifo */
	lis2dh_emul_set_fifo_data(emul, fake_sample, sizeof(fake_sample));

	/* Run interrupt handler */
	zassert_ok(lis2dh_drv.irq_handler(acc, &evt));

	/* Read data has been queue up in the motion_sense fifo */
	count = motion_sense_fifo_read(sizeof(fifo_data),
				       ARRAY_SIZE(fake_sample) / 3 * 2,
				       fifo_data, &read_byte_count);

	/*
	 * Each accel sample is paired with a timestamp entry so there should be
	 * 2 entries for each 3 samples in the fake_sample array.
	 */
	zassert_equal(count, ARRAY_SIZE(fake_sample) / 3 * 2);

	/* Data from fifo should match spoof values */
	for (i = 0; i < ARRAY_SIZE(fake_sample) / 3; i++) {
		zassert_equal(fifo_data[i * 2 + 1].data[X], expected_spoof[X]);
		zassert_equal(fifo_data[i * 2 + 1].data[Y], expected_spoof[Y]);
		zassert_equal(fifo_data[i * 2 + 1].data[Z], expected_spoof[Z]);
	}

	/* raw_xyz still tracks the last sample read from the sensor */
	zassert_equal(acc->raw_xyz[X], fake_sample[3]);
	zassert_equal(acc->raw_xyz[Y], fake_sample[4]);
	zassert_equal(acc->raw_xyz[Z], fake_sample[5]);
}

ZTEST_USER(lis2dh, test_lis2dh__trigger_interrupt)
{
	struct stprivate_data *drvdata = acc->drv_data;
	int16_t fake_sample[] = { 10, 20, 30, 40, 50, 60 };
	int i;

	/* Basic initialization works. */
	zassert_ok(lis2dh_drv.init(acc));

	/* Clear out the soft motionsense FIFO */
	motion_sense_fifo_reset();

	/* Set data rate to 10Hz, without this the FIFO will never be enabled */
	acc->config[SENSOR_CONFIG_AP].odr = 10000;
	acc->drv->set_data_rate(acc, 10000, 1);
	acc->oversampling_ratio = 1;

	/* Verify fifo mode is enabled */
	zassert_true(lis2dh_emul_is_fifo_enabled(emul));

	/* Reading requires a range to be set. Use 1 so it has no effect
	 * when scaling samples. Also need to set the sensor resolution
	 * manually.
	 */
	lis2dh_drv.set_range(acc, 1, 0);
	drvdata->resol = LIS2DH_RESOLUTION;

	/* Interrupt should be inactive */
	zassert_equal(lis2dh_emul_get_interrupt_pin(emul), 0);

	/*
	 * Samples from the lis2dh are left aligned so shift left by requiired
	 * amount.
	 */
	for (i = 0; i < ARRAY_SIZE(fake_sample); i++) {
		fake_sample[i] <<= (15 - LIS2DH_RESOLUTION);
	}
	/* Add data to the lis2dh emulated fifo */
	lis2dh_emul_set_fifo_data(emul, fake_sample, sizeof(fake_sample));

	/* lis2dh fifo data should exceed watermark */
	zassert_equal(lis2dh_emul_get_interrupt_pin(emul), 1);
}

ZTEST(lis2dh, test_lis2dh_init__fail_interrupt_config)
{
	struct i2c_common_emul_data *common_data =
		emul_lis2dh_get_i2c_common_data(emul);
	int rv;

	i2c_common_emul_set_write_fail_reg(common_data, LIS2DH_FIFO_CTRL_ADDR);
	rv = lis2dh_drv.init(acc);
	zassert_equal(EC_ERROR_INVAL, rv);
}

ZTEST(lis2dh, test_lis2dh__set_range_fifo_fail)
{
	struct i2c_common_emul_data *common_data =
		emul_lis2dh_get_i2c_common_data(emul);
	int rv;

	zassert_ok(lis2dh_drv.init(acc));
	zassert_ok(acc->drv->set_data_rate(acc, 10000, 1));
	zassert_ok(lis2dh_drv.set_range(acc, 4, 0));

	/* Configure LIS2DH_FIFO_CTRL_ADDR write to fail */
	i2c_common_emul_set_write_fail_reg(common_data, LIS2DH_FIFO_CTRL_ADDR);
	rv = lis2dh_drv.set_range(acc, 2, 0);
	zassert_equal(rv, EC_ERROR_INVAL);
	zassert_equal(acc->current_range, 4);
}

#endif /* ACCEL_LIS2DH_INT_ENABLE */
