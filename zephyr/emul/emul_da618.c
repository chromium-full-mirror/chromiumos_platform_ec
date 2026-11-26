/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "driver/accel_da618.h"
#include "emul/emul_common_i2c.h"
#include "emul/emul_da618.h"
#include "motion_sense.h"

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/drivers/emul_stub_device.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/drivers/i2c_emul.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/minmax.h>
#include <zephyr/sys/util.h>
#ifdef CONFIG_ZTEST
#include <zephyr/ztest.h>
#endif

#define DT_DRV_COMPAT cros_da618_emul

LOG_MODULE_REGISTER(da618_emul, LOG_LEVEL_INF);

#define DA618_EMUL_NUM_REGS 0x3c

struct da618_emul_data {
	struct i2c_common_emul_data i2c;
	uint8_t regs[DA618_EMUL_NUM_REGS];
	int16_t raw_xyz[3];
	bool data_ready;
	const uint8_t *fifo_data;
	uint16_t fifo_available;
};

struct da618_emul_cfg {
	struct i2c_common_emul_cfg i2c;
	int sensor_id;
};

static void da618_emul_apply_por_defaults(struct da618_emul_data *data)
{
	memset(data->regs, 0, sizeof(data->regs));
	data->regs[DA618_REG_SPI_CONFIG] = 0x81;
	data->regs[DA618_REG_CHIP_ID] = DA618_CHIP_ID;
	data->regs[DA618_REG_RESOLUTION_RANGE] = DA618_RES_RANGE_DEFAULT;
	data->regs[DA618_REG_MODE_ODR] = 0x17;
	data->regs[DA618_REG_MODE_AXIS] = DA618_PWR_OFF;
	data->regs[DA618_REG_SWAP_POLARITY] = 0x0e;
	data->fifo_data = NULL;
	data->fifo_available = 0;
}

void da618_emul_reset(const struct emul *emul)
{
	struct da618_emul_data *data = emul->data;

	i2c_common_emul_set_read_fail_reg(&data->i2c,
					  I2C_COMMON_EMUL_NO_FAIL_REG);
	i2c_common_emul_set_read_func(&data->i2c, NULL, NULL);
	i2c_common_emul_set_write_fail_reg(&data->i2c,
					   I2C_COMMON_EMUL_NO_FAIL_REG);
	i2c_common_emul_set_write_func(&data->i2c, NULL, NULL);

	da618_emul_apply_por_defaults(data);
	memset(data->raw_xyz, 0, sizeof(data->raw_xyz));
	data->data_ready = true;
}

struct i2c_common_emul_data *da618_emul_get_i2c(const struct emul *emul)
{
	struct da618_emul_data *data = emul->data;

	return &data->i2c;
}

int da618_emul_get_sensor_num(const struct emul *emul)
{
	const struct da618_emul_cfg *cfg = emul->cfg;

	return cfg->sensor_id;
}

struct motion_sensor_t *da618_emul_get_sensor_data(const struct emul *emul)
{
	return &motion_sensors[da618_emul_get_sensor_num(emul)];
}

bool da618_emul_is_accel_enabled(const struct emul *emul)
{
	struct da618_emul_data *data = emul->data;

	return (data->regs[DA618_REG_MODE_AXIS] & DA618_PWR_OFF) == 0;
}

void da618_emul_set_accel_enabled(const struct emul *emul, bool enabled)
{
	struct da618_emul_data *data = emul->data;

	if (enabled) {
		data->regs[DA618_REG_MODE_AXIS] &= ~DA618_PWR_OFF;
	} else {
		data->regs[DA618_REG_MODE_AXIS] |= DA618_PWR_OFF;
	}
}

uint8_t da618_emul_get_range(const struct emul *emul)
{
	struct da618_emul_data *data = emul->data;
	uint8_t fs = data->regs[DA618_REG_RESOLUTION_RANGE] & DA618_FS_MASK;

	/* DS_da618G Table 45: FS[1:0] = 0..3 selects +/-2^(fs + 1) g */
	return 2U << fs;
}

