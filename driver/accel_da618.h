/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

/* MiraMEMS DA618G triaxial accelerometer driver for ChromeOS Zephyr EC */

#ifndef PLATFORM_EC_DRIVER_ACCEL_DA618_H_
#define PLATFORM_EC_DRIVER_ACCEL_DA618_H_

#include "accelgyro.h"
#include "gpio_signal.h"
#include "motion_sense.h"
#include "task.h"

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/devicetree.h>
#include <zephyr/sys/util.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 7-bit I2C addresses selected by SA0/SDO pin (0 = GND, 1 = VDDIO) */
#define DA618_ADDR0_FLAGS 0x26
#define DA618_ADDR1_FLAGS 0x27

/* Register map (ds_da618G Rev 0.1) */
#define DA618_REG_SPI_CONFIG 0x00
/* Tables 21-22: mirrored Soft Reset bits at bit 5 and bit 2 */
#define DA618_SOFT_RESET_VAL (BIT(5) | BIT(2))

#define DA618_REG_CHIP_ID 0x01
#define DA618_CHIP_ID 0x13

#define DA618_REG_ACC_X_LSB 0x02
#define DA618_REG_ACC_X_MSB 0x03
#define DA618_REG_ACC_Y_LSB 0x04
#define DA618_REG_ACC_Y_MSB 0x05
#define DA618_REG_ACC_Z_LSB 0x06
#define DA618_REG_ACC_Z_MSB 0x07
#define DA618_XYZ_DATA_LEN 6

#define DA618_REG_FIFO_STATUS 0x08
#define DA618_FIFO_WATERMARK_INT BIT(7)
#define DA618_FIFO_FULL_INT BIT(6)
#define DA618_FIFO_ENTRIES_MASK GENMASK(5, 0)
#define DA618_FIFO_MAX_ENTRIES 32

#define DA618_REG_MOTION_FLAG1 0x09

#define DA618_REG_MOTION_FLAG2 0x0a
#define DA618_NEW_DATA_INT BIT(0)

#define DA618_REG_RESOLUTION_RANGE 0x0f
#define DA618_HP_EN BIT(7)
#define DA618_WDT_EN BIT(6)
#define DA618_WDT_TIME_50MS BIT(5)
#define DA618_RES_MASK GENMASK(3, 2)
#define DA618_RES_16BIT 0x00
#define DA618_FS_MASK GENMASK(1, 0)
#define DA618_FS_2G 0x00
#define DA618_FS_4G 0x01
#define DA618_FS_8G 0x02
#define DA618_FS_16G 0x03
#define DA618_RES_RANGE_DEFAULT \
	(DA618_WDT_EN | DA618_WDT_TIME_50MS | DA618_RES_16BIT)

#define DA618_REG_MODE_ODR 0x10
#define DA618_PERF_MODE BIT(7)
#define DA618_PERF_LEVEL_MASK GENMASK(6, 4)
#define DA618_ODR_MASK GENMASK(3, 0)
#define DA618_ODR_0_8HZ 0x00
#define DA618_ODR_1_6HZ 0x01
#define DA618_ODR_3_125HZ 0x02
#define DA618_ODR_6_25HZ 0x03
#define DA618_ODR_12_5HZ 0x04
#define DA618_ODR_25HZ 0x05
#define DA618_ODR_50HZ 0x06
#define DA618_ODR_100HZ 0x07
#define DA618_ODR_200HZ 0x08
#define DA618_ODR_400HZ 0x09
#define DA618_ODR_800HZ 0x0a
#define DA618_ODR_1600HZ 0x0b

#define DA618_REG_MODE_AXIS 0x11
#define DA618_PWR_OFF BIT(7)
#define DA618_SELF_TEST BIT(4)
#define DA618_AXIS_DISABLE_MASK GENMASK(3, 1)
#define DA618_AUTOSLEEP_EN BIT(0)

#define DA618_REG_SWAP_POLARITY 0x12

#define DA618_REG_FIFO_CTRL 0x14
#define DA618_FIFO_MODE_MASK GENMASK(7, 6)
#define DA618_FIFO_MODE_BYPASS 0x00
#define DA618_FIFO_MODE_FIFO BIT(6)
#define DA618_FIFO_MODE_STREAM BIT(7)
#define DA618_FIFO_CLR BIT(5)
#define DA618_FIFO_WM_MASK GENMASK(4, 0)

#define DA618_REG_INT_SET0 0x15
#define DA618_INT_WATERMARK_EN BIT(3)
#define DA618_INT_FIFO_FULL_EN BIT(2)

#define DA618_REG_INT_SET1 0x16

#define DA618_REG_INT_SET2 0x17
#define DA618_INT_NEW_DATA_EN BIT(4)

#define DA618_REG_INT_MAP1 0x19

#define DA618_REG_INT_MAP2 0x1a
#define DA618_INT1_MAP_FIFO_FULL BIT(2)
#define DA618_INT1_MAP_WATERMARK BIT(1)
#define DA618_INT1_MAP_NEW_DATA BIT(0)

#define DA618_REG_INT_CONFIG 0x20
#define DA618_RESET_INT BIT(7)
#define DA618_INT1_OD BIT(1)
#define DA618_INT1_ACTIVE_LOW BIT(0)

#define DA618_REG_INT_LATCH 0x21
#define DA618_LATCH_INT1_MASK GENMASK(3, 0)

/* Sensor characteristics & timing (ds_da618G Table 2 & Table 3) */
#define DA618_RESOLUTION 16
#define DA618_MIN_RANGE 2
#define DA618_MAX_RANGE 16
/* Table 3: TSU start-up time = 3 ms, TWU wake-up time from standby = 1 ms */
#define DA618_RESET_DELAY_MS 3
#define DA618_WAKEUP_DELAY_MS 1

/*
 * Minimum and maximum sampling frequencies in mHz (Table 47, MODE_ODR 0x10):
 * 12.5 Hz (ODR[3:0] = 0x04) min EC rate up to 1600 Hz (0x0b) max hardware ODR.
 */
#define DA618_ACCEL_MIN_FREQ 12500
#define DA618_ACCEL_MAX_FREQ \
	MOTION_MAX_SENSOR_FREQUENCY(1600000, DA618_ACCEL_MIN_FREQ)

struct da618_drv_data {
	struct accelgyro_saved_data_t base;
	int16_t offset[3];
	bool fifo_enabled;
};

extern const struct accelgyro_drv da618_accel_drv;

void da618_interrupt(enum gpio_signal signal);

#if DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(da618_int))
#if DT_NODE_HAS_PROP(DT_ALIAS(da618_int), alternate_for)
#define DA618_INT_SENSOR_ID \
	SENSOR_ID(DT_PHANDLE(DT_ALIAS(da618_int), alternate_for))
#else
#define DA618_INT_SENSOR_ID SENSOR_ID(DT_ALIAS(da618_int))
#endif
#define DA618_INT_EVENT TASK_EVENT_MOTION_SENSOR_INTERRUPT(DA618_INT_SENSOR_ID)
#endif

#ifdef __cplusplus
}
#endif

#endif /* PLATFORM_EC_DRIVER_ACCEL_DA618_H_ */
