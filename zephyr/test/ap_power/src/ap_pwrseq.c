/* Copyright 2022 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "ap_power/ap_power.h"
#include "ap_power/ap_power_interface.h"
#include "ap_power_host_sleep.h"
#include "chipset.h"
#include "ec_commands.h"
#include "emul/emul_power_signals.h"
#include "host_command.h"
#include "lpc.h"
#include "power_signals.h"
#include "system.h"
#include "test_mocks.h"
#include "test_state.h"
#include "zephyr/sys/util.h"

#include <errno.h>
#include <string.h>

#include <zephyr/drivers/espi.h>
#include <zephyr/drivers/espi_emul.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/ztest.h>

#include <ap_power/ap_pwrseq.h>
#include <ap_power_override_functions.h>

LOG_MODULE_REGISTER(test_ap_pwrseq);

static int power_resume_count;
static int power_start_up_count;
static int power_hard_off_count;
static int power_shutdown_count;
static int power_shutdown_complete_count;
static int power_suspend_count;
static int power_s0ix_reset_tracking_count;

#define S5_INACTIVITY_TIMEOUT_MS                                               \
	COND_CODE_0(                                                           \
		AP_PWRSEQ_DT_VALUE(s5_inactivity_timeout), (2 * MSEC_PER_SEC), \
		(AP_PWRSEQ_DT_VALUE(s5_inactivity_timeout) * MSEC_PER_SEC))

#define TEST_SLEEP_TIMEOUT_MS 50

#ifdef CONFIG_AP_PWRSEQ_DRIVER
static void ap_pwrseq_wake(void)
{
	const struct device *dev = ap_pwrseq_get_instance();

	ap_pwrseq_post_event(dev, AP_PWRSEQ_EVENT_POWER_SIGNAL);
}
#endif

#define PWRSEQ_OUTPUT(nodeid)                                 \
	{                                                     \
		.signal_enum = PWR_SIGNAL_ENUM(nodeid),       \
		.signal_name = DT_PROP(nodeid, enum_name),    \
		.gpio_spec = GPIO_DT_SPEC_GET(nodeid, gpios), \
	},

#define PWRSEQ_GPIOS(nodeid) \
	IF_ENABLED(DT_PROP(nodeid, output), (PWRSEQ_OUTPUT(nodeid)))

struct ec_output {
	uint8_t signal_enum;
	char *signal_name;
	struct gpio_dt_spec gpio_spec;
};

/*
 * Get a list of power signals that are GPIO outputs.
 */
static const struct ec_output ec_outputs[] = { DT_FOREACH_STATUS_OKAY(
	intel_ap_pwrseq_gpio, PWRSEQ_GPIOS) };

/*
 * List of input signals to the AP that are driven by the EC. All signals
 * should start out at physical level 0 while in G3 and should end up at
 * physical level 1 when reaching S0.
 */
#ifdef CONFIG_AP_X86_INTEL_MTL
static const uint8_t ap_inputs[] = {
	PWR_EC_PCH_RSMRST,
	PWR_EC_PCH_SYS_PWROK,
};
#endif

#ifdef CONFIG_AP_X86_INTEL_ADL
static const uint8_t ap_inputs[] = {
	PWR_EC_SOC_DSW_PWROK,
	PWR_PCH_PWROK,
	PWR_EC_PCH_RSMRST,
#ifndef CONFIG_AP_PWRSEQ_DRIVER
	/* TODO: b/317918383 - AP_PWRSEQ_DRIVER: ADL chipset needs to support
	 * PWR_VCCST_PWRGD and PWR_EC_PCH_SYS_PWROK
	 */
	PWR_VCCST_PWRGD,
	PWR_EC_PCH_SYS_PWROK,
#endif
};
#endif

static void emul_ev_handler(struct ap_power_ev_callback *callback,
			    struct ap_power_ev_data data)
{
	switch (data.event) {
	case AP_POWER_RESUME:
		power_resume_count++;
		break;

	case AP_POWER_STARTUP:
		power_start_up_count++;
		break;

	case AP_POWER_HARD_OFF:
		zassert_true(ap_power_in_state(AP_POWER_STATE_HARD_OFF),
			     "AP_POWER_HARD_OFF fired before entering G3");
		power_hard_off_count++;
		break;

	case AP_POWER_SHUTDOWN:
		power_shutdown_count++;
		break;

	case AP_POWER_SHUTDOWN_COMPLETE:
		power_shutdown_complete_count++;
		break;

	case AP_POWER_SUSPEND:
		power_suspend_count++;
		break;

	case AP_POWER_S0IX_RESET_TRACKING:
		power_s0ix_reset_tracking_count++;
		break;

	default:
		break;
	};
}
AP_POWER_EVENT_CALLBACK_DEFINE(emul_ev_handler, AP_POWER_RESUME,
			       AP_POWER_STARTUP, AP_POWER_HARD_OFF,
			       AP_POWER_SUSPEND, AP_POWER_SHUTDOWN,
			       AP_POWER_SHUTDOWN_COMPLETE,
			       AP_POWER_S0IX_RESET_TRACKING);

