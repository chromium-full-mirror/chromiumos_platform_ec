/* Copyright 2022 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

/**
 * @file
 * @brief Unit Tests for panic.
 */

#include "common.h"
#include "ec_tasks.h"
#include "hooks.h"
#include "host_command.h"
#include "panic.h"
#include "system.h"
#include "test/drivers/stubs.h"
#include "test/drivers/test_state.h"

#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/ztest.h>

int panic_data_init(void);

struct panic_test_fixture {
	struct panic_data saved_pdata;
};

static struct panic_data hard_watchdog_panic;

static void panic_setup_hard_watchdog_panic(void)
{
	panic_data_reset(&hard_watchdog_panic);
	hard_watchdog_panic.flags &=
		~(PANIC_DATA_FLAG_RW_IMAGE | PANIC_DATA_FLAG_RO_IMAGE);
	panic_set_reason_reg(&hard_watchdog_panic, PANIC_SW_WATCHDOG_HARD);
	panic_data_finalize(&hard_watchdog_panic);
}

static void *panic_test_setup(void)
{
	static struct panic_test_fixture panic_fixture = { 0 };

	panic_setup_hard_watchdog_panic();
	return &panic_fixture;
}

static void panic_before(void *state)
{
	struct panic_test_fixture *fixture = state;
	struct panic_data *pdata = get_panic_data_write();

	ARG_UNUSED(state);
	system_clear_reset_flags(-1);

	fixture->saved_pdata = *pdata;
	memset(pdata, 0, CONFIG_PANIC_DATA_SIZE);
}

static void panic_after(void *state)
{
	struct panic_test_fixture *fixture = state;
	struct panic_data *pdata = get_panic_data_write();

	ARG_UNUSED(state);

	*pdata = fixture->saved_pdata;
}

/**
 * @brief Test Suite: Verifies panic functionality.
 */
ZTEST_SUITE(panic, drivers_predicate_post_main, panic_test_setup, panic_before,
	    panic_after, NULL);

/**
 * @brief TestPurpose: Verify panic set/get reason.
 *
 * @details
 * Validate panic set/get reason.
 *
 * Expected Results
 *  - Success
 */
ZTEST(panic, test_panic_reason)
{
	struct panic_data *pdata = panic_get_data();

	zassert_is_null(pdata, NULL);
	panic_data_write_sw(PANIC_SW_WATCHDOG, 0x12, 0x34);

	pdata = panic_get_data();
	zassert_not_null(pdata, NULL);
	zassert_equal(PANIC_SW_WATCHDOG, panic_get_reason_reg(pdata));
	zassert_equal(0x12, panic_get_info_reg(pdata));
	zassert_equal(0x34, panic_get_exception_reg(pdata));

	zassert_equal(pdata->struct_version, PANIC_DATA_VERSION);
	zassert_equal(pdata->magic, PANIC_DATA_MAGIC);
	zassert_equal(pdata->struct_size, CONFIG_PANIC_DATA_SIZE);

	panic_data_print(pdata);
}

ZTEST(panic, test_panic_data_start_bad_magic)
{
	struct panic_data *pdata = get_panic_data_write();

	pdata->magic = PANIC_DATA_MAGIC + 1;
	zassert_equal(0, get_panic_data_start(), NULL);
}

ZTEST(panic, test_get_panic_data_start)
{
	struct panic_data *pdata = get_panic_data_write();

	pdata->magic = PANIC_DATA_MAGIC;
	pdata->struct_size = CONFIG_PANIC_DATA_SIZE;
	zassert_equal((uintptr_t)pdata, get_panic_data_start(), NULL);
}

