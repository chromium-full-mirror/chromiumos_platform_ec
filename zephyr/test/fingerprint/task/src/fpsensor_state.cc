/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "mock_fingerprint_algorithm.h"

#include <zephyr/fff.h>
#include <zephyr/ztest.h>
#include <zephyr/ztest_assert.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <ec_commands.h>
#include <fpsensor/fpsensor_state.h>
#include <host_command.h>
#include <optional>
#include <span>

/* Define the missing FFF mocks for the linker */
FAKE_VALUE_FUNC(int, mkbp_send_event, uint8_t);

constexpr size_t TARGET_SHA256_DIGEST_LENGTH = 32;

/*
 * Manual mock state variables.
 * FFF (Fake Function Framework) requires mock argument types to be
 * default-constructible to support historical call tracking. Because fixed-size
 * std::span types lack a default constructor, we must implement this mock
 * manually rather than using FFF macros.
 */
static int validate_request_call_count = 0;
static enum ec_error_list validate_request_return_val = EC_SUCCESS;

/*
 * Production symbol override.
 *
 * The production instance of validate_request() in the firmware source is
 * annotated with `test_mockable` (which expands to a weak attribute during test
 * builds). This normal (strong) definition cleanly overrides it for this test
 * suite.
 *
 * Note: A manual mock is implemented here instead of using the Fake Function
 * Framework (FFF) because FFF requires mock arguments to be
 * default-constructible to track call history. Fixed-size std::span types do
 * not possess a default constructor.
 */
enum ec_error_list
validate_request(std::span<const uint8_t> context,
		 std::span<const uint8_t> operation,
		 std::span<const uint8_t, TARGET_SHA256_DIGEST_LENGTH> mac)
{
	validate_request_call_count++;
	return validate_request_return_val;
}

ZTEST_USER(fpsensor_state, test_single_fp_mode_auth_accepted)
{
	struct ec_params_fp_mode_v1 params = {
		.mode = FP_MODE_MATCH,
		.mac = { 0xa5 }, /* Provide MAC payload to satisfy verification
				    check. */
	};
	struct ec_response_fp_mode response;

	/* Setup authenticating state context. */
	global_context.fp_encryption_status |=
		FP_CONTEXT_STATUS_SESSION_ESTABLISHED;
	validate_request_return_val = EC_SUCCESS;

	/* Submit standard single-mode transition request. */
	int rv = ec_cmd_fp_mode_v1(NULL, &params, &response);

	/* Verify request is accepted with EC_RES_SUCCESS. */
	zassert_equal(rv, EC_RES_SUCCESS,
		      "Expected single auth mode request to succeed, got %d",
		      rv);

	/* Verify that the downstream mock was actually executed. */
	zassert_equal(validate_request_call_count, 1,
		      "Expected validate_request to be called exactly once");
}

ZTEST_USER(fpsensor_state, test_compound_fp_mode_auth_bypass_rejected)
{
	struct ec_params_fp_mode_v1 params = {
		.mode = FP_MODE_ENROLL_SESSION | FP_MODE_MATCH,
		.mac = { 0xa5 },
	};
	struct ec_response_fp_mode response;

	global_context.fp_encryption_status |=
		FP_CONTEXT_STATUS_SESSION_ESTABLISHED;
	validate_request_return_val = EC_SUCCESS;

	int rv = ec_cmd_fp_mode_v1(NULL, &params, &response);

	zassert_equal(
		rv, EC_RES_ACCESS_DENIED,
		"Expected compound auth modes to return EC_RES_ACCESS_DENIED, got %d",
		rv);

	zassert_equal(
		validate_request_call_count, 0,
		"Expected validate_request to not be called due to early popcount rejection");
}

