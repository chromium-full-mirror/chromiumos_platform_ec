/* Copyright 2022 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */
#include "host_command.h"
#include "led_common.h"
#include "test/drivers/test_state.h"

#include <zephyr/fff.h>
#include <zephyr/ztest.h>

ZTEST(led_common, test_host_command__query)
{
	/* Gets the brightness range for an LED */

	int ret;
	struct ec_response_led_control response;
	struct ec_params_led_control params = {
		.led_id = EC_LED_ID_BATTERY_LED,
		.flags = EC_LED_FLAGS_QUERY,
	};

	/* Expected brightness levels per color channel for this LED */
	uint8_t expected_brightness_ranges[] = {
		[EC_LED_COLOR_RED] = 0,	  [EC_LED_COLOR_GREEN] = 0,
		[EC_LED_COLOR_BLUE] = 1,  [EC_LED_COLOR_YELLOW] = 0,
		[EC_LED_COLOR_WHITE] = 1, [EC_LED_COLOR_AMBER] = 0,
	};

	ret = ec_cmd_led_control_v1(NULL, &params, &response);

	zassert_ok(ret, "Host command returned %d", ret);
	zassert_mem_equal(expected_brightness_ranges, response.brightness_range,
			  sizeof(expected_brightness_ranges), NULL);
}

ZTEST(led_common, test_host_command__invalid_led)
{
	/* Try accessing info on a non-existent LED */

	int ret;
	struct ec_response_led_control response;
	struct ec_params_led_control params = {
		.led_id = EC_LED_ID_COUNT, /* Non-existent */
		.flags = EC_LED_FLAGS_QUERY,
	};

	ret = ec_cmd_led_control_v1(NULL, &params, &response);

	zassert_equal(EC_RES_INVALID_PARAM, ret, "Host command returned %d",
		      ret);
}

ZTEST(led_common, test_host_command__supported_channel)
{
	/* Try setting brightness on a color channel that is not supported */

	int ret;
	struct ec_response_led_control response;
	struct ec_params_led_control params = {
		.led_id = EC_LED_ID_BATTERY_LED,
		.flags = 0x00,
		.brightness = {
			/* This LED does not have a red channel */
			[EC_LED_COLOR_RED] = 100,
		},
	};

	ret = ec_cmd_led_control_v1(NULL, &params, &response);

	zassert_equal(EC_RES_INVALID_PARAM, ret, "Host command returned %d",
		      ret);
}

ZTEST(led_common, test_host_command__manual_control)
{
	/* Set brightness for an LED directly */

	int ret;
	struct ec_response_led_control response;
	struct ec_params_led_control params = {
		.led_id = EC_LED_ID_BATTERY_LED,
		.flags = 0x00,
		.brightness = {
			[EC_LED_COLOR_BLUE] = 1,
			/* All other color channels off */
		},
	};

	ret = ec_cmd_led_control_v1(NULL, &params, &response);

	zassert_equal(EC_RES_SUCCESS, ret, "Host command returned %d", ret);
	zassert_true(
		gpio_pin_get_dt(GPIO_DT_FROM_NODELABEL(gpio_ec_chg_led_y_c0)),
		"LED blue channel is not on");
	zassert_false(
		gpio_pin_get_dt(GPIO_DT_FROM_NODELABEL(gpio_ec_chg_led_w_c0)),
		"LED white channel is not off");
}

FAKE_VOID_FUNC(board_led_auto_control);

ZTEST(led_common, test_host_command__auto_control)
{
	/* Configure an LED for automatic control */

	int ret;
	struct ec_response_led_control response;
	struct ec_params_led_control params = {
		.led_id = EC_LED_ID_BATTERY_LED,
		.flags = EC_LED_FLAGS_AUTO,
	};

	ret = ec_cmd_led_control_v1(NULL, &params, &response);

	zassert_equal(EC_RES_SUCCESS, ret, "Host command returned %d", ret);
	zassert_equal(1, board_led_auto_control_fake.call_count,
		      "Did not call auto control function.");
}