ZTEST(panic, test_get_panic_data_start_bounds)
{
	struct panic_data *pdata = get_panic_data_write();
	uint32_t max_valid_size =
		PANIC_DATA_MAX_SIZE - (PANIC_DATA_MAX_SIZE % 4);

	pdata->magic = PANIC_DATA_MAGIC;

	/* Test struct_size too small (0 or < PANIC_DATA_MIN_SIZE) */
	pdata->struct_size = 0;
	zassert_equal(0, get_panic_data_start(), NULL);

	pdata->struct_size = PANIC_DATA_MIN_SIZE - 4;
	zassert_equal(0, get_panic_data_start(), NULL);

	/* Test struct_size unaligned (not a multiple of 4) */
	pdata->struct_size = CONFIG_PANIC_DATA_SIZE + 2;
	zassert_equal(0, get_panic_data_start(), NULL);

	/* Test struct_size too large (> PANIC_DATA_MAX_SIZE) */
	pdata->struct_size = max_valid_size + 4;
	zassert_equal(0, get_panic_data_start(), NULL);

	pdata->struct_size = CONFIG_PRESERVED_END_OF_RAM_SIZE;
	zassert_equal(0, get_panic_data_start(), NULL);

	/* Test valid bounds: PANIC_DATA_MIN_SIZE */
	pdata->struct_size = PANIC_DATA_MIN_SIZE;
	zassert_equal((uintptr_t)pdata + CONFIG_PANIC_DATA_SIZE -
			      PANIC_DATA_MIN_SIZE,
		      get_panic_data_start(), NULL);

	/*
	 * Test valid bounds: max_valid_size (<= PANIC_DATA_MAX_SIZE and 4-byte
	 * aligned)
	 */
	pdata->struct_size = max_valid_size;
	zassert_equal((uintptr_t)pdata + CONFIG_PANIC_DATA_SIZE -
			      max_valid_size,
		      get_panic_data_start(), NULL);

	/* If PANIC_DATA_MAX_SIZE is not aligned, verify it returns 0 */
	if ((PANIC_DATA_MAX_SIZE % 4) != 0) {
		pdata->struct_size = PANIC_DATA_MAX_SIZE;
		zassert_equal(0, get_panic_data_start(), NULL);
	}

	/* Test valid size larger than local CONFIG_PANIC_DATA_SIZE */
	pdata->struct_size = CONFIG_PANIC_DATA_SIZE + 4;
	zassert_equal((uintptr_t)pdata - 4, get_panic_data_start(), NULL);

	/* Restore standard struct_size */
	pdata->struct_size = CONFIG_PANIC_DATA_SIZE;
	zassert_equal((uintptr_t)pdata, get_panic_data_start(), NULL);
}

ZTEST(panic, test_panic_data_init__watch_dog_panic)
{
	/* Watchdog reset should result in any existing panic data being
	 * overwritten (if in RW)
	 */
	panic_data_write_sw(PANIC_SW_DIV_ZERO, 0x12, 0x34);
	const struct panic_data original_pdata = *panic_get_data();

	/* Simulate a watchdog reset cause */
	system_set_reset_flags(EC_RESET_FLAG_WATCHDOG);
	panic_data_init();

	if (IS_ENABLED(CONFIG_CROS_EC_RW)) {
		zassert_mem_equal(panic_get_data(), &hard_watchdog_panic,
				  sizeof(hard_watchdog_panic), NULL);
	} else {
		/* In RO, existing panic data should remain unchanged */
		zassert_mem_equal(panic_get_data(), &original_pdata,
				  sizeof(original_pdata), NULL);
	}
}

ZTEST(panic, test_panic_data_init__watch_dog_warn_panic_ro)
{
	/* Panic reason PANIC_SW_WATCHDOG_WARN from RO should be switched
	 * to PANIC_SW_WATCHDOG after a watchdog reset (if in RW).
	 * Info, exception, and RO_IMAGE flag should be preserved.
	 */
	panic_data_write_sw(PANIC_SW_WATCHDOG_WARN, 0x12, 0x34);

	/* Set RO flag explicitly to test flag preservation */
	struct panic_data *pdata = get_panic_data_write();
	pdata->flags &= ~PANIC_DATA_FLAG_RW_IMAGE;
	pdata->flags |= PANIC_DATA_FLAG_RO_IMAGE;
	const struct panic_data original_pdata = *pdata;

	/* Simulate a watchdog reset cause */
	system_set_reset_flags(EC_RESET_FLAG_WATCHDOG);
	panic_data_init();

	if (IS_ENABLED(CONFIG_CROS_EC_RW)) {
		struct panic_data expected_pdata = original_pdata;

		panic_set_reason_reg(&expected_pdata, PANIC_SW_WATCHDOG);
		zassert_mem_equal(panic_get_data(), &expected_pdata,
				  sizeof(expected_pdata), NULL);
	} else {
		/* In RO, existing panic data should remain unchanged */
		zassert_mem_equal(panic_get_data(), &original_pdata,
				  sizeof(original_pdata), NULL);
	}
}

