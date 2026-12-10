/* Copyright 2022 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "chipset.h"
#include "console.h"
#include "hooks.h"
#include "host_command.h"
#include "keyboard_scan.h"
#include "lpc.h"
#include "mkbp_event.h"
#include "mkbp_fifo.h"
#include "power.h"
#include "test/drivers/test_mocks.h"
#include "test/drivers/test_state.h"
#include "test/drivers/utils.h"

#include <zephyr/drivers/emul.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/fff.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell_dummy.h>
#include <zephyr/ztest.h>

#include <emul/emul_kb_raw.h>

/**
 * @brief FFF fake that will be registered as a callback to monitor the EC->AP
 *        interrupt pin. Implements `gpio_callback_handler_t`.
 */
FAKE_VOID_FUNC(interrupt_gpio_monitor, const struct device *,
	       struct gpio_callback *, gpio_port_pins_t);

FAKE_VALUE_FUNC(int, test_unavailable_get_data, uint8_t *);
DECLARE_EVENT_SOURCE(EC_MKBP_EVENT_FINGERPRINT, test_unavailable_get_data);

/**
 * @brief Fixture to hold state while the suite is running.
 */
struct event_fixture {
	/** Configuration for the interrupt pin change callback */
	struct gpio_callback callback_config;
};

static struct event_fixture fixture;

ZTEST(mkbp_event, test_host_command_get_events__empty)
{
	/* Issue a host command to get the next event (from any source) */
	uint16_t ret;
	struct ec_response_get_next_event response;

	ret = ec_cmd_get_next_event(NULL, &response);
	zassert_equal(EC_RES_UNAVAILABLE, ret,
		      "Expected EC_RES_UNAVAILABLE but got %d", ret);
}

ZTEST(mkbp_event, test_activate_with_events)
{
	const struct device *gpio_dev = DEVICE_DT_GET(
		DT_GPIO_CTLR(DT_NODELABEL(gpio_ap_ec_int_l), gpios));
	const int gpio_pin = DT_GPIO_PIN(DT_NODELABEL(gpio_ap_ec_int_l), gpios);

	/* Put the chipset to sleep */
	chipset_force_shutdown(CHIPSET_SHUTDOWN_BUTTON);
	k_sleep(K_SECONDS(15));

	/* Activate with no events, should not trigger an interrupt */
	activate_mkbp_with_events(0);

	/* Check that GPIO is still 1 */
	zassert_equal(1, gpio_emul_output_get(gpio_dev, gpio_pin));
}

ZTEST(mkbp_event, test_host_command_host_event_wake_mask)
{
	struct ec_response_mkbp_event_wake_mask response = { 0 };
	struct ec_params_mkbp_event_wake_mask params = { 0 };

	/* Set the wake mask to 0x12345678 */
	params.action = SET_WAKE_MASK;
	params.mask_type = EC_MKBP_HOST_EVENT_WAKE_MASK;
	params.new_wake_mask = 0x12345678;

	zassert_ok(ec_cmd_mkbp_wake_mask(NULL, &params, &response));

	/* Get the wake mask */
	params.action = GET_WAKE_MASK;

	zassert_ok(ec_cmd_mkbp_wake_mask(NULL, &params, &response));
	zassert_equal(0x12345678, response.wake_mask);
}

ZTEST(mkbp_event, test_host_command_event_wake_mask)
{
	struct ec_response_mkbp_event_wake_mask response = { 0 };
	struct ec_params_mkbp_event_wake_mask params = { 0 };

	/* Set the wake mask to 0x87654321 */
	params.action = SET_WAKE_MASK;
	params.mask_type = EC_MKBP_EVENT_WAKE_MASK;
	params.new_wake_mask = 0x87654321;

	zassert_ok(ec_cmd_mkbp_wake_mask(NULL, &params, &response));

	/* Get the wake mask */
	params.action = GET_WAKE_MASK;

	zassert_ok(ec_cmd_mkbp_wake_mask(NULL, &params, &response));
	zassert_equal(0x87654321, response.wake_mask);
}

ZTEST(mkbp_event, test_host_command_wake_mask__invalid_args)
{
	struct ec_response_mkbp_event_wake_mask response = { 0 };
	struct ec_params_mkbp_event_wake_mask params = {
		.action = -1,
		.mask_type = -1,
	};

	/* Check invalid action */
	zassert_equal(EC_RES_INVALID_PARAM,
		      ec_cmd_mkbp_wake_mask(NULL, &params, &response));

	/* Check invalid mask type in getter */
	params.action = GET_WAKE_MASK;
	zassert_equal(EC_RES_INVALID_PARAM,
		      ec_cmd_mkbp_wake_mask(NULL, &params, &response));

	/* Check invalid mask type in setter */
	params.action = SET_WAKE_MASK;
	zassert_equal(EC_RES_INVALID_PARAM,
		      ec_cmd_mkbp_wake_mask(NULL, &params, &response));
}

