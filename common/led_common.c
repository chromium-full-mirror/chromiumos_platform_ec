/* Copyright 2013 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 *
 * Common functions for blinking LEDs.
 */

#include "console.h"
#include "ec_commands.h"
#include "hooks.h"
#include "host_command.h"
#include "led_common.h"
#include "util.h"

#define LED_AUTO_CONTROL_FLAG(id) (1 << (id))

static uint32_t led_auto_control_flags = ~0x00;

__overridable int led_is_supported(enum ec_led_id led_id)
{
	int i;
	static int supported_leds = -1;

	if (supported_leds == -1) {
		supported_leds = 0;

		for (i = 0; i < supported_led_ids_count; i++)
			supported_leds |= (1 << supported_led_ids[i]);
	}

	return ((1 << (int)led_id) & supported_leds);
}

void led_auto_control(enum ec_led_id led_id, int enable)
{
	if (enable)
		led_auto_control_flags |= LED_AUTO_CONTROL_FLAG(led_id);
	else
		led_auto_control_flags &= ~LED_AUTO_CONTROL_FLAG(led_id);
}

int led_auto_control_is_enabled(enum ec_led_id led_id)
{
	if (!led_is_supported(led_id))
		return 0;

	return (led_auto_control_flags & LED_AUTO_CONTROL_FLAG(led_id)) != 0;
}

/* Empty functions cannot be verified in testing to not have had any
 * side-effects, remove from coverage.
 * LCOV_EXCL_START
 */
__attribute__((weak)) void board_led_auto_control(void)
{
	/*
	 * The projects have only power led won't change the led
	 * state immediately as the auto command is called for
	 * they only check the led state while the power state
	 * is changed.
	 */
}
/* LCOV_EXCL_STOP */

static enum ec_host_cmd_status
led_command_control(struct ec_host_cmd_handler_args *args)
{
	const struct ec_params_led_control *p = args->input_buf;
	struct ec_response_led_control *r = args->output_buf;
	const uint8_t *req_brightness;
	uint8_t brightness[EC_LED_COLOR_COUNT] = { 0 };
	uint8_t brightness_range[EC_LED_COLOR_COUNT] = { 0 };
	size_t req_colors;
	size_t rsp_colors;
	size_t i;

	if (args->input_buf_size <
	    offsetof(struct ec_params_led_control, brightness))
		return EC_HOST_CMD_REQUEST_TRUNCATED;

	req_colors = args->input_buf_size -
		     offsetof(struct ec_params_led_control, brightness);
	if (req_colors == 0 && (p->flags & EC_LED_FLAGS_QUERY))
		rsp_colors = sizeof(r->brightness_range);
	else
		rsp_colors = min(req_colors, sizeof(r->brightness_range));
	rsp_colors = min(rsp_colors, (size_t)args->output_buf_max);

	if (!led_is_supported(p->led_id))
		return EC_HOST_CMD_INVALID_PARAM;

	led_get_brightness_range(p->led_id, brightness_range);
	if (rsp_colors > 0)
		memcpy(r->brightness_range, brightness_range, rsp_colors);
	args->output_buf_size = rsp_colors;
	if (p->flags & EC_LED_FLAGS_QUERY)
		return EC_HOST_CMD_SUCCESS;

	/*
	 * Copy only the brightness channels actually sent by the caller so
	 * stale bytes in the shared host-command RX buffer are treated as 0
	 * for older callers (e.g. pre-magenta 6-color ectool).
	 */
	req_brightness = (const uint8_t *)args->input_buf +
			 offsetof(struct ec_params_led_control, brightness);
	if (req_colors > 0)
		memcpy(brightness, req_brightness,
		       min(req_colors, sizeof(brightness)));

	for (i = 0; i < EC_LED_COLOR_COUNT; i++)
		if (brightness_range[i] == 0 && brightness[i] != 0)
			return EC_HOST_CMD_INVALID_PARAM;

	for (i = EC_LED_COLOR_COUNT; i < req_colors; i++)
		if (req_brightness[i] != 0)
			return EC_HOST_CMD_INVALID_PARAM;

	if (p->flags & EC_LED_FLAGS_AUTO) {
		led_auto_control(p->led_id, 1);
		if (!IS_ENABLED(CONFIG_LED_ONOFF_STATES))
			board_led_auto_control();
	} else {
		if (led_set_brightness(p->led_id, brightness) != EC_SUCCESS)
			return EC_HOST_CMD_INVALID_PARAM;
		led_auto_control(p->led_id, 0);
	}

	return EC_HOST_CMD_SUCCESS;
}
EC_HOST_CMD_HANDLER_UNBOUND(EC_CMD_LED_CONTROL, led_command_control,
			    EC_VER_MASK(1));

/* Trigger board-specific LED diagnostics for a power-on sequence failure.
 *
 * Boards that support power rail failure diagnostics should override this
 * function.
 */
__attribute__((weak)) void board_diag_led_power_fail(void)
{
}