static void ap_pwrseq_reset_ev_counters(void)
{
	power_resume_count = 0;
	power_start_up_count = 0;
	power_hard_off_count = 0;
	power_shutdown_count = 0;
	power_shutdown_complete_count = 0;
	power_suspend_count = 0;
	power_s0ix_reset_tracking_count = 0;
}

static void verify_ap_inputs(bool in_s0)
{
	int expected_level;

	if (in_s0) {
		expected_level = 1;
	} else {
		expected_level = 0;
	}

	LOG_INF("Verifying AP inputs are at physical level %d", expected_level);

	for (int ap = 0; ap < ARRAY_SIZE(ap_inputs); ap++) {
		for (int ec = 0; ec < ARRAY_SIZE(ec_outputs); ec++) {
			int phys_level;
			gpio_flags_t flags;

			if (ec_outputs[ec].signal_enum == ap_inputs[ap]) {
				gpio_emul_flags_get_dt(
					&ec_outputs[ec].gpio_spec, &flags);
				phys_level =
					gpio_emul_output_get_dt(
						&ec_outputs[ec].gpio_spec) ^
					(flags & GPIO_ACTIVE_LOW);
				zassert_equal(
					phys_level,
					expected_level ^
						(flags & GPIO_ACTIVE_LOW),
					"%s (%d) signal isn't at physical %d",
					ec_outputs[ec].signal_name,
					ec_outputs[ec].signal_enum,
					expected_level);
			}
		}
	}
}

static void power_up_test_g3_to_s0_helper(void)
{
	/* Verify all inputs to the AP start a physical level 0. */
	verify_ap_inputs(false);

	zassert_equal(0,
		      power_signal_emul_load(
			      EMUL_POWER_SIGNAL_TEST_PLATFORM(tp_sys_g3_to_s0)),
		      "Unable to load test platform `tp_sys_g3_to_s0`");

	ap_power_exit_hardoff();
	k_msleep(400);

	zassert_equal(1, power_start_up_count,
		      "AP_POWER_STARTUP event not generated");
	zassert_equal(1, power_resume_count,
		      "AP_POWER_RESUME event not generated");

	/* Once reaching S0, validate that all inputs to the
	 * AP are set to high level.
	 */
	verify_ap_inputs(true);
}

static bool get_cse_early_recovery_gpio_level(void)
{
	const static struct gpio_dt_spec cse_early_rec_gpio = GPIO_DT_SPEC_GET(
		DT_NODELABEL(cse_early_recovery), cse_early_rec_gpios);

	return gpio_emul_output_get_dt(&cse_early_rec_gpio);
}

ZTEST(ap_pwrseq, test_ap_pwrseq_0)
{
#ifdef CONFIG_TEST_AP_POWER_RECOVERY_MODE
	/* When recovery boot is requested, the CSE early recovery GPIO driver
	 * should assert a given GPIO pin when exiting G3.
	 */
	system_enter_manual_recovery();
#endif /* CONFIG_TEST_AP_POWER_RECOVERY_MODE */

	zassert_equal(0, get_cse_early_recovery_gpio_level());
	power_up_test_g3_to_s0_helper();

#ifdef CONFIG_TEST_AP_POWER_RECOVERY_MODE
	/* This is a recovery boot. GPIO should be asserted. */
	zassert_equal(1, get_cse_early_recovery_gpio_level());
#else
	/* Not doing a recovery boot. GPIO should be deasserted. */
	zassert_equal(0, get_cse_early_recovery_gpio_level());
#endif
}

/* Sleep hang test - this assumes the test is run after the test_ap_pwrseq_0
 * test above and that the current power state is S0.
 * At completion the power state remains in S0.
 */
