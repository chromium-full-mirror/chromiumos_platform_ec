/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/cache.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/watchdog.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#define WDT_NODE DT_ALIAS(watchdog0)
#define WDT_GUARD_MAGIC 0x57445447U /* "WDTG" */

struct aic_watchdog_api_fixture {
	const struct device *wdt;
};

struct wdt_reset_guard {
	uint32_t magic;
	bool in_progress;
	uint32_t active_timeout_ms;
	volatile uint32_t cb_count;
};

static __noinit struct wdt_reset_guard reset_guard;
static bool unexpected_reset_seen;
static uint32_t unexpected_timeout_ms;
static uint32_t unexpected_cb_count;

static void wdt_guard_flush(void)
{
	sys_cache_data_flush_range(&reset_guard, sizeof(reset_guard));
}

static void wdt_guard_arm(uint32_t timeout_ms)
{
	reset_guard.magic = WDT_GUARD_MAGIC;
	reset_guard.in_progress = true;
	reset_guard.active_timeout_ms = timeout_ms;
	reset_guard.cb_count = 0U;
	wdt_guard_flush();
}

static void wdt_guard_disarm(void)
{
	reset_guard.in_progress = false;
	reset_guard.magic = 0U;
	wdt_guard_flush();
}

static void wdt_callback(const struct device *wdt_dev, int channel_id)
{
	ARG_UNUSED(wdt_dev);
	ARG_UNUSED(channel_id);

	reset_guard.cb_count++;
	wdt_guard_flush();
}

static void *aic_watchdog_api_setup(void)
{
	static struct aic_watchdog_api_fixture fixture = {
		.wdt = DEVICE_DT_GET(WDT_NODE),
	};

	zassert_true(device_is_ready(fixture.wdt),
		     "Watchdog device %s is not ready", fixture.wdt->name);
	return &fixture;
}

static void aic_watchdog_api_before(void *fixture)
{
	ARG_UNUSED(fixture);

	if (reset_guard.magic == WDT_GUARD_MAGIC && reset_guard.in_progress) {
		unexpected_reset_seen = true;
		unexpected_timeout_ms = reset_guard.active_timeout_ms;
		unexpected_cb_count = reset_guard.cb_count;
		wdt_guard_disarm();
	}

	zassert_false(unexpected_reset_seen,
		      "Unexpected WDT reset during timeout=%u ms (cb_count=%u)",
		      unexpected_timeout_ms, unexpected_cb_count);
}

static void aic_watchdog_api_after(void *fixture)
{
	struct aic_watchdog_api_fixture *f = fixture;

	(void)wdt_disable(f->wdt);
	wdt_guard_disarm();
}

ZTEST_SUITE(aic_watchdog_api, NULL, aic_watchdog_api_setup,
	    aic_watchdog_api_before, aic_watchdog_api_after, NULL);

ZTEST_F(aic_watchdog_api, test_wdt_invalid_args)
{
	struct wdt_timeout_cfg cfg = {
		.window = { .min = 10U, .max = 1000U },
		.callback = NULL,
		.flags = WDT_FLAG_RESET_SOC,
	};

	zassert_equal(wdt_setup(fixture->wdt, 0), -EINVAL,
		      "wdt_setup without installed timeout should be -EINVAL");

	zassert_equal(wdt_install_timeout(fixture->wdt, &cfg), -EINVAL,
		      "Non-zero window.min should return -EINVAL");

	cfg.window.min = 0U;
	cfg.window.max = 0U;
	zassert_equal(wdt_install_timeout(fixture->wdt, &cfg), -EINVAL,
		      "Zero window.max should return -EINVAL");
}

ZTEST_F(aic_watchdog_api, test_wdt_feed_keeps_alive)
{
	struct wdt_timeout_cfg cfg = {
		.window = { .min = 0U, .max = 500U },
		.callback = wdt_callback,
		.flags = WDT_FLAG_RESET_SOC,
	};
	int chan = wdt_install_timeout(fixture->wdt, &cfg);

	zassert_true(chan >= 0, "wdt_install_timeout failed: %d", chan);

	wdt_guard_arm(cfg.window.max);
	zassert_ok(wdt_setup(fixture->wdt, 0));

	for (int i = 0; i < 10; i++) {
		k_msleep(150);
		zassert_ok(wdt_feed(fixture->wdt, chan));
	}

	zassert_ok(wdt_disable(fixture->wdt));
	zassert_equal(reset_guard.cb_count, 0U,
		      "Unexpected WDT callback during periodic feeding: %u",
		      reset_guard.cb_count);
	wdt_guard_disarm();
}

