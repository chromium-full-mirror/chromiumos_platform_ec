/* Copyright 2024 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "mock_fingerprint_algorithm.h"

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/fff.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>
#include <zephyr/ztest_assert.h>

#include <cerrno>
#include <cstdint>
#include <drivers/fingerprint.h>
#include <drivers/fingerprint_sim.h>
#include <ec_commands.h>
#include <ec_tasks.h>
#include <fingerprint/fingerprint_alg.h>
#include <fpsensor/fpsensor_auth_commands.h>
#include <fpsensor/fpsensor_state.h>
#include <host_command.h>
#include <limits>

FAKE_VALUE_FUNC(int, mkbp_send_event, uint8_t);

#define fp_sim DEVICE_DT_GET(DT_CHOSEN(cros_fp_fingerprint_sensor))
#define IMAGE_SIZE                                                 \
	MAX_FROM_LIST(LISTIFY(NUM_IMAGE_CAPTURE_TYPES,             \
			      FINGERPRINT_SENSOR_FRAME_SIZE, (, ), \
			      DT_CHOSEN(cros_fp_fingerprint_sensor)))
static uint8_t image_buffer[IMAGE_SIZE];

static const size_t test_info_buffer_size =
	sizeof(struct ec_response_fp_info_v3) +
	sizeof(struct fp_image_frame_params_v2) * FP_MAX_CAPTURE_TYPES;
static uint8_t buffer[test_info_buffer_size];
static struct ec_response_fp_info_v3 *test_info_buffer =
	(struct ec_response_fp_info_v3 *)buffer;

static int enroll_percent;
static int enroll_step_return_val;
static int custom_enroll_step(const struct fingerprint_algorithm *const alg,
			      const uint8_t *const image, int *percent)
{
	zassert_mem_equal(image, image_buffer, IMAGE_SIZE);
	*percent = enroll_percent;

	return enroll_step_return_val;
}

static void trigger_enroll_step(int percent)
{
	struct fingerprint_sensor_state state;

	fingerprint_get_state(fp_sim, &state);
	state.finger_state = FINGERPRINT_FINGER_STATE_PRESENT;
	fingerprint_set_state(fp_sim, &state);

	memset(image_buffer, 1, IMAGE_SIZE);
	fingerprint_load_image(fp_sim, image_buffer, IMAGE_SIZE);

	enroll_percent = percent;
	mock_alg_enroll_step_fake.custom_fake = custom_enroll_step;

	fingerprint_run_callback(fp_sim);
	k_msleep(1);
}

ZTEST_USER(fpsensor_enroll, test_enroll_start_stop)
{
	struct ec_params_fp_mode params = {
		.mode = FP_MODE_ENROLL_SESSION | FP_MODE_ENROLL_IMAGE,
	};
	struct ec_response_fp_mode response;

	/* Start enroll session. */
	zassert_ok(ec_cmd_fp_mode(NULL, &params, &response));
	zassert_true(response.mode &
		     (FP_MODE_ENROLL_SESSION | FP_MODE_ENROLL_IMAGE));

	/* Give opportunity for fpsensor task to change mode. */
	k_msleep(1);

	/* Make sure the 'enroll_start' callback was called. */
	zassert_equal(mock_alg_enroll_start_fake.call_count, 1);

	/* Stop enroll session. */
	params.mode = 0;
	zassert_ok(ec_cmd_fp_mode(NULL, &params, &response));
	zassert_false(response.mode &
		      (FP_MODE_ENROLL_SESSION | FP_MODE_ENROLL_IMAGE));

	/* Give opportunity for fpsensor task to change mode. */
	k_msleep(1);

	/* Confirm that enroll session is not running. */
	params.mode = FP_MODE_DONT_CHANGE;
	zassert_ok(ec_cmd_fp_mode(NULL, &params, &response));
	zassert_false(response.mode & FP_MODE_ENROLL_SESSION);

	/* Make sure the 'enroll_finish' callback was called. */
	zassert_equal(mock_alg_enroll_finish_fake.call_count, 1);
}

ZTEST_USER(fpsensor_enroll, test_enroll_start_failure)
{
	struct ec_params_fp_mode params = {
		.mode = FP_MODE_ENROLL_SESSION | FP_MODE_ENROLL_IMAGE,
	};
	struct ec_response_fp_mode response;

	/* Return failure on attempt to start enroll session. */
	mock_alg_enroll_start_fake.return_val = -EINVAL;

	/* Try to start enroll session. */
	zassert_ok(ec_cmd_fp_mode(NULL, &params, &response));
	zassert_true(response.mode &
		     (FP_MODE_ENROLL_SESSION | FP_MODE_ENROLL_IMAGE));

	/* Give opportunity for fpsensor task to change mode. */
	k_msleep(1);

	/* Confirm that enroll session is not running. */
	params.mode = FP_MODE_DONT_CHANGE;
	zassert_ok(ec_cmd_fp_mode(NULL, &params, &response));
	zassert_false(response.mode & FP_MODE_ENROLL_SESSION);

	/* Make sure that 'enroll_finish' callback was NOT called. */
	zassert_equal(mock_alg_enroll_finish_fake.call_count, 0);
	/* A failed start doesn't leave the enrollment open. */
	zassert_false(fp_task_session_busy());
}

