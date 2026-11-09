/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "bsp_helper.h"
#include "heci.h"
#include "heci_internal.h"
#include "heci_intf.h"
#include "heci_system_state.h"

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/ipm.h>
#include <zephyr/fff.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <../drivers/ipm/ipm_sedi.h>
#include <sedi_driver_ipc.h>
#include <sedi_soc_funcs.h>

DEFINE_FFF_GLOBALS;

FAKE_VOID_FUNC(PM_VNN_DRIVER_RESET, vnn_id_t);

static uint8_t test_client_fw_addr;

#define TEST_HOST_ADDR 0x11
#define TEST_RX_BUF_SIZE 512
#define TEST_LARGE_RESP_LEN 300
#define TEST_MAX_FRAG_PAYLOAD (IPC_DATA_LEN_MAX - sizeof(struct heci_hdr_t))
#define MAX_CAPTURED_TX_PKTS 16
#define MAX_QUEUED_RX_PKTS 4
#define HELPER_STACK_SIZE 1024
#define TEST_FC_SHORT_TIMEOUT_MS 10
#define TEST_THREAD_SETTLE_MS 20
#define TEST_SYNC_TIMEOUT K_SECONDS(1)
#define RX_FIFO_POISON_BYTE 0xCC

struct captured_tx_pkt {
	uint32_t drbl;
	uint32_t len;
	uint8_t buf[IPC_DATA_LEN_MAX];
};

static struct ipm_sedi_context fake_ipm_ctx;
static uint8_t shared_rx_fifo_reg[IPC_DATA_LEN_MAX];
static K_SEM_DEFINE(host_ack_sem, 0, MAX_CAPTURED_TX_PKTS);
static K_SEM_DEFINE(send_entered_sem, 0, 1);
static K_SEM_DEFINE(send_release_sem, 0, 1);

static struct {
	struct captured_tx_pkt pkts[MAX_CAPTURED_TX_PKTS];
	uint32_t vnn_reset_count_at_entry[MAX_CAPTURED_TX_PKTS];
	uint32_t vnn_reset_count_at_ack[MAX_CAPTURED_TX_PKTS];
	bool vnn_reset_irq_locked[MAX_CAPTURED_TX_PKTS];
	uint32_t vnn_irq_sample_count;
	uint32_t tx_count_at_ack[MAX_CAPTURED_TX_PKTS];
	struct captured_tx_pkt rx_queue[MAX_QUEUED_RX_PKTS];
	uint32_t rx_queue_len;
	uint32_t rx_queue_idx;
	uint32_t ack_count;
	uint32_t count;
	uint32_t call_count;
	/*
	 * -1: always succeed; 0: fail immediately; >0: succeed N times then
	 * fail
	 */
	int fail_after_n_ok;
	int fail_err;
	bool give_stale_sem_on_fail;
	bool block_next_send;
} fake_ipm_state;

static void record_vnn_driver_reset(vnn_id_t vnn_id)
{
	uint32_t idx = fake_ipm_state.vnn_irq_sample_count++;

	ARG_UNUSED(vnn_id);
	if (idx < MAX_CAPTURED_TX_PKTS) {
		fake_ipm_state.vnn_reset_irq_locked[idx] =
			!arch_cpu_irqs_are_enabled();
	}
}

static void reset_vnn_fake(void)
{
	RESET_FAKE(PM_VNN_DRIVER_RESET);
	PM_VNN_DRIVER_RESET_fake.custom_fake = record_vnn_driver_reset;
	fake_ipm_state.vnn_irq_sample_count = 0;
}

static int fake_ipm_send(const struct device *dev, int wait, uint32_t id,
			 const void *data, int size)
{
	struct ipm_sedi_context *ctx = dev->data;
	struct captured_tx_pkt *pkt;
	uint32_t call_idx = fake_ipm_state.call_count++;

	if (wait == 0) {
		return -ENOTSUP;
	}
	if (size < 0 || size > IPC_DATA_LEN_MAX || (size > 0 && data == NULL) ||
	    !(id & BIT(IPC_BUSY_BIT))) {
		return -EINVAL;
	}

	if (call_idx < MAX_CAPTURED_TX_PKTS) {
		fake_ipm_state.vnn_reset_count_at_entry[call_idx] =
			PM_VNN_DRIVER_RESET_fake.call_count;
	}

	if (fake_ipm_state.block_next_send) {
		fake_ipm_state.block_next_send = false;
		k_sem_give(&send_entered_sem);
		(void)k_sem_take(&send_release_sem, TEST_SYNC_TIMEOUT);
	}

	if (fake_ipm_state.fail_after_n_ok == 0) {
		if (fake_ipm_state.give_stale_sem_on_fail) {
			k_sem_give(&ctx->device_write_msg_sem);
		}
		return fake_ipm_state.fail_err;
	}

	if (fake_ipm_state.fail_after_n_ok > 0) {
		fake_ipm_state.fail_after_n_ok--;
	}

	if (fake_ipm_state.count >= MAX_CAPTURED_TX_PKTS) {
		return -ENOSPC;
	}

	pkt = &fake_ipm_state.pkts[fake_ipm_state.count++];
	pkt->drbl = id;
	pkt->len = (uint32_t)size;
	if (size > 0) {
		memcpy(pkt->buf, data, (size_t)size);
	}

	return 0;
}

static void fake_ipm_register_callback(const struct device *dev,
				       ipm_callback_t cb, void *user_data)
{
	struct ipm_sedi_context *ctx = dev->data;

	ctx->rx_msg_notify_cb = cb;
	ctx->rx_msg_notify_cb_data = user_data;
}

static int fake_ipm_max_data_size_get(const struct device *dev)
{
	ARG_UNUSED(dev);
	return IPC_DATA_LEN_MAX;
}

static uint32_t fake_ipm_max_id_val_get(const struct device *dev)
{
	ARG_UNUSED(dev);
	return UINT32_MAX;
}

static int fake_ipm_set_enabled(const struct device *dev, int enable)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(enable);
	return 0;
}