ZTEST(ap_pwrseq, test_ap_pwrseq_0_sleep_hang)
{
	host_event_t lpc_event_mask;
	host_event_t mask = EC_HOST_EVENT_MASK(EC_HOST_EVENT_HANG_DETECT);

	/* Enable the hang detect event in the LPC event mask. */
	lpc_event_mask = lpc_get_host_event_mask(LPC_HOST_EVENT_SCI);
	lpc_set_host_event_mask(LPC_HOST_EVENT_SCI, lpc_event_mask | mask);

	struct ec_params_host_sleep_event_v1 host_sleep_ev_p = {
		.sleep_event = HOST_SLEEP_EVENT_S0IX_SUSPEND,
		.suspend_params.sleep_timeout_ms = TEST_SLEEP_TIMEOUT_MS,
	};
	struct ec_response_host_sleep_event_v1 host_sleep_ev_r;
	struct host_cmd_handler_args host_sleep_ev_args = BUILD_HOST_COMMAND(
		EC_CMD_HOST_SLEEP_EVENT, 1, host_sleep_ev_r, host_sleep_ev_p);

	/* Now tell the EC that the AP is going to sleep, but don't change
	 * any of the power signals.  This causes a sleep timeout.
	 */
	zassert_ok(host_command_process(&host_sleep_ev_args));

	/* Purposely leave the SLP_S0 signal de-asserted to cause a timeout. */
	k_msleep(TEST_SLEEP_TIMEOUT_MS * 2);

	zassert_true(host_is_event_set(EC_HOST_EVENT_HANG_DETECT));

	/* Retest, but this time set an infinite timeout.  Verify no event
	 * is reported.
	 */
	host_clear_events(EC_HOST_EVENT_MASK(EC_HOST_EVENT_HANG_DETECT));
	host_sleep_ev_p.suspend_params.sleep_timeout_ms =
		EC_HOST_SLEEP_TIMEOUT_INFINITE;
	zassert_ok(host_command_process(&host_sleep_ev_args));
	k_sleep(K_SECONDS(10));

	zassert_false(host_is_event_set(EC_HOST_EVENT_HANG_DETECT));
}

/* Sleep success test - this assumes the current power state is S0 and
 * at completion the power state will be S0ix.
 */
ZTEST(ap_pwrseq, test_ap_pwrseq_0_sleep_success)
{
	struct ec_params_host_sleep_event_v1 host_sleep_ev_p = {
		.sleep_event = HOST_SLEEP_EVENT_S0IX_SUSPEND,
		.suspend_params = { EC_HOST_SLEEP_TIMEOUT_DEFAULT },
	};
	struct ec_response_host_sleep_event_v1 host_sleep_ev_r;
	struct host_cmd_handler_args host_sleep_ev_args = BUILD_HOST_COMMAND(
		EC_CMD_HOST_SLEEP_EVENT, 1, host_sleep_ev_r, host_sleep_ev_p);

	struct ec_params_s0ix_cnt s0ix_cnt_ev_p = {
		.flags = EC_S0IX_COUNTER_RESET
	};
	struct ec_response_s0ix_cnt s0ix_cnt_ev_r;
	struct host_cmd_handler_args s0ix_cnt_ev_args = BUILD_HOST_COMMAND(
		EC_CMD_GET_S0IX_COUNTER, 0, s0ix_cnt_ev_r, s0ix_cnt_ev_p);

	/* Verify that counter is set to 0 */
	zassert_ok(host_command_process(&s0ix_cnt_ev_args),
		   "Failed to get s0ix counter");
	zassert_equal(s0ix_cnt_ev_r.s0ix_counter, 0);

	/* Send host sleep event */
	zassert_ok(host_command_process(&host_sleep_ev_args));

	/* Assert SLP_S0# */
	zassert_equal(0,
		      power_signal_emul_load(
			      EMUL_POWER_SIGNAL_TEST_PLATFORM(tp_sys_sleep)),
		      "Unable to load test platform `tp_sys_g3_to_s0`");

	k_msleep(500);

	/*
	 * Verify that counter has been increased,
	 * clear the flag for get command
	 */
	s0ix_cnt_ev_p.flags = 0;
	zassert_ok(host_command_process(&s0ix_cnt_ev_args),
		   "Failed to get s0ix counter");
	zassert_equal(s0ix_cnt_ev_r.s0ix_counter, 1);
}

/* Wake from S0ix.  This test assumes the current power state is S0ix and
 * at completion the power state is S0.
 */