ZTEST(panic, test_panic_data_init__watch_dog_warn_panic_rw)
{
	/* Recovered RW watchdog warning (PANIC_SW_WATCHDOG_WARN with RW_IMAGE)
	 * should be overwritten with PANIC_SW_WATCHDOG_HARD after a subsequent
	 * unhandled watchdog reset in RW.
	 */
	panic_data_write_sw(PANIC_SW_WATCHDOG_WARN, 0x12, 0x34);

	struct panic_data *pdata = get_panic_data_write();
	pdata->flags &= ~PANIC_DATA_FLAG_RO_IMAGE;
	pdata->flags |= PANIC_DATA_FLAG_RW_IMAGE;
	const struct panic_data original_pdata = *pdata;

	/* Simulate a watchdog reset cause */
	system_set_reset_flags(EC_RESET_FLAG_WATCHDOG);
	panic_data_init();

	if (IS_ENABLED(CONFIG_CROS_EC_RW)) {
		zassert_mem_equal(panic_get_data(), &hard_watchdog_panic,
				  sizeof(hard_watchdog_panic), NULL);
	} else {
		/* In RO, existing panic data should remain unchanged */
		zassert_mem_equal(panic_get_data(), &original_pdata,
				  sizeof(original_pdata), NULL);
	}
}

ZTEST(panic, test_panic_data_init__watch_dog_warn_panic_already_read)
{
	panic_data_write_sw(PANIC_SW_WATCHDOG_WARN, 0x12, 0x34);
	struct panic_data *pdata = get_panic_data_write();
	pdata->flags |= PANIC_DATA_FLAG_OLD_HOSTCMD;
	const struct panic_data original_pdata = *pdata;

	/* Simulate a watchdog reset cause */
	system_set_reset_flags(EC_RESET_FLAG_WATCHDOG);
	panic_data_init();

	if (IS_ENABLED(CONFIG_CROS_EC_RW)) {
		zassert_mem_equal(panic_get_data(), &hard_watchdog_panic,
				  sizeof(hard_watchdog_panic), NULL);
	} else {
		/* In RO, existing panic data should remain unchanged */
		zassert_mem_equal(panic_get_data(), &original_pdata,
				  sizeof(original_pdata), NULL);
	}
}

ZTEST(panic, test_panic_data_init__watch_dog_panic_already_initialized)
{
	/* Watchdog reset should not overwrite panic info if already filled
	 * in with watchdog panic info that HAS NOT been read by host
	 */
	panic_data_write_sw(PANIC_SW_WATCHDOG, 0x12, 0x34);
	const struct panic_data original_pdata = *panic_get_data();

	/* Simulate a watchdog reset cause */
	system_set_reset_flags(EC_RESET_FLAG_WATCHDOG);
	panic_data_init();

	zassert_mem_equal(panic_get_data(), &original_pdata,
			  sizeof(original_pdata), NULL);
}

ZTEST(panic, test_panic_data_init__watch_dog_hard_panic_already_initialized)
{
	/* Watchdog reset should not overwrite panic info if already filled
	 * in with watchdog hard panic info that HAS NOT been read by host
	 */
	panic_data_write_sw(PANIC_SW_WATCHDOG_HARD, 0x12, 0x34);
	const struct panic_data original_pdata = *panic_get_data();

	/* Simulate a watchdog reset cause */
	system_set_reset_flags(EC_RESET_FLAG_WATCHDOG);
	panic_data_init();

	zassert_mem_equal(panic_get_data(), &original_pdata,
			  sizeof(original_pdata), NULL);
}