static void fake_ipm_complete(const struct device *dev)
{
	uint32_t ack_idx = fake_ipm_state.ack_count++;

	if (ack_idx < MAX_CAPTURED_TX_PKTS) {
		fake_ipm_state.tx_count_at_ack[ack_idx] = fake_ipm_state.count;
		fake_ipm_state.vnn_reset_count_at_ack[ack_idx] =
			PM_VNN_DRIVER_RESET_fake.call_count;
	}

	/*
	 * Simulate hardware unmasking AGENT2ISH_DB as soon as HOST2ISH_DRBL is
	 * ACKed: poison the single unbuffered RX mailbox immediately, and if
	 * the host has a queued message waiting, deliver it right away.
	 */
	memset(shared_rx_fifo_reg, RX_FIFO_POISON_BYTE,
	       sizeof(shared_rx_fifo_reg));

	if (fake_ipm_state.rx_queue_idx < fake_ipm_state.rx_queue_len) {
		const struct captured_tx_pkt *next_rx =
			&fake_ipm_state.rx_queue[fake_ipm_state.rx_queue_idx++];

		memcpy(shared_rx_fifo_reg, next_rx->buf, next_rx->len);
		fake_ipm_ctx.rx_msg_notify_cb(
			dev, fake_ipm_ctx.rx_msg_notify_cb_data, next_rx->drbl,
			shared_rx_fifo_reg);
	}

	k_sem_give(&host_ack_sem);
}

static int fake_ipm_init(const struct device *dev)
{
	struct ipm_sedi_context *ctx = dev->data;

	k_sem_init(&ctx->device_write_msg_sem, 0, 1);
	k_mutex_init(&ctx->device_write_lock);
	ctx->status = 0;
	return 0;
}

static DEVICE_API(ipm, fake_ipm_api) = {
	.send = fake_ipm_send,
	.register_callback = fake_ipm_register_callback,
	.max_data_size_get = fake_ipm_max_data_size_get,
	.max_id_val_get = fake_ipm_max_id_val_get,
	.set_enabled = fake_ipm_set_enabled,
	.complete = fake_ipm_complete,
};

DEVICE_DT_DEFINE(DT_NODELABEL(ipmhost), fake_ipm_init, NULL, &fake_ipm_ctx,
		 NULL, POST_KERNEL, CONFIG_KERNEL_INIT_PRIORITY_DEVICE,
		 &fake_ipm_api);

static uint8_t test_rx_buf[TEST_RX_BUF_SIZE];
static struct heci_rx_msg_t test_rx_msg = {
	.buffer = test_rx_buf,
};
static uint32_t last_client_event;
static uint32_t client_event_count;

static void test_client_event_cb(uint32_t event, void *arg)
{
	ARG_UNUSED(arg);
	last_client_event = event;
	client_event_count++;
}

static void reset_tx_capture(void)
{
	memset(&fake_ipm_state, 0, sizeof(fake_ipm_state));
	fake_ipm_state.fail_after_n_ok = -1;
	fake_ipm_state.fail_err = -ETIMEDOUT;
}

static uint32_t build_heci_rx_frame(uint8_t *dst_frame, uint8_t host_addr,
				    uint8_t fw_addr, bool last_frag,
				    const void *payload, uint32_t payload_len)
{
	struct heci_bus_msg_t *msg = (struct heci_bus_msg_t *)dst_frame;
	uint32_t total_len = sizeof(struct heci_hdr_t) + payload_len;

	zassert_true(total_len <= IPC_DATA_LEN_MAX);
	memset(dst_frame, 0, IPC_DATA_LEN_MAX);

	msg->hdr.fw_addr = fw_addr;
	msg->hdr.host_addr = host_addr;
	msg->hdr.len = payload_len;
	msg->hdr.last_frag = last_frag ? 1 : 0;
	if (payload != NULL && payload_len > 0) {
		memcpy(msg->payload, payload, payload_len);
	}

	return BUILD_DRBL(total_len, PROTOCOL_HECI);
}

static void queue_host_heci_msg_on_ack(uint8_t host_addr, uint8_t fw_addr,
				       bool last_frag, const void *payload,
				       uint32_t payload_len)
{
	struct captured_tx_pkt *slot;

	zassert_true(fake_ipm_state.rx_queue_len < MAX_QUEUED_RX_PKTS);
	slot = &fake_ipm_state.rx_queue[fake_ipm_state.rx_queue_len++];
	slot->len = sizeof(struct heci_hdr_t) + payload_len;
	slot->drbl = build_heci_rx_frame(slot->buf, host_addr, fw_addr,
					 last_frag, payload, payload_len);
}

static void inject_host_heci_msg(uint8_t host_addr, uint8_t fw_addr,
				 bool last_frag, const void *payload,
				 uint32_t payload_len)
{
	const struct device *ipm_dev = DEVICE_DT_GET(DT_NODELABEL(ipmhost));
	uint32_t drbl = build_heci_rx_frame(shared_rx_fifo_reg, host_addr,
					    fw_addr, last_frag, payload,
					    payload_len);

	zassert_not_null(fake_ipm_ctx.rx_msg_notify_cb);

	k_sem_reset(&host_ack_sem);
	fake_ipm_ctx.rx_msg_notify_cb(ipm_dev,
				      fake_ipm_ctx.rx_msg_notify_cb_data, drbl,
				      shared_rx_fifo_reg);
	zassert_ok(k_sem_take(&host_ack_sem, TEST_SYNC_TIMEOUT));
}

static void inject_host_resume_status(void)
{
	struct ss_status resume_msg = {
		.hdr = {
			.cmd = SYSTEM_STATE_STATUS,
			.cmd_status = 0,
		},
		.supported_states = SUSPEND_STATE_BIT,
		.states_status = 0,
	};

	inject_host_heci_msg(0, HECI_SYSTEM_STATE_CLIENT_ADDR, true,
			     &resume_msg, sizeof(resume_msg));
}

static void inject_host_flow_control(uint8_t fw_addr, uint8_t host_addr,
				     uint8_t packets)
{
	struct heci_flow_ctrl_t fc = {
		.command = HECI_BUS_MSG_FLOW_CONTROL,
		.fw_addr = fw_addr,
		.host_addr = host_addr,
		.number_of_packets = packets,
		.reserved = 0,
	};

	inject_host_heci_msg(HECI_DRIVER_ADDRESS, HECI_DRIVER_ADDRESS, true,
			     &fc, sizeof(fc));
}

static uint32_t connect_test_client(void)
{
	struct heci_conn_req_t conn_req = {
		.command = HECI_BUS_MSG_CLIENT_CONNECT_REQ,
		.fw_addr = test_client_fw_addr,
		.host_addr = TEST_HOST_ADDR,
		.reserved = 0,
	};
	uint32_t conn_id;

	client_event_count = 0;
	inject_host_heci_msg(HECI_DRIVER_ADDRESS, HECI_DRIVER_ADDRESS, true,
			     &conn_req, sizeof(conn_req));

	zassert_equal(1, client_event_count);
	zassert_equal(HECI_EVENT_NEW_MSG, last_client_event);
	zassert_equal(HECI_CONNECT, test_rx_msg.type);

	conn_id = test_rx_msg.connection_id;
	zassert_true(heci_send_flow_control(conn_id));
	reset_tx_capture();

	return conn_id;
}