ZTEST(mkbp_event, test_console_command_wake_mask_event)
{
	check_console_cmd("mkbpwakemask event 500",
			  "MKBP event wake mask: 0x000001f4", 0, __FILE__,
			  __LINE__);
	check_console_cmd("mkbpwakemask hostevent 7934",
			  "MKBP host event wake mask: 0x00001efe", 0, __FILE__,
			  __LINE__);
	check_console_cmd("mkbpwakemask",
			  "MKBP host event wake mask: 0x00001efe", 0, __FILE__,
			  __LINE__);
	check_console_cmd("mkbpwakemask event f", NULL, -EINVAL, __FILE__,
			  __LINE__);
	check_console_cmd("mkbpwakemask event", NULL, -EINVAL, __FILE__,
			  __LINE__);
}

ZTEST(mkbp_event, test_host_command_get_events__get_event)
{
	/* Dispatch a fake keyboard event and ensure it gets returned by the
	 * host command.
	 */
	int ret;

	struct ec_response_get_next_event expected_event = {
		.event_type = EC_MKBP_EVENT_KEY_MATRIX,
		.data.key_matrix = {
			/* Arbitrary key matrix data (uint8_t[13]) */
			0x1, 0x2, 0x3, 0x4, 0x5, 0x6, 0x7, 0x8, 0x9, 0xa, 0xb,
			0xc, 0xd
		},
	};

	/* Add the above event to the MKBP keyboard FIFO and raise the event */

	ret = mkbp_fifo_add(expected_event.event_type,
			    (const uint8_t *)&expected_event.data.key_matrix);
	activate_mkbp_with_events(BIT(expected_event.event_type));

	zassert_equal(EC_SUCCESS, ret, "Got %d when adding to FIFO", ret);

	/* Retrieve this event via host command */

	struct ec_response_get_next_event response;

	ret = ec_cmd_get_next_event(NULL, &response);
	zassert_equal(EC_RES_SUCCESS, ret, "Expected EC_RES_SUCCESS but got %d",
		      ret);

	/* Compare event data in response */
	zassert_equal(expected_event.event_type, response.event_type,
		      "Got event type 0x%02x", response.event_type);
	zassert_mem_equal(&expected_event.data.key_matrix,
			  &response.data.key_matrix,
			  sizeof(expected_event.data.key_matrix),
			  "Event data payload does not match.");

	/* Check for two pin change events (initial assertion when the event
	 * was sent, and a de-assertion once we retrieved it through the host
	 * command)
	 */

	zassert_equal(2, interrupt_gpio_monitor_fake.call_count,
		      "Only %d pin events",
		      interrupt_gpio_monitor_fake.call_count);
}

ZTEST(mkbp_event, test_host_command_get_events__get_event_v2)
{
	/*
	 * Dispatch some fake events and ensure they get returned by the
	 * host command. Event types must be different.
	 */

	const struct ec_response_get_next_event_v1 expected_event = {
		.event_type = EC_MKBP_EVENT_KEY_MATRIX,
		.data.key_matrix = {
			/* Arbitrary key matrix data (uint8_t[13]) */
			0x1, 0x2, 0x3, 0x4, 0x5, 0x6, 0x7, 0x8, 0x9, 0xa, 0xb,
			0xc, 0xd
		},
	};
	const struct ec_response_get_next_event_v1 expected_event2 = {
		.event_type = EC_MKBP_EVENT_BUTTON,
		.data.buttons = BIT(EC_MKBP_VOL_UP) | BIT(EC_MKBP_VOL_DOWN),
	};
	int ret;

	/*
	 * Add the above events to the MKBP keyboard FIFO and raise the
	 * events
	 */

	ret = mkbp_fifo_add(expected_event.event_type,
			    expected_event.data.key_matrix);
	zassert_equal(EC_SUCCESS, ret, "Got %d when adding to FIFO", ret);

	ret = mkbp_fifo_add(expected_event2.event_type,
			    expected_event2.data.key_matrix);
	zassert_equal(EC_SUCCESS, ret, "Got %d when adding to FIFO", ret);

	activate_mkbp_with_events(BIT(expected_event.event_type));
	activate_mkbp_with_events(BIT(expected_event2.event_type));

	/* Retrieve these events via host commands */

	struct ec_response_get_next_event_v1 response;

	ret = ec_cmd_get_next_event_v2(NULL, &response);
	zassert_equal(EC_RES_SUCCESS, ret, "Expected EC_RES_SUCCESS but got %d",
		      ret);
	zassert_true((response.event_type & EC_MKBP_HAS_MORE_EVENTS) != 0,
		     "Expected EC_MKBP_HAS_MORE_EVENTS but got 0x%x",
		     response.event_type);

	ret = ec_cmd_get_next_event_v2(NULL, &response);
	zassert_equal(EC_RES_SUCCESS, ret, "Expected EC_RES_SUCCESS but got %d",
		      ret);
	zassert_true((response.event_type & EC_MKBP_HAS_MORE_EVENTS) == 0,
		     "Expected no EC_MKBP_HAS_MORE_EVENTS but got 0x%x",
		     response.event_type);
}

