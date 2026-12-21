/* Copyright 2023 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef PLATFORM_EC_ZEPHYR_SUBSYS_HOST_SERVICE_HECI_HECI_SYSTEM_STATE_H_
#define PLATFORM_EC_ZEPHYR_SUBSYS_HOST_SERVICE_HECI_HECI_SYSTEM_STATE_H_

#include "heci_internal.h"

#include <zephyr/sys/util.h>

#define SYSTEM_STATE_SUBSCRIBE 0x1
#define SYSTEM_STATE_STATUS 0x2
#define SYSTEM_STATE_QUERY_SUBSCRIBERS 0x3
#define SYSTEM_STATE_STATE_CHANGE_REQ 0x4

#define SUSPEND_STATE_BIT BIT(1)

struct ss_header {
	uint32_t cmd;
	uint32_t cmd_status;
} __packed;

struct ss_query_subscribers {
	struct ss_header hdr;
} __packed;

struct ss_subscribe {
	struct ss_header hdr;
	uint32_t states;
} __packed;

struct ss_status {
	struct ss_header hdr;
	uint32_t supported_states;
	uint32_t states_status;
} __packed;

struct ss_state_change_req {
	struct ss_header hdr;
	uint32_t requested_states;
	uint32_t states_status;
} __packed;

/**
 * Process system state messages. Called by HECI layer when there is
 * system state message arrives
 *
 * ISH registers as AP ISHTP system state client. So AP will send
 * SYSTEM_STATE_QUERY_SUBSCRIBERS and SYSTEM_STATE_STATUS messages
 * to ISH.
 *
 * @param msg:  Payload of heci_bus_msg_t.
 * @param length:  Length of msg.
 */
void heci_handle_system_state_msg(uint8_t *msg, const size_t length);

#endif /* PLATFORM_EC_ZEPHYR_SUBSYS_HOST_SERVICE_HECI_HECI_SYSTEM_STATE_H_ */