ZTEST(ap_pwrseq, test_ap_pwrseq_0_wake)
{
	struct ec_params_host_sleep_event_v1 p = {
		.sleep_event = HOST_SLEEP_EVENT_S0IX_RESUME,
		.suspend_params = { EC_HOST_SLEEP_TIMEOUT_DEFAULT },
	};
	struct ec_response_host_sleep_event_v1 r;
	struct host_cmd_handler_args args =
		BUILD_HOST_COMMAND(EC_CMD_HOST_SLEEP_EVENT, 1, r, p);
	struct ec_params_s0ix_cnt s0ix_cnt_ev_p = { .flags = 0 };
	struct ec_response_s0ix_cnt s0ix_cnt_ev_r;
	struct host_cmd_handler_args s0ix_cnt_ev_args = BUILD_HOST_COMMAND(
		EC_CMD_GET_S0IX_COUNTER, 0, s0ix_cnt_ev_r, s0ix_cnt_ev_p);

	/* Confirm that counters keeps the same value through wakeup */
	zassert_ok(host_command_process(&s0ix_cnt_ev_args),
		   "Failed to get s0ix counter");
	zassert_equal(s0ix_cnt_ev_args.response_size, sizeof(s0ix_cnt_ev_r));
	zassert_equal(s0ix_cnt_ev_r.s0ix_counter, 1);

	zassert_equal(0,
		      power_signal_emul_load(
			      EMUL_POWER_SIGNAL_TEST_PLATFORM(tp_sys_wake)),
		      "Unable to load test platform `tp_sys_g3_to_s0`");

	k_msleep(500);
	zassert_ok(host_command_process(&args));
	zassert_equal(args.response_size, sizeof(r));
	zassert_ok(host_command_process(&s0ix_cnt_ev_args),
		   "Failed to get sleep counter");
	zassert_equal(s0ix_cnt_ev_args.response_size, sizeof(s0ix_cnt_ev_r));
	zassert_equal(s0ix_cnt_ev_r.s0ix_counter, 1);

	/* Verify the reset command sets the counter to zero */
	s0ix_cnt_ev_p.flags = EC_S0IX_COUNTER_RESET;
	zassert_ok(host_command_process(&s0ix_cnt_ev_args),
		   "Failed to get s0ix counter");
	zassert_equal(s0ix_cnt_ev_args.response_size, sizeof(s0ix_cnt_ev_r));

	s0ix_cnt_ev_p.flags = 0;
	zassert_ok(host_command_process(&s0ix_cnt_ev_args),
		   "Failed to get s0ix counter");
	zassert_equal(s0ix_cnt_ev_args.response_size, sizeof(s0ix_cnt_ev_r));
	zassert_equal(s0ix_cnt_ev_r.s0ix_counter, 0);
}

ZTEST(ap_pwrseq, test_ap_pwrseq_1)
{
	zassert_equal(0,
		      power_signal_emul_load(EMUL_POWER_SIGNAL_TEST_PLATFORM(
			      tp_sys_s0_power_fail)),
		      "Unable to load test platform `tp_sys_s0_power_fail`");

	/*
	 * Once emulated power signals are loaded, we need to wake AP power
	 * Sequence thread up to start executing new set of power signals
	 */
	ap_pwrseq_wake();
	k_msleep(500);
	zassert_equal(1, power_shutdown_count,
		      "AP_POWER_SHUTDOWN event not generated");
	zassert_equal(1, power_shutdown_complete_count,
		      "AP_POWER_SHUTDOWN_COMPLETE event not generated");
	zassert_equal(0, power_suspend_count,
		      "AP_POWER_SUSPEND event generated");
}

ZTEST(ap_pwrseq, test_ap_pwrseq_2)
{
	zassert_equal(
		0,
		power_signal_emul_load(EMUL_POWER_SIGNAL_TEST_PLATFORM(
			tp_sys_g3_to_s0_power_down)),
		"Unable to load test platform `tp_sys_g3_to_s0_power_down`");

	ap_power_exit_hardoff();
	k_sleep(K_MSEC(S5_INACTIVITY_TIMEOUT_MS * 1.5));
	zassert_equal(1, power_shutdown_count,
		      "AP_POWER_SHUTDOWN event not generated");
	zassert_equal(1, power_shutdown_complete_count,
		      "AP_POWER_SHUTDOWN_COMPLETE event not generated");
	zassert_equal(1, power_suspend_count,
		      "AP_POWER_SUSPEND event not generated");
	zassert_equal(1, power_hard_off_count,
		      "AP_POWER_HARD_OFF event not generated");
}