static void assert_tx_client_pkt(uint32_t pkt_idx, uint8_t fw_addr,
				 uint8_t host_addr, bool last_frag,
				 const void *expected_payload,
				 uint32_t expected_len)
{
	const struct captured_tx_pkt *pkt;
	const struct heci_bus_msg_t *msg;
	uint32_t total_len = sizeof(struct heci_hdr_t) + expected_len;

	zassert_true(pkt_idx < fake_ipm_state.count);
	pkt = &fake_ipm_state.pkts[pkt_idx];
	msg = (const struct heci_bus_msg_t *)pkt->buf;

	zassert_equal(total_len, pkt->len);
	zassert_equal(BUILD_DRBL(total_len, PROTOCOL_HECI), pkt->drbl);
	zassert_equal(fw_addr, msg->hdr.fw_addr);
	zassert_equal(host_addr, msg->hdr.host_addr);
	zassert_equal(last_frag ? 1 : 0, msg->hdr.last_frag);
	zassert_equal(expected_len, msg->hdr.len);
	zassert_mem_equal(msg->payload, expected_payload, expected_len);
}

static void assert_tx_fc_pkt(uint32_t pkt_idx, uint8_t fw_addr,
			     uint8_t host_addr, uint8_t expected_packets)
{
	const struct captured_tx_pkt *pkt;
	const struct heci_bus_msg_t *msg;
	const struct heci_flow_ctrl_t *fc;
	uint32_t total_len =
		sizeof(struct heci_hdr_t) + sizeof(struct heci_flow_ctrl_t);

	zassert_true(pkt_idx < fake_ipm_state.count);
	pkt = &fake_ipm_state.pkts[pkt_idx];
	msg = (const struct heci_bus_msg_t *)pkt->buf;
	fc = (const struct heci_flow_ctrl_t *)msg->payload;

	zassert_equal(total_len, pkt->len);
	zassert_equal(BUILD_DRBL(total_len, PROTOCOL_HECI), pkt->drbl);
	zassert_equal(HECI_DRIVER_ADDRESS, msg->hdr.fw_addr);
	zassert_equal(HECI_DRIVER_ADDRESS, msg->hdr.host_addr);
	zassert_equal(1, msg->hdr.last_frag);
	zassert_equal(sizeof(*fc), msg->hdr.len);
	zassert_equal(HECI_BUS_MSG_FLOW_CONTROL, fc->command);
	zassert_equal(fw_addr, fc->fw_addr);
	zassert_equal(host_addr, fc->host_addr);
	zassert_equal(expected_packets, fc->number_of_packets);
}

static void *host_service_suite_setup(void)
{
	struct heci_client_t client = {
		.protocol_id = { 0x12345678,
				 0x9abc,
				 0xdef0,
				 { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
				   0x88 } },
		.max_msg_size = TEST_RX_BUF_SIZE,
		.protocol_ver = 1,
		.max_n_of_connections = 1,
		.rx_buffer_len = TEST_RX_BUF_SIZE,
		.rx_msg = &test_rx_msg,
		.event_cb = test_client_event_cb,
	};
	struct heci_host_enum_req_t enum_req = {
		.command = HECI_BUS_MSG_HOST_ENUM_REQ,
		.client_req_bits = 1,
	};

	/* Yield once so host_service_thread completes heci_init(). */
	k_yield();

	reset_tx_capture();
	if (test_client_fw_addr == 0) {
		zassert_ok(heci_register(&client));
		for (int i = 0; i < HECI_MAX_NUM_OF_CLIENTS; i++) {
			if (heci_dev.clients[i].properties.rx_msg ==
			    &test_rx_msg) {
				test_client_fw_addr =
					heci_dev.clients[i].client_addr;
				break;
			}
		}
	}
	zassert_true(test_client_fw_addr >= HECI_FIXED_CLIENT_NUM);

	inject_host_heci_msg(HECI_DRIVER_ADDRESS, HECI_DRIVER_ADDRESS, true,
			     &enum_req, sizeof(enum_req));
	reset_tx_capture();

	return NULL;
}

static void host_service_before(void *fixture)
{
	ARG_UNUSED(fixture);

	reset_tx_capture();
	heci_reset();
	for (uint32_t i = 0; i < HECI_MAX_NUM_OF_CONNECTIONS; i++) {
		if (heci_dev.connections[i].state &
		    HECI_CONN_STATE_DISCONNECTING) {
			(void)heci_complete_disconnect(i);
		}
	}
	test_rx_msg.msg_lock = MSG_UNLOCKED;
	test_rx_msg.length = 0;
	last_client_event = 0;
	client_event_count = 0;
	k_sem_reset(&fake_ipm_ctx.device_write_msg_sem);
	k_sem_reset(&send_entered_sem);
	k_sem_reset(&send_release_sem);

	reset_vnn_fake();
}

static K_THREAD_STACK_DEFINE(helper_stack_a, HELPER_STACK_SIZE);
static K_THREAD_STACK_DEFINE(helper_stack_b, HELPER_STACK_SIZE);
static struct k_thread helper_thread_a;
static struct k_thread helper_thread_b;
static bool helper_a_active;
static bool helper_b_active;

static void host_service_after(void *fixture)
{
	ARG_UNUSED(fixture);

	fake_ipm_state.block_next_send = false;
	k_sem_give(&send_release_sem);
	if (helper_a_active) {
		(void)k_thread_join(&helper_thread_a, TEST_SYNC_TIMEOUT);
		helper_a_active = false;
	}
	if (helper_b_active) {
		(void)k_thread_join(&helper_thread_b, TEST_SYNC_TIMEOUT);
		helper_b_active = false;
	}
}

