/* Copyright 2020 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "bbram.h"
#include "common.h"
#include "console.h"
#include "cros_version.h"
#include "system.h"
#include "watchdog.h"

#include <zephyr/device.h>
#include <zephyr/logging/log.h>
#include <zephyr/shell/shell.h>

#include <drivers/cros_system.h>

LOG_MODULE_REGISTER(shim_system, LOG_LEVEL_ERR);

static const struct device *const bbram_dev =
	COND_CODE_1(DT_HAS_CHOSEN(cros_ec_bbram),
		    DEVICE_DT_GET(DT_CHOSEN(cros_ec_bbram)), NULL);

/* Map idx to a bbram offset/size, or return -1 on invalid idx */
static int bbram_lookup(enum system_bbram_idx idx, int *offset_out,
			int *size_out)
{
	switch (idx) {
#if BBRAM_HAS_REGION(pd0)
	case SYSTEM_BBRAM_IDX_PD0:
		*offset_out = BBRAM_REGION_OFFSET(pd0);
		*size_out = BBRAM_REGION_SIZE(pd0);
		break;
#endif
#if BBRAM_HAS_REGION(pd1)
	case SYSTEM_BBRAM_IDX_PD1:
		*offset_out = BBRAM_REGION_OFFSET(pd1);
		*size_out = BBRAM_REGION_SIZE(pd1);
		break;
#endif
#if BBRAM_HAS_REGION(pd2)
	case SYSTEM_BBRAM_IDX_PD2:
		*offset_out = BBRAM_REGION_OFFSET(pd2);
		*size_out = BBRAM_REGION_SIZE(pd2);
		break;
#endif
#if BBRAM_HAS_REGION(try_slot)
	case SYSTEM_BBRAM_IDX_TRY_SLOT:
		*offset_out = BBRAM_REGION_OFFSET(try_slot);
		*size_out = BBRAM_REGION_SIZE(try_slot);
		break;
#endif
#if BBRAM_HAS_REGION(chg_limit_lower)
	case SYSTEM_BBRAM_IDX_CHG_LIMIT_LOWER:
		*offset_out = BBRAM_REGION_OFFSET(chg_limit_lower);
		*size_out = BBRAM_REGION_SIZE(chg_limit_lower);
		break;
#endif
#if BBRAM_HAS_REGION(chg_limit_upper)
	case SYSTEM_BBRAM_IDX_CHG_LIMIT_UPPER:
		*offset_out = BBRAM_REGION_OFFSET(chg_limit_upper);
		*size_out = BBRAM_REGION_SIZE(chg_limit_upper);
		break;
#endif
#if BBRAM_HAS_REGION(chg_limit_flags)
	case SYSTEM_BBRAM_IDX_CHG_LIMIT_FLAGS:
		*offset_out = BBRAM_REGION_OFFSET(chg_limit_flags);
		*size_out = BBRAM_REGION_SIZE(chg_limit_flags);
		break;
#endif
	default:
		return EC_ERROR_INVAL;
	}
	return EC_SUCCESS;
}

int system_get_bbram(enum system_bbram_idx idx, uint8_t *value)
{
	int offset, size, rc;

	if (bbram_dev == NULL)
		return EC_ERROR_INVAL;

	rc = bbram_lookup(idx, &offset, &size);
	if (rc)
		return rc;

	rc = system_bbram_read(bbram_dev, offset, size, value);

	return rc ? EC_ERROR_INVAL : EC_SUCCESS;
}

int system_set_bbram(enum system_bbram_idx idx, uint8_t value)
{
	int offset, size, rc;

	if (bbram_dev == NULL)
		return EC_ERROR_INVAL;

	rc = bbram_lookup(idx, &offset, &size);
	if (rc)
		return rc;

	rc = system_bbram_write(bbram_dev, offset, size, &value);

	return rc ? EC_ERROR_INVAL : EC_SUCCESS;
}

