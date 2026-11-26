/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef PLATFORM_EC_ZEPHYR_INCLUDE_EMUL_EMUL_DA618_H_
#define PLATFORM_EC_ZEPHYR_INCLUDE_EMUL_EMUL_DA618_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/drivers/emul.h>
#include <zephyr/drivers/i2c_emul.h>

/** Reset the state of the provided da618 emulator. */
void da618_emul_reset(const struct emul *emul);

/** Get the common I2C emulator data used by this emulator. */
struct i2c_common_emul_data *da618_emul_get_i2c(const struct emul *emul);

/** Get the motion_sensor_t associated with this emulator. */
struct motion_sensor_t *da618_emul_get_sensor_data(const struct emul *emul);

/** Get the motion_sensors[] index associated with this emulator. */
int da618_emul_get_sensor_num(const struct emul *emul);

/** Return whether the accelerometer is active (not in suspend mode). */
bool da618_emul_is_accel_enabled(const struct emul *emul);

/** Set whether the accelerometer is active (not in suspend mode). */
void da618_emul_set_accel_enabled(const struct emul *emul, bool enabled);

/** Get the currently programmed full-scale range in g (2, 4, 8, or 16). */
uint8_t da618_emul_get_range(const struct emul *emul);

/** Get the currently programmed output data rate in mHz. */
uint32_t da618_emul_get_odr(const struct emul *emul);

/** Set raw 16-bit signed XYZ register values returned in bypass mode. */
void da618_emul_set_raw_xyz(const struct emul *emul, int16_t x, int16_t y,
			    int16_t z);

/** Control whether MOTION_FLAG2 reports new_data_int = 1. */
void da618_emul_set_data_ready(const struct emul *emul, bool ready);

/** Queue raw 6-byte little-endian frames to be served from the FIFO. */
void da618_emul_set_fifo_data(const struct emul *emul, const uint8_t *fifo_data,
			      uint16_t data_sz);

/** Return true if FIFO_CTRL selects any non-Bypass mode (FIFO/Stream/Trigger).
 */
bool da618_emul_is_fifo_enabled(const struct emul *emul);

/** Read raw register value stored in the emulator for inspection in tests. */
uint8_t da618_emul_peek_reg(const struct emul *emul, uint8_t reg);

#endif /* PLATFORM_EC_ZEPHYR_INCLUDE_EMUL_EMUL_DA618_H_ */