ZTEST(mkbp_event, test_host_command_get_events__source_unavailable)
{
	const struct device *gpio_dev = DEVICE_DT_GET(
		DT_GPIO_CTLR(DT_NODELABEL(gpio_ap_ec_int_l), gpios));
	const int gpio_pin = DT_GPIO_PIN(DT_NODELABEL(gpio_ap_ec_int_l), gpios);
	struct ec_response_get_next_event response;
	int ret;

	test_unavailable_get_data_fake.return_val = -EC_ERROR_UNAVAILABLE;
	activate_mkbp_with_events(BIT(EC_MKBP_EVENT_FINGERPRINT));
	zassert_equal(0, gpio_emul_output_get(gpio_dev, gpio_pin));

	ret = ec_cmd_get_next_event(NULL, &response);
	zassert_equal(EC_RES_UNAVAILABLE, ret,
		      "Expected EC_RES_UNAVAILABLE but got %d", ret);
	zassert_equal(1, test_unavailable_get_data_fake.call_count);
	zassert_equal(1, gpio_emul_output_get(gpio_dev, gpio_pin));
	zassert_equal(2, interrupt_gpio_monitor_fake.call_count);
}

ZTEST(mkbp_event, test_host_command_get_events__skip_unavailable_source)
{
	const struct device *gpio_dev = DEVICE_DT_GET(
		DT_GPIO_CTLR(DT_NODELABEL(gpio_ap_ec_int_l), gpios));
	const int gpio_pin = DT_GPIO_PIN(DT_NODELABEL(gpio_ap_ec_int_l), gpios);
	const struct ec_response_get_next_event_v1 expected_event = {
		.event_type = EC_MKBP_EVENT_KEY_MATRIX,
		.data.key_matrix = { 0x1, 0x2, 0x3, 0x4, 0x5, 0x6, 0x7, 0x8,
				     0x9, 0xa, 0xb, 0xc, 0xd },
	};
	struct ec_response_get_next_event_v1 response = { 0 };
	int ret;

	/*
	 * Service one KEY_MATRIX event first so the round-robin cursor starts
	 * after EC_MKBP_EVENT_KEY_MATRIX (0) and visits
	 * EC_MKBP_EVENT_FINGERPRINT (5) before KEY_MATRIX.
	 */
	ret = mkbp_fifo_add(expected_event.event_type,
			    expected_event.data.key_matrix);
	zassert_equal(EC_SUCCESS, ret);
	activate_mkbp_with_events(BIT(expected_event.event_type));
	zassert_equal(EC_RES_SUCCESS,
		      ec_cmd_get_next_event_v2(NULL, &response));

	memset(&response, 0, sizeof(response));
	test_unavailable_get_data_fake.return_val = -EC_ERROR_UNAVAILABLE;
	ret = mkbp_fifo_add(expected_event.event_type,
			    expected_event.data.key_matrix);
	zassert_equal(EC_SUCCESS, ret);
	activate_mkbp_with_events(BIT(EC_MKBP_EVENT_FINGERPRINT) |
				  BIT(expected_event.event_type));

	ret = ec_cmd_get_next_event_v2(NULL, &response);
	zassert_equal(EC_RES_SUCCESS, ret, "Expected EC_RES_SUCCESS but got %d",
		      ret);
	zassert_equal(1, test_unavailable_get_data_fake.call_count);
	zassert_equal(expected_event.event_type, response.event_type,
		      "Got event type 0x%02x", response.event_type);
	zassert_mem_equal(&expected_event.data.key_matrix,
			  &response.data.key_matrix, keyboard_get_cols());
	zassert_equal(1, gpio_emul_output_get(gpio_dev, gpio_pin));
}