ZTEST(panic, test_panic_data_init__watch_dog_panic_already_read)
{
	/* Watchdog reset should overwrite panic info if already filled
	 * in with watchdog panic info that HAS been read by host (if in RW)
	 */
	panic_data_write_sw(PANIC_SW_WATCHDOG, 0x12, 0x34);
	struct panic_data *pdata = get_panic_data_write();
	pdata->flags |= PANIC_DATA_FLAG_OLD_HOSTCMD;
	const struct panic_data original_pdata = *pdata;

	zassert_false(panic_data_is_new());

	/* Simulate a watchdog reset cause */
	system_set_reset_flags(EC_RESET_FLAG_WATCHDOG);
	panic_data_init();

	if (IS_ENABLED(CONFIG_CROS_EC_RW)) {
		zassert_true(panic_data_is_new());
		zassert_mem_equal(panic_get_data(), &hard_watchdog_panic,
				  sizeof(hard_watchdog_panic), NULL);
	} else {
		/* In RO, existing panic data should remain unchanged */
		zassert_false(panic_data_is_new());
		zassert_mem_equal(panic_get_data(), &original_pdata,
				  sizeof(original_pdata), NULL);
	}
}

ZTEST(panic, test_panic_data_init__no_watchdog_reset_flag)
{
	panic_data_write_sw(PANIC_SW_DIV_ZERO, 0x12, 0x34);
	const struct panic_data original_pdata = *panic_get_data();

	/* Simulate a power-on reset cause */
	system_set_reset_flags(EC_RESET_FLAG_POWER_ON);
	panic_data_init();

	zassert_mem_equal(panic_get_data(), &original_pdata,
			  sizeof(original_pdata), NULL);
}

ZTEST(panic, test_panic_data_init__watch_dog_hard_panic_already_read)
{
	panic_data_write_sw(PANIC_SW_WATCHDOG_HARD, 0x12, 0x34);
	struct panic_data *pdata = get_panic_data_write();
	pdata->flags |= PANIC_DATA_FLAG_OLD_HOSTCMD;
	const struct panic_data original_pdata = *pdata;

	/* Simulate a watchdog reset cause */
	system_set_reset_flags(EC_RESET_FLAG_WATCHDOG);
	panic_data_init();

	if (IS_ENABLED(CONFIG_CROS_EC_RW)) {
		zassert_mem_equal(panic_get_data(), &hard_watchdog_panic,
				  sizeof(hard_watchdog_panic), NULL);
	} else {
		/* In RO, existing panic data should remain unchanged */
		zassert_mem_equal(panic_get_data(), &original_pdata,
				  sizeof(original_pdata), NULL);
	}
}

ZTEST(panic, test_panic_data_init__invalid_sw_reason)
{
	panic_data_write_sw(0, 0x12, 0x34);
	const struct panic_data original_pdata = *panic_get_data();

	/* Simulate a power-on reset cause */
	system_set_reset_flags(EC_RESET_FLAG_POWER_ON);
	panic_data_init();

	zassert_mem_equal(panic_get_data(), &original_pdata,
			  sizeof(original_pdata), NULL);
}

ZTEST(panic, test_panic_data_init__old_panic_no_watchdog)
{
	panic_data_write_sw(PANIC_SW_DIV_ZERO, 0x12, 0x34);
	struct panic_data *pdata = get_panic_data_write();
	pdata->flags |= PANIC_DATA_FLAG_OLD_HOSTCMD;
	const struct panic_data original_pdata = *pdata;

	zassert_false(panic_data_is_new());

	/* Simulate a power-on reset cause */
	system_set_reset_flags(EC_RESET_FLAG_POWER_ON);
	panic_data_init();

	zassert_false(panic_data_is_new());
	zassert_mem_equal(panic_get_data(), &original_pdata,
			  sizeof(original_pdata), NULL);
}

ZTEST(panic, test_panic_data_init__invalid_sw_reason_watchdog)
{
	panic_data_write_sw(0, 0x12, 0x34);
	const struct panic_data original_pdata = *panic_get_data();

	/* Simulate a watchdog reset cause */
	system_set_reset_flags(EC_RESET_FLAG_WATCHDOG);
	panic_data_init();

	if (IS_ENABLED(CONFIG_CROS_EC_RW)) {
		zassert_mem_equal(panic_get_data(), &hard_watchdog_panic,
				  sizeof(hard_watchdog_panic), NULL);
	} else {
		/* In RO, existing panic data should remain unchanged */
		zassert_mem_equal(panic_get_data(), &original_pdata,
				  sizeof(original_pdata), NULL);
	}
}

