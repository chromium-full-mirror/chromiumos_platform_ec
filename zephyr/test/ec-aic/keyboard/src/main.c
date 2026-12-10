/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#define DT_DRV_COMPAT cros_kbd_gpio_test

#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/init.h>
#include <zephyr/logging/log.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/util.h>

LOG_MODULE_REGISTER(kbd_gpio_test, LOG_LEVEL_INF);

BUILD_ASSERT(DT_NUM_INST_STATUS_OKAY(DT_DRV_COMPAT) == 1,
	     "only one 'cros,kbd-gpio-test' compatible node may be present");

static const struct gpio_dt_spec kbd_ksi_gpios[] = {
	DT_INST_FOREACH_PROP_ELEM_SEP(0, ksi_gpios, GPIO_DT_SPEC_GET_BY_IDX,
				      (, ))
};

static const struct gpio_dt_spec kbd_kso_gpios[] = {
	DT_INST_FOREACH_PROP_ELEM_SEP(0, kso_gpios, GPIO_DT_SPEC_GET_BY_IDX,
				      (, ))
};

BUILD_ASSERT(ARRAY_SIZE(kbd_ksi_gpios) <= 8, "at most 8 KSI pins supported");

static int kbd_drive_columns(uint32_t drive_low_mask)
{
	int ret;

	for (size_t i = 0; i < ARRAY_SIZE(kbd_kso_gpios); i++) {
		gpio_flags_t flags = (drive_low_mask & BIT(i)) ?
					     GPIO_OUTPUT_LOW :
					     GPIO_INPUT;

		ret = gpio_pin_configure_dt(&kbd_kso_gpios[i], flags);
		if (ret < 0) {
			LOG_ERR("failed to configure KSO%zu: %d", i, ret);
			return ret;
		}
	}

	return 0;
}

static int kbd_test_init(void)
{
	int ret;

	for (size_t i = 0; i < ARRAY_SIZE(kbd_ksi_gpios); i++) {
		if (!gpio_is_ready_dt(&kbd_ksi_gpios[i])) {
			LOG_ERR_DEVICE_NOT_READY(kbd_ksi_gpios[i].port);
			return -ENODEV;
		}
		ret = gpio_pin_configure_dt(&kbd_ksi_gpios[i],
					    GPIO_INPUT | GPIO_PULL_UP);
		if (ret < 0) {
			LOG_ERR("failed to init KSI%zu: %d", i, ret);
			return ret;
		}
	}

	/*
	 * Verify KSO GPIO controllers are ready and release all KSO pins to
	 * high-Z; individual KSO pins are driven low on demand via
	 * kbd_drive_columns().
	 */
	for (size_t i = 0; i < ARRAY_SIZE(kbd_kso_gpios); i++) {
		if (!gpio_is_ready_dt(&kbd_kso_gpios[i])) {
			LOG_ERR_DEVICE_NOT_READY(kbd_kso_gpios[i].port);
			return -ENODEV;
		}
	}

	return kbd_drive_columns(0);
}

SYS_INIT(kbd_test_init, APPLICATION, 99);

static int cmd_kbd_drive(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t mask;
	int ret;

	ARG_UNUSED(argc);

	if (strcmp(argv[1], "none") == 0) {
		mask = 0;
	} else if (strcmp(argv[1], "all") == 0) {
		mask = BIT_MASK(ARRAY_SIZE(kbd_kso_gpios));
	} else {
		int err = 0;
		long col = shell_strtol(argv[1], 0, &err);

		if (err || col < 0 || col >= (long)ARRAY_SIZE(kbd_kso_gpios)) {
			shell_error(sh, "Invalid column: %s (0..%zu)", argv[1],
				    ARRAY_SIZE(kbd_kso_gpios) - 1);
			return -EINVAL;
		}
		mask = BIT(col);
	}

	ret = kbd_drive_columns(mask);
	if (ret < 0) {
		shell_error(sh, "Failed to drive column %s: %d", argv[1], ret);
		return ret;
	}

	shell_print(sh, "kbd_test: drive %s", argv[1]);
	return 0;
}

static int cmd_kbd_read(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t row = 0;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	for (size_t i = 0; i < ARRAY_SIZE(kbd_ksi_gpios); i++) {
		int val = gpio_pin_get_dt(&kbd_ksi_gpios[i]);

		if (val < 0) {
			shell_error(sh, "Failed to read KSI%zu: %d", i, val);
			return val;
		}
		if (val == 0) {
			row |= BIT(i);
		}
	}

	shell_print(sh, "row: 0x%02x", row);
	return 0;
}

static int cmd_kbd_info(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	shell_print(sh, "rows: %zu cols: %zu", ARRAY_SIZE(kbd_ksi_gpios),
		    ARRAY_SIZE(kbd_kso_gpios));
	return 0;
}

/* clang-format off */
SHELL_STATIC_SUBCMD_SET_CREATE(kbd_test_cmds,
	SHELL_CMD_ARG(drive, NULL, "Drive column (<col>|all|none)",
		      cmd_kbd_drive, 2, 0),
	SHELL_CMD_ARG(read, NULL, "Read KSI row bitmask",
		      cmd_kbd_read, 1, 0),
	SHELL_CMD_ARG(info, NULL, "Print matrix dimensions",
		      cmd_kbd_info, 1, 0),
	SHELL_SUBCMD_SET_END);
/* clang-format on */

SHELL_CMD_REGISTER(kbd_test, &kbd_test_cmds, "Keyboard GPIO test commands",
		   NULL);
