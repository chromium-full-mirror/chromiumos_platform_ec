/* Copyright 2012 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

/* Temperature sensor module for Chrome EC */

#include "common.h"
#include "console.h"
#include "hooks.h"
#include "host_command.h"
#include "task.h"
#include "temp_sensor.h"
#include "temp_sensor/temp_sensor.h"
#include "thermal.h"
#include "timer.h"
#include "util.h"

#include <zephyr/shell/shell.h>

static void update_mapped_memory(void)
{
	int i, t;
	uint8_t *mptr = host_get_memmap(EC_MEMMAP_TEMP_SENSOR);

	for (i = 0; i < TEMP_SENSOR_COUNT; i++, mptr++) {
		/*
		 * Switch to second range if first one is full, or stop if
		 * second range is also full.
		 */
		if (i == EC_TEMP_SENSOR_ENTRIES)
			mptr = host_get_memmap(EC_MEMMAP_TEMP_SENSOR_B);
		else if (i >= EC_TEMP_SENSOR_ENTRIES + EC_TEMP_SENSOR_B_ENTRIES)
			break;

		switch (temp_sensor_read(i, &t)) {
		case EC_ERROR_NOT_POWERED:
			*mptr = EC_TEMP_SENSOR_NOT_POWERED;
			break;
		case EC_ERROR_NOT_CALIBRATED:
			*mptr = EC_TEMP_SENSOR_NOT_CALIBRATED;
			break;
		case EC_SUCCESS:
			*mptr = t - EC_TEMP_SENSOR_OFFSET;
			break;
		default:
			*mptr = EC_TEMP_SENSOR_ERROR;
		}
	}
}
/* Run after other TEMP tasks, so sensors will have updated first. */
DECLARE_HOOK(HOOK_SECOND, update_mapped_memory, HOOK_PRIO_TEMP_SENSOR_DONE);

static void temp_sensor_init(void)
{
	int i;
	uint8_t *base, *base_b;

	/*
	 * Initialize memory-mapped data so that if a temperature value is read
	 * before we actually poll the sensors, we don't return an impossible
	 * or out-of-range value.
	 */
	base = host_get_memmap(EC_MEMMAP_TEMP_SENSOR);
	base_b = host_get_memmap(EC_MEMMAP_TEMP_SENSOR_B);
	for (i = 0; i < TEMP_SENSOR_COUNT; ++i) {
		if (i < EC_TEMP_SENSOR_ENTRIES)
			base[i] = EC_TEMP_SENSOR_DEFAULT;
		else
			base_b[i - EC_TEMP_SENSOR_ENTRIES] =
				EC_TEMP_SENSOR_DEFAULT;
	}

	/* Set the rest of memory region to SENSOR_NOT_PRESENT */
	for (; i < EC_TEMP_SENSOR_ENTRIES + EC_TEMP_SENSOR_B_ENTRIES; ++i) {
		if (i < EC_TEMP_SENSOR_ENTRIES)
			base[i] = EC_TEMP_SENSOR_NOT_PRESENT;
		else
			base_b[i - EC_TEMP_SENSOR_ENTRIES] =
				EC_TEMP_SENSOR_NOT_PRESENT;
	}

	/* Temp sensor data is present, with B range supported. */
	*host_get_memmap(EC_MEMMAP_THERMAL_VERSION) = 2;
}
DECLARE_HOOK(HOOK_INIT, temp_sensor_init, HOOK_PRIO_DEFAULT);

static int print_temps_sh(const struct shell *sh)
{
	int t, i;
	int rv, rv1 = EC_SUCCESS;

	for (i = 0; i < TEMP_SENSOR_COUNT; ++i) {
		shell_fprintf(sh, SHELL_NORMAL, "  %-20s  ",
			      temp_sensors[i].name);
		rv = temp_sensor_read(i, &t);
		if (rv)
			rv1 = rv;

		switch (rv) {
		case EC_SUCCESS:
			shell_fprintf(sh, SHELL_NORMAL, "%d K (= %d C)", t,
				      K_TO_C(t));
#ifdef CONFIG_THROTTLE_AP
			if (thermal_params[i].temp_fan_off &&
			    thermal_params[i].temp_fan_max)
				shell_fprintf(
					sh, SHELL_NORMAL,
					"  %11d%% (%d K and %d K)",
					thermal_fan_percent(
						thermal_params[i].temp_fan_off,
						thermal_params[i].temp_fan_max,
						t),
					thermal_params[i].temp_fan_off,
					thermal_params[i].temp_fan_max);
#endif
			shell_fprintf(sh, SHELL_NORMAL, "\n");
			break;
		case EC_ERROR_NOT_POWERED:
			shell_print(sh, "Not powered");
			break;
		case EC_ERROR_NOT_CALIBRATED:
			shell_print(sh, "Not calibrated");
			break;
		default:
			shell_print(sh, "Error %d", rv);
		}
	}

	return rv1;
}

int print_temps(void)
{
	return print_temps_sh(get_ec_shell());
}

/*****************************************************************************/
/* Console commands */

#ifdef CONFIG_CMD_TEMP_SENSOR
static int command_temps(const struct shell *sh, size_t argc, const char **argv)
{
	return ec_error_to_errno(print_temps_sh(sh));
}
SHELL_CMD_ARG_REGISTER(temps, NULL, "Print temp sensors and temp ratio.",
		       command_temps, 1, 0);
#endif

/*****************************************************************************/
/* Host commands */

static enum ec_host_cmd_status
temp_sensor_command_get_info(struct ec_host_cmd_handler_args *args)
{
	const struct ec_params_temp_sensor_get_info *p = args->input_buf;
	struct ec_response_temp_sensor_get_info *r = args->output_buf;
	int id = p->id;

	if (id >= TEMP_SENSOR_COUNT)
		return EC_HOST_CMD_ERROR;

	strzcpy(r->sensor_name, temp_sensors[id].name, sizeof(r->sensor_name));
	r->sensor_type = temp_sensors[id].type;

	args->output_buf_size = sizeof(*r);

	return EC_HOST_CMD_SUCCESS;
}
EC_HOST_CMD_HANDLER(EC_CMD_TEMP_SENSOR_GET_INFO, temp_sensor_command_get_info,
		    EC_VER_MASK(0), struct ec_params_temp_sensor_get_info,
		    struct ec_response_temp_sensor_get_info);