ZTEST_USER(fpsensor_enroll, test_enroll_configure_detect)
{
	struct ec_params_fp_mode params = {
		.mode = FP_MODE_ENROLL_SESSION | FP_MODE_ENROLL_IMAGE,
	};
	struct ec_response_fp_mode response;
	struct fingerprint_sensor_state state;

	/* Start enroll session. */
	zassert_ok(ec_cmd_fp_mode(NULL, &params, &response));
	zassert_true(response.mode &
		     (FP_MODE_ENROLL_SESSION | FP_MODE_ENROLL_IMAGE));

	/* Give opportunity for fpsensor task to change mode. */
	k_msleep(1);

	/* Confirm that detect mode was enabled. */
	fingerprint_get_state(fp_sim, &state);
	zassert_true(state.detect_mode);

	/* Stop enroll session. */
	params.mode = 0;
	zassert_ok(ec_cmd_fp_mode(NULL, &params, &response));
	zassert_false(response.mode &
		      (FP_MODE_ENROLL_SESSION | FP_MODE_ENROLL_IMAGE));

	/* Give opportunity for fpsensor task to change mode. */
	k_msleep(1);

	/* Confirm that detect mode was disabled. */
	fingerprint_get_state(fp_sim, &state);
	zassert_false(state.detect_mode);

	/* Confirm that the enrollment session was properly torn down. */
	zassert_equal(
		mock_alg_enroll_finish_fake.call_count, 1,
		"Algorithm finish should be called when explicitly closing the session");
}

ZTEST_USER(fpsensor_enroll, test_enroll_step)
{
	struct ec_params_fp_mode params = {
		.mode = FP_MODE_ENROLL_SESSION | FP_MODE_ENROLL_IMAGE,
	};
	struct ec_response_fp_mode response;
	struct fingerprint_sensor_state state;
	uint32_t fp_events;

	/* Switch mode to enroll. */
	zassert_ok(ec_cmd_fp_mode(NULL, &params, &response));
	zassert_true(response.mode &
		     (FP_MODE_ENROLL_SESSION | FP_MODE_ENROLL_IMAGE));

	/* Give opportunity for fpsensor task to change mode. */
	k_msleep(1);

	/* Put finger on the sensor. */
	fingerprint_get_state(fp_sim, &state);
	state.finger_state = FINGERPRINT_FINGER_STATE_PRESENT;
	fingerprint_set_state(fp_sim, &state);

	/* Prepare image. */
	memset(image_buffer, 1, IMAGE_SIZE);

	/* Load image to simulator. */
	fingerprint_load_image(fp_sim, image_buffer, IMAGE_SIZE);

	/*
	 * Use custom enroll step function to confirm that provided image is
	 * correct and return enroll progress to fpsensor task.
	 */
	enroll_percent = 33;
	mock_alg_enroll_step_fake.custom_fake = custom_enroll_step;

	/* Ping fpsensor task. */
	fingerprint_run_callback(fp_sim);

	/* Give opportunity for fpsensor task process event. */
	k_msleep(1);

	/* Confirm MKBP events were sent twice. */
	zassert_equal(mkbp_send_event_fake.call_count, 2);
	zassert_equal(mkbp_send_event_fake.arg0_history[0],
		      EC_MKBP_EVENT_FINGERPRINT);
	zassert_equal(mkbp_send_event_fake.arg0_history[1],
		      EC_MKBP_EVENT_FINGERPRINT);

	/*
	 * Confirm that:
	 * - MKBP events are FINGER_DOWN and FP_ENROLL
	 * - No errors
	 * - Reported enroll progress is correct
	 */
	fp_get_next_event((uint8_t *)&fp_events);
	zassert_equal(fp_events, EC_MKBP_FP_FINGER_DOWN);

	fp_get_next_event((uint8_t *)&fp_events);
	zassert_false(fp_events & EC_MKBP_FP_FINGER_DOWN);
	zassert_true(fp_events & EC_MKBP_FP_ENROLL);
	zassert_equal(EC_MKBP_FP_ERRCODE(fp_events), 0);
	zassert_equal(EC_MKBP_FP_ENROLL_PROGRESS(fp_events), enroll_percent);

	/*
	 * Confirm that a normal mid-enrollment step does not finish the
	 * session.
	 */
	zassert_equal(
		mock_alg_enroll_finish_fake.call_count, 0,
		"Algorithm finish should not be called during an active enrollment step");
}