#if defined(CONFIG_AP_X86_INTEL_MTL)
ZTEST(ap_pwrseq, test_ap_pwrseq_3_sleep_reset)
{
	struct ec_params_host_sleep_event_v1 host_sleep_ev_p = {
		.sleep_event = HOST_SLEEP_EVENT_S0IX_SUSPEND,
		.suspend_params = { EC_HOST_SLEEP_TIMEOUT_DEFAULT },
	};
	struct ec_response_host_sleep_event_v1 host_sleep_ev_r;
	struct host_cmd_handler_args host_sleep_ev_args = BUILD_HOST_COMMAND(
		EC_CMD_HOST_SLEEP_EVENT, 1, host_sleep_ev_r, host_sleep_ev_p);

	struct ec_params_s0ix_cnt s0ix_cnt_ev_p = {
		.flags = EC_S0IX_COUNTER_RESET
	};
	struct ec_response_s0ix_cnt s0ix_cnt_ev_r;
	struct host_cmd_handler_args s0ix_cnt_ev_args = BUILD_HOST_COMMAND(
		EC_CMD_GET_S0IX_COUNTER, 0, s0ix_cnt_ev_r, s0ix_cnt_ev_p);

	/* Verify that counter is set to 0 */
	zassert_ok(host_command_process(&s0ix_cnt_ev_args),
		   "Failed to get s0ix counter");
	zassert_equal(s0ix_cnt_ev_r.s0ix_counter, 0);

	zassert_equal(0,
		      power_signal_emul_load(EMUL_POWER_SIGNAL_TEST_PLATFORM(
			      tp_sys_g3_to_sleep_reset_then_power_fail)),
		      "Unable to load test platform "
		      "`tp_sys_g3_to_sleep_reset_then_power_fail`");

	ap_power_exit_hardoff();
	k_msleep(100);
	s0ix_cnt_ev_p.flags = 0;
	zassert_ok(host_command_process(&host_sleep_ev_args));

	zassert_ok(host_command_process(&s0ix_cnt_ev_args),
		   "Failed to get s0ix counter");
	zassert_equal(s0ix_cnt_ev_r.s0ix_counter, 0);

	k_msleep(100);
	zassert_ok(host_command_process(&s0ix_cnt_ev_args),
		   "Failed to get s0ix counter");

	/* Verify that counter has been increased */
	zassert_equal(s0ix_cnt_ev_r.s0ix_counter, 1);

	/* Trigger reset and later power fail */
	power_signal_set(PWR_SYS_RST, 1);
	k_msleep(100);
	power_signal_set(PWR_SYS_RST, 0);

	/* Verify host sleep state was reset after chipset reset */
	zassert_true(power_s0ix_reset_tracking_count > 0,
		     "AP_POWER_S0IX_RESET_TRACKING not called");
	zassert_equal(0, ap_power_sleep_get_notify(),
		      "Host sleep state not reset after power loss");

	/* Allow up to 50 ms for the force-shutdown timeout loop plus the
	 * 30 ms minimum power-down delay in board_ap_power_force_shutdown.
	 */
	k_msleep(150);

	/* Verify power down was detected */
	zassert_equal(1, power_hard_off_count,
		      "AP_POWER_HARD_OFF event generated");
}

#endif /* CONFIG_AP_X86_INTEL_MTL */

#if defined(CONFIG_AP_X86_INTEL_ADL)
ZTEST(ap_pwrseq, test_ap_pwrseq_3)
{
	zassert_equal(0,
		      power_signal_emul_load(EMUL_POWER_SIGNAL_TEST_PLATFORM(
			      tp_sys_s5_slp_sus_fail)),
		      "Unable to load test platform `tp_sys_s5_slp_sus_fail`");

	ap_power_exit_hardoff();
	k_msleep(500);

	/*
	 * AP_PWRSEQ_DRIVER inhibits transition up from G3 due to slp_sus signal
	 * error, whereas the other implementation goes to G3S5 then notices the
	 * problem and goes back to G3, emitting a AP_POWER_HARD_OFF event in
	 * the process.
	 */
	if (IS_ENABLED(CONFIG_AP_PWRSEQ_DRIVER)) {
		zassert_equal(0, power_hard_off_count,
			      "AP_POWER_HARD_OFF event generated");
	} else {
		zassert_equal(1, power_hard_off_count,
			      "AP_POWER_HARD_OFF event not generated");
	}
}

ZTEST(ap_pwrseq, test_ap_pwrseq_4)
{
	zassert_equal(
		0,
		power_signal_emul_load(EMUL_POWER_SIGNAL_TEST_PLATFORM(
			tp_sys_s4_dsw_pwrok_fail)),
		"Unable to load test platform `tp_sys_s4_dsw_pwrok_fail`");

	ap_power_exit_hardoff();
	k_msleep(500);

	zassert_equal(1, power_hard_off_count,
		      "AP_POWER_HARD_OFF event generated");
	zassert_equal(1, power_shutdown_count,
		      "AP_POWER_SHUTDOWN event not generated");
	zassert_equal(1, power_shutdown_complete_count,
		      "AP_POWER_SHUTDOWN_COMPLETE event not generated");
}