ZTEST(mkbp_event, test_no_ap_response)
{
	/* Cause an event but do not send any host commands. This should cause
	 * the EC to send the interrupt to the AP 3 times before giving up.
	 * Use the GPIO emulator to monitor for interrupts.
	 */

	int ret;

	struct ec_response_get_next_event expected_event = {
		.event_type = EC_MKBP_EVENT_KEY_MATRIX,
	};

	ret = mkbp_fifo_add(expected_event.event_type,
			    (uint8_t *)&expected_event.data.key_matrix);
	activate_mkbp_with_events(BIT(expected_event.event_type));
	zassert_equal(EC_SUCCESS, ret, "Got %d when adding to FIFO", ret);

	/* EC will attempt to signal the interrupt 3 times. Each attempt lasts
	 * 1 second, so sleep for 5 and then count the number of times the
	 * interrupt pin was asserted. (It does not get de-asserted)
	 */

	k_sleep(K_SECONDS(5));

	zassert_equal(3, interrupt_gpio_monitor_fake.call_count,
		      "Interrupt pin asserted only %d times.",
		      interrupt_gpio_monitor_fake.call_count);
}

ZTEST(mkbp_event, test_clear_all_resets_retries)
{
	const struct device *gpio_dev = DEVICE_DT_GET(
		DT_GPIO_CTLR(DT_NODELABEL(gpio_ap_ec_int_l), gpios));
	const int gpio_pin = DT_GPIO_PIN(DT_NODELABEL(gpio_ap_ec_int_l), gpios);
	int count;

	/*
	 * The AP does not read the event, so it is signaled again 1 second
	 * later, which uses up one attempt.
	 */
	activate_mkbp_with_events(BIT(EC_MKBP_EVENT_KEY_MATRIX));
	zassert_equal(0, gpio_emul_output_get(gpio_dev, gpio_pin));
	k_sleep(K_MSEC(1500));
	zassert_equal(2, interrupt_gpio_monitor_fake.call_count);

	/* Dropping the event resets the interrupt and its retries. */
	mkbp_event_clear_all();
	zassert_equal(1, gpio_emul_output_get(gpio_dev, gpio_pin));
	RESET_FAKE(interrupt_gpio_monitor);

	/* The next event signals the AP at once and gets all 3 attempts. */
	activate_mkbp_with_events(BIT(EC_MKBP_EVENT_KEY_MATRIX));
	zassert_equal(0, gpio_emul_output_get(gpio_dev, gpio_pin));
	zassert_equal(1, interrupt_gpio_monitor_fake.call_count);
	k_sleep(K_SECONDS(5));
	count = interrupt_gpio_monitor_fake.call_count;
	zassert_equal(3, count, "Expected 3 attempts, got %d", count);
}

/*
 * Set the wake masks for the sleep tests: SWITCH, HOST_EVENT and HOST_EVENT64
 * are the only MKBP events in the wake mask, and AC_CONNECTED is the only host
 * event in the host event wake mask. A key press may always wake the AP.
 */
static void set_wake_masks(void)
{
	struct ec_response_mkbp_event_wake_mask resp = { 0 };
	struct ec_params_mkbp_event_wake_mask params = {
		.action = SET_WAKE_MASK,
		.mask_type = EC_MKBP_EVENT_WAKE_MASK,
		.new_wake_mask = BIT(EC_MKBP_EVENT_SWITCH) |
				 BIT(EC_MKBP_EVENT_HOST_EVENT) |
				 BIT(EC_MKBP_EVENT_HOST_EVENT64),
	};

	zassert_ok(ec_cmd_mkbp_wake_mask(NULL, &params, &resp));
	params.mask_type = EC_MKBP_HOST_EVENT_WAKE_MASK;
	params.new_wake_mask = EC_HOST_EVENT_MASK(EC_HOST_EVENT_AC_CONNECTED);
	zassert_ok(ec_cmd_mkbp_wake_mask(NULL, &params, &resp));
}

/*
 * Suspend the AP at once. test_set_chipset_to_power_level() takes longer than
 * the retry period, so enter S3 the way that helper does, without its delays.
 */
static void suspend_now(void)
{
	power_set_state(POWER_S3);
	hook_notify(HOOK_CHIPSET_SUSPEND);
	zassert_false(chipset_in_state(CHIPSET_STATE_ON));
	host_clear_events(~0ULL);
	RESET_FAKE(interrupt_gpio_monitor);
}

/* Suspend the AP with no MKBP event and no host event pending. */
static void suspend_with_no_events(void)
{
	set_wake_masks();
	suspend_now();
}

/*
 * Raise an MKBP event in S0, leave it unread and suspend the AP before the
 * 1-second retry fires, so that the retry cycle started in S0 runs while the
 * AP is sleeping.
 */