ZTEST_USER(fpsensor_enroll, test_enroll_step_failure)
{
	struct ec_params_fp_mode params = {
		.mode = FP_MODE_ENROLL_SESSION | FP_MODE_ENROLL_IMAGE,
	};
	struct ec_response_fp_mode response;
	struct fingerprint_sensor_state state;
	uint32_t fp_events;

	/* Switch mode to enroll. */
	zassert_ok(ec_cmd_fp_mode(NULL, &params, &response));
	zassert_true(response.mode &
		     (FP_MODE_ENROLL_SESSION | FP_MODE_ENROLL_IMAGE));

	/* Give opportunity for fpsensor task to change mode. */
	k_msleep(1);

	/* Put finger on the sensor. */
	fingerprint_get_state(fp_sim, &state);
	state.finger_state = FINGERPRINT_FINGER_STATE_PRESENT;
	fingerprint_set_state(fp_sim, &state);

	/* Return critical error from enroll_step. */
	mock_alg_enroll_step_fake.return_val = -EINVAL;

	/* Ping fpsensor task. */
	fingerprint_run_callback(fp_sim);

	/* Give opportunity for fpsensor task process event. */
	k_msleep(1);

	/* Confirm MKBP events were sent twice. */
	zassert_equal(mkbp_send_event_fake.call_count, 2);
	zassert_equal(mkbp_send_event_fake.arg0_history[0],
		      EC_MKBP_EVENT_FINGERPRINT);
	zassert_equal(mkbp_send_event_fake.arg0_history[1],
		      EC_MKBP_EVENT_FINGERPRINT);

	/*
	 * Confirm that:
	 * - MKBP events are FINGER_DOWN and FP_ENROLL
	 * - Internal error is reported
	 * - No progress is reported
	 */
	fp_get_next_event((uint8_t *)&fp_events);
	zassert_equal(fp_events, EC_MKBP_FP_FINGER_DOWN);

	fp_get_next_event((uint8_t *)&fp_events);
	zassert_false(fp_events & EC_MKBP_FP_FINGER_DOWN);
	zassert_true(fp_events & EC_MKBP_FP_ENROLL);
	zassert_equal(EC_MKBP_FP_ERRCODE(fp_events),
		      EC_MKBP_FP_ERR_ENROLL_INTERNAL);
	zassert_equal(EC_MKBP_FP_ENROLL_PROGRESS(fp_events), 0);

	/* Confirm that enroll session is still running. */
	params.mode = FP_MODE_DONT_CHANGE;
	zassert_ok(ec_cmd_fp_mode(NULL, &params, &response));
	zassert_true(response.mode & FP_MODE_ENROLL_SESSION);

	/*
	 * Confirm that the underlying enrollment session wasn't prematurely
	 * finished.
	 */
	zassert_equal(
		mock_alg_enroll_finish_fake.call_count, 0,
		"Algorithm finish should not be called on transient step failure");
}

ZTEST_USER(fpsensor_enroll, test_enroll_step_low_quality_warning)
{
	struct ec_params_fp_mode params = {
		.mode = FP_MODE_ENROLL_SESSION | FP_MODE_ENROLL_IMAGE,
	};
	struct ec_response_fp_mode response;
	struct fingerprint_sensor_state state;
	uint32_t fp_events;

	/* Switch mode to enroll. */
	zassert_ok(ec_cmd_fp_mode(NULL, &params, &response));
	zassert_true(response.mode &
		     (FP_MODE_ENROLL_SESSION | FP_MODE_ENROLL_IMAGE));

	/* Give opportunity for fpsensor task to change mode. */
	k_msleep(1);

	/* Put finger on the sensor. */
	fingerprint_get_state(fp_sim, &state);
	state.finger_state = FINGERPRINT_FINGER_STATE_PRESENT;
	fingerprint_set_state(fp_sim, &state);

	/* Prepare image. */
	memset(image_buffer, 1, IMAGE_SIZE);

	/* Load image to simulator. */
	fingerprint_load_image(fp_sim, image_buffer, IMAGE_SIZE);

	/*
	 * Use custom enroll step function to warn about low quality of the
	 * image and provide enroll progress to fpsensor task.
	 */
	enroll_percent = 33;
	enroll_step_return_val = FP_ENROLLMENT_RESULT_LOW_QUALITY;
	mock_alg_enroll_step_fake.custom_fake = custom_enroll_step;

	/* Ping fpsensor task. */
	fingerprint_run_callback(fp_sim);

	/* Give opportunity for fpsensor task process event. */
	k_msleep(1);

	/* Confirm MKBP events were sent twice. */
	zassert_equal(mkbp_send_event_fake.call_count, 2);
	zassert_equal(mkbp_send_event_fake.arg0_history[0],
		      EC_MKBP_EVENT_FINGERPRINT);
	zassert_equal(mkbp_send_event_fake.arg0_history[1],
		      EC_MKBP_EVENT_FINGERPRINT);

	/*
	 * Confirm that:
	 * - MKBP events are FINGER_DOWN and FP_ENROLL
	 * - Low Quality warning is reported
	 * - Correct progress is reported
	 */
	fp_get_next_event((uint8_t *)&fp_events);
	zassert_equal(fp_events, EC_MKBP_FP_FINGER_DOWN);

	fp_get_next_event((uint8_t *)&fp_events);
	zassert_false(fp_events & EC_MKBP_FP_FINGER_DOWN);
	zassert_true(fp_events & EC_MKBP_FP_ENROLL);
	zassert_equal(EC_MKBP_FP_ERRCODE(fp_events),
		      EC_MKBP_FP_ERR_ENROLL_LOW_QUALITY);
	zassert_equal(EC_MKBP_FP_ENROLL_PROGRESS(fp_events), enroll_percent);

	/* Confirm that enroll session is still running. */
	params.mode = FP_MODE_DONT_CHANGE;
	zassert_ok(ec_cmd_fp_mode(NULL, &params, &response));
	zassert_true(response.mode & FP_MODE_ENROLL_SESSION);

	/*
	 * Confirm that a low quality warning does not prematurely finish the
	 * session.
	 */
	zassert_equal(
		mock_alg_enroll_finish_fake.call_count, 0,
		"Algorithm finish should not be called on a transient quality warning");
}