ZTEST(panic, test_panic_data_write_esf)
{
	struct arch_esf esf = { 0 };
	uint8_t expected_flags = IS_ENABLED(CONFIG_CROS_EC_RW) ?
					 PANIC_DATA_FLAG_RW_IMAGE :
					 PANIC_DATA_FLAG_RO_IMAGE;

	if (IS_ENABLED(CONFIG_ARM)) {
		expected_flags |= PANIC_DATA_FLAG_FRAME_VALID;
	}

	panic_data_write_esf(&esf);

	struct panic_data *pdata = panic_get_data();

	zassert_not_null(pdata, NULL);
	zassert_equal(pdata->magic, PANIC_DATA_MAGIC);
	zassert_equal(pdata->struct_version, PANIC_DATA_VERSION);
	zassert_equal(pdata->struct_size, CONFIG_PANIC_DATA_SIZE);
	zassert_equal(pdata->flags, expected_flags);
	if (IS_ENABLED(CONFIG_ARCH_POSIX)) {
		zassert_equal(pdata->posix.exception,
			      (uint8_t)(uintptr_t)k_current_get(),
			      "Exception register must store thread ID");
	}
}

ZTEST(panic, test_panic_data_write_esf_null)
{
	uint8_t expected_flags = IS_ENABLED(CONFIG_CROS_EC_RW) ?
					 PANIC_DATA_FLAG_RW_IMAGE :
					 PANIC_DATA_FLAG_RO_IMAGE;

	panic_data_write_esf(NULL);

	struct panic_data *pdata = panic_get_data();

	zassert_not_null(pdata, NULL);
	zassert_equal(pdata->magic, PANIC_DATA_MAGIC);
	zassert_equal(pdata->struct_version, PANIC_DATA_VERSION);
	zassert_equal(pdata->struct_size, CONFIG_PANIC_DATA_SIZE);
	zassert_equal(pdata->flags, expected_flags);
}

ZTEST(panic, test_panic_data_reset_and_finalize)
{
	struct panic_data *pdata = get_panic_data_write();

	/* Pre-populate with old magic to ensure reset clears it */
	pdata->magic = PANIC_DATA_MAGIC;

	struct panic_data *res = panic_data_reset(pdata);

	zassert_equal(res, pdata);
	zassert_equal(pdata->magic, 0, "magic should be 0 after reset, got %x",
		      pdata->magic);
	zassert_equal(pdata->struct_version, PANIC_DATA_VERSION);
	zassert_equal(pdata->struct_size, CONFIG_PANIC_DATA_SIZE);

	panic_data_finalize(pdata);
	zassert_equal(pdata->magic, PANIC_DATA_MAGIC,
		      "magic should be PANIC_DATA_MAGIC after finalize, got %x",
		      pdata->magic);
}

ZTEST(panic, test_panic_data_reset_null)
{
	struct panic_data *expected_pdata = get_panic_data_write();
	expected_pdata->magic = PANIC_DATA_MAGIC;

	struct panic_data *res = panic_data_reset(NULL);
	zassert_equal(res, expected_pdata);
	zassert_equal(res->magic, 0, "magic should be 0 after reset, got %x",
		      res->magic);
	zassert_equal(res->struct_version, PANIC_DATA_VERSION);
	zassert_equal(res->struct_size, CONFIG_PANIC_DATA_SIZE);
}

ZTEST(panic, test_panic_data_finalize_null)
{
	panic_data_finalize(NULL);
}

ZTEST(panic, test_panic_reason_reg)
{
	struct panic_data test_pdata = { 0 };

	zassert_equal(panic_get_reason_reg(NULL), 0);

	panic_set_reason_reg(NULL, PANIC_SW_DIV_ZERO);

	panic_set_reason_reg(&test_pdata, PANIC_SW_DIV_ZERO);
	zassert_equal(panic_get_reason_reg(&test_pdata), PANIC_SW_DIV_ZERO);

	panic_set_reason_reg(&test_pdata, PANIC_SW_WATCHDOG);
	zassert_equal(panic_get_reason_reg(&test_pdata), PANIC_SW_WATCHDOG);
}

