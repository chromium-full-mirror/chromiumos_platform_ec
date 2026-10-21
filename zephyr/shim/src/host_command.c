/* Copyright 2021 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "hooks.h"
#include "host_command.h"
#include "string.h"
#include "task.h"

#include <zephyr/kernel.h>
#include <zephyr/mgmt/ec_host_cmd/ec_host_cmd.h>
#include <zephyr/sys/iterable_sections.h>

#define HOST_CMD_MIN_REST_TICKS \
	k_us_to_ticks_ceil32(CONFIG_HOSTCMD_RATE_LIMITING_MIN_REST)
#define HOST_CMD_RATE_LIMIT_PERIOD_TICKS \
	k_us_to_ticks_ceil32(CONFIG_HOSTCMD_RATE_LIMITING_PERIOD)
#define HOST_CMD_RECESS_TICKS \
	k_us_to_ticks_ceil32(CONFIG_HOSTCMD_RATE_LIMITING_RECESS)

#ifndef CONFIG_ZTEST
#ifdef CONFIG_EC_HOST_CMD_DEDICATED_THREAD
#error "The upstream Host Command subsystem is supported only with reusing " \
	"the main thread."
#endif
#endif /* !CONFIG_ZTEST */

#ifdef CONFIG_SUPPRESSED_HOST_COMMANDS
__maybe_unused static uint16_t suppressed_cmds[] = {
	CONFIG_SUPPRESSED_HOST_COMMANDS
};
BUILD_ASSERT(ARRAY_SIZE(suppressed_cmds) <=
		     CONFIG_EC_HOST_CMD_LOG_SUPPRESSED_NUMBER,
	     "Increase number of the maximum number.");
#endif /* CONFIG_SUPPRESSED_HOST_COMMANDS */

BUILD_ASSERT(sizeof(struct host_cmd_handler_args) ==
		     sizeof(struct ec_host_cmd_handler_args),
	     "Incompatible structure.");
BUILD_ASSERT(offsetof(struct host_cmd_handler_args, command) ==
	     offsetof(struct ec_host_cmd_handler_args, command));
BUILD_ASSERT(offsetof(struct host_cmd_handler_args, version) ==
	     offsetof(struct ec_host_cmd_handler_args, version));
BUILD_ASSERT(offsetof(struct host_cmd_handler_args, params) ==
	     offsetof(struct ec_host_cmd_handler_args, input_buf));
BUILD_ASSERT(offsetof(struct host_cmd_handler_args, params_size) ==
	     offsetof(struct ec_host_cmd_handler_args, input_buf_size));
BUILD_ASSERT(offsetof(struct host_cmd_handler_args, response) ==
	     offsetof(struct ec_host_cmd_handler_args, output_buf));
BUILD_ASSERT(offsetof(struct host_cmd_handler_args, response_max) ==
	     offsetof(struct ec_host_cmd_handler_args, output_buf_max));
BUILD_ASSERT(offsetof(struct host_cmd_handler_args, response_size) ==
	     offsetof(struct ec_host_cmd_handler_args, output_buf_size));

/* The struct ec_host_cmd_request_header used in the upstream is the same as */
/* ec_host_request, but with different struct name. We use struct
 * ec_host_request in the shim for code simplicity. These checks ensure that
 * the two structures are really identical.
 */
BUILD_ASSERT(sizeof(struct ec_host_request) ==
		     sizeof(struct ec_host_cmd_request_header),
	     "Incompatible structure.");
BUILD_ASSERT(offsetof(struct ec_host_request, struct_version) ==
	     offsetof(struct ec_host_cmd_request_header, prtcl_ver));
BUILD_ASSERT(offsetof(struct ec_host_request, checksum) ==
	     offsetof(struct ec_host_cmd_request_header, checksum));
BUILD_ASSERT(offsetof(struct ec_host_request, command) ==
	     offsetof(struct ec_host_cmd_request_header, cmd_id));