ZTEST_USER(fpsensor_enroll, test_enroll_step_finish_failed)
{
	struct ec_params_fp_mode params = {
		.mode = FP_MODE_ENROLL_SESSION | FP_MODE_ENROLL_IMAGE,
	};
	struct ec_response_fp_mode response;
	struct fingerprint_sensor_state state;
	uint32_t fp_events;

	/* Switch mode to enroll. */
	zassert_ok(ec_cmd_fp_mode(NULL, &params, &response));
	zassert_true(response.mode &
		     (FP_MODE_ENROLL_SESSION | FP_MODE_ENROLL_IMAGE));

	/* Give opportunity for fpsensor task to change mode. */
	k_msleep(1);

	/* Put finger on the sensor. */
	fingerprint_get_state(fp_sim, &state);
	state.finger_state = FINGERPRINT_FINGER_STATE_PRESENT;
	fingerprint_set_state(fp_sim, &state);

	/* Prepare image. */
	memset(image_buffer, 1, IMAGE_SIZE);

	/* Load image to simulator. */
	fingerprint_load_image(fp_sim, image_buffer, IMAGE_SIZE);

	/*
	 * Use custom enroll step function to confirm that provided image is
	 * correct and return enroll progress to fpsensor task.
	 */
	enroll_percent = 100;
	mock_alg_enroll_step_fake.custom_fake = custom_enroll_step;

	/* Return error on call to enroll_finish. */
	mock_alg_enroll_finish_fake.return_val = -EINVAL;

	/* Ping fpsensor task. */
	fingerprint_run_callback(fp_sim);

	/* Give opportunity for fpsensor task process event. */
	k_msleep(1);

	/* Confirm MKBP events were sent twice. */
	zassert_equal(mkbp_send_event_fake.call_count, 2);
	zassert_equal(mkbp_send_event_fake.arg0_history[0],
		      EC_MKBP_EVENT_FINGERPRINT);
	zassert_equal(mkbp_send_event_fake.arg0_history[1],
		      EC_MKBP_EVENT_FINGERPRINT);

	/*
	 * Confirm that:
	 * - MKBP events are FINGER_DOWN and FP_ENROLL
	 * - Internal error was returned
	 * - Reported enroll progress is correct
	 */
	fp_get_next_event((uint8_t *)&fp_events);
	zassert_equal(fp_events, EC_MKBP_FP_FINGER_DOWN);

	fp_get_next_event((uint8_t *)&fp_events);
	zassert_false(fp_events & EC_MKBP_FP_FINGER_DOWN);
	zassert_true(fp_events & EC_MKBP_FP_ENROLL);
	zassert_equal(EC_MKBP_FP_ERRCODE(fp_events),
		      EC_MKBP_FP_ERR_ENROLL_INTERNAL);
	zassert_equal(EC_MKBP_FP_ENROLL_PROGRESS(fp_events), enroll_percent);

	/* Confirm that enroll session is not running. */
	params.mode = FP_MODE_DONT_CHANGE;
	zassert_ok(ec_cmd_fp_mode(NULL, &params, &response));
	zassert_false(response.mode & FP_MODE_ENROLL_SESSION);

	/*
	 * Confirm that 'enroll_finish' was called after the conversion failure.
	 */
	zassert_equal(
		mock_alg_enroll_finish_fake.call_count, 1,
		"Algorithm finish should be called to close out the session");
}

ZTEST_USER(fpsensor_enroll, test_enroll_step_finish_success)
{
	struct ec_params_fp_mode params = {
		.mode = FP_MODE_ENROLL_SESSION | FP_MODE_ENROLL_IMAGE,
	};
	struct ec_response_fp_mode response;
	struct fingerprint_sensor_state state;
	uint32_t fp_events;

	/* Switch mode to enroll. */
	zassert_ok(ec_cmd_fp_mode(NULL, &params, &response));
	zassert_true(response.mode &
		     (FP_MODE_ENROLL_SESSION | FP_MODE_ENROLL_IMAGE));

	/* Give opportunity for fpsensor task to change mode. */
	k_msleep(1);

	/* Put finger on the sensor. */
	fingerprint_get_state(fp_sim, &state);
	state.finger_state = FINGERPRINT_FINGER_STATE_PRESENT;
	fingerprint_set_state(fp_sim, &state);

	/* Prepare image. */
	memset(image_buffer, 1, IMAGE_SIZE);

	/* Load image to simulator. */
	fingerprint_load_image(fp_sim, image_buffer, IMAGE_SIZE);

	/*
	 * Use custom enroll step function to confirm that provided image is
	 * correct and return enroll progress to fpsensor task.
	 */
	enroll_percent = 100;
	mock_alg_enroll_step_fake.custom_fake = custom_enroll_step;

	/* Ping fpsensor task. */
	fingerprint_run_callback(fp_sim);

	/* Give opportunity for fpsensor task process event. */
	k_msleep(1);

	/* Confirm that 'enroll_finish' was called. */
	zassert_equal(mock_alg_enroll_finish_fake.call_count, 1);

	/* Confirm MKBP events were sent twice. */
	zassert_equal(mkbp_send_event_fake.call_count, 2);
	zassert_equal(mkbp_send_event_fake.arg0_history[0],
		      EC_MKBP_EVENT_FINGERPRINT);
	zassert_equal(mkbp_send_event_fake.arg0_history[1],
		      EC_MKBP_EVENT_FINGERPRINT);

	/*
	 * Confirm that:
	 * - MKBP event is FP_ENROLL
	 * - No errors
	 * - Reported enroll progress is correct
	 */
	fp_get_next_event((uint8_t *)&fp_events);
	zassert_equal(fp_events, EC_MKBP_FP_FINGER_DOWN);

	fp_get_next_event((uint8_t *)&fp_events);
	zassert_false(fp_events & EC_MKBP_FP_FINGER_DOWN);
	zassert_true(fp_events & EC_MKBP_FP_ENROLL);
	zassert_equal(EC_MKBP_FP_ERRCODE(fp_events), 0);
	zassert_equal(EC_MKBP_FP_ENROLL_PROGRESS(fp_events), enroll_percent);

	/* Confirm that enroll session is not running. */
	params.mode = FP_MODE_DONT_CHANGE;
	zassert_ok(ec_cmd_fp_mode(NULL, &params, &response));
	zassert_false(response.mode & FP_MODE_ENROLL_SESSION);

	/* Confirm that there is 1 valid template. */
	zassert_ok(ec_cmd_fp_info_v3(NULL, test_info_buffer,
				     test_info_buffer_size));
	zassert_equal(test_info_buffer->template_info.template_valid, 1);
	/* Don't forget that template_dirty is a bitmask. */
	zassert_equal(test_info_buffer->template_info.template_dirty, 0x1);
	/* A completed enrollment is closed. */
	zassert_false(fp_task_session_busy());
}