ZTEST_USER(fpsensor_state, test_two_step_bypass_mitigation)
{
	struct ec_params_fp_mode_v1 params = {};
	struct ec_response_fp_mode response;

	global_context.fp_encryption_status |=
		FP_CONTEXT_STATUS_SESSION_ESTABLISHED;

	/*
	 * STEP 1: Simulate the system already being in a non-auth-gated mode
	 * safely.
	 */
	global_context.sensor_mode = FP_MODE_DEEPSLEEP;

	/*
	 * STEP 2: Attacker attempts to leverage the current state delta to
	 * switch to an auth-gated mode (FP_MODE_MATCH). Because the production
	 * logic uses ec_cmd_fp_mode_v1, an empty payload is treated as a
	 * 32-byte zeroed array token. We instruct our mock cryptoprocessor to
	 * reject this invalid signature layout.
	 */
	params.mode = FP_MODE_DEEPSLEEP | FP_MODE_MATCH;
	validate_request_return_val = EC_ERROR_ACCESS_DENIED;

	int rv = ec_cmd_fp_mode_v1(NULL, &params, &response);

	/*
	 * Verify that because a token validation path was triggered by the
	 * state transition, the unauthorized token error bubbles up and
	 * correctly denies the command.
	 */
	zassert_equal(
		rv, EC_RES_ACCESS_DENIED,
		"Expected two-step state injection to return ACCESS_DENIED, got %d",
		rv);

	/*
	 * Verify that the mock validator was indeed targeted to inspect the
	 * token.
	 */
	zassert_equal(
		validate_request_call_count, 1,
		"Expected validate_request to be called to verify the state escalation step");
}

ZTEST_USER(fpsensor_state, test_validate_fp_mode_invalid_capture_type)
{
	struct ec_params_fp_mode_v1 params = {
		.mode = FP_MODE_CAPTURE |
			(FP_CAPTURE_TYPE_MAX << FP_MODE_CAPTURE_TYPE_SHIFT)
	};
	struct ec_response_fp_mode response;

	int rv = ec_cmd_fp_mode_v1(NULL, &params, &response);

	zassert_equal(
		rv, EC_RES_INVALID_PARAM,
		"Expected invalid capture type to return INVALID_PARAM, got %d",
		rv);

	zassert_equal(
		validate_request_call_count, 0,
		"Expected validate_request not to be called for invalid capture type");
}

ZTEST_USER(fpsensor_state, test_validate_fp_mode_invalid_algo_bits)
{
	struct ec_params_fp_mode_v1 params = {
		.mode = ~FP_VALID_MODES & ~FP_MODE_CAPTURE_TYPE_MASK,
	};
	struct ec_response_fp_mode response;

	int rv = ec_cmd_fp_mode_v1(NULL, &params, &response);

	zassert_equal(
		rv, EC_RES_INVALID_PARAM,
		"Expected invalid mode flags to return INVALID_PARAM, got %d",
		rv);

	zassert_equal(
		validate_request_call_count, 0,
		"Expected validate_request not to be called for invalid mode flags");
}

ZTEST_USER(fpsensor_state, test_validate_fp_mode_max_templates_exceeded)
{
	struct ec_params_fp_mode_v1 params = {
		.mode = FP_MODE_ENROLL_SESSION,
	};
	struct ec_response_fp_mode response;

	global_context.templ_valid = FP_MAX_FINGER_COUNT;

	int rv = ec_cmd_fp_mode_v1(NULL, &params, &response);

	zassert_equal(
		rv, EC_RES_INVALID_PARAM,
		"Expected ENROLL_SESSION with max templates to fail, got %d",
		rv);

	zassert_equal(
		validate_request_call_count, 0,
		"Expected validate_request not to be called when max templates exceeded");
}

ZTEST_USER(fpsensor_state,
	   test_validate_fp_mode_reset_sensor_while_active_fails)
{
	struct ec_params_fp_mode_v1 params = {
		.mode = FP_MODE_RESET_SENSOR,
	};
	struct ec_response_fp_mode response;

	global_context.sensor_mode = FP_MODE_MATCH;

	int rv = ec_cmd_fp_mode_v1(NULL, &params, &response);

	zassert_equal(
		rv, EC_RES_INVALID_PARAM,
		"Expected RESET_SENSOR while active to return INVALID_PARAM, got %d",
		rv);

	zassert_equal(
		validate_request_call_count, 0,
		"Expected validate_request not to be called when resetting active sensor");
}

ZTEST_USER(fpsensor_state,
	   test_validate_fp_mode_reset_sensor_while_idle_succeeds)
{
	struct ec_params_fp_mode_v1 params = {
		.mode = FP_MODE_RESET_SENSOR,
	};
	struct ec_response_fp_mode response;

	global_context.sensor_mode = 0;

	int rv = ec_cmd_fp_mode_v1(NULL, &params, &response);

	zassert_equal(rv, EC_RES_SUCCESS,
		      "Expected RESET_SENSOR while idle to succeed, got %d",
		      rv);

	zassert_equal(
		validate_request_call_count, 0,
		"Expected RESET_SENSOR while idle to bypass validate_request");
}