ZTEST(host_service, test_ipm_vnn_reset_and_stale_sem_cleanup)
{
	const struct device *ipm_dev = DEVICE_DT_GET(DT_NODELABEL(ipmhost));
	struct heci_version_req_t ver_req = {
		.command = HECI_BUS_MSG_VERSION_REQ,
		.major_ver = HECI_DRIVER_MAJOR_VERSION,
		.minor_ver = HECI_DRIVER_MINOR_VERSION,
	};
	uint32_t null_msg_drbl =
		BUILD_DRBL(sizeof(struct heci_hdr_t), PROTOCOL_HECI);

	/*
	 * 1. Successful inbound + outbound exchange:
	 *    send_host_msg() resets VNN_ID_IPC_HOST_W and ack_host() ->
	 *    send_host_ack() resets VNN_ID_IPC_HOST_R.
	 */
	inject_host_heci_msg(HECI_DRIVER_ADDRESS, HECI_DRIVER_ADDRESS, true,
			     &ver_req, sizeof(ver_req));

	zassert_equal(1, fake_ipm_state.count);
	zassert_equal(2, PM_VNN_DRIVER_RESET_fake.call_count);
	zassert_equal(VNN_ID_IPC_HOST_W,
		      PM_VNN_DRIVER_RESET_fake.arg0_history[0]);
	zassert_equal(VNN_ID_IPC_HOST_R,
		      PM_VNN_DRIVER_RESET_fake.arg0_history[1]);
	/*
	 * Verify send_host_ack() runs PM_VNN_DRIVER_RESET(VNN_ID_IPC_HOST_R)
	 * strictly after ipm_complete() and while IRQs are locked.
	 */
	zassert_equal(1, fake_ipm_state.vnn_reset_count_at_ack[0]);
	zassert_false(fake_ipm_state.vnn_reset_irq_locked[0]);
	zassert_true(fake_ipm_state.vnn_reset_irq_locked[1]);

	/*
	 * 2. Outbound ipm_send() timeout leaving a stale semaphore token in
	 *    device_write_msg_sem: send_host_msg() must reset both the stale
	 *    semaphore token and VNN_ID_IPC_HOST_W.
	 */
	reset_vnn_fake();
	fake_ipm_state.fail_after_n_ok = 0;
	fake_ipm_state.fail_err = -ETIMEDOUT;
	fake_ipm_state.give_stale_sem_on_fail = true;

	zassert_false(heci_send_proto_msg(
		HECI_DRIVER_ADDRESS, HECI_DRIVER_ADDRESS, true,
		(uint8_t *)&ver_req, sizeof(ver_req)));
	zassert_equal(0, k_sem_count_get(&fake_ipm_ctx.device_write_msg_sem));
	zassert_equal(1, PM_VNN_DRIVER_RESET_fake.call_count);
	zassert_equal(VNN_ID_IPC_HOST_W, PM_VNN_DRIVER_RESET_fake.arg0_val);
	zassert_false(fake_ipm_state.vnn_reset_irq_locked[0]);

	/*
	 * 3. Inbound notification with NULL payload fails read_host_msg()
	 *    cleanly while still ACKing the host and resetting
	 *    VNN_ID_IPC_HOST_R under irq_lock().
	 */
	reset_vnn_fake();
	fake_ipm_state.ack_count = 0;
	k_sem_reset(&host_ack_sem);
	fake_ipm_ctx.rx_msg_notify_cb(ipm_dev,
				      fake_ipm_ctx.rx_msg_notify_cb_data,
				      null_msg_drbl, NULL);
	zassert_ok(k_sem_take(&host_ack_sem, TEST_SYNC_TIMEOUT));
	zassert_equal(0, fake_ipm_state.vnn_reset_count_at_ack[0]);
	zassert_equal(1, PM_VNN_DRIVER_RESET_fake.call_count);
	zassert_equal(VNN_ID_IPC_HOST_R, PM_VNN_DRIVER_RESET_fake.arg0_val);
	zassert_true(fake_ipm_state.vnn_reset_irq_locked[0]);

	/* 4. set_ready(0) is a safe no-op. */
	zassert_not_null(host_intf);
	host_intf->set_ready(0);
}

struct sender_thread_state {
	atomic_t started;
	atomic_t done;
	int ret;
	uint8_t payload;
};

static void concurrent_sender_entry(void *p1, void *p2, void *p3)
{
	struct sender_thread_state *st = p1;
	uint32_t drbl = BUILD_DRBL(sizeof(st->payload), PROTOCOL_HECI);

	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	atomic_set(&st->started, 1);
	st->ret = host_intf->send_msg(drbl, &st->payload, sizeof(st->payload));
	atomic_set(&st->done, 1);
}

ZTEST(host_service, test_ipm_send_mutex_serialization)
{
	static struct sender_thread_state sender_a;
	static struct sender_thread_state sender_b;

	sender_a = (struct sender_thread_state){
		.started = ATOMIC_INIT(0),
		.done = ATOMIC_INIT(0),
		.ret = -1,
		.payload = 0xAA,
	};
	sender_b = (struct sender_thread_state){
		.started = ATOMIC_INIT(0),
		.done = ATOMIC_INIT(0),
		.ret = -1,
		.payload = 0x55,
	};

	fake_ipm_state.block_next_send = true;

	helper_a_active = true;
	k_thread_create(&helper_thread_a, helper_stack_a,
			K_THREAD_STACK_SIZEOF(helper_stack_a),
			concurrent_sender_entry, &sender_a, NULL, NULL,
			K_PRIO_PREEMPT(1), 0, K_NO_WAIT);

	/*
	 * Wait until sender A is blocked inside fake_ipm_send() holding
	 * host_write_lock.
	 */
	zassert_ok(k_sem_take(&send_entered_sem, TEST_SYNC_TIMEOUT));
	zassert_equal(1, atomic_get(&sender_a.started));
	zassert_equal(0, atomic_get(&sender_a.done));
	zassert_equal(1, fake_ipm_state.call_count);
	zassert_equal(0, PM_VNN_DRIVER_RESET_fake.call_count);

	/*
	 * Start sender B while sender A still holds host_write_lock.
	 * Sender B must block on host_write_lock before entering ipm_send().
	 */
	helper_b_active = true;
	k_thread_create(&helper_thread_b, helper_stack_b,
			K_THREAD_STACK_SIZEOF(helper_stack_b),
			concurrent_sender_entry, &sender_b, NULL, NULL,
			K_PRIO_PREEMPT(1), 0, K_NO_WAIT);
	k_sleep(K_MSEC(TEST_THREAD_SETTLE_MS));

	zassert_equal(1, atomic_get(&sender_b.started));
	zassert_equal(0, atomic_get(&sender_b.done));
	zassert_equal(1, fake_ipm_state.call_count);

	/*
	 * Release sender A and verify sender A completes PM_VNN_DRIVER_RESET()
	 * before sender B enters fake_ipm_send().
	 */
	k_sem_give(&send_release_sem);
	zassert_ok(k_thread_join(&helper_thread_a, TEST_SYNC_TIMEOUT));
	helper_a_active = false;
	zassert_ok(k_thread_join(&helper_thread_b, TEST_SYNC_TIMEOUT));
	helper_b_active = false;

	zassert_equal(1, atomic_get(&sender_a.done));
	zassert_equal(1, atomic_get(&sender_b.done));
	zassert_ok(sender_a.ret);
	zassert_ok(sender_b.ret);
	zassert_equal(2, fake_ipm_state.call_count);
	zassert_equal(2, PM_VNN_DRIVER_RESET_fake.call_count);
	zassert_equal(0, fake_ipm_state.vnn_reset_count_at_entry[0]);
	zassert_equal(1, fake_ipm_state.vnn_reset_count_at_entry[1]);
	zassert_equal(2, fake_ipm_state.count);
	zassert_equal(0xAA, fake_ipm_state.pkts[0].buf[0]);
	zassert_equal(0x55, fake_ipm_state.pkts[1].buf[0]);
}