uint32_t da618_emul_get_odr(const struct emul *emul)
{
	struct da618_emul_data *data = emul->data;
	uint8_t odr = data->regs[DA618_REG_MODE_ODR] & DA618_ODR_MASK;

	if (odr > DA618_ODR_1600HZ) {
		return 0;
	}

	/*
	 * DS_da618G Table 47: ODR[3:0] 0x00..0x0b = ceil(1600 Hz / 2^(0x0b -
	 * odr))
	 */
	return DIV_ROUND_UP(1600000U, BIT(DA618_ODR_1600HZ - odr));
}

void da618_emul_set_raw_xyz(const struct emul *emul, int16_t x, int16_t y,
			    int16_t z)
{
	struct da618_emul_data *data = emul->data;

	data->raw_xyz[0] = x;
	data->raw_xyz[1] = y;
	data->raw_xyz[2] = z;
}

void da618_emul_set_data_ready(const struct emul *emul, bool ready)
{
	struct da618_emul_data *data = emul->data;

	data->data_ready = ready;
}

bool da618_emul_is_fifo_enabled(const struct emul *emul)
{
	struct da618_emul_data *data = emul->data;

	return (data->regs[DA618_REG_FIFO_CTRL] & DA618_FIFO_MODE_MASK) !=
	       DA618_FIFO_MODE_BYPASS;
}

void da618_emul_set_fifo_data(const struct emul *emul, const uint8_t *fifo_data,
			      uint16_t data_sz)
{
	struct da618_emul_data *data = emul->data;

	__ASSERT(data_sz % DA618_XYZ_DATA_LEN == 0,
		 "FIFO data must be a multiple of 6-byte frames");
	data->fifo_data = fifo_data;
	data->fifo_available = data_sz;
}

uint8_t da618_emul_peek_reg(const struct emul *emul, uint8_t reg)
{
	struct da618_emul_data *data = emul->data;

	__ASSERT_NO_MSG(reg < DA618_EMUL_NUM_REGS);
	return data->regs[reg];
}

static int da618_emul_read_byte(const struct emul *target, int reg,
				uint8_t *val, int bytes)
{
	struct da618_emul_data *data = target->data;

	/*
	 * In FIFO / Stream mode, burst reads starting at ACC_X_LSB (0x02) wrap
	 * from 0x07 back to 0x02 and pop one 6-byte frame per complete read.
	 */
	if (reg == DA618_REG_ACC_X_LSB && da618_emul_is_fifo_enabled(target)) {
		uint8_t byte_in_frame = bytes % DA618_XYZ_DATA_LEN;

		if (data->fifo_available < DA618_XYZ_DATA_LEN) {
			*val = 0;
			return 0;
		}
		*val = data->fifo_data[byte_in_frame];
		if (byte_in_frame == DA618_XYZ_DATA_LEN - 1) {
			data->fifo_data += DA618_XYZ_DATA_LEN;
			data->fifo_available -= DA618_XYZ_DATA_LEN;
		}
		return 0;
	}

	int cur_reg = reg + bytes;

	if (cur_reg < 0 || cur_reg >= DA618_EMUL_NUM_REGS) {
		return -ENOTSUP;
	}

	switch (cur_reg) {
	case DA618_REG_ACC_X_LSB ... DA618_REG_ACC_Z_MSB: {
		if (!da618_emul_is_accel_enabled(target)) {
			*val = 0;
			return 0;
		}
		int idx = cur_reg - DA618_REG_ACC_X_LSB;
		uint16_t raw = (uint16_t)data->raw_xyz[idx / 2];

		*val = (idx % 2 == 0) ? (raw & 0xff) : (raw >> 8);
		return 0;
	}
	case DA618_REG_FIFO_STATUS: {
		uint8_t entries = min(data->fifo_available / DA618_XYZ_DATA_LEN,
				      DA618_FIFO_MAX_ENTRIES);
		uint8_t wm = data->regs[DA618_REG_FIFO_CTRL] &
			     DA618_FIFO_WM_MASK;
		uint8_t status = entries;

		if (wm > 0 && entries >= wm) {
			status |= DA618_FIFO_WATERMARK_INT;
		}
		if (entries == DA618_FIFO_MAX_ENTRIES) {
			status |= DA618_FIFO_FULL_INT;
		}
		*val = status;
		return 0;
	}
	case DA618_REG_MOTION_FLAG2:
		*val = (da618_emul_is_accel_enabled(target) &&
			(data->regs[DA618_REG_INT_SET2] &
			 DA618_INT_NEW_DATA_EN) &&
			data->data_ready) ?
			       DA618_NEW_DATA_INT :
			       0x00;
		return 0;
	default:
		*val = data->regs[cur_reg];
		return 0;
	}
}