BUILD_ASSERT(offsetof(struct ec_host_request, command_version) ==
	     offsetof(struct ec_host_cmd_request_header, cmd_ver));
BUILD_ASSERT(offsetof(struct ec_host_request, reserved) ==
	     offsetof(struct ec_host_cmd_request_header, reserved));
BUILD_ASSERT(offsetof(struct ec_host_request, data_len) ==
	     offsetof(struct ec_host_cmd_request_header, data_len));

BUILD_ASSERT(sizeof(struct ec_host_response) ==
		     sizeof(struct ec_host_cmd_response_header),
	     "Incompatible structure.");
BUILD_ASSERT(offsetof(struct ec_host_response, struct_version) ==
	     offsetof(struct ec_host_cmd_response_header, prtcl_ver));
BUILD_ASSERT(offsetof(struct ec_host_response, checksum) ==
	     offsetof(struct ec_host_cmd_response_header, checksum));
BUILD_ASSERT(offsetof(struct ec_host_response, result) ==
	     offsetof(struct ec_host_cmd_response_header, result));
BUILD_ASSERT(offsetof(struct ec_host_response, data_len) ==
	     offsetof(struct ec_host_cmd_response_header, data_len));
BUILD_ASSERT(offsetof(struct ec_host_response, reserved) ==
	     offsetof(struct ec_host_cmd_response_header, reserved));

static struct {
	uint32_t t_last;
	uint32_t t_recess;
	struct k_timer timer;
} hc_rate_limit;

static void host_cmd_recess_expiry(struct k_timer *timer)
{
	const struct ec_host_cmd *hc = ec_host_cmd_get_hc();

	ARG_UNUSED(timer);

	if (hc->thread) {
		k_thread_resume(hc->thread);
	}
}

static void ec_host_cmd_user_cb(const struct ec_host_cmd_rx_ctx *rx_ctx,
				void *user_data)
{
	const struct ec_host_cmd_request_header *const rx_header =
		(void *)rx_ctx->buf;
	uint32_t t_now;
	unsigned int key;
	bool need_recess;

	ARG_UNUSED(user_data);

	/*
	 * If this is the reboot command, reboot immediately. This gives the
	 * host processor a way to unwedge the EC even if it's busy with some
	 * other command.
	 */
	if (rx_header->cmd_id == EC_CMD_REBOOT) {
		system_reset(SYSTEM_RESET_HARD);
	}

	/*
	 * Rate limiting: pause the host command thread when back-to-back
	 * commands arrive without rest for longer than the rate-limit period
	 * so lower-priority threads (such as sysworkq watchdog petting) can
	 * run. Backends invoke ec_host_cmd_rx_notify from ISR or RX callback
	 * context rather than hc->thread, so suspend hc->thread and arm a
	 * one-shot timer to resume it after the recess.
	 */
	t_now = (uint32_t)k_uptime_ticks();
	key = irq_lock();
	if (t_now - hc_rate_limit.t_last > HOST_CMD_MIN_REST_TICKS) {
		hc_rate_limit.t_recess = t_now;
	}
	need_recess = (t_now - hc_rate_limit.t_recess >
		       HOST_CMD_RATE_LIMIT_PERIOD_TICKS);
	if (need_recess) {
		t_now += HOST_CMD_RECESS_TICKS;
		hc_rate_limit.t_recess = t_now;
	}
	hc_rate_limit.t_last = t_now;
	irq_unlock(key);

	if (need_recess) {
		const struct ec_host_cmd *hc = ec_host_cmd_get_hc();

		if (hc->thread) {
			k_thread_suspend(hc->thread);
			k_timer_start(&hc_rate_limit.timer,
				      K_TICKS(HOST_CMD_RECESS_TICKS),
				      K_NO_WAIT);
		}
	}
}

void host_command_main(void)
{
	k_thread_priority_set(get_main_thread(),
			      EC_TASK_PRIORITY(EC_TASK_HOSTCMD_PRIO));
	k_thread_name_set(get_main_thread(), "HOSTCMD");
#ifndef CONFIG_EC_HOST_CMD_DEDICATED_THREAD
	ec_host_cmd_task();
#endif /* CONFIG_EC_HOST_CMD_DEDICATED_THREAD */
}