ZTEST(led_common, test_host_command__legacy_caller_query)
{
	/*
	 * Simulate a pre-magenta (6-color) ectool querying an LED over a
	 * transport with a large response_max buffer. The response must be
	 * clamped to the 6 colors requested so the kernel does not return
	 * -EMSGSIZE.
	 */
	const size_t legacy_colors = EC_LED_COLOR_AMBER + 1;
	uint8_t params_buf[offsetof(struct ec_params_led_control, brightness) +
			   EC_LED_COLOR_AMBER + 1] = {
		[0] = EC_LED_ID_BATTERY_LED,
		[1] = EC_LED_FLAGS_QUERY,
	};
	uint8_t response_buf[64];
	struct host_cmd_handler_args args = {
		.command = EC_CMD_LED_CONTROL,
		.version = 1,
		.params = params_buf,
		.params_size = sizeof(params_buf),
		.response = response_buf,
		.response_max = sizeof(response_buf),
	};
	uint8_t expected_brightness_ranges[] = {
		[EC_LED_COLOR_RED] = 0,	  [EC_LED_COLOR_GREEN] = 0,
		[EC_LED_COLOR_BLUE] = 1,  [EC_LED_COLOR_YELLOW] = 0,
		[EC_LED_COLOR_WHITE] = 1, [EC_LED_COLOR_AMBER] = 0,
	};
	int ret;

	BUILD_ASSERT(ARRAY_SIZE(expected_brightness_ranges) ==
		     EC_LED_COLOR_AMBER + 1);

	ret = host_command_process(&args);

	zassert_equal(EC_RES_SUCCESS, ret, "Host command returned %d", ret);
	zassert_equal(legacy_colors, args.response_size,
		      "Expected response_size %zu, got %u", legacy_colors,
		      args.response_size);
	zassert_mem_equal(expected_brightness_ranges, response_buf,
			  legacy_colors, NULL);
}

ZTEST(led_common, test_host_command__legacy_caller_stale_rx_buf)
{
	/*
	 * Simulate a pre-magenta (6-color) ectool sending AUTO and manual
	 * control commands when stale non-zero data sits in the shared RX
	 * buffer at the magenta byte offset (b/575569155).
	 */
	const size_t legacy_colors = EC_LED_COLOR_AMBER + 1;
	const size_t legacy_params_size =
		offsetof(struct ec_params_led_control, brightness) +
		legacy_colors;
	struct ec_params_led_control pollute_params = {
		.led_id = EC_LED_ID_BATTERY_LED,
		.flags = 0x00,
		.brightness = {
			[EC_LED_COLOR_MAGENTA] = 'e',
		},
	};
	uint8_t params_buf[sizeof(struct ec_params_led_control)] = { 0 };
	struct ec_params_led_control *params =
		(struct ec_params_led_control *)params_buf;
	uint8_t response_buf[64];
	struct host_cmd_handler_args pollute_args = {
		.command = EC_CMD_LED_CONTROL,
		.version = 1,
		.params = &pollute_params,
		.params_size = sizeof(pollute_params),
		.response = response_buf,
		.response_max = sizeof(response_buf),
	};
	struct host_cmd_handler_args args = {
		.command = EC_CMD_LED_CONTROL,
		.version = 1,
		.params = params_buf,
		.params_size = legacy_params_size,
		.response = response_buf,
		.response_max = sizeof(response_buf),
	};
	int ret;

	/*
	 * Send a full-size request with magenta set first so the shared RX
	 * buffer in the .ec_host_cmd simulator holds non-zero data at the
	 * magenta byte offset.
	 */
	ret = host_command_process(&pollute_args);
	zassert_equal(EC_RES_INVALID_PARAM, ret, "Host command returned %d",
		      ret);

	/* AUTO command with polluted byte at EC_LED_COLOR_MAGENTA */
	params->led_id = EC_LED_ID_BATTERY_LED;
	params->flags = EC_LED_FLAGS_AUTO;
	params->brightness[EC_LED_COLOR_MAGENTA] = 'e';

	ret = host_command_process(&args);

	zassert_equal(EC_RES_SUCCESS, ret, "Host command returned %d", ret);
	zassert_equal(legacy_colors, args.response_size);
	zassert_equal(1, board_led_auto_control_fake.call_count);

	/* Manual off then blue with polluted byte at EC_LED_COLOR_MAGENTA */
	pollute_args.response_size = 0;
	ret = host_command_process(&pollute_args);
	zassert_equal(EC_RES_INVALID_PARAM, ret, "Host command returned %d",
		      ret);

	memset(params_buf, 0, sizeof(params_buf));
	params->led_id = EC_LED_ID_BATTERY_LED;
	params->flags = 0x00;
	params->brightness[EC_LED_COLOR_MAGENTA] = 'e';
	args.response_size = 0;

	ret = host_command_process(&args);

	zassert_equal(EC_RES_SUCCESS, ret, "Host command returned %d", ret);
	zassert_equal(legacy_colors, args.response_size);
	zassert_false(
		gpio_pin_get_dt(GPIO_DT_FROM_NODELABEL(gpio_ec_chg_led_y_c0)),
		"LED blue channel is not off");

	pollute_args.response_size = 0;
	ret = host_command_process(&pollute_args);
	zassert_equal(EC_RES_INVALID_PARAM, ret, "Host command returned %d",
		      ret);

	params->brightness[EC_LED_COLOR_BLUE] = 1;
	args.response_size = 0;

	ret = host_command_process(&args);

	zassert_equal(EC_RES_SUCCESS, ret, "Host command returned %d", ret);
	zassert_equal(legacy_colors, args.response_size);
	zassert_true(
		gpio_pin_get_dt(GPIO_DT_FROM_NODELABEL(gpio_ec_chg_led_y_c0)),
		"LED blue channel is not on");
}