ZTEST_USER(fpsensor_state,
	   test_validate_fp_mode_reject_mode_clearing_during_crypto)
{
	struct ec_params_fp_mode_v1 params = {
		.mode = 0,
	};
	struct ec_response_fp_mode response;

	global_context.sensor_mode = FP_MODE_ENCRYPT_TEMPLATE;

	int rv = ec_cmd_fp_mode_v1(NULL, &params, &response);

	zassert_equal(
		rv, EC_RES_INVALID_PARAM,
		"Expected clearing mode during crypto to be rejected, got %d",
		rv);

	zassert_equal(
		global_context.sensor_mode, FP_MODE_ENCRYPT_TEMPLATE,
		"Expected sensor_mode to retain FP_MODE_ENCRYPT_TEMPLATE, "
		"got 0x%x",
		global_context.sensor_mode);
}

ZTEST_USER(fpsensor_state, test_validate_fp_mode_reject_mode_swap_during_crypto)
{
	struct ec_params_fp_mode_v1 params = {
		.mode = FP_MODE_DECRYPT_TEMPLATE,
	};
	struct ec_response_fp_mode response;

	global_context.sensor_mode = FP_MODE_ENCRYPT_TEMPLATE;

	int rv = ec_cmd_fp_mode_v1(NULL, &params, &response);

	zassert_equal(
		rv, EC_RES_INVALID_PARAM,
		"Expected swapping crypto mode during crypto to be rejected, "
		"got %d",
		rv);

	zassert_equal(
		global_context.sensor_mode, FP_MODE_ENCRYPT_TEMPLATE,
		"Expected sensor_mode to remain FP_MODE_ENCRYPT_TEMPLATE, "
		"got 0x%x",
		global_context.sensor_mode);
}

ZTEST_USER(fpsensor_state,
	   test_validate_fp_mode_allow_dont_change_during_crypto)
{
	struct ec_params_fp_mode_v1 params = {
		.mode = FP_MODE_DONT_CHANGE,
	};
	struct ec_response_fp_mode response;

	global_context.sensor_mode = FP_MODE_ENCRYPT_TEMPLATE;

	int rv = ec_cmd_fp_mode_v1(NULL, &params, &response);

	zassert_equal(
		rv, EC_RES_SUCCESS,
		"Expected FP_MODE_DONT_CHANGE during crypto to be accepted, got %d",
		rv);

	zassert_equal(
		global_context.sensor_mode, FP_MODE_ENCRYPT_TEMPLATE,
		"Expected sensor_mode to retain FP_MODE_ENCRYPT_TEMPLATE, got 0x%x",
		global_context.sensor_mode);
}

ZTEST_USER(fpsensor_state,
	   test_validate_fp_mode_reject_identical_mode_during_crypto)
{
	struct ec_params_fp_mode_v1 params = {
		.mode = FP_MODE_ENCRYPT_TEMPLATE,
	};
	struct ec_response_fp_mode response;

	global_context.sensor_mode = FP_MODE_ENCRYPT_TEMPLATE;

	int rv = ec_cmd_fp_mode_v1(NULL, &params, &response);

	zassert_equal(rv, EC_RES_INVALID_PARAM,
		      "Expected submitting mode during crypto to be rejected, "
		      "got %d",
		      rv);
}

ZTEST_USER(fpsensor_state,
	   test_validate_fp_mode_enroll_image_without_session_in_mode_fails)
{
	struct ec_params_fp_mode_v1 params = {
		.mode = FP_MODE_ENROLL_IMAGE,
	};
	struct ec_response_fp_mode response;

	/*
	 * Even if cur_mode has FP_MODE_ENROLL_SESSION set, params.mode missing
	 * FP_MODE_ENROLL_SESSION must be rejected to prevent session clearing.
	 */
	global_context.sensor_mode = FP_MODE_ENROLL_SESSION;

	int rv = ec_cmd_fp_mode_v1(NULL, &params, &response);

	zassert_equal(rv, EC_RES_INVALID_PARAM,
		      "Expected ENROLL_IMAGE without ENROLL_SESSION in mode to "
		      "return INVALID_PARAM, got %d",
		      rv);
}