ZTEST_USER(fpsensor_enroll, test_enroll_max_capacity_reached)
{
	struct ec_params_fp_mode params = {
		.mode = FP_MODE_ENROLL_SESSION | FP_MODE_ENROLL_IMAGE,
	};
	struct ec_response_fp_mode response;
	struct fingerprint_sensor_state state;
	uint32_t fp_events;

	/* Successfully start an enrollment session. */
	zassert_ok(ec_cmd_fp_mode(NULL, &params, &response));
	zassert_true(response.mode &
		     (FP_MODE_ENROLL_SESSION | FP_MODE_ENROLL_IMAGE));

	/* Give opportunity for fpsensor task to change mode. */
	k_msleep(1);

	/* Artificially simulate reaching full capacity mid-session. */
	global_context.templ_valid = FP_MAX_FINGER_COUNT;

	/* Put finger on the sensor. */
	fingerprint_get_state(fp_sim, &state);
	state.finger_state = FINGERPRINT_FINGER_STATE_PRESENT;
	fingerprint_set_state(fp_sim, &state);

	/* Prepare image. */
	memset(image_buffer, 1, IMAGE_SIZE);
	fingerprint_load_image(fp_sim, image_buffer, IMAGE_SIZE);

	/* Ping fpsensor task. */
	fingerprint_run_callback(fp_sim);
	k_msleep(1);

	/* Confirm MKBP events were sent twice. */
	zassert_equal(mkbp_send_event_fake.call_count, 2);
	zassert_equal(mkbp_send_event_fake.arg0_history[0],
		      EC_MKBP_EVENT_FINGERPRINT);
	zassert_equal(mkbp_send_event_fake.arg0_history[1],
		      EC_MKBP_EVENT_FINGERPRINT);

	/*
	 * Confirm that:
	 * - MKBP events are FINGER_DOWN and FP_ENROLL
	 * - Internal error was returned
	 */
	fp_get_next_event((uint8_t *)&fp_events);
	zassert_equal(fp_events, EC_MKBP_FP_FINGER_DOWN);

	fp_get_next_event((uint8_t *)&fp_events);
	zassert_false(fp_events & EC_MKBP_FP_FINGER_DOWN);
	zassert_true(fp_events & EC_MKBP_FP_ENROLL);
	zassert_equal(EC_MKBP_FP_ERRCODE(fp_events),
		      EC_MKBP_FP_ERR_ENROLL_INTERNAL);

	/*
	 * Confirm that the enrollment session was automatically torn down and
	 * the algorithm's state is properly cleaned up.
	 */
	params.mode = FP_MODE_DONT_CHANGE;
	zassert_ok(ec_cmd_fp_mode(NULL, &params, &response));
	zassert_false(response.mode & FP_MODE_ENROLL_SESSION,
		      "Enrollment session should have been deactivated");
	zassert_equal(mock_alg_enroll_finish_fake.call_count, 1,
		      "Algorithm enrollment state should be aborted");
	zassert_false(fp_task_session_busy());
}

ZTEST_USER(fpsensor_enroll, test_enroll_positive_match_secret_classic_flow)
{
	struct ec_params_fp_mode params = {
		.mode = FP_MODE_ENROLL_SESSION | FP_MODE_ENROLL_IMAGE,
	};
	struct ec_response_fp_mode response;

	/* Ensure fingerprint auth flow is NOT enabled. */
	zassert_false(fingerprint_auth_enabled());

	/* Start enrollment session. */
	zassert_ok(ec_cmd_fp_mode(NULL, &params, &response));
	k_msleep(1);

	/* Simulate finger present and completion. */
	trigger_enroll_step(100);

	/*
	 * In classic flow, post-enrollment positive match secret should be
	 * enabled/armed.
	 */
	zassert_true(global_context.positive_match_secret_state.readable);
	zassert_equal(
		global_context.positive_match_secret_state.template_matched, 0);
	zassert_equal(global_context.templ_valid, 1);
}