ZTEST(panic, test_panic_field_accessors)
{
	struct panic_data test_pdata = { 0 };

	zassert_equal(panic_get_info_reg(NULL), 0);
	panic_set_info_reg(NULL, 0x1234);
	panic_set_info_reg(&test_pdata, 0x12345678);
	zassert_equal(panic_get_info_reg(&test_pdata), 0x12345678);

	zassert_equal(panic_get_exception_reg(NULL), 0);
	panic_set_exception_reg(NULL, 0x5a);
	panic_set_exception_reg(&test_pdata, 0x5a);
	zassert_equal(panic_get_exception_reg(&test_pdata), 0x5a);
}

ZTEST(panic, test_panic_data_write_assert)
{
	panic_data_write_assert("src/platform/ec/charge.c", 124);

	struct panic_data *pdata = panic_get_data();

	zassert_not_null(pdata, "Panic data must not be NULL after write");
	zassert_equal(pdata->magic, PANIC_DATA_MAGIC, "Magic must be valid");
	zassert_equal(pdata->struct_version, PANIC_DATA_VERSION,
		      "Version mismatch");
	zassert_equal(panic_get_reason_reg(pdata), PANIC_SW_ASSERT,
		      "Reason must be PANIC_SW_ASSERT");

	uint32_t expected_info = ('c' << 24) | ('h' << 16) | 124;

	zassert_equal(panic_get_info_reg(pdata), expected_info,
		      "Info register must encode filename initials and line");
	zassert_equal(panic_get_exception_reg(pdata),
		      (uint8_t)(uintptr_t)k_current_get(),
		      "Exception register must store current thread ID");
}

ZTEST(panic, test_panic_data_write_assert_no_file)
{
	panic_data_write_assert(NULL, 0);

	struct panic_data *pdata = panic_get_data();

	zassert_not_null(pdata, "Panic data must not be NULL after write");
	zassert_equal(pdata->magic, PANIC_DATA_MAGIC, "Magic must be valid");
	zassert_equal(panic_get_reason_reg(pdata), PANIC_SW_ASSERT,
		      "Reason must be PANIC_SW_ASSERT");
	zassert_equal(panic_get_info_reg(pdata), (uint32_t)-1,
		      "Info register must be -1 when path is NULL");
	zassert_equal(panic_get_exception_reg(pdata),
		      (uint8_t)(uintptr_t)k_current_get(),
		      "Exception register must store current thread ID");
}

ZTEST(panic, test_panic_data_write_watchdog)
{
	panic_data_write_watchdog(0x10080000, k_current_get());

	struct panic_data *pdata = panic_get_data();

	zassert_not_null(pdata, "Panic data must not be NULL after write");
	zassert_equal(pdata->magic, PANIC_DATA_MAGIC, "Magic must be valid");
	zassert_equal(panic_get_reason_reg(pdata), PANIC_SW_WATCHDOG,
		      "Reason must be PANIC_SW_WATCHDOG");
	zassert_equal(panic_get_info_reg(pdata), 0x10080000,
		      "Info register must match PC");
	zassert_equal(panic_get_exception_reg(pdata),
		      (uint8_t)(uintptr_t)k_current_get(),
		      "Exception register must store thread ID");
}

ZTEST(panic, test_panic_data_downgrade_watchdog)
{
	/* Empty panic data must remain NULL */
	zassert_is_null(panic_get_data());
	panic_data_downgrade_watchdog();
	zassert_is_null(panic_get_data());

	/* Non-watchdog panic data must remain unchanged */
	panic_data_write_sw(PANIC_SW_DIV_ZERO, 0x12, 0x34);
	const struct panic_data non_wdt_pdata = *panic_get_data();

	panic_data_downgrade_watchdog();
	zassert_mem_equal(panic_get_data(), &non_wdt_pdata,
			  sizeof(non_wdt_pdata), NULL);

	/* Active watchdog panic must be downgraded in place */
	panic_data_write_watchdog(0x10080000, k_current_get());
	struct panic_data expected_pdata = *panic_get_data();

	panic_set_reason_reg(&expected_pdata, PANIC_SW_WATCHDOG_WARN);
	panic_data_downgrade_watchdog();
	zassert_mem_equal(panic_get_data(), &expected_pdata,
			  sizeof(expected_pdata), NULL);

	/* Already-read watchdog panic (OLD_HOSTCMD) must not be downgraded */
	panic_data_write_watchdog(0x10080000, k_current_get());
	panic_get_data()->flags |= PANIC_DATA_FLAG_OLD_HOSTCMD;
	const struct panic_data read_wdt_pdata = *panic_get_data();

	panic_data_downgrade_watchdog();
	zassert_mem_equal(panic_get_data(), &read_wdt_pdata,
			  sizeof(read_wdt_pdata), NULL);
}