ZTEST_USER(fpsensor_state,
	   test_validate_fp_mode_enroll_image_with_active_session_succeeds)
{
	struct ec_params_fp_mode_v1 params = {
		.mode = FP_MODE_ENROLL_IMAGE | FP_MODE_ENROLL_SESSION,
	};
	struct ec_response_fp_mode response;

	global_context.sensor_mode = FP_MODE_ENROLL_SESSION;

	int rv = ec_cmd_fp_mode_v1(NULL, &params, &response);

	zassert_equal(
		rv, EC_RES_SUCCESS,
		"Expected ENROLL_IMAGE with active session to succeed, got %d",
		rv);
	zassert_equal(
		global_context.sensor_mode & FP_MODE_ENROLL_SESSION,
		FP_MODE_ENROLL_SESSION,
		"Expected ENROLL_SESSION bit to remain set in sensor_mode");
}

ZTEST_USER(fpsensor_state,
	   test_validate_fp_mode_enroll_image_concurrent_session_succeeds)
{
	struct ec_params_fp_mode_v1 params = {
		.mode = FP_MODE_ENROLL_IMAGE | FP_MODE_ENROLL_SESSION,
	};
	struct ec_response_fp_mode response;

	global_context.sensor_mode = 0;

	int rv = ec_cmd_fp_mode_v1(NULL, &params, &response);

	zassert_equal(
		rv, EC_RES_SUCCESS,
		"Expected concurrent ENROLL_IMAGE | ENROLL_SESSION request to "
		"succeed, got %d",
		rv);
	zassert_equal(
		global_context.sensor_mode,
		FP_MODE_ENROLL_IMAGE | FP_MODE_ENROLL_SESSION,
		"Expected sensor_mode to be ENROLL_IMAGE | ENROLL_SESSION, got 0x%x",
		global_context.sensor_mode);
}

ZTEST_USER(fpsensor_state, test_fp_mode_v1_truncated)
{
	struct ec_params_fp_mode_v1 params = {
		.mode = FP_MODE_MATCH,
	};
	struct ec_response_fp_mode response;
	constexpr size_t truncated_size = sizeof(params) - 1;

	int rv = CROS_EC_COMMAND(NULL, EC_CMD_FP_MODE, 1, &params,
				 truncated_size, &response, sizeof(response));

	zassert_equal(rv, EC_HOST_CMD_REQUEST_TRUNCATED,
		      "Expected truncated v1 request to be rejected, got %d",
		      rv);
}

namespace
{

void fill_all_finger_slots(uint8_t value)
{
	for (auto &templ : fp_template) {
		std::ranges::fill(templ, value);
	}
	for (auto &salt : global_context.fp_positive_match_salt) {
		std::ranges::fill(salt, value);
	}
}

void assert_finger_slot_filled(uint16_t slot, uint8_t expected)
{
	const auto is_expected = [expected](uint8_t byte) {
		return byte == expected;
	};

	zassert_true(std::ranges::all_of(fp_template[slot], is_expected),
		     "Expected fp_template[%u] to be filled with 0x%02x", slot,
		     expected);
	zassert_true(
		std::ranges::all_of(global_context.fp_positive_match_salt[slot],
				    is_expected),
		"Expected fp_positive_match_salt[%u] to be filled with 0x%02x",
		slot, expected);
}

} // namespace

ZTEST_USER(fpsensor_state, test_fp_clear_finger_context_out_of_range_ignored)
{
	static_assert(offsetof(fpsensor_context, template_encrypted_id) ==
		      offsetof(fpsensor_context, fp_positive_match_salt) +
			      sizeof(fpsensor_context::fp_positive_match_salt));
	constexpr uint8_t canary_byte = 0xab;
	constexpr uint16_t sentinel_encrypted_id = 0x1234;

	fill_all_finger_slots(canary_byte);
	/*
	 * template_encrypted_id immediately follows fp_positive_match_salt in
	 * global_context, so an off-by-one cleanse at FP_MAX_FINGER_COUNT
	 * zeroes it even without AddressSanitizer.
	 */
	global_context.template_encrypted_id = sentinel_encrypted_id;

	fp_clear_finger_context(FP_MAX_FINGER_COUNT);
	fp_clear_finger_context(FP_MAX_FINGER_COUNT + 1);
	fp_clear_finger_context(FP_NO_SUCH_TEMPLATE);

	for (uint16_t slot = 0; slot < FP_MAX_FINGER_COUNT; slot++) {
		assert_finger_slot_filled(slot, canary_byte);
	}
	zassert_equal(global_context.template_encrypted_id,
		      sentinel_encrypted_id,
		      "Expected adjacent template_encrypted_id to remain 0x%x, "
		      "got 0x%x",
		      sentinel_encrypted_id,
		      global_context.template_encrypted_id);
}