int host_command_upstream_init(void)
{
#ifdef CONFIG_SUPPRESSED_HOST_COMMANDS
	uint16_t hc_suppressed_cmd[] = { CONFIG_SUPPRESSED_HOST_COMMANDS };

	for (int i = 0; i < ARRAY_SIZE(hc_suppressed_cmd); i++) {
		ec_host_cmd_add_suppressed(hc_suppressed_cmd[i]);
	}
#endif

	k_timer_init(&hc_rate_limit.timer, host_cmd_recess_expiry, NULL);

	/* Set the user callback for custom EC procedures */
	ec_host_cmd_set_user_cb(ec_host_cmd_user_cb, NULL);

#ifdef CONFIG_EC_HOST_CMD_DEDICATED_THREAD
	/* Rename upstream host command thread to match legacy */
	const struct ec_host_cmd *hc = ec_host_cmd_get_hc();
	k_tid_t hc_thread = hc->thread;

	if (hc_thread) {
		k_thread_name_set(hc_thread, "HOSTCMD");
	}
#endif

	return 0;
}
SYS_INIT(host_command_upstream_init, POST_KERNEL,
	 CONFIG_EC_HOST_CMD_INIT_PRIORITY);
DECLARE_HOOK(HOOK_INIT, host_command_init, HOOK_PRIO_DEFAULT);

static enum ec_host_cmd_status
host_command_get_cmd_versions(struct ec_host_cmd_handler_args *args)
{
	const struct ec_host_cmd_handler *found_handler = NULL;
	const struct ec_params_get_cmd_versions *p = args->input_buf;
	const struct ec_params_get_cmd_versions_v1 *p_v1 = args->input_buf;
	struct ec_response_get_cmd_versions *r = args->output_buf;

	memset(r, 0, sizeof(*r));
	STRUCT_SECTION_FOREACH(ec_host_cmd_handler, handler)
	{
		int searched_id = (args->version == 1) ? p_v1->cmd : p->cmd;

		if (handler->id == searched_id) {
			found_handler = handler;
			break;
		}
	}

	if (!found_handler)
		return EC_HOST_CMD_INVALID_PARAM;

	r->version_mask = found_handler->version_mask;

	args->output_buf_size = sizeof(*r);

	return EC_HOST_CMD_SUCCESS;
}
EC_HOST_CMD_HANDLER(EC_CMD_GET_CMD_VERSIONS, host_command_get_cmd_versions,
		    EC_VER_MASK(0) | EC_VER_MASK(1),
		    SMALLEST_TYPE(struct ec_params_get_cmd_versions,
				  struct ec_params_get_cmd_versions_v1),
		    struct ec_response_get_cmd_versions);

test_export_static enum ec_host_cmd_status
host_command_protocol_info(struct ec_host_cmd_handler_args *args)
{
	struct ec_response_get_protocol_info *r = args->output_buf;
	const struct ec_host_cmd *hc = ec_host_cmd_get_hc();

	r->protocol_versions = BIT(3);
	r->flags = 0
#if defined(CONFIG_HOST_COMMAND_STATUS) && \
	defined(CONFIG_EC_HOST_CMD_IN_PROGRESS_STATUS)
		   | EC_PROTOCOL_INFO_IN_PROGRESS_SUPPORTED
#endif
		;

	r->max_request_packet_size = hc->rx_ctx.len_max;
	r->max_response_packet_size = hc->tx.len_max;

	args->output_buf_size = sizeof(*r);

	return EC_HOST_CMD_SUCCESS;
}
EC_HOST_CMD_HANDLER_RESP_ONLY(EC_CMD_GET_PROTOCOL_INFO,
			      host_command_protocol_info, EC_VER_MASK(0),
			      struct ec_response_get_protocol_info);