static void suspend_with_unread_event(uint8_t event_type)
{
	set_wake_masks();

	/* S0: the AP is signaled once but does not read the event. */
	zassert_true(chipset_in_state(CHIPSET_STATE_ON));
	activate_mkbp_with_events(BIT(event_type));
	zassert_equal(1, interrupt_gpio_monitor_fake.call_count);

	k_sleep(K_MSEC(100));
	suspend_now();
}

/*
 * Let the retry cycle run out while the AP sleeps. Returns how many times the
 * AP was signaled.
 */
static int sleep_through_retries(void)
{
	k_sleep(K_SECONDS(5));
	zassert_false(chipset_in_state(CHIPSET_STATE_ON));

	return interrupt_gpio_monitor_fake.call_count;
}

/*
 * A wake event raised while the AP sleeps gets all 3 attempts, even though
 * force_mkbp_if_events() retries with events_to_add == 0. Left unread, it must
 * not let a non-wake event wake the AP afterwards.
 */
static void check_sleep_wake_event(uint8_t event_type)
{
	int count;

	suspend_with_no_events();

	activate_mkbp_with_events(BIT(event_type));
	count = sleep_through_retries();
	zassert_equal(3, count, "Expected 3 wake attempts, got %d", count);

	/* SENSOR_FIFO is not in the MKBP event wake mask. */
	RESET_FAKE(interrupt_gpio_monitor);
	activate_mkbp_with_events(BIT(EC_MKBP_EVENT_SENSOR_FIFO));
	count = sleep_through_retries();
	zassert_equal(0, count, "Non-wake event signaled the AP %d time(s)",
		      count);
}

ZTEST(mkbp_event, test_sleep_non_wake_event)
{
	int count;

	suspend_with_no_events();

	/* SENSOR_FIFO is not in the MKBP event wake mask. */
	activate_mkbp_with_events(BIT(EC_MKBP_EVENT_SENSOR_FIFO));
	count = sleep_through_retries();
	zassert_equal(0, count, "Non-wake event signaled the AP %d time(s)",
		      count);
}

ZTEST(mkbp_event, test_sleep_wake_event)
{
	/* SWITCH is in the MKBP event wake mask. */
	check_sleep_wake_event(EC_MKBP_EVENT_SWITCH);
}

ZTEST(mkbp_event, test_sleep_key_matrix)
{
	int count;

	/* KEY_MATRIX is not in the MKBP event wake mask, but always wakes. */
	check_sleep_wake_event(EC_MKBP_EVENT_KEY_MATRIX);

	/* A masked host event must also stay masked while KEY_MATRIX is set. */
	RESET_FAKE(interrupt_gpio_monitor);
	host_set_single_event(EC_HOST_EVENT_PANIC);
	activate_mkbp_with_events(BIT(EC_MKBP_EVENT_HOST_EVENT));
	count = sleep_through_retries();
	zassert_equal(0, count, "Masked host event signaled %d time(s)", count);

	/* A wake event raised afterwards still gets all 3 attempts. */
	RESET_FAKE(interrupt_gpio_monitor);
	activate_mkbp_with_events(BIT(EC_MKBP_EVENT_SWITCH));
	count = sleep_through_retries();
	zassert_equal(3, count, "Expected 3 wake attempts for SWITCH, got %d",
		      count);
}

ZTEST(mkbp_event, test_sleep_masked_host_event)
{
	int count;

	suspend_with_no_events();

	/* PANIC is not in the host event wake mask. */
	host_set_single_event(EC_HOST_EVENT_PANIC);
	activate_mkbp_with_events(BIT(EC_MKBP_EVENT_HOST_EVENT));
	count = sleep_through_retries();
	zassert_equal(0, count, "Masked host event signaled the AP %d time(s)",
		      count);
}

ZTEST(mkbp_event, test_sleep_wake_host_event)
{
	int count;

	suspend_with_no_events();

	/* AC_CONNECTED is in the host event wake mask. */
	host_set_single_event(EC_HOST_EVENT_AC_CONNECTED);
	activate_mkbp_with_events(BIT(EC_MKBP_EVENT_HOST_EVENT));
	count = sleep_through_retries();
	zassert_equal(3, count,
		      "Expected 3 wake attempts for the host event, got %d",
		      count);
}