ZTEST_USER(fpsensor_enroll, test_enroll_positive_match_secret_auth_flow)
{
	struct ec_params_fp_mode params = {
		.mode = FP_MODE_ENROLL_SESSION | FP_MODE_ENROLL_IMAGE,
	};
	struct ec_response_fp_mode response;

	/*
	 * Start enrollment session prior to enabling auth mode session state to
	 * bypass authenticate_fp_mode() MAC verification (since this test suite
	 * does not mock validate_request()).
	 */
	zassert_ok(ec_cmd_fp_mode(NULL, &params, &response));
	k_msleep(1);

	/* Enable fingerprint auth flow session flag mid-session. */
	global_context.fp_encryption_status |=
		FP_CONTEXT_STATUS_SESSION_ESTABLISHED;
	zassert_true(fingerprint_auth_enabled());

	/* Simulate finger present and completion. */
	trigger_enroll_step(100);

	/*
	 * In Fingerprint Auth flow, positive match secret should NOT be armed
	 * for classic host readback.
	 */
	zassert_false(global_context.positive_match_secret_state.readable);
	zassert_equal(
		global_context.positive_match_secret_state.template_matched,
		FP_NO_SUCH_TEMPLATE);
	zassert_equal(global_context.templ_valid, 0);
}

namespace
{

/* How long to wait for fp_task to open or close an enrollment. */
constexpr uint32_t kEnrollmentStateTimeoutUs = 100 * USEC_PER_MSEC;

/* -1 isn't a valid EC status, so a fake that never ran can't pass. */
struct PreemptedResult {
	int cancel = -1;
	uint32_t mode_after_cancel = std::numeric_limits<uint32_t>::max();
	int establish_session = -1;
};
PreemptedResult preempted_result;

/*
 * Sends the host commands that can preempt fp_task: cancel with FP_MODE(0),
 * then try to establish a session.
 */
void cancel_and_establish_session()
{
	ec_params_fp_mode cancel_params = { .mode = 0 };
	ec_response_fp_mode response = {
		.mode = std::numeric_limits<uint32_t>::max(),
	};
	ec_params_fp_establish_session session_params{};

	preempted_result.cancel =
		ec_cmd_fp_mode(nullptr, &cancel_params, &response);
	preempted_result.mode_after_cancel = response.mode;
	preempted_result.establish_session =
		ec_cmd_fp_establish_session(nullptr, &session_params);
}

/* Enroll start hook: runs on fp_task while it opens an enrollment. */
int cancel_and_establish_session_on_start(const fingerprint_algorithm *)
{
	cancel_and_establish_session();
	return 0;
}

/* Enroll finish hook: requests a session while fp_task closes it. */
int establish_session_on_finish(const fingerprint_algorithm *, void *)
{
	ec_params_fp_establish_session session_params{};

	preempted_result.establish_session =
		ec_cmd_fp_establish_session(nullptr, &session_params);
	return 0;
}

/*
 * Once nothing refuses the session, it resets the context and fails
 * authenticating the zero-initialized enc_tpm_seed/tag in session_params.
 */
void assert_session_no_longer_refused()
{
	ec_params_fp_establish_session session_params{};

	zassert_equal(ec_cmd_fp_establish_session(nullptr, &session_params),
		      EC_RES_ERROR);
	zassert_false(fp_tpm_seed_is_set());
}

/*
 * The session requested while fp_task was busy was refused without changing
 * any state, and is accepted once fp_task is done.
 */
void assert_preempted_session_refused()
{
	zassert_equal(preempted_result.establish_session, EC_RES_BUSY);
	zassert_true(fp_tpm_seed_is_set());
	assert_session_no_longer_refused();
}

/*
 * Same, for a session requested right after cancelling with FP_MODE(0), which
 * clears the mode at once.
 */
void assert_cancelled_and_session_refused()
{
	zassert_equal(preempted_result.cancel, EC_RES_SUCCESS);
	zassert_equal(preempted_result.mode_after_cancel, 0u);
	assert_preempted_session_refused();
}

} // namespace

ZTEST_USER(fpsensor_enroll, test_establish_session_busy_while_enrollment_opens)
{
	ec_params_fp_mode params = {
		.mode = FP_MODE_ENROLL_SESSION | FP_MODE_ENROLL_IMAGE,
	};
	ec_response_fp_mode response{};

	preempted_result = {};
	global_context.fp_encryption_status |= FP_CONTEXT_SESSION_NONCE_SET |
					       FP_ENC_STATUS_SEED_SET;
	mock_alg_enroll_start_fake.custom_fake =
		cancel_and_establish_session_on_start;

	zassert_ok(ec_cmd_fp_mode(nullptr, &params, &response));
	zassert_true(WAIT_FOR(mock_alg_enroll_finish_fake.call_count == 1 &&
				      !fp_task_session_busy(),
			      kEnrollmentStateTimeoutUs, k_msleep(1)));

	zassert_equal(mock_alg_enroll_start_fake.call_count, 1);
	/*
	 * The mode was cleared and the enrollment isn't open yet, so only
	 * fp_task handling the mode change can refuse the session. fp_task
	 * then handled the cancel and closed the enrollment.
	 */
	assert_cancelled_and_session_refused();
}