ZTEST(host_service, test_heci_blocking_send_deferred_retry_and_rx_fc_order)
{
	static const uint8_t req_payload[] = { 0x10, 0x20, 0x30, 0x40 };
	static const uint8_t resp_payload[] = { 0xDE, 0xAD, 0xBE, 0xEF, 0x5A };
	struct mrd_t resp_mrd = {
		.next = NULL,
		.buf = resp_payload,
		.len = sizeof(resp_payload),
	};
	uint32_t conn_id = connect_test_client();

	/* Grant 1 TX buffer credit from host and send a client request. */
	inject_host_flow_control(test_client_fw_addr, TEST_HOST_ADDR, 1);
	inject_host_heci_msg(TEST_HOST_ADDR, test_client_fw_addr, true,
			     req_payload, sizeof(req_payload));
	zassert_equal(HECI_REQUEST, test_rx_msg.type);
	zassert_equal(sizeof(req_payload), test_rx_msg.length);
	zassert_mem_equal(test_rx_msg.buffer, req_payload, sizeof(req_payload));

	/*
	 * Simulate AP s2idle entry: outbound ipm_send() times out.
	 * Blocking heci_send() fails and records pending_resp_buf/len;
	 * heci_send_flow_control() defers RX flow control without transmitting
	 * FC ahead of the pending response.
	 */
	reset_tx_capture();
	fake_ipm_state.fail_after_n_ok = 0;
	fake_ipm_state.fail_err = -ETIMEDOUT;

	zassert_false(heci_send(conn_id, &resp_mrd));
	zassert_equal(1, fake_ipm_state.call_count);
	zassert_equal(1, heci_dev.connections[conn_id].host_buffers);
	zassert_false(heci_send_flow_control(conn_id));
	/*
	 * Flow control must not attempt ipm_send while response is still
	 * pending.
	 */
	zassert_equal(1, fake_ipm_state.call_count);

	/*
	 * Simulate AP resume: re-enable IPC and inject SYSTEM_STATE_STATUS.
	 * Verify response is flushed first, followed immediately by RX FC.
	 */
	reset_tx_capture();
	inject_host_resume_status();

	zassert_equal(2, fake_ipm_state.count);
	zassert_equal(0, heci_dev.connections[conn_id].host_buffers);

	assert_tx_client_pkt(0, test_client_fw_addr, TEST_HOST_ADDR, true,
			     resp_payload, sizeof(resp_payload));
	assert_tx_fc_pkt(1, test_client_fw_addr, TEST_HOST_ADDR, 1);

	/*
	 * Subsequent host message must not re-send already flushed transfers.
	 */
	reset_tx_capture();
	inject_host_resume_status();
	zassert_equal(0, fake_ipm_state.count);
}

ZTEST(host_service, test_heci_flow_control_only_deferred_retry)
{
	static const uint8_t req_payload[] = { 0x01, 0x02 };
	static const uint8_t resp_payload[] = { 0x99, 0x88, 0x77 };
	struct mrd_t resp_mrd = {
		.next = NULL,
		.buf = resp_payload,
		.len = sizeof(resp_payload),
	};
	uint32_t conn_id = connect_test_client();

	inject_host_flow_control(test_client_fw_addr, TEST_HOST_ADDR, 1);
	inject_host_heci_msg(TEST_HOST_ADDR, test_client_fw_addr, true,
			     req_payload, sizeof(req_payload));

	/*
	 * 1. Response succeeds right before AP suspends (1st ipm_send OK),
	 *    then heci_send_flow_control() times out (2nd ipm_send fails).
	 */
	reset_tx_capture();
	fake_ipm_state.fail_after_n_ok = 1;
	fake_ipm_state.fail_err = -ETIMEDOUT;

	zassert_true(heci_send(conn_id, &resp_mrd));
	zassert_equal(1, fake_ipm_state.count);
	assert_tx_client_pkt(0, test_client_fw_addr, TEST_HOST_ADDR, true,
			     resp_payload, sizeof(resp_payload));
	zassert_false(heci_send_flow_control(conn_id));

	/* On resume, only the deferred RX flow control message is sent. */
	reset_tx_capture();
	inject_host_resume_status();

	zassert_equal(1, fake_ipm_state.count);
	assert_tx_fc_pkt(0, test_client_fw_addr, TEST_HOST_ADDR, 1);

	/*
	 * 2. Split retry inside heci_retry_pending_transfers(): both response
	 *    and RX FC are deferred, then on 1st resume the response retry
	 *    succeeds while RX FC retry times out; 2nd resume must retry only
	 *    RX FC without duplicating the response.
	 */
	inject_host_flow_control(test_client_fw_addr, TEST_HOST_ADDR, 1);
	fake_ipm_state.fail_after_n_ok = 0;
	fake_ipm_state.fail_err = -ETIMEDOUT;
	zassert_false(heci_send(conn_id, &resp_mrd));
	zassert_false(heci_send_flow_control(conn_id));

	reset_tx_capture();
	fake_ipm_state.fail_after_n_ok = 1;
	fake_ipm_state.fail_err = -ETIMEDOUT;
	inject_host_resume_status();

	zassert_equal(1, fake_ipm_state.count);
	zassert_equal(2, fake_ipm_state.call_count);
	zassert_equal(0, heci_dev.connections[conn_id].host_buffers);
	assert_tx_client_pkt(0, test_client_fw_addr, TEST_HOST_ADDR, true,
			     resp_payload, sizeof(resp_payload));

	reset_tx_capture();
	inject_host_resume_status();

	zassert_equal(1, fake_ipm_state.count);
	assert_tx_fc_pkt(0, test_client_fw_addr, TEST_HOST_ADDR, 1);
}

