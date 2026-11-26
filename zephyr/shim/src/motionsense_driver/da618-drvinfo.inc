/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "driver/accel_da618.h"

/*
 * Create driver data for each DA618 drvinfo instance in device tree.
 * (compatible = "cros-ec,drvdata-da618")
 */
#define CREATE_SENSOR_DATA_DA618(id, drvdata_name) \
	static struct da618_drv_data drvdata_name;

CREATE_SENSOR_DATA(cros_ec_drvdata_da618, CREATE_SENSOR_DATA_DA618)

/*
 * Create a motion_sensor_t entry for each DA618 instance
 * (compatible = "cros-ec,da618") in device tree.
 */
CREATE_MOTION_SENSOR(cros_ec_da618, MOTIONSENSE_CHIP_DA618,
		     MOTIONSENSE_TYPE_ACCEL, da618_accel_drv,
		     DA618_ACCEL_MIN_FREQ, DA618_ACCEL_MAX_FREQ)