void chip_save_reset_flags(uint32_t flags)
{
	BUILD_ASSERT(BBRAM_REGION_SIZE(saved_reset_flags) <= sizeof(flags));

	if (bbram_dev == NULL) {
		LOG_ERR("bbram_dev doesn't binding");
		return;
	}

	system_bbram_write(bbram_dev, BBRAM_REGION_OFFSET(saved_reset_flags),
			   BBRAM_REGION_SIZE(saved_reset_flags),
			   (uint8_t *)&flags);
}

uint32_t chip_read_reset_flags(void)
{
	uint32_t flags = 0;

	BUILD_ASSERT(BBRAM_REGION_SIZE(saved_reset_flags) <= sizeof(flags));

	if (bbram_dev == NULL) {
		LOG_ERR("bbram_dev doesn't binding");
		return 0;
	}

	if (system_bbram_read(bbram_dev, BBRAM_REGION_OFFSET(saved_reset_flags),
			      BBRAM_REGION_SIZE(saved_reset_flags),
			      (uint8_t *)&flags)) {
		return 0;
	}

	return flags;
}

int system_set_scratchpad(uint32_t value)
{
	BUILD_ASSERT(BBRAM_REGION_SIZE(scratchpad) <= sizeof(value));

	if (bbram_dev == NULL) {
		LOG_ERR("bbram_dev doesn't binding");
		return -EC_ERROR_INVAL;
	}

	return system_bbram_write(bbram_dev, BBRAM_REGION_OFFSET(scratchpad),
				  BBRAM_REGION_SIZE(scratchpad),
				  (uint8_t *)&value);
}

int system_get_scratchpad(uint32_t *value)
{
	uint32_t scratchpad = 0;

	BUILD_ASSERT(BBRAM_REGION_SIZE(scratchpad) <= sizeof(scratchpad));

	if (value == NULL) {
		return -EC_ERROR_INVAL;
	}

	if (bbram_dev == NULL) {
		LOG_ERR("bbram_dev doesn't binding");
		return -EC_ERROR_INVAL;
	}

	if (system_bbram_read(bbram_dev, BBRAM_REGION_OFFSET(scratchpad),
			      BBRAM_REGION_SIZE(scratchpad),
			      (uint8_t *)&scratchpad)) {
		return -EC_ERROR_INVAL;
	}

	*value = scratchpad;
	return 0;
}

test_mockable void system_hibernate(uint32_t seconds, uint32_t microseconds)
{
	int err;

	if (board_hibernate)
		board_hibernate();

	/* Save 'wake-up from hibernate' reset flag */
	chip_save_reset_flags(chip_read_reset_flags() |
			      EC_RESET_FLAG_HIBERNATE);

	/* Flush console before hibernating */
	cflush();

	err = cros_system_hibernate(seconds, microseconds);
	if (err < 0) {
		LOG_ERR("hibernate failed %d", err);
		return;
	}

	/*
	 * Ignore infinite loop for coverage as the test would fail via timeout
	 * and not report regardless of executing code.
	 */
	/* LCOV_EXCL_START */
	/* should never reach this point */
	while (1)
		continue;
	/* LCOV_EXCL_STOP */
}

#ifdef CONFIG_PM
/**
 * Print low power idle statistics
 */
static int command_idle_stats(const struct shell *sh, size_t argc,
			      const char **argv)
{
	timestamp_t ts = get_time();
	uint64_t deep_sleep_ticks = cros_system_deep_sleep_ticks();
	uint64_t deep_sleep_us = k_ticks_to_us_near64(deep_sleep_ticks);

	shell_print(sh, "Time spent in deep-sleep:            %lld.%06llds",
		    deep_sleep_us / USEC_PER_SEC, deep_sleep_us % USEC_PER_SEC);
	shell_print(sh, "Total time on:                       %lld.%06llds",
		    ts.val / USEC_PER_SEC, ts.val % USEC_PER_SEC);
	return 0;
}
SHELL_CMD_ARG_REGISTER(idlestats, NULL, "Print last idle stats",
		       command_idle_stats, 1, 0);
#endif

const char *system_get_chip_vendor(void)
{
	return cros_system_chip_vendor();
}

const char *system_get_chip_name(void)
{
	return cros_system_chip_name();
}

const char *system_get_chip_revision(void)
{
	return cros_system_chip_revision();
}

