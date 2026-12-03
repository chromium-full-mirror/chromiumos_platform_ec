/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "bsp_helper.h"
#include "heci_internal.h"
#include "heci_intf.h"

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

static K_SEM_DEFINE(ack_sem, 0, 1);
static uint32_t rx_drbl;
static uint8_t rx_buf[HECI_PACKET_SIZE];
static uint32_t tx_count;
static uint8_t tx_buf[HECI_PACKET_SIZE];
static uint32_t tx_len;
static uint32_t ack_count;

static int fake_read_msg(uint32_t *drbl, uint8_t *msg, uint32_t msg_size)
{
	*drbl = rx_drbl;
	if (msg != NULL && msg_size > 0) {
		memcpy(msg, rx_buf, MIN(msg_size, sizeof(rx_buf)));
	}
	return 0;
}

static int fake_send_msg(uint32_t drbl, uint8_t *msg, uint32_t msg_size)
{
	ARG_UNUSED(drbl);
	tx_count++;
	tx_len = MIN(msg_size, sizeof(tx_buf));
	memcpy(tx_buf, msg, tx_len);
	return 0;
}

static int fake_send_ack(void)
{
	ack_count++;
	k_sem_give(&ack_sem);
	return 0;
}

HECI_INTF_DEFINE(host)
struct heci_bsp_t test_heci_bsp = {
	.core_id = CONFIG_HECI_CORE_ID,
	.peer_is_host = 1,
	.max_fragment_size = HECI_PACKET_SIZE,
	.read_msg = fake_read_msg,
	.send_msg = fake_send_msg,
	.send_ack = fake_send_ack,
};

static void send_bus_msg(const void *payload, uint32_t payload_len)
{
	struct heci_bus_msg_t *msg = (struct heci_bus_msg_t *)rx_buf;
	uint32_t total_len = sizeof(msg->hdr) + payload_len;

	zassert_true(payload_len <= HECI_MAX_PAYLOAD_SIZE);
	memset(rx_buf, 0, total_len);
	msg->hdr.fw_addr = HECI_DRIVER_ADDRESS;
	msg->hdr.host_addr = HECI_DRIVER_ADDRESS;
	msg->hdr.len = payload_len;
	msg->hdr.last_frag = 1;
	memcpy(msg->payload, payload, payload_len);
	rx_drbl = BUILD_DRBL(total_len, PROTOCOL_HECI);

	zassert_ok(send_heci_newmsg_notify(&test_heci_bsp));
	zassert_ok(k_sem_take(&ack_sem, K_MSEC(1000)));
}

static void heci_core_before(void *f)
{
	ARG_UNUSED(f);
	k_sem_reset(&ack_sem);
	rx_drbl = 0;
	tx_count = 0;
	tx_len = 0;
	memset(tx_buf, 0, sizeof(tx_buf));
	ack_count = 0;
}

ZTEST_SUITE(heci_core, NULL, NULL, heci_core_before, NULL, NULL);

ZTEST(heci_core, test_disconnect_resp_ignored_and_acked)
{
	struct heci_disconn_resp_t disconn_resp = {
		.command = HECI_BUS_MSG_CLIENT_DISCONNECT_RESP,
	};
	struct heci_version_req_t ver_req = {
		.command = HECI_BUS_MSG_VERSION_REQ,
		.major_ver = HECI_DRIVER_MAJOR_VERSION,
		.minor_ver = HECI_DRIVER_MINOR_VERSION,
	};
	const struct heci_bus_msg_t *tx_msg;
	const struct heci_version_resp_t *ver_resp;

	/*
	 * Receiving an unexpected DISCONNECT_RESP must log an error, send no
	 * bus response, and still ACK the host doorbell cleanly.
	 */
	send_bus_msg(&disconn_resp, sizeof(disconn_resp));
	zassert_equal(1, ack_count);
	zassert_equal(0, tx_count);

	/* Subsequent valid bus messages continue to be processed normally. */
	send_bus_msg(&ver_req, sizeof(ver_req));
	zassert_equal(2, ack_count);
	zassert_equal(1, tx_count);
	zassert_equal(sizeof(tx_msg->hdr) + sizeof(*ver_resp), tx_len);

	tx_msg = (const struct heci_bus_msg_t *)tx_buf;
	ver_resp = (const struct heci_version_resp_t *)tx_msg->payload;
	zassert_equal(HECI_BUS_MSG_VERSION_RESP, ver_resp->command);
	zassert_equal(1, ver_resp->supported);
}