ZTEST(host_service, test_heci_retry_after_flow_control_replenishes_credit)
{
	static const uint8_t resp_payload[] = { 0xCA, 0xFE, 0xBA, 0xBE };
	static const uint8_t mkbp_payload[] = { 0xEE };
	struct mrd_t resp_mrd = {
		.next = NULL,
		.buf = resp_payload,
		.len = sizeof(resp_payload),
	};
	struct mrd_t mkbp_mrd = {
		.next = NULL,
		.buf = mkbp_payload,
		.len = sizeof(mkbp_payload),
	};
	uint32_t conn_id = connect_test_client();

	/*
	 * Grant 1 credit, then fail blocking send so response + FC are pending.
	 */
	inject_host_flow_control(test_client_fw_addr, TEST_HOST_ADDR, 1);

	fake_ipm_state.fail_after_n_ok = 0;
	fake_ipm_state.fail_err = -ETIMEDOUT;
	zassert_false(heci_send(conn_id, &resp_mrd));
	zassert_false(heci_send_flow_control(conn_id));

	/*
	 * Consume the single host_buffers credit via a non-blocking MKBP event
	 * (simulating the MKBP retry timer firing as the AP wakes), leaving
	 * host_buffers == 0 while pending_resp_buf and rx_fc_pending remain
	 * queued.
	 */
	reset_tx_capture();
	zassert_true(heci_send_nowait(conn_id, &mkbp_mrd));
	zassert_equal(0, heci_dev.connections[conn_id].host_buffers);

	/* Without host_buffers, SYSTEM_STATE_STATUS must not transmit yet. */
	reset_tx_capture();
	inject_host_resume_status();
	zassert_equal(0, fake_ipm_state.count);

	/*
	 * Now host sends HECI_BUS_MSG_FLOW_CONTROL replenishing host_buffers
	 * from 0 -> 1. The post-process retry in heci_handler() must flush
	 * both the deferred response and deferred RX FC immediately.
	 */
	reset_tx_capture();
	inject_host_flow_control(test_client_fw_addr, TEST_HOST_ADDR, 1);

	zassert_equal(2, fake_ipm_state.count);
	zassert_equal(0, heci_dev.connections[conn_id].host_buffers);

	assert_tx_client_pkt(0, test_client_fw_addr, TEST_HOST_ADDR, true,
			     resp_payload, sizeof(resp_payload));
	assert_tx_fc_pkt(1, test_client_fw_addr, TEST_HOST_ADDR, 1);
}

ZTEST(host_service, test_heci_multi_fragment_partial_send_retry)
{
	static uint8_t large_resp[TEST_LARGE_RESP_LEN];
	struct mrd_t resp_mrd = {
		.next = NULL,
		.buf = large_resp,
		.len = sizeof(large_resp),
	};
	const uint32_t frag3_offset = 2 * TEST_MAX_FRAG_PAYLOAD;
	const uint32_t frag3_len = sizeof(large_resp) - frag3_offset;
	uint32_t conn_id = connect_test_client();

	for (size_t i = 0; i < sizeof(large_resp); i++) {
		large_resp[i] = (uint8_t)(((i * 7U) + (i >> 8) + 3U) & 0xFFU);
	}

	inject_host_flow_control(test_client_fw_addr, TEST_HOST_ADDR, 1);

	/*
	 * 1. Initial heci_send() of 300-byte response (124 + 124 + 52 bytes):
	 *    Fragment 1 (124 bytes) succeeds, Fragment 2 times out.
	 */
	reset_tx_capture();
	fake_ipm_state.fail_after_n_ok = 1;
	fake_ipm_state.fail_err = -ETIMEDOUT;

	zassert_false(heci_send(conn_id, &resp_mrd));
	zassert_false(heci_send_flow_control(conn_id));
	zassert_equal(1, fake_ipm_state.count);
	zassert_equal(1, heci_dev.connections[conn_id].host_buffers);
	assert_tx_client_pkt(0, test_client_fw_addr, TEST_HOST_ADDR, false,
			     large_resp, TEST_MAX_FRAG_PAYLOAD);

	/*
	 * 2. First resume retry makes partial progress: Fragment 2 (124 bytes
	 *    at offset 124) succeeds, then Fragment 3 times out. Verify
	 *    pending_resp_buf/len advance without sending RX FC prematurely.
	 */
	reset_tx_capture();
	fake_ipm_state.fail_after_n_ok = 1;
	fake_ipm_state.fail_err = -ETIMEDOUT;

	inject_host_resume_status();

	zassert_equal(1, fake_ipm_state.count);
	zassert_equal(1, heci_dev.connections[conn_id].host_buffers);
	assert_tx_client_pkt(0, test_client_fw_addr, TEST_HOST_ADDR, false,
			     large_resp + TEST_MAX_FRAG_PAYLOAD,
			     TEST_MAX_FRAG_PAYLOAD);

	/*
	 * 3. Second resume retry completes Fragment 3 (52 bytes at offset 248,
	 *    last_frag = 1), consumes the TX credit, and sends deferred RX FC.
	 */
	reset_tx_capture();
	inject_host_resume_status();

	zassert_equal(2, fake_ipm_state.count);
	zassert_equal(0, heci_dev.connections[conn_id].host_buffers);
	assert_tx_client_pkt(0, test_client_fw_addr, TEST_HOST_ADDR, true,
			     large_resp + frag3_offset, frag3_len);
	assert_tx_fc_pkt(1, test_client_fw_addr, TEST_HOST_ADDR, 1);
}