ZTEST(led_common, test_host_command__clamped_response_max)
{
	/* Verify response is also clamped to args->response_max */
	struct ec_params_led_control params = {
		.led_id = EC_LED_ID_BATTERY_LED,
		.flags = EC_LED_FLAGS_QUERY,
	};
	uint8_t response_buf[sizeof(struct ec_response_led_control)];
	struct host_cmd_handler_args args = {
		.command = EC_CMD_LED_CONTROL,
		.version = 1,
		.params = &params,
		.params_size = sizeof(params),
		.response = response_buf,
		.response_max = 4,
	};
	int ret;

	memset(response_buf, 0xaa, sizeof(response_buf));
	ret = host_command_process(&args);

	zassert_equal(EC_RES_SUCCESS, ret, "Host command returned %d", ret);
	zassert_equal(4, args.response_size);
	zassert_equal(1, response_buf[EC_LED_COLOR_BLUE]);
	zassert_equal(0xaa, response_buf[4],
		      "Response wrote past response_max");

	/* Zero-length response_max should also succeed without writing */
	memset(response_buf, 0xaa, sizeof(response_buf));
	args.response_max = 0;
	args.response_size = 0;
	ret = host_command_process(&args);

	zassert_equal(EC_RES_SUCCESS, ret, "Host command returned %d", ret);
	zassert_equal(0, args.response_size);
	zassert_equal(0xaa, response_buf[0],
		      "Response wrote past zero response_max");
}

ZTEST(led_common, test_host_command__truncated_request)
{
	uint8_t short_buf[1] = { EC_LED_ID_BATTERY_LED };
	struct ec_response_led_control response;
	struct host_cmd_handler_args args = {
		.command = EC_CMD_LED_CONTROL,
		.version = 1,
		.params = short_buf,
		.params_size = 0,
		.response = &response,
		.response_max = sizeof(response),
	};
	int ret;

	ret = host_command_process(&args);
	zassert_equal(EC_RES_REQUEST_TRUNCATED, ret, "Host command returned %d",
		      ret);

	args.params_size = sizeof(short_buf);
	ret = host_command_process(&args);
	zassert_equal(EC_RES_REQUEST_TRUNCATED, ret, "Host command returned %d",
		      ret);
}