ZTEST(panic, test_panic_data_write_fatal)
{
	panic_data_write_fatal(42, k_current_get());

	struct panic_data *pdata = panic_get_data();

	zassert_not_null(pdata, "Panic data must not be NULL after write");
	zassert_equal(pdata->magic, PANIC_DATA_MAGIC, "Magic must be valid");
	zassert_equal(panic_get_reason_reg(pdata), PANIC_ZEPHYR_FATAL_ERROR,
		      "Reason must be PANIC_ZEPHYR_FATAL_ERROR");
	zassert_equal(panic_get_info_reg(pdata), 42,
		      "Info register must match fatal reason code");
	zassert_equal(panic_get_exception_reg(pdata),
		      (uint8_t)(uintptr_t)k_current_get(),
		      "Exception register must store thread ID");
}

ZTEST(panic, test_panic_data_write_sw)
{
	panic_data_write_sw(PANIC_SW_DIV_ZERO, 0x12345678, 0x5a);

	struct panic_data *pdata = panic_get_data();

	zassert_not_null(pdata, "Panic data must not be NULL after write");
	zassert_equal(pdata->magic, PANIC_DATA_MAGIC, "Magic must be valid");
	zassert_equal(pdata->struct_version, PANIC_DATA_VERSION,
		      "Version mismatch");
	zassert_equal(panic_get_reason_reg(pdata), PANIC_SW_DIV_ZERO,
		      "Reason mismatch");
	zassert_equal(panic_get_info_reg(pdata), 0x12345678, "Info mismatch");
	zassert_equal(panic_get_exception_reg(pdata), 0x5a,
		      "Exception mismatch");
}

ZTEST(panic, test_panic_host_event)
{
	struct panic_data *pdata;

	if (!IS_ENABLED(CONFIG_PLATFORM_EC_PANIC_HOST_EVENT)) {
		ztest_test_skip();
	}

	host_clear_events(CONFIG_HOST_EVENT_REPORT_MASK);
	zassert_false(host_is_event_set(EC_HOST_EVENT_PANIC), NULL);

	/* Set panic reason */
	panic_data_write_sw(PANIC_SW_DIV_ZERO, 0, 0);

	/* Trigger HOOK_CHIPSET_STARTUP */
	hook_notify(HOOK_CHIPSET_STARTUP);

	/* Verify host event is set and flag is set in panic data */
	zassert_true(host_is_event_set(EC_HOST_EVENT_PANIC), NULL);
	pdata = panic_get_data();
	zassert_not_null(pdata, NULL);
	zassert_true(pdata->flags & PANIC_DATA_FLAG_OLD_HOSTEVENT, NULL);

	/* Verify subsequent HOOK_CHIPSET_STARTUP does not re-set host event */
	host_clear_events(CONFIG_HOST_EVENT_REPORT_MASK);
	hook_notify(HOOK_CHIPSET_STARTUP);
	zassert_false(host_is_event_set(EC_HOST_EVENT_PANIC), NULL);
}

ZTEST(panic, test_panic_data_is_new__cross_size)
{
	struct panic_data *pdata_actual = get_panic_data_write();
	uint32_t cross_size = CONFIG_PANIC_DATA_SIZE - 4;
	struct panic_data *pdata =
		(struct panic_data *)((uintptr_t)pdata_actual + 4);

	pdata_actual->magic = PANIC_DATA_MAGIC;
	pdata_actual->struct_size = cross_size;
	pdata->flags = 0;

	zassert_true(
		panic_data_is_new(),
		"Expected panic_data_is_new() to be true for unread cross-size panic data");

	pdata->flags |= PANIC_DATA_FLAG_OLD_HOSTCMD;
	zassert_false(
		panic_data_is_new(),
		"Expected panic_data_is_new() to be false when OLD_HOSTCMD is set");

	pdata_actual->struct_size = CONFIG_PANIC_DATA_SIZE;
}