ZTEST(ap_pwrseq, test_ap_pwrseq_5)
{
	zassert_equal(
		0,
		power_signal_emul_load(EMUL_POWER_SIGNAL_TEST_PLATFORM(
			tp_sys_s3_dsw_pwrok_fail)),
		"Unable to load test platform `tp_sys_s3_dsw_pwrok_fail`");

	ap_power_exit_hardoff();
	k_msleep(500);

	zassert_equal(1, power_hard_off_count,
		      "AP_POWER_HARD_OFF event generated");
	zassert_equal(1, power_shutdown_count,
		      "AP_POWER_SHUTDOWN event not generated");
	zassert_equal(1, power_shutdown_complete_count,
		      "AP_POWER_SHUTDOWN_COMPLETE event not generated");
}
#endif /* CONFIG_AP_X86_INTEL_ADL */

ZTEST(ap_pwrseq, test_ap_pwrseq_6)
{
	zassert_equal(
		0,
		power_signal_emul_load(
			EMUL_POWER_SIGNAL_TEST_PLATFORM(tp_sys_s3_rsmrst_fail)),
		"Unable to load test platform `tp_sys_s3_dsw_pwrok_fail`");

	ap_power_exit_hardoff();
	/* Add 50 ms buffer to account for the 30 ms minimum power-down delay
	 * in board_ap_power_force_shutdown during the G3 re-entry.
	 */
	k_sleep(K_MSEC(S5_INACTIVITY_TIMEOUT_MS * 1.5 + 50));

#if defined(CONFIG_AP_X86_INTEL_ADL)
	zassert_equal(1, power_hard_off_count,
		      "AP_POWER_HARD_OFF event generated");
#endif /* CONFIG_AP_X86_INTEL_ADL */
	zassert_equal(1, power_start_up_count,
		      "AP_POWER_STARTUP event not generated");
	zassert_equal(1, power_shutdown_count,
		      "AP_POWER_SHUTDOWN event not generated");
	zassert_equal(1, power_shutdown_complete_count,
		      "AP_POWER_SHUTDOWN_COMPLETE event not generated");
}

ZTEST(ap_pwrseq, test_insufficient_power_blocks_s5)
{
	zassert_equal(0,
		      power_signal_emul_load(
			      EMUL_POWER_SIGNAL_TEST_PLATFORM(tp_sys_g3_to_s0)),
		      "Unable to load test platform `tp_sys_g3_to_s0`");
	system_can_boot_ap_fake.return_val = 0;

	ap_power_exit_hardoff();
	k_msleep(5000);

	zassert_equal(40, system_can_boot_ap_fake.call_count);
	zassert_true(
		chipset_in_or_transitioning_to_state(CHIPSET_STATE_HARD_OFF));
}

/* Utilities for finding a Zephyr thread by name */
static k_tid_t found_thread;
static void find_thread_by_name_cb(const struct k_thread *thread,
				   void *user_data)
{
	const char *name = (const char *)user_data;

	if (strcmp(k_thread_name_get((k_tid_t)thread), name) == 0) {
		found_thread = (k_tid_t)thread;
	}
}

static k_tid_t find_thread_by_name(const char *name)
{
	found_thread = NULL;
	k_thread_foreach_unlocked(find_thread_by_name_cb, (void *)name);
	return found_thread;
}

ZTEST(ap_pwrseq, test_get_ap_pwrseq_thread)
{
	k_tid_t pwrseq_thread;
	const char *pwrseq_name;

	if (IS_ENABLED(CONFIG_AP_PWRSEQ_DRIVER))
		pwrseq_name = "ap_pwrseq_tid";
	else
		pwrseq_name = "pwrseq_task";
	pwrseq_thread = find_thread_by_name(pwrseq_name);
	zassert_not_null(pwrseq_thread);
	zassert_equal(pwrseq_thread, get_ap_pwrseq_thread());
}

ZTEST(ap_pwrseq, test_get_power_info)
{
	struct ap_power_info ap_info;
	struct chipset_power_info chipset_info;
	uint32_t expected_signals;
#ifdef CONFIG_AP_PWRSEQ_DRIVER
	const int expected_state = AP_POWER_STATE_G3;
#else
	const int expected_state = SYS_POWER_STATE_G3;
#endif

	zassert_equal(ap_power_get_info(NULL), -EINVAL);
	zassert_equal(chipset_get_power_info(NULL), -EINVAL);

	zassert_true(ap_power_in_state(AP_POWER_STATE_HARD_OFF));
	expected_signals = power_get_signals();

	zassert_ok(ap_power_get_info(&ap_info));
	zassert_equal(ap_info.state, expected_state);
	zassert_not_null(ap_info.state_name);
	zassert_equal(strcmp(ap_info.state_name, "G3"), 0);
	zassert_equal(ap_info.in_signals, expected_signals);

	zassert_ok(chipset_get_power_info(&chipset_info));
	zassert_equal(chipset_info.state, ap_info.state);
	zassert_not_null(chipset_info.state_name);
	zassert_equal(strcmp(chipset_info.state_name, ap_info.state_name), 0);
	zassert_equal(chipset_info.in_signals, ap_info.in_signals);
}