ZTEST(mkbp_event, test_sleep_host_event64)
{
	int count;

	suspend_with_no_events();

	/*
	 * BODY_DETECT_CHANGE (> 32) cannot be in the 32-bit host event wake
	 * mask, so EC_MKBP_EVENT_HOST_EVENT64 must not wake the AP on its own.
	 */
#ifdef CONFIG_HOSTCMD_X86
	lpc_set_host_event_mask(
		LPC_HOST_EVENT_SCI,
		EC_HOST_EVENT_MASK(EC_HOST_EVENT_BODY_DETECT_CHANGE));
#endif
	host_set_single_event(EC_HOST_EVENT_BODY_DETECT_CHANGE);
	zassert_true((host_get_events() &
		      EC_HOST_EVENT_MASK(EC_HOST_EVENT_BODY_DETECT_CHANGE)) !=
		     0);
	activate_mkbp_with_events(BIT(EC_MKBP_EVENT_HOST_EVENT64));
	count = sleep_through_retries();
	zassert_equal(0, count, "Masked 64-bit host event signaled %d time(s)",
		      count);

	/* When AC_CONNECTED is also pending, HOST_EVENT64 gets 3 attempts. */
	host_set_single_event(EC_HOST_EVENT_AC_CONNECTED);
	activate_mkbp_with_events(BIT(EC_MKBP_EVENT_HOST_EVENT64));
	count = sleep_through_retries();
	zassert_equal(3, count,
		      "Expected 3 wake attempts for HOST_EVENT64, got %d",
		      count);
}

ZTEST(mkbp_event, test_s0ix_host_sleep_state)
{
	int count;

	set_wake_masks();
	host_clear_events(~0ULL);
	RESET_FAKE(interrupt_gpio_monitor);

	/*
	 * In S0ix the chipset remains in POWER_S0 while the self-reported host
	 * sleep state marks the AP as sleeping.
	 */
	zassert_true(chipset_in_state(CHIPSET_STATE_ON));
	power_set_host_sleep_state(HOST_SLEEP_EVENT_S0IX_SUSPEND);

	activate_mkbp_with_events(BIT(EC_MKBP_EVENT_SENSOR_FIFO));
	k_sleep(K_SECONDS(5));
	count = interrupt_gpio_monitor_fake.call_count;
	zassert_equal(0, count, "Non-wake event signaled in S0ix %d time(s)",
		      count);

	activate_mkbp_with_events(BIT(EC_MKBP_EVENT_SWITCH));
	k_sleep(K_SECONDS(5));
	count = interrupt_gpio_monitor_fake.call_count;
	zassert_equal(3, count, "Expected 3 wake attempts in S0ix, got %d",
		      count);
}

ZTEST(mkbp_event, test_sleep_retry_only_non_wake_events_pending)
{
	int count;

	/* SENSOR_FIFO is not in the MKBP event wake mask. */
	suspend_with_unread_event(EC_MKBP_EVENT_SENSOR_FIFO);

	/* PANIC is not in the host event wake mask. */
	host_set_single_event(EC_HOST_EVENT_PANIC);
	activate_mkbp_with_events(BIT(EC_MKBP_EVENT_HOST_EVENT));
	zassert_equal(0, interrupt_gpio_monitor_fake.call_count);

	/* Nothing that is pending may wake the AP, so no retry may either. */
	count = sleep_through_retries();
	zassert_equal(0, count,
		      "Sleeping AP signaled %d time(s) for non-wake events",
		      count);
}

ZTEST(mkbp_event, test_sleep_retry_wake_host_event_pending)
{
	int count;

	/* SENSOR_FIFO is not in the MKBP event wake mask. */
	suspend_with_unread_event(EC_MKBP_EVENT_SENSOR_FIFO);

	/*
	 * AC_CONNECTED is in the host event wake mask. The interrupt sent in
	 * S0 is still outstanding, so the event is not signaled on its own.
	 */
	host_set_single_event(EC_HOST_EVENT_AC_CONNECTED);
	activate_mkbp_with_events(BIT(EC_MKBP_EVENT_HOST_EVENT));
	zassert_equal(0, interrupt_gpio_monitor_fake.call_count);

	/* The two attempts left in the retry cycle have to carry it. */
	count = sleep_through_retries();
	zassert_equal(2, count,
		      "Expected 2 wake attempts for the host event, got %d",
		      count);
}

ZTEST(mkbp_event, test_sleep_retry_wake_event_and_masked_host_event)
{
	int count;

	/* SWITCH is in the MKBP event wake mask. */
	suspend_with_unread_event(EC_MKBP_EVENT_SWITCH);

	/* PANIC is not in the host event wake mask. */
	host_set_single_event(EC_HOST_EVENT_PANIC);
	activate_mkbp_with_events(BIT(EC_MKBP_EVENT_HOST_EVENT));
	zassert_equal(0, interrupt_gpio_monitor_fake.call_count);

	/* The masked host event must not stop the retries for SWITCH. */
	count = sleep_through_retries();
	zassert_equal(2, count, "Expected 2 wake attempts for SWITCH, got %d",
		      count);
}