ZTEST(host_service, test_heci_mkbp_nowait_not_deferred)
{
	static const uint8_t mkbp_payload[] = { 0xE1, 0xE2, 0xE3 };
	struct mrd_t mkbp_mrd = {
		.next = NULL,
		.buf = mkbp_payload,
		.len = sizeof(mkbp_payload),
	};
	uint32_t conn_id = connect_test_client();

	/*
	 * 1. With host_buffers == 0, both non-blocking heci_send_nowait() and
	 *    a timed-out blocking heci_send_timeout() fail without touching
	 *    ipm_send() or queueing a deferred retry.
	 */
	zassert_false(heci_send_nowait(conn_id, &mkbp_mrd));
	zassert_equal(0, fake_ipm_state.call_count);
	zassert_false(heci_send_timeout(conn_id, &mkbp_mrd,
					K_MSEC(TEST_FC_SHORT_TIMEOUT_MS)));
	zassert_equal(0, fake_ipm_state.call_count);

	reset_tx_capture();
	inject_host_resume_status();
	zassert_equal(0, fake_ipm_state.count);

	/*
	 * 2. With host_buffers == 1, non-blocking heci_send_nowait()
	 * (K_NO_WAIT) is used by MKBP events which have their own retry logic
	 * in common/mkbp_event.c, so HECI must not queue a duplicate retry.
	 */
	inject_host_flow_control(test_client_fw_addr, TEST_HOST_ADDR, 1);
	reset_tx_capture();
	fake_ipm_state.fail_after_n_ok = 0;
	fake_ipm_state.fail_err = -ETIMEDOUT;
	zassert_false(heci_send_nowait(conn_id, &mkbp_mrd));
	zassert_equal(1, fake_ipm_state.call_count);
	zassert_equal(1, heci_dev.connections[conn_id].host_buffers);

	reset_tx_capture();
	inject_host_resume_status();
	zassert_equal(0, fake_ipm_state.count);

	/* 3. Subsequent heci_send_nowait() succeeds once IPC is restored. */
	zassert_true(heci_send_nowait(conn_id, &mkbp_mrd));
	zassert_equal(1, fake_ipm_state.count);
	zassert_equal(0, heci_dev.connections[conn_id].host_buffers);
}

ZTEST(host_service, test_heci_reset_and_disconnect_clear_pending_transfers)
{
	static const uint8_t stale_payload[] = { 0xBA, 0xAD, 0xF0, 0x0D };
	static const uint8_t fresh_req[] = { 0x42, 0x43 };
	struct mrd_t stale_mrd = {
		.next = NULL,
		.buf = stale_payload,
		.len = sizeof(stale_payload),
	};
	struct heci_reset_req_t reset_req = {
		.command = HECI_BUS_MSG_RESET_REQ,
		.fw_addr = test_client_fw_addr,
		.host_addr = TEST_HOST_ADDR,
	};
	struct heci_disconn_req_t disconn_req = {
		.command = HECI_BUS_MSG_CLIENT_DISCONNECT_REQ,
		.fw_addr = test_client_fw_addr,
		.host_addr = TEST_HOST_ADDR,
	};
	uint8_t unexpected_disconn_resp = HECI_BUS_MSG_CLIENT_DISCONNECT_RESP;
	uint32_t conn_id = connect_test_client();

	/* 1. RESET_REQ clears pending response + RX FC and sends RESET_RESP. */
	inject_host_flow_control(test_client_fw_addr, TEST_HOST_ADDR, 1);
	fake_ipm_state.fail_after_n_ok = 0;
	fake_ipm_state.fail_err = -ETIMEDOUT;
	zassert_false(heci_send(conn_id, &stale_mrd));
	zassert_false(heci_send_flow_control(conn_id));

	reset_tx_capture();
	inject_host_heci_msg(HECI_DRIVER_ADDRESS, HECI_DRIVER_ADDRESS, true,
			     &reset_req, sizeof(reset_req));
	zassert_equal(1, fake_ipm_state.count);
	const struct heci_bus_msg_t *reset_resp_msg =
		(const struct heci_bus_msg_t *)fake_ipm_state.pkts[0].buf;
	zassert_equal(HECI_BUS_MSG_RESET_RESP, reset_resp_msg->payload[0]);

	reset_tx_capture();
	inject_host_flow_control(test_client_fw_addr, TEST_HOST_ADDR, 1);
	zassert_equal(0, fake_ipm_state.count);

	/*
	 * 2. A newly arriving client request clears any stale pending response
	 *    (even while host_buffers == 1) so it cannot be delivered as a
	 *    mismatched reply to the new request.
	 */
	fake_ipm_state.fail_after_n_ok = 0;
	zassert_false(heci_send(conn_id, &stale_mrd));
	zassert_false(heci_send_flow_control(conn_id));
	zassert_equal(1, heci_dev.connections[conn_id].host_buffers);

	reset_tx_capture();
	inject_host_heci_msg(TEST_HOST_ADDR, test_client_fw_addr, true,
			     fresh_req, sizeof(fresh_req));
	zassert_equal(0, fake_ipm_state.count);
	inject_host_flow_control(test_client_fw_addr, TEST_HOST_ADDR, 1);
	zassert_equal(0, fake_ipm_state.count);
	zassert_true(heci_send_flow_control(conn_id));
	reset_tx_capture();

	/*
	 * 3. DISCONNECT_REQ clears pending state without leaking stale packets,
	 *    and heci_complete_disconnect() sends CLIENT_DISCONNECT_RESP.
	 */
	fake_ipm_state.fail_after_n_ok = 0;
	zassert_false(heci_send(conn_id, &stale_mrd));
	zassert_false(heci_send_flow_control(conn_id));

	reset_tx_capture();
	inject_host_heci_msg(HECI_DRIVER_ADDRESS, HECI_DRIVER_ADDRESS, true,
			     &disconn_req, sizeof(disconn_req));
	zassert_equal(0, fake_ipm_state.count);
	zassert_ok(heci_complete_disconnect(conn_id));

	zassert_equal(1, fake_ipm_state.count);
	const struct heci_bus_msg_t *disconn_resp_msg =
		(const struct heci_bus_msg_t *)fake_ipm_state.pkts[0].buf;
	zassert_equal(HECI_BUS_MSG_CLIENT_DISCONNECT_RESP,
		      disconn_resp_msg->payload[0]);

	/*
	 * 4. Flow control on a closed connection returns false without sending.
	 */
	reset_tx_capture();
	zassert_false(heci_send_flow_control(conn_id));
	zassert_equal(0, fake_ipm_state.count);

	/* 5. Unexpected DISCONNECT_RESP bus message is ignored cleanly. */
	inject_host_heci_msg(HECI_DRIVER_ADDRESS, HECI_DRIVER_ADDRESS, true,
			     &unexpected_disconn_resp,
			     sizeof(unexpected_disconn_resp));
	zassert_equal(0, fake_ipm_state.count);
}

struct mkbp_blocker_args {
	uint32_t conn_id;
	struct mrd_t *mrd;
	bool ok;
};

static void mkbp_blocker_entry(void *p1, void *p2, void *p3)
{
	struct mkbp_blocker_args *args = p1;

	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	args->ok = heci_send_nowait(args->conn_id, args->mrd);
}