ZTEST_USER(fpsensor_state, test_fp_clear_finger_context_cleanses_valid_slots)
{
	static_assert(FP_MAX_FINGER_COUNT >= 2);
	constexpr uint8_t canary_byte = 0xab;

	for (uint16_t target_slot = 0; target_slot < FP_MAX_FINGER_COUNT;
	     target_slot++) {
		fill_all_finger_slots(canary_byte);

		fp_clear_finger_context(target_slot);

		for (uint16_t slot = 0; slot < FP_MAX_FINGER_COUNT; slot++) {
			assert_finger_slot_filled(
				slot, slot == target_slot ? 0 : canary_byte);
		}
	}
}

ZTEST_USER(fpsensor_state, test_fp_pop_event)
{
	zassert_equal(fp_pop_event(), std::nullopt);

	zassert_equal(fp_push_event(EC_MKBP_FP_FINGER_DOWN), EC_SUCCESS);
	zassert_equal(fp_pop_event(), EC_MKBP_FP_FINGER_DOWN);
	zassert_equal(fp_pop_event(), std::nullopt);
}

ZTEST_USER(fpsensor_state, test_fp_clear_events)
{
	zassert_equal(fp_push_event(EC_MKBP_FP_FINGER_DOWN), EC_SUCCESS);
	zassert_equal(fp_push_event(EC_MKBP_FP_IMAGE_READY), EC_SUCCESS);

	fp_clear_events();
	zassert_equal(fp_pop_event(), std::nullopt);

	/* Queue remains usable after clearing. */
	zassert_equal(fp_push_event(EC_MKBP_FP_FINGER_UP), EC_SUCCESS);
	zassert_equal(fp_pop_event(), EC_MKBP_FP_FINGER_UP);
	zassert_equal(fp_pop_event(), std::nullopt);
}

ZTEST_USER(fpsensor_state, test_fp_reset_context_clears_events)
{
	zassert_equal(fp_push_event(EC_MKBP_FP_FINGER_DOWN), EC_SUCCESS);
	zassert_equal(fp_push_event(EC_MKBP_FP_IMAGE_READY), EC_SUCCESS);
	fp_reset_context();
	zassert_equal(fp_pop_event(), std::nullopt);
}

ZTEST_USER(fpsensor_state, test_fp_get_next_event_unavailable)
{
	fp_event_t event = 0xDEADBEEF;

	zassert_equal(fp_get_next_event(reinterpret_cast<uint8_t *>(&event)),
		      -EC_ERROR_UNAVAILABLE);
	zassert_equal(event, 0xDEADBEEF);

	zassert_equal(fp_push_event(EC_MKBP_FP_FINGER_DOWN), EC_SUCCESS);
	zassert_equal(fp_get_next_event(reinterpret_cast<uint8_t *>(&event)),
		      sizeof(event));
	zassert_equal(event, EC_MKBP_FP_FINGER_DOWN);

	zassert_equal(fp_get_next_event(reinterpret_cast<uint8_t *>(&event)),
		      -EC_ERROR_UNAVAILABLE);
}

ZTEST_USER(fpsensor_state, test_fp_event_queue_fifo_order)
{
	constexpr uint32_t kMatchEvent = EC_MKBP_FP_MATCH |
					 EC_MKBP_FP_ERR_MATCH_YES;

	zassert_equal(fp_push_event(EC_MKBP_FP_FINGER_DOWN), EC_SUCCESS);
	zassert_equal(fp_push_event(EC_MKBP_FP_IMAGE_READY), EC_SUCCESS);
	zassert_equal(fp_push_event(kMatchEvent), EC_SUCCESS);

	zassert_equal(fp_pop_event(), EC_MKBP_FP_FINGER_DOWN);
	zassert_equal(fp_pop_event(), EC_MKBP_FP_IMAGE_READY);
	zassert_equal(fp_pop_event(), kMatchEvent);
	zassert_equal(fp_pop_event(), std::nullopt);
}