ZTEST(mkbp_event, test_sleep_retry_skipped_resets_attempts)
{
	const struct shell *sh = get_ec_shell();
	const char *log;
	size_t log_size;
	int count;

	set_wake_masks();

	/*
	 * SENSOR_FIFO is not in the MKBP event wake mask. The AP does not read
	 * it in S0, so it is signaled again 1 second later, which uses up one
	 * attempt and is logged.
	 */
	shell_backend_dummy_clear_output(sh);
	activate_mkbp_with_events(BIT(EC_MKBP_EVENT_SENSOR_FIFO));
	k_sleep(K_MSEC(1500));
	zassert_equal(2, interrupt_gpio_monitor_fake.call_count);
	log = shell_backend_dummy_get_output(sh, &log_size);
	zassert_true(log_size < CONFIG_SHELL_BACKEND_DUMMY_BUF_SIZE - 1);
	zassert_not_null(strstr(log, "MKBP not cleared"), "Log: %s", log);

	/* The AP suspends, so the next retry is skipped and not logged. */
	suspend_now();
	shell_backend_dummy_clear_output(sh);
	k_sleep(K_SECONDS(1));
	zassert_equal(0, interrupt_gpio_monitor_fake.call_count);
	log = shell_backend_dummy_get_output(sh, &log_size);
	zassert_true(log_size < CONFIG_SHELL_BACKEND_DUMMY_BUF_SIZE - 1);
	zassert_is_null(strstr(log, "MKBP"), "Log: %s", log);

	/*
	 * A wake event raised afterwards must still get all 3 attempts, and
	 * its first retry must reach failure count 2 (showing the skipped
	 * retry was not counted in ap_comm_failure_count either).
	 */
	shell_backend_dummy_clear_output(sh);
	activate_mkbp_with_events(BIT(EC_MKBP_EVENT_SWITCH));
	count = sleep_through_retries();
	zassert_equal(3, count, "Expected 3 wake attempts for SWITCH, got %d",
		      count);
	log = shell_backend_dummy_get_output(sh, &log_size);
	zassert_true(log_size < CONFIG_SHELL_BACKEND_DUMMY_BUF_SIZE - 1);
	zassert_not_null(strstr(log, "The AP is failing to respond"), "Log: %s",
			 log);
}

static K_THREAD_STACK_DEFINE(cancel_race_stack, 1024);
static struct k_thread cancel_race_thread;
static K_SEM_DEFINE(cancel_race_sem, 0, 1);

static void cancel_race_entry(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	k_sem_take(&cancel_race_sem, K_FOREVER);
	activate_mkbp_with_events(BIT(EC_MKBP_EVENT_KEY_MATRIX));
}

static void wake_cancel_race_thread(const struct device *port,
				    struct gpio_callback *cb,
				    gpio_port_pins_t pins)
{
	const struct device *gpio_dev = DEVICE_DT_GET(
		DT_GPIO_CTLR(DT_NODELABEL(gpio_ap_ec_int_l), gpios));
	const int gpio_pin = DT_GPIO_PIN(DT_NODELABEL(gpio_ap_ec_int_l), gpios);

	ARG_UNUSED(port);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);

	/* De-assertion runs inside set_inactive_if_no_events() under lock. */
	if (gpio_emul_output_get(gpio_dev, gpio_pin) == 1) {
		interrupt_gpio_monitor_fake.custom_fake = NULL;
		k_sem_give(&cancel_race_sem);
	}
}