ZTEST(host_service, test_heci_ack_host_deferred_until_processing_complete)
{
	const struct device *ipm_dev = DEVICE_DT_GET(DT_NODELABEL(ipmhost));
	static const uint8_t deferred_resp[] = { 0xA1, 0xA2, 0xA3 };
	static const uint8_t mkbp_payload[] = { 0xE9 };
	static const uint8_t burst_req[] = { 0x71, 0x72, 0x73, 0x74 };
	struct mrd_t deferred_mrd = {
		.next = NULL,
		.buf = deferred_resp,
		.len = sizeof(deferred_resp),
	};
	static struct mrd_t mkbp_mrd;
	struct ss_status resume_msg = {
		.hdr = {
			.cmd = SYSTEM_STATE_STATUS,
			.cmd_status = 0,
		},
		.supported_states = SUSPEND_STATE_BIT,
		.states_status = 0,
	};
	struct heci_flow_ctrl_t host_fc = {
		.command = HECI_BUS_MSG_FLOW_CONTROL,
		.fw_addr = 0,
		.host_addr = TEST_HOST_ADDR,
		.number_of_packets = 1,
		.reserved = 0,
	};
	static struct mkbp_blocker_args blocker_args;
	uint32_t conn_id = connect_test_client();
	uint32_t msg1_drbl;

	mkbp_mrd = (struct mrd_t){
		.next = NULL,
		.buf = mkbp_payload,
		.len = sizeof(mkbp_payload),
	};
	host_fc.fw_addr = test_client_fw_addr;

	/*
	 * 1. Queue a deferred client response + RX FC on conn_id, leaving
	 *    host_buffers == 1 so an in-flight MKBP send can enter ipm_send()
	 *    while holding heci_lock().
	 */
	inject_host_flow_control(test_client_fw_addr, TEST_HOST_ADDR, 1);
	fake_ipm_state.fail_after_n_ok = 0;
	fake_ipm_state.fail_err = -ETIMEDOUT;
	zassert_false(heci_send(conn_id, &deferred_mrd));
	zassert_false(heci_send_flow_control(conn_id));

	/*
	 * 2. Hold heci_lock() inside fake_ipm_send() via heci_send_nowait()
	 *    (simulating an in-flight MKBP doorbell when the AP resumes).
	 */
	reset_tx_capture();
	fake_ipm_state.block_next_send = true;
	blocker_args = (struct mkbp_blocker_args){
		.conn_id = conn_id,
		.mrd = &mkbp_mrd,
		.ok = false,
	};

	helper_a_active = true;
	k_thread_create(&helper_thread_a, helper_stack_a,
			K_THREAD_STACK_SIZEOF(helper_stack_a),
			mkbp_blocker_entry, &blocker_args, NULL, NULL,
			K_PRIO_PREEMPT(2), 0, K_NO_WAIT);
	zassert_ok(k_sem_take(&send_entered_sem, TEST_SYNC_TIMEOUT));

	/*
	 * 3. Arm a 3-message AP resume burst:
	 *    - Msg 1: SYSTEM_STATE_STATUS(RESUME) (injected while heci_lock()
	 *      is contended)
	 *    - Msg 2: HECI_BUS_MSG_FLOW_CONTROL (auto-sent inside
	 *      fake_ipm_complete() as soon as Msg 1 is ACKed)
	 *    - Msg 3: Client request burst_req (auto-sent inside
	 *      fake_ipm_complete() as soon as Msg 2 is ACKed)
	 */
	client_event_count = 0;
	k_sem_reset(&host_ack_sem);
	queue_host_heci_msg_on_ack(HECI_DRIVER_ADDRESS, HECI_DRIVER_ADDRESS,
				   true, &host_fc, sizeof(host_fc));
	queue_host_heci_msg_on_ack(TEST_HOST_ADDR, test_client_fw_addr, true,
				   burst_req, sizeof(burst_req));

	msg1_drbl = build_heci_rx_frame(shared_rx_fifo_reg, 0,
					HECI_SYSTEM_STATE_CLIENT_ADDR, true,
					&resume_msg, sizeof(resume_msg));
	fake_ipm_ctx.rx_msg_notify_cb(ipm_dev,
				      fake_ipm_ctx.rx_msg_notify_cb_data,
				      msg1_drbl, shared_rx_fifo_reg);

	/*
	 * Let host_service_thread copy shared_rx_fifo_reg via read_msg() and
	 * block on heci_lock(). Because ack_host() is deferred until after
	 * heci_process_message() and post-message retries finish,
	 * ipm_complete() must NOT have fired yet, holding off the queued AP
	 * burst messages while heci_lock() is contended.
	 */
	k_sleep(K_MSEC(TEST_THREAD_SETTLE_MS));
	zassert_equal(0, k_sem_count_get(&host_ack_sem));
	zassert_equal(0, fake_ipm_state.ack_count);
	zassert_equal(0, fake_ipm_state.rx_queue_idx);

	/*
	 * 4. Release the blocked MKBP send and wait for all 3 AP messages in
	 *    the burst to be ACKed in sequence.
	 */
	k_sem_give(&send_release_sem);
	zassert_ok(k_thread_join(&helper_thread_a, TEST_SYNC_TIMEOUT));
	helper_a_active = false;
	zassert_true(blocker_args.ok);
	for (int i = 0; i < 3; i++) {
		zassert_ok(k_sem_take(&host_ack_sem, TEST_SYNC_TIMEOUT));
	}

	/*
	 * Verify all 3 outbound packets (MKBP, deferred_resp, deferred RX FC)
	 * were sent, deferred_resp + RX FC flushed before Msg 2 was ACKed, and
	 * Msg 3 arrived intact without RX mailbox corruption.
	 */
	zassert_equal(3, fake_ipm_state.ack_count);
	zassert_equal(2, fake_ipm_state.rx_queue_idx);
	zassert_equal(3, fake_ipm_state.count);
	zassert_equal(1, fake_ipm_state.tx_count_at_ack[0]);
	zassert_equal(3, fake_ipm_state.tx_count_at_ack[1]);

	assert_tx_client_pkt(0, test_client_fw_addr, TEST_HOST_ADDR, true,
			     mkbp_payload, sizeof(mkbp_payload));
	assert_tx_client_pkt(1, test_client_fw_addr, TEST_HOST_ADDR, true,
			     deferred_resp, sizeof(deferred_resp));
	assert_tx_fc_pkt(2, test_client_fw_addr, TEST_HOST_ADDR, 1);

	zassert_equal(1, client_event_count);
	zassert_equal(HECI_REQUEST, test_rx_msg.type);
	zassert_equal(sizeof(burst_req), test_rx_msg.length);
	zassert_mem_equal(test_rx_msg.buffer, burst_req, sizeof(burst_req));
}

ZTEST_SUITE(host_service, NULL, host_service_suite_setup, host_service_before,
	    host_service_after, NULL);