ZTEST(ap_pwrseq, test_pwr_seq_initial_state)
{
	if (IS_ENABLED(CONFIG_AP_PWRSEQ_DRIVER)) {
		ztest_test_skip();
		return;
	}

	power_signal_set(PWR_EC_PCH_SYS_PWROK, 0);

	/* Bring system up to S0 */
	power_up_test_g3_to_s0_helper();
	zassert_true(ap_power_in_state(AP_POWER_STATE_ON));

	/*
	 * Test 1: Late sysjump in S0.
	 * SLEEP_MASK_AP_RUN should be set.
	 */
	enable_sleep(SLEEP_MASK_AP_RUN);
	zassert_equal(atomic_get(&sleep_mask) & SLEEP_MASK_AP_RUN, 0);

	system_set_reset_flags(EC_RESET_FLAG_SYSJUMP);
	pwr_seq_set_initial_state();

	zassert_true(ap_power_in_state(AP_POWER_STATE_ON));
	zassert_not_equal(atomic_get(&sleep_mask) & SLEEP_MASK_AP_RUN, 0);

	system_clear_reset_flags(EC_RESET_FLAG_SYSJUMP);

	/*
	 * Test 2: Reset without sysjump flag while signals are in S0.
	 * CPU should be forced to G3 and SLEEP_MASK_AP_RUN should NOT be set.
	 */
	ap_pwrseq_reset_ev_counters();
	enable_sleep(SLEEP_MASK_AP_RUN);
	zassert_equal(atomic_get(&sleep_mask) & SLEEP_MASK_AP_RUN, 0);

	pwr_seq_set_initial_state();

	zassert_true(ap_power_in_state(AP_POWER_STATE_HARD_OFF));
	zassert_equal(atomic_get(&sleep_mask) & SLEEP_MASK_AP_RUN, 0);

	ap_pwrseq_wake();
	k_msleep(50);
	zassert_equal(0, power_hard_off_count,
		      "Spurious AP_POWER_HARD_OFF on non-sysjump reset");

	/*
	 * Test 3: Sysjump while AP is already in G3.
	 * Must remain in G3 without emitting a spurious AP_POWER_HARD_OFF.
	 */
	k_msleep(150);
	power_signal_emul_unload();
	ap_pwrseq_reset_ev_counters();
	system_set_reset_flags(EC_RESET_FLAG_SYSJUMP);
	pwr_seq_set_initial_state();
	system_clear_reset_flags(EC_RESET_FLAG_SYSJUMP);

	zassert_true(ap_power_in_state(AP_POWER_STATE_HARD_OFF));
	ap_pwrseq_wake();
	k_msleep(50);
	zassert_equal(0, power_hard_off_count,
		      "Spurious AP_POWER_HARD_OFF on G3 sysjump");
}

static void simulate_in_s0_sysjump(void)
{
	if (IS_ENABLED(CONFIG_AP_PWRSEQ_DRIVER)) {
		return;
	}

	/*
	 * Start from G3 and raise hardware signals directly to S0 without
	 * passing through G3 -> G3S5, simulating an in-S0 sysjump into a fresh
	 * EC image.
	 */
	zassert_true(ap_power_in_state(AP_POWER_STATE_HARD_OFF));
	zassert_equal(0,
		      power_signal_emul_load(
			      EMUL_POWER_SIGNAL_TEST_PLATFORM(tp_sys_g3_to_s0)),
		      "Unable to load test platform `tp_sys_g3_to_s0`");
	board_ap_power_action_g3_s5();
	k_msleep(150);
	power_signal_set(PWR_EC_PCH_RSMRST, 0);
	k_msleep(100);
	power_signal_set(PWR_PCH_PWROK, 1);
	power_signal_set(PWR_EC_PCH_SYS_PWROK, 1);
	zassert_true(ap_power_in_state(AP_POWER_STATE_HARD_OFF));

	ap_pwrseq_reset_ev_counters();
	system_set_reset_flags(EC_RESET_FLAG_SYSJUMP);
	pwr_seq_set_initial_state();
	system_clear_reset_flags(EC_RESET_FLAG_SYSJUMP);
	zassert_true(ap_power_in_state(AP_POWER_STATE_ON));
}