static int da618_emul_write_byte(const struct emul *target, int reg,
				 uint8_t val, int bytes)
{
	struct da618_emul_data *data = target->data;

	if (bytes != 1 || reg < 0 || reg >= DA618_EMUL_NUM_REGS) {
		return -ENOTSUP;
	}

	switch (reg) {
	case DA618_REG_CHIP_ID ... 0x0e:
		return -EINVAL;
	case DA618_REG_SPI_CONFIG:
		if ((val & DA618_SOFT_RESET_VAL) == DA618_SOFT_RESET_VAL) {
			da618_emul_apply_por_defaults(data);
		} else {
			data->regs[reg] = val;
		}
		return 0;
	case DA618_REG_FIFO_CTRL:
		if ((val & DA618_FIFO_CLR) ||
		    ((val & DA618_FIFO_MODE_MASK) == DA618_FIFO_MODE_BYPASS)) {
			data->fifo_data = NULL;
			data->fifo_available = 0;
		}
		data->regs[reg] = val & ~DA618_FIFO_CLR;
		return 0;
	default:
		data->regs[reg] = val;
		return 0;
	}
}

static int da618_emul_init(const struct emul *emul, const struct device *parent)
{
	struct da618_emul_data *data = emul->data;

	data->i2c.i2c = parent;
	i2c_common_emul_init(&data->i2c);
	da618_emul_reset(emul);

	return 0;
}

#define INIT_DA618_EMUL(n)                                            \
	static struct da618_emul_data da618_emul_data_##n = { \
		.i2c = { \
			.write_byte = da618_emul_write_byte, \
			.read_byte = da618_emul_read_byte, \
			.i2c = DEVICE_DT_GET(DT_INST_PARENT(n)), \
		}, \
	};       \
	static const struct da618_emul_cfg da618_emul_cfg_##n = { \
		.i2c = { \
			.dev_label = DT_NODE_FULL_NAME(DT_DRV_INST(n)), \
			.addr = DT_INST_REG_ADDR(n), \
		}, \
		.sensor_id = \
			SENSOR_ID(DT_INST_PHANDLE(n, motionsense_sensor)), \
	};   \
	EMUL_DT_INST_DEFINE(n, da618_emul_init, &da618_emul_data_##n, \
			    &da618_emul_cfg_##n, &i2c_common_emul_api, NULL)

DT_INST_FOREACH_STATUS_OKAY(INIT_DA618_EMUL)
DT_INST_FOREACH_STATUS_OKAY(EMUL_STUB_DEVICE);

#ifdef CONFIG_ZTEST
static void da618_emul_reset_rule_before(const struct ztest_unit_test *test,
					 void *data)
{
	ARG_UNUSED(test);
	ARG_UNUSED(data);

#define DA618_EMUL_ENTRY(n) EMUL_DT_GET(DT_DRV_INST(n)),
	const struct emul *const emuls[] = { DT_INST_FOREACH_STATUS_OKAY(
		DA618_EMUL_ENTRY) };

	for (size_t i = 0; i < ARRAY_SIZE(emuls); i++) {
		da618_emul_reset(emuls[i]);
	}
}
ZTEST_RULE(da618_emul_reset, da618_emul_reset_rule_before, NULL);
#endif /* CONFIG_ZTEST */