static void run_disable_cycle(const struct device *wdt, uint32_t t_ms,
			      bool do_feed, uint32_t max_disable_ms,
			      uint32_t quiet_ms)
{
	struct wdt_timeout_cfg cfg = {
		.window = { .min = 0U, .max = t_ms },
		.callback = wdt_callback,
		.flags = WDT_FLAG_RESET_SOC,
	};
	int chan = wdt_install_timeout(wdt, &cfg);
	int64_t elapsed;
	int64_t t0;
	int ret;

	zassert_true(chan >= 0, "wdt_install_timeout(%u ms) failed: %d", t_ms,
		     chan);

	wdt_guard_arm(t_ms);
	ret = wdt_setup(wdt, 0);
	zassert_ok(ret, "wdt_setup(%u ms) failed: %d", t_ms, ret);

	if (do_feed) {
		ret = wdt_feed(wdt, chan);
		zassert_ok(ret, "wdt_feed(%u ms) failed: %d", t_ms, ret);
	}

	t0 = k_uptime_get();
	ret = wdt_disable(wdt);
	elapsed = k_uptime_get() - t0;

	zassert_ok(ret, "wdt_disable(%u ms) failed: %d", t_ms, ret);
	zassert_equal(reset_guard.cb_count, 0U,
		      "Unexpected WDT callback before disable (%u ms): %u",
		      t_ms, reset_guard.cb_count);
	zassert_true(elapsed >= 0 && elapsed < (int64_t)max_disable_ms,
		     "wdt_disable(%u ms) took %lld ms (limit %u ms)", t_ms,
		     elapsed, max_disable_ms);
	TC_PRINT("wdt_disable(timeout=%u ms, feed=%d): elapsed=%lld ms\n", t_ms,
		 do_feed, elapsed);

	if (quiet_ms > 0U) {
		k_msleep(quiet_ms);
		zassert_equal(reset_guard.cb_count, 0U,
			      "WDT callback fired after disable (%u ms): %u",
			      t_ms, reset_guard.cb_count);
	}

	wdt_guard_disarm();
}

ZTEST_F(aic_watchdog_api, test_wdt_busy_when_running)
{
	struct wdt_timeout_cfg cfg = {
		.window = { .min = 0U, .max = 500U },
		.callback = wdt_callback,
		.flags = WDT_FLAG_RESET_SOC,
	};
	int chan = wdt_install_timeout(fixture->wdt, &cfg);

	zassert_true(chan >= 0, "wdt_install_timeout failed: %d", chan);

	wdt_guard_arm(cfg.window.max);
	zassert_ok(wdt_setup(fixture->wdt, 0));

	zassert_equal(wdt_install_timeout(fixture->wdt, &cfg), -EBUSY,
		      "wdt_install_timeout while running != -EBUSY");
	zassert_equal(wdt_setup(fixture->wdt, 0), -EBUSY,
		      "wdt_setup while running != -EBUSY");

	zassert_ok(wdt_disable(fixture->wdt));
	wdt_guard_disarm();
}

ZTEST_F(aic_watchdog_api, test_wdt_disable_after_feed)
{
	static const uint32_t timeouts_ms[] = {
		100U, 200U, 500U, 1100U, 5000U, 10000U,
	};

	for (size_t i = 0; i < ARRAY_SIZE(timeouts_ms); i++) {
		uint32_t t_ms = timeouts_ms[i];
		uint32_t quiet_ms = (t_ms <= 1100U) ? (t_ms + 700U) : 1000U;

		run_disable_cycle(fixture->wdt, t_ms, true, t_ms / 2U,
				  quiet_ms);
	}
}

ZTEST_F(aic_watchdog_api, test_wdt_disable_after_setup)
{
	run_disable_cycle(fixture->wdt, 200U, false, 100U, 900U);
	run_disable_cycle(fixture->wdt, 200U, false, 100U, 0U);
}