ZTEST(led_common, test_host_command__zero_colors_request)
{
	uint8_t header_only[2] = { EC_LED_ID_BATTERY_LED, EC_LED_FLAGS_AUTO };
	struct ec_response_led_control response;
	struct host_cmd_handler_args args = {
		.command = EC_CMD_LED_CONTROL,
		.version = 1,
		.params = header_only,
		.params_size = sizeof(header_only),
		.response = &response,
		.response_max = sizeof(response),
	};
	uint8_t expected_brightness_ranges[EC_LED_COLOR_COUNT] = {
		[EC_LED_COLOR_RED] = 0,	    [EC_LED_COLOR_GREEN] = 0,
		[EC_LED_COLOR_BLUE] = 1,    [EC_LED_COLOR_YELLOW] = 0,
		[EC_LED_COLOR_WHITE] = 1,   [EC_LED_COLOR_AMBER] = 0,
		[EC_LED_COLOR_MAGENTA] = 0,
	};
	int ret;

	ret = host_command_process(&args);

	zassert_equal(EC_RES_SUCCESS, ret, "Host command returned %d", ret);
	zassert_equal(0, args.response_size);
	zassert_equal(1, board_led_auto_control_fake.call_count);

	/* Header-only QUERY should still return the full brightness range */
	header_only[1] = EC_LED_FLAGS_QUERY;
	memset(&response, 0xaa, sizeof(response));
	args.response_size = 0;

	ret = host_command_process(&args);

	zassert_equal(EC_RES_SUCCESS, ret, "Host command returned %d", ret);
	zassert_equal(sizeof(response), args.response_size);
	zassert_mem_equal(expected_brightness_ranges, response.brightness_range,
			  sizeof(expected_brightness_ranges), NULL);

	/* Header-only QUERY still respects smaller response_max */
	memset(&response, 0xaa, sizeof(response));
	args.response_max = 4;
	args.response_size = 0;

	ret = host_command_process(&args);

	zassert_equal(EC_RES_SUCCESS, ret, "Host command returned %d", ret);
	zassert_equal(4, args.response_size);
	zassert_mem_equal(expected_brightness_ranges, response.brightness_range,
			  4, NULL);
	zassert_equal(0xaa, response.brightness_range[4]);
}

ZTEST(led_common, test_host_command__extended_caller_request)
{
	/*
	 * Simulate a newer caller sending an extra color channel beyond
	 * EC_LED_COLOR_COUNT.
	 */
	uint8_t params_buf[sizeof(struct ec_params_led_control) + 1] = { 0 };
	struct ec_params_led_control *params =
		(struct ec_params_led_control *)params_buf;
	uint8_t response_buf[EC_LED_COLOR_COUNT + 1];
	struct host_cmd_handler_args args = {
		.command = EC_CMD_LED_CONTROL,
		.version = 1,
		.params = params_buf,
		.params_size = sizeof(params_buf),
		.response = response_buf,
		.response_max = sizeof(response_buf),
	};
	int ret;

	/* Extra color channel is 0 -> succeeds, response capped at EC count */
	params->led_id = EC_LED_ID_BATTERY_LED;
	params->flags = 0x00;
	params->brightness[EC_LED_COLOR_BLUE] = 1;
	ret = host_command_process(&args);

	zassert_equal(EC_RES_SUCCESS, ret, "Host command returned %d", ret);
	zassert_equal(EC_LED_COLOR_COUNT, args.response_size);

	/* Extra color channel is non-zero -> rejected for non-QUERY */
	params_buf[sizeof(struct ec_params_led_control)] = 1;
	args.response_size = 0;
	ret = host_command_process(&args);

	zassert_equal(EC_RES_INVALID_PARAM, ret, "Host command returned %d",
		      ret);

	/* QUERY ignores brightness channels including trailing ones */
	params->flags = EC_LED_FLAGS_QUERY;
	args.response_size = 0;
	ret = host_command_process(&args);

	zassert_equal(EC_RES_SUCCESS, ret, "Host command returned %d", ret);
	zassert_equal(EC_LED_COLOR_COUNT, args.response_size);
}

static void reset(void *data)
{
	ARG_UNUSED(data);

	RESET_FAKE(board_led_auto_control);
}

ZTEST_SUITE(led_common, drivers_predicate_post_main, NULL, reset, reset, NULL);