int system_get_hibernate_wake_source(enum hibernate_wake_source *source)
{
	return cros_system_get_hibernate_wake_source(source);
}

__attribute__((weak)) uint64_t cros_system_deep_sleep_ticks(void)
{
	return 0;
}

__attribute__((weak)) int
cros_system_get_hibernate_wake_source(enum hibernate_wake_source *source)
{
	return -ENOSYS;
}

__attribute__((weak)) int cros_system_hibernate(uint32_t seconds,
						uint32_t microseconds)
{
	return -ENOSYS;
}

test_mockable void system_reset(int flags)
{
	int err;
	uint32_t save_flags;

	/* Disable interrupts to avoid task swaps during reboot */
	irq_lock();

	/*  Get flags to be saved in BBRAM */
	system_encode_save_flags(flags, &save_flags);

	/* Store flags to battery backed RAM. */
	chip_save_reset_flags(save_flags);

	/* If WAIT_EXT is set, then allow 10 seconds for external reset */
	if (flags & SYSTEM_RESET_WAIT_EXT) {
		int i;

		/* Wait 10 seconds for external reset */
		for (i = 0; i < 1000; i++) {
			watchdog_reload();
			k_busy_wait(10000);
		}
	}

	err = cros_system_soc_reset();

	if (err < 0)
		LOG_ERR("soc reset failed");

	/*
	 * Ignore infinite loop for coverage as the test would fail via timeout
	 * and not report regardless of executing code.
	 */
	/* LCOV_EXCL_START */
	/* should never return */
	while (1)
		continue;
	/* LCOV_EXCL_STOP */
}

static int check_reset_cause(void)
{
	uint32_t system_flags = chip_read_reset_flags(); /* system reset flag */
	uint32_t chip_flags = 0; /* used to write back to the BBRAM */
	int chip_reset_cause = 0; /* chip-level reset cause */

	chip_reset_cause = cros_system_get_reset_cause();
	if (chip_reset_cause < 0)
		return -1;

	if (IS_ENABLED(CONFIG_POWER_BUTTON_INIT_IDLE)) {
		/*
		 * We're not sure whether we're booting or not. AP_IDLE will be
		 * cleared on S5->S3 transition.
		 */
		chip_flags = system_flags & EC_RESET_FLAG_AP_IDLE;
	}

	switch (chip_reset_cause) {
	case POWERUP:
		system_flags |= EC_RESET_FLAG_POWER_ON;
		break;

	case VCC1_RST_PIN:
		system_flags |= EC_RESET_FLAG_RESET_PIN;
		break;

	case DEBUG_RST:
		system_flags |= EC_RESET_FLAG_SOFT;
		break;

	case WATCHDOG_RST:
		/*
		 * Don't set EC_RESET_FLAG_WATCHDOG flag if watchdog is issued
		 * by system_reset or hibernate in order to distinguish reset
		 * cause is panic reason or not.
		 */
		if (!(system_flags & (EC_RESET_FLAG_SOFT | EC_RESET_FLAG_HARD |
				      EC_RESET_FLAG_HIBERNATE)))
			system_flags |= EC_RESET_FLAG_WATCHDOG;
		break;
	}

	/* Clear & set the reset flags for the following reset. */
	chip_save_reset_flags(chip_flags);

	/* Set the system reset flags. */
	system_set_reset_flags(system_flags);

	return 0;
}

test_export_static int system_preinitialize(void)
{
	if (bbram_dev) {
		if (!device_is_ready(bbram_dev)) {
			LOG_ERR_DEVICE_NOT_READY(bbram_dev);
			return -1;
		}

		if (system_bbram_init(bbram_dev)) {
			LOG_ERR("Failed to init BBRAM");
			return -1;
		}
	}

	/* check the reset cause */
	if (check_reset_cause() != 0) {
		LOG_ERR("check the reset cause failed");
		return -1;
	}

	system_common_pre_init();
	return 0;
}

SYS_INIT(system_preinitialize, PRE_KERNEL_1,
	 CONFIG_PLATFORM_EC_SYSTEM_PRE_INIT_PRIORITY);