ZTEST_USER(fpsensor_enroll, test_establish_session_busy_while_enrollment_closes)
{
	ec_params_fp_mode params = {
		.mode = FP_MODE_ENROLL_SESSION | FP_MODE_ENROLL_IMAGE,
	};
	ec_response_fp_mode response{};

	zassert_ok(ec_cmd_fp_mode(nullptr, &params, &response));
	zassert_true(WAIT_FOR(mock_alg_enroll_start_fake.call_count == 1,
			      kEnrollmentStateTimeoutUs, k_msleep(1)));

	preempted_result = {};
	global_context.fp_encryption_status |= FP_CONTEXT_SESSION_NONCE_SET |
					       FP_ENC_STATUS_SEED_SET;
	mock_alg_enroll_finish_fake.custom_fake = establish_session_on_finish;

	/* Cancel it; fp_task closes it with fp_enrollment_finish(). */
	params.mode = 0;
	zassert_ok(ec_cmd_fp_mode(nullptr, &params, &response));
	zassert_true(WAIT_FOR(!fp_task_session_busy(),
			      kEnrollmentStateTimeoutUs, k_msleep(1)));

	zassert_equal(mock_alg_enroll_finish_fake.call_count, 1);
	/* The session is refused until the enrollment is closed. */
	assert_preempted_session_refused();
}

/*
 * A session can't be established while fp_task captures an image, so a frame
 * captured for the previous session can't be processed in the new one.
 */
ZTEST_USER(fpsensor_enroll, test_establish_session_busy_during_capture)
{
	ec_params_fp_mode params = {
		.mode = FP_MODE_CAPTURE |
			(FP_CAPTURE_SIMPLE_IMAGE << FP_MODE_CAPTURE_TYPE_SHIFT),
	};
	ec_response_fp_mode response{};
	fingerprint_sensor_state state{};

	zassert_ok(ec_cmd_fp_mode(nullptr, &params, &response));
	k_msleep(1);

	preempted_result = {};
	global_context.fp_encryption_status |= FP_CONTEXT_SESSION_NONCE_SET |
					       FP_ENC_STATUS_SEED_SET;

	/* Put a finger on the sensor and preempt fp_task while it captures. */
	fingerprint_get_state(fp_sim, &state);
	state.finger_state = FINGERPRINT_FINGER_STATE_PRESENT;
	state.acquire_image_hook = cancel_and_establish_session;
	fingerprint_set_state(fp_sim, &state);
	fingerprint_run_callback(fp_sim);
	zassert_true(WAIT_FOR(preempted_result.establish_session != -1 &&
				      !fp_task_session_busy(),
			      kEnrollmentStateTimeoutUs, k_msleep(1)));

	assert_cancelled_and_session_refused();
}

/*
 * Captures that don't need a finger are handled while fp_task processes the
 * mode change, then fp_task goes back to waiting for an event without running
 * the rest of the loop, so this also checks that it is no longer busy then.
 */
ZTEST_USER(fpsensor_enroll,
	   test_establish_session_busy_during_no_finger_capture)
{
	ec_params_fp_mode params = {
		.mode = FP_MODE_CAPTURE |
			(FP_CAPTURE_PATTERN0 << FP_MODE_CAPTURE_TYPE_SHIFT),
	};
	ec_response_fp_mode response{};
	fingerprint_sensor_state state{};

	preempted_result = {};
	global_context.fp_encryption_status |= FP_CONTEXT_SESSION_NONCE_SET |
					       FP_ENC_STATUS_SEED_SET;

	fingerprint_get_state(fp_sim, &state);
	state.acquire_image_hook = cancel_and_establish_session;
	fingerprint_set_state(fp_sim, &state);

	zassert_ok(ec_cmd_fp_mode(nullptr, &params, &response));
	zassert_true(WAIT_FOR(preempted_result.establish_session != -1 &&
				      !fp_task_session_busy(),
			      kEnrollmentStateTimeoutUs, k_msleep(1)));

	assert_cancelled_and_session_refused();
}

namespace
{

void start_enroll_session()
{
	constexpr uint32_t kEnrollModeMask = FP_MODE_ENROLL_SESSION |
					     FP_MODE_ENROLL_IMAGE;
	const ec_params_fp_mode params = {
		.mode = kEnrollModeMask,
	};
	ec_response_fp_mode response{};

	zassert_ok(ec_cmd_fp_mode(nullptr, &params, &response));
	zassert_equal(response.mode, kEnrollModeMask);

	/* Give opportunity for fpsensor task to change mode. */
	k_msleep(1);
}

void assert_enroll_mkbp_event(uint32_t expected_err, uint32_t expected_progress)
{
	uint32_t fp_events = 0;

	fp_get_next_event(reinterpret_cast<uint8_t *>(&fp_events));
	zassert_equal(fp_events, EC_MKBP_FP_FINGER_DOWN);

	fp_get_next_event(reinterpret_cast<uint8_t *>(&fp_events));
	const uint32_t expected_events =
		EC_MKBP_FP_ENROLL | expected_err |
		(expected_progress << EC_MKBP_FP_ENROLL_PROGRESS_OFFSET);
	zassert_equal(fp_events, expected_events);
}

void assert_fp_mode(uint32_t expected_mode)
{
	const ec_params_fp_mode params = {
		.mode = FP_MODE_DONT_CHANGE,
	};
	ec_response_fp_mode response{};

	zassert_ok(ec_cmd_fp_mode(nullptr, &params, &response));
	zassert_equal(response.mode, expected_mode);
}

} // namespace