ZTEST_USER(fpsensor_state, test_fp_event_queue_overflow_preserves_existing)
{
	for (uint32_t i = 1; i <= CONFIG_PLATFORM_EC_FP_EVENT_QUEUE_SIZE; ++i) {
		zassert_equal(fp_push_event(i), EC_SUCCESS);
	}

	/* Queue is full; pushing another event fails without dropping queued
	 * items. */
	zassert_equal(fp_push_event(0xDEADBEEF), EC_ERROR_OVERFLOW);

	for (uint32_t i = 1; i <= CONFIG_PLATFORM_EC_FP_EVENT_QUEUE_SIZE; ++i) {
		zassert_equal(fp_pop_event(), i);
	}
	zassert_equal(fp_pop_event(), std::nullopt);
}

ZTEST_USER(fpsensor_state, test_fp_event_queue_wraparound)
{
	constexpr uint32_t kHalf = CONFIG_PLATFORM_EC_FP_EVENT_QUEUE_SIZE / 2;

	for (uint32_t i = 1; i <= CONFIG_PLATFORM_EC_FP_EVENT_QUEUE_SIZE; ++i) {
		zassert_equal(fp_push_event(i), EC_SUCCESS);
	}
	for (uint32_t i = 1; i <= kHalf; ++i) {
		zassert_equal(fp_pop_event(), i);
	}
	for (uint32_t i = 1; i <= kHalf; ++i) {
		zassert_equal(
			fp_push_event(CONFIG_PLATFORM_EC_FP_EVENT_QUEUE_SIZE +
				      i),
			EC_SUCCESS);
	}
	for (uint32_t i = kHalf + 1;
	     i <= CONFIG_PLATFORM_EC_FP_EVENT_QUEUE_SIZE + kHalf; ++i) {
		zassert_equal(fp_pop_event(), i);
	}
	zassert_equal(fp_pop_event(), std::nullopt);
}

ZTEST_USER(fpsensor_state, test_fp_get_next_event_retriggers_mkbp)
{
	uint32_t event = 0;

	zassert_equal(fp_push_event(EC_MKBP_FP_FINGER_DOWN), EC_SUCCESS);
	zassert_equal(fp_push_event(EC_MKBP_FP_IMAGE_READY), EC_SUCCESS);
	zassert_equal(fp_push_event(EC_MKBP_FP_FINGER_UP), EC_SUCCESS);

	zassert_equal(fp_get_next_event(reinterpret_cast<uint8_t *>(&event)),
		      sizeof(event));
	zassert_equal(event, EC_MKBP_FP_FINGER_DOWN);
	zassert_equal(mkbp_send_event_fake.call_count, 1);
	zassert_equal(mkbp_send_event_fake.arg0_history[0],
		      EC_MKBP_EVENT_FINGERPRINT);

	zassert_equal(fp_get_next_event(reinterpret_cast<uint8_t *>(&event)),
		      sizeof(event));
	zassert_equal(event, EC_MKBP_FP_IMAGE_READY);
	zassert_equal(mkbp_send_event_fake.call_count, 2);
	zassert_equal(mkbp_send_event_fake.arg0_history[1],
		      EC_MKBP_EVENT_FINGERPRINT);

	/* Last event drained: must not re-trigger MKBP. */
	zassert_equal(fp_get_next_event(reinterpret_cast<uint8_t *>(&event)),
		      sizeof(event));
	zassert_equal(event, EC_MKBP_FP_FINGER_UP);
	zassert_equal(mkbp_send_event_fake.call_count, 2);

	/* Empty queue returns -EC_ERROR_UNAVAILABLE without triggering MKBP. */
	zassert_equal(fp_get_next_event(reinterpret_cast<uint8_t *>(&event)),
		      -EC_ERROR_UNAVAILABLE);
	zassert_equal(mkbp_send_event_fake.call_count, 2);
}

static void *fpsensor_setup(void)
{
	/* Start shimmed tasks. */
	start_ec_tasks();
	k_msleep(100);

	return NULL;
}

static void fpsensor_state_before(void *f)
{
	/* Reset context before each test case. */
	fp_reset_and_clear_context();
	fp_clear_events();

	/* Reset manual mock states. */
	validate_request_call_count = 0;
	validate_request_return_val = EC_SUCCESS;

	/* Reset remaining FFF mocks. */
	RESET_FAKE(mkbp_send_event);
}

ZTEST_SUITE(fpsensor_state, NULL, fpsensor_setup, fpsensor_state_before, NULL,
	    NULL);