ZTEST(panic, test_get_panic_data_flags__cross_size)
{
	struct panic_data *pdata_actual = get_panic_data_write();
	uint32_t cross_size = CONFIG_PANIC_DATA_SIZE - 4;
	struct panic_data *pdata =
		(struct panic_data *)((uintptr_t)pdata_actual + 4);

	pdata_actual->magic = PANIC_DATA_MAGIC;
	pdata_actual->struct_size = cross_size;
	pdata->flags = 0x5A;

	uint8_t *flags = get_panic_data_flags();

	zassert_not_null(
		flags,
		"Expected non-NULL flags for valid cross-size panic data");
	zassert_equal(*flags, 0x5A, "Expected flags value to match");

	*flags = 0xA5;
	zassert_equal(pdata->flags, 0xA5,
		      "Expected mutating *flags to update panic data");

	/* If magic is invalid, get_panic_data_flags() returns NULL */
	pdata_actual->magic = 0;
	zassert_is_null(get_panic_data_flags(),
			"Expected NULL flags for invalid magic");

	pdata_actual->magic = PANIC_DATA_MAGIC;
	pdata_actual->struct_size = CONFIG_PANIC_DATA_SIZE;
}

ZTEST(panic, test_panic_host_event_cross_size)
{
	struct panic_data *pdata_actual;
	struct panic_data *pdata;
	uint32_t cross_size = CONFIG_PANIC_DATA_SIZE - 4;

	if (!IS_ENABLED(CONFIG_PLATFORM_EC_PANIC_HOST_EVENT)) {
		ztest_test_skip();
	}

	host_clear_events(CONFIG_HOST_EVENT_REPORT_MASK);
	zassert_false(host_is_event_set(EC_HOST_EVENT_PANIC), NULL);

	pdata_actual = get_panic_data_write();
	pdata = (struct panic_data *)((uintptr_t)pdata_actual + 4);
	pdata_actual->magic = PANIC_DATA_MAGIC;
	pdata_actual->struct_size = cross_size;
	pdata->flags = 0;

	/* Trigger HOOK_CHIPSET_STARTUP */
	hook_notify(HOOK_CHIPSET_STARTUP);

	/* Verify host event is set and flag is set in cross-size panic data */
	zassert_true(host_is_event_set(EC_HOST_EVENT_PANIC), NULL);
	zassert_equal(pdata->flags & PANIC_DATA_FLAG_OLD_HOSTEVENT,
		      PANIC_DATA_FLAG_OLD_HOSTEVENT, NULL);

	/* Verify subsequent HOOK_CHIPSET_STARTUP does not re-set host event */
	host_clear_events(CONFIG_HOST_EVENT_REPORT_MASK);
	hook_notify(HOOK_CHIPSET_STARTUP);
	zassert_false(host_is_event_set(EC_HOST_EVENT_PANIC), NULL);

	pdata_actual->struct_size = CONFIG_PANIC_DATA_SIZE;
}

ZTEST(panic, test_ro_panic_data_size_config)
{
#if defined(CONFIG_PLATFORM_EC_RO_PANIC_DATA_SIZE) && \
	(CONFIG_PLATFORM_EC_RO_PANIC_DATA_SIZE > 0)
	zassert_equal(CONFIG_RO_PANIC_DATA_SIZE,
		      CONFIG_PLATFORM_EC_RO_PANIC_DATA_SIZE);
	zassert_equal(sizeof(struct panic_data),
		      CONFIG_PLATFORM_EC_RO_PANIC_DATA_SIZE);
#else
#ifdef CONFIG_RO_PANIC_DATA_SIZE
	zassert_unreachable("CONFIG_RO_PANIC_DATA_SIZE should be undefined");
#endif
#endif

	zassert_equal(IS_ENABLED(CONFIG_DO_NOT_INCLUDE_RV32I_PANIC_DATA),
		      !IS_ENABLED(CONFIG_PLATFORM_EC_INCLUDE_RV32I_PANIC_DATA));
}