ZTEST_USER(fpsensor_enroll,
	   test_enroll_step_incomplete_does_not_mark_templ_dirty)
{
	static_assert(FP_MAX_FINGER_COUNT >= 2);
	global_context.templ_valid = 1;
	global_context.templ_dirty = BIT(0);

	start_enroll_session();
	trigger_enroll_step(99);

	assert_enroll_mkbp_event(EC_MKBP_FP_ERR_ENROLL_OK, 99);
	assert_fp_mode(FP_MODE_ENROLL_SESSION);
	zassert_equal(mock_alg_enroll_finish_fake.call_count, 0);

	zassert_ok(ec_cmd_fp_info_v3(nullptr, test_info_buffer,
				     test_info_buffer_size));
	zassert_equal(test_info_buffer->template_info.template_valid, 1);
	zassert_equal(test_info_buffer->template_info.template_dirty, BIT(0));
}

ZTEST_USER(fpsensor_enroll,
	   test_enroll_finish_failure_does_not_mark_templ_dirty)
{
	static_assert(FP_MAX_FINGER_COUNT >= 2);
	global_context.templ_valid = 1;
	global_context.templ_dirty = BIT(0);

	start_enroll_session();
	mock_alg_enroll_finish_fake.return_val = -EINVAL;
	trigger_enroll_step(100);

	assert_enroll_mkbp_event(EC_MKBP_FP_ERR_ENROLL_INTERNAL, 100);
	assert_fp_mode(0);
	zassert_equal(mock_alg_enroll_finish_fake.call_count, 1);

	zassert_ok(ec_cmd_fp_info_v3(nullptr, test_info_buffer,
				     test_info_buffer_size));
	zassert_equal(test_info_buffer->template_info.template_valid, 1);
	zassert_equal(test_info_buffer->template_info.template_dirty, BIT(0));
}

ZTEST_USER(fpsensor_enroll, test_enroll_finish_success_marks_nonzero_slot_dirty)
{
	static_assert(FP_MAX_FINGER_COUNT >= 2);
	global_context.templ_valid = 1;
	global_context.templ_dirty = BIT(0);

	start_enroll_session();
	trigger_enroll_step(100);

	assert_enroll_mkbp_event(EC_MKBP_FP_ERR_ENROLL_OK, 100);
	assert_fp_mode(0);
	zassert_equal(mock_alg_enroll_finish_fake.call_count, 1);
	zassert_equal(global_context.template_newly_enrolled, 1);

	zassert_ok(ec_cmd_fp_info_v3(nullptr, test_info_buffer,
				     test_info_buffer_size));
	zassert_equal(test_info_buffer->template_info.template_valid, 2);
	zassert_equal(test_info_buffer->template_info.template_dirty,
		      BIT(0) | BIT(1));
}

static void *fpsensor_setup(void)
{
	/* Start shimmed tasks. */
	start_ec_tasks();
	k_msleep(100);

	return NULL;
}

static void fpsensor_before(void *f)
{
	struct fingerprint_sensor_state state = {
		.bad_pixels = 0,
		.maintenance_ran = false,
		.detect_mode = false,
		.low_power_mode = false,
		.finger_state = FINGERPRINT_FINGER_STATE_NONE,
		.init_result = 0,
		.deinit_result = 0,
		.config_result = 0,
		.get_info_result = 0,
		.acquire_image_result = FINGERPRINT_SENSOR_SCAN_GOOD,
		.last_acquire_image_mode = -1,
	};
	struct ec_params_fp_mode params = {
		.mode = 0,
	};
	struct ec_response_fp_mode response;

	/* Reset global context to a clean state. */
	fp_reset_and_clear_context();
	global_context.fp_encryption_status = 0;

	zassert_ok(ec_cmd_fp_mode(NULL, &params, &response));
	zassert_equal(response.mode, 0);

	/* Give opportunity for fpsensor task to change mode. */
	k_msleep(1);

	enroll_percent = 0;
	enroll_step_return_val = 0;

	fingerprint_set_state(fp_sim, &state);
	RESET_FAKE(mkbp_send_event);

	RESET_FAKE(mock_alg_init);
	RESET_FAKE(mock_alg_exit);
	RESET_FAKE(mock_alg_enroll_start);
	RESET_FAKE(mock_alg_enroll_step);
	RESET_FAKE(mock_alg_enroll_finish);
	RESET_FAKE(mock_alg_match);

	/* Clear MKBP events from previous tests. */
	fp_clear_events();
}

static void fpsensor_after(void *)
{
	fingerprint_sensor_state state{};

	/*
	 * fpsensor_before() sends FP_MODE(0) before resetting the fakes, so a
	 * failed test must not leave a hook that sends host commands.
	 */
	mock_alg_enroll_start_fake.custom_fake = nullptr;
	mock_alg_enroll_finish_fake.custom_fake = nullptr;
	fingerprint_get_state(fp_sim, &state);
	state.acquire_image_hook = nullptr;
	fingerprint_set_state(fp_sim, &state);
}

ZTEST_SUITE(fpsensor_enroll, nullptr, fpsensor_setup, fpsensor_before,
	    fpsensor_after, nullptr);