ZTEST(ap_pwrseq, test_pwr_seq_sysjump_hard_off)
{
	if (IS_ENABLED(CONFIG_AP_PWRSEQ_DRIVER)) {
		ztest_test_skip();
		return;
	}

	simulate_in_s0_sysjump();

	/* First S0 -> G3 shutdown after in-S0 sysjump must fire HARD_OFF. */
	power_signal_emul_unload();
	zassert_equal(0,
		      power_signal_emul_load(EMUL_POWER_SIGNAL_TEST_PLATFORM(
			      tp_sys_s0_power_fail)),
		      "Unable to load test platform `tp_sys_s0_power_fail`");
	ap_pwrseq_wake();
	k_msleep(500);

	zassert_true(ap_power_in_state(AP_POWER_STATE_HARD_OFF));
	zassert_equal(1, power_shutdown_count,
		      "AP_POWER_SHUTDOWN event not generated");
	zassert_equal(1, power_shutdown_complete_count,
		      "AP_POWER_SHUTDOWN_COMPLETE event not generated");
	zassert_equal(
		1, power_hard_off_count,
		"AP_POWER_HARD_OFF event not generated after in-S0 sysjump");

	/* Subsequent wakes in G3 must not double-fire AP_POWER_HARD_OFF. */
	ap_pwrseq_wake();
	k_msleep(50);
	zassert_equal(1, power_hard_off_count,
		      "AP_POWER_HARD_OFF double-fired in G3");

	/*
	 * Verify S3/S5 -> S5G3 -> G3 after a sysjump (without passing through
	 * G3 -> G3S5) also fires AP_POWER_HARD_OFF once.
	 */
	power_signal_emul_unload();
	zassert_equal(0,
		      power_signal_emul_load(
			      EMUL_POWER_SIGNAL_TEST_PLATFORM(tp_sys_g3_to_s0)),
		      "Unable to load test platform `tp_sys_g3_to_s0`");
	board_ap_power_action_g3_s5();
	k_msleep(150);
	power_signal_emul_unload();
	power_signal_set(PWR_EC_PCH_RSMRST, 0);
	zassert_true(ap_power_in_state(AP_POWER_STATE_HARD_OFF));

	ap_pwrseq_reset_ev_counters();
	system_set_reset_flags(EC_RESET_FLAG_SYSJUMP);
	pwr_seq_set_initial_state();
	system_clear_reset_flags(EC_RESET_FLAG_SYSJUMP);
	zassert_true(ap_power_in_state(AP_POWER_STATE_SUSPEND));

	ap_pwrseq_wake();
	k_sleep(K_MSEC(S5_INACTIVITY_TIMEOUT_MS * 1.5));

	zassert_true(ap_power_in_state(AP_POWER_STATE_HARD_OFF));
	zassert_equal(1, power_shutdown_count,
		      "AP_POWER_SHUTDOWN event not generated");
	zassert_equal(1, power_shutdown_complete_count,
		      "AP_POWER_SHUTDOWN_COMPLETE event not generated");
	zassert_equal(1, power_hard_off_count,
		      "AP_POWER_HARD_OFF event not generated on S5->S5G3->G3");

	/* Subsequent wakes in G3 must not double-fire AP_POWER_HARD_OFF. */
	ap_pwrseq_wake();
	k_msleep(50);
	zassert_equal(1, power_hard_off_count,
		      "AP_POWER_HARD_OFF double-fired in G3");

	/*
	 * Verify ap_power_force_shutdown() after an in-S0 sysjump also
	 * transitions to G3 and fires AP_POWER_HARD_OFF once.
	 */
	simulate_in_s0_sysjump();

	ap_power_force_shutdown(AP_POWER_SHUTDOWN_CONSOLE_CMD);
	k_msleep(200);

	zassert_true(ap_power_in_state(AP_POWER_STATE_HARD_OFF));
	zassert_equal(1, power_shutdown_count,
		      "AP_POWER_SHUTDOWN event not generated");
	zassert_equal(1, power_shutdown_complete_count,
		      "AP_POWER_SHUTDOWN_COMPLETE event not generated");
	zassert_equal(
		1, power_hard_off_count,
		"AP_POWER_HARD_OFF event not generated on force shutdown");

	/* Subsequent wakes in G3 must not double-fire AP_POWER_HARD_OFF. */
	ap_pwrseq_wake();
	k_msleep(50);
	zassert_equal(1, power_hard_off_count,
		      "AP_POWER_HARD_OFF double-fired in G3");
}

void ap_pwrseq_after_test(void *data)
{
	system_exit_manual_recovery();
	power_signal_emul_unload();
	ap_pwrseq_reset_ev_counters();
}

ZTEST_SUITE(ap_pwrseq, ap_power_predicate_post_main, NULL, NULL,
	    ap_pwrseq_after_test, NULL);