ZTEST(mkbp_event, test_get_next_event_cancel_race)
{
	const struct device *gpio_dev = DEVICE_DT_GET(
		DT_GPIO_CTLR(DT_NODELABEL(gpio_ap_ec_int_l), gpios));
	const int gpio_pin = DT_GPIO_PIN(DT_NODELABEL(gpio_ap_ec_int_l), gpios);
	struct ec_response_get_next_event expected_event = {
		.event_type = EC_MKBP_EVENT_KEY_MATRIX,
	};
	struct ec_response_get_next_event response;
	const int orig_prio = k_thread_priority_get(k_current_get());
	int join_rv;
	int count;
	int ret;

	ret = mkbp_fifo_add(expected_event.event_type,
			    (const uint8_t *)&expected_event.data.key_matrix);
	zassert_equal(EC_SUCCESS, ret, "Got %d when adding to FIFO", ret);
	activate_mkbp_with_events(BIT(expected_event.event_type));
	zassert_equal(1, interrupt_gpio_monitor_fake.call_count);

	/*
	 * Wake a higher-priority preemptible thread when the interrupt pin is
	 * de-asserted inside set_inactive_if_no_events(). It blocks on
	 * state.lock and runs activate_mkbp_with_events() as soon as
	 * set_inactive_if_no_events() unlocks state.lock.
	 */
	k_sem_reset(&cancel_race_sem);
	k_thread_create(&cancel_race_thread, cancel_race_stack,
			K_THREAD_STACK_SIZEOF(cancel_race_stack),
			cancel_race_entry, NULL, NULL, NULL, K_PRIO_PREEMPT(0),
			0, K_NO_WAIT);

	RESET_FAKE(interrupt_gpio_monitor);
	interrupt_gpio_monitor_fake.custom_fake = wake_cancel_race_thread;
	k_thread_priority_set(k_current_get(), K_PRIO_PREEMPT(2));
	ret = ec_cmd_get_next_event(NULL, &response);
	k_thread_priority_set(k_current_get(), orig_prio);
	interrupt_gpio_monitor_fake.custom_fake = NULL;

	join_rv = k_thread_join(&cancel_race_thread, K_SECONDS(1));
	if (join_rv != 0)
		k_thread_abort(&cancel_race_thread);
	zassert_ok(join_rv);

	zassert_equal(EC_RES_SUCCESS, ret, "Expected EC_RES_SUCCESS, got %d",
		      ret);
	zassert_equal(0, gpio_emul_output_get(gpio_dev, gpio_pin));
	/* 1 de-assertion when drained + 1 assertion from the racing event. */
	zassert_equal(2, interrupt_gpio_monitor_fake.call_count);

	/*
	 * The racing event was not read; its retry timer must stay armed and
	 * deliver all 3 attempts (1 de-assertion + 3 assertions = 4 total).
	 */
	k_sleep(K_SECONDS(5));
	count = interrupt_gpio_monitor_fake.call_count - 1;
	zassert_equal(3, count, "Expected 3 attempts for racing event, got %d",
		      count);
}

/* Set up a mock for mkbp_send_event(). This function is called by the MKBP
 * event sources to signal that a new event is available for servicing. Since we
 * are unit testing just event handling code, we do not want the various event
 * source tasks to raise unexpected events during testing and throw us off.
 * This mock will essentially cause mkbp_send_event() to become a no-op and
 * block the reset of the EC code from raising events and interfering. The test
 * code will bypass this by calling mkbp_event.c's internal
 * `activate_mkbp_with_events()` directly.
 */
FAKE_VALUE_FUNC(int, mkbp_send_event, uint8_t);

static void *setup(void)
{
	/* Add a callback to the EC->AP interrupt pin so we can log interrupt
	 * attempts with an FFF fake.
	 */

	const struct gpio_dt_spec *interrupt_pin =
		GPIO_DT_FROM_NODELABEL(gpio_ap_ec_int_l);

	fixture.callback_config = (struct gpio_callback){
		.pin_mask = BIT(interrupt_pin->pin),
		.handler = interrupt_gpio_monitor,
	};

	zassert_ok(gpio_add_callback(interrupt_pin->port,
				     &fixture.callback_config),
		   "Could not configure GPIO callback.");

	return &fixture;
}

static void teardown(void *data)
{
	/* Remove the GPIO callback on the interrupt pin */

	struct event_fixture *f = (struct event_fixture *)data;
	const struct gpio_dt_spec *interrupt_pin =
		GPIO_DT_FROM_NODELABEL(gpio_ap_ec_int_l);

	gpio_remove_callback(interrupt_pin->port, &f->callback_config);
}

static void reset_events(void *data)
{
	/*
	 * Bring the chipset back to S0 and clear any self-reported sleep state
	 * before clearing events and mocks, so resume hooks cannot leave side
	 * effects behind.
	 */
	test_set_chipset_to_power_level(POWER_S0);
#ifdef CONFIG_POWER_TRACK_HOST_SLEEP_STATE
	power_set_host_sleep_state(HOST_SLEEP_EVENT_DEFAULT_RESET);
#endif

	/* Clear any keyboard scan events (type EC_MKBP_EVENT_KEY_MATRIX) */
	mkbp_clear_fifo();

	/* Clear pending events */
#ifdef CONFIG_HOSTCMD_X86
	lpc_set_host_event_mask(LPC_HOST_EVENT_SCI, 0);
#endif
	host_clear_events(~0ULL);
	mkbp_event_clear_all();

	/* Mock reset */
	RESET_FAKE(interrupt_gpio_monitor);
	RESET_FAKE(mkbp_send_event);
	RESET_FAKE(test_unavailable_get_data);
	mkbp_send_event_fake.return_val = 1;
}

ZTEST_SUITE(mkbp_event, drivers_predicate_post_main, setup, reset_events,
	    reset_events, teardown);
