/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "battery.h"
#include "console.h"
#include "ec_commands.h"
#include "ec_tasks.h"
#include "emul/emul_isl923x.h"
#include "emul/emul_smart_battery.h"
#include "emul/tcpc/emul_tcpci.h"
#include "emul/tcpc/emul_tcpci_partner_drp.h"
#include "emul/tcpc/emul_tcpci_partner_snk.h"
#include "emul/tcpc/emul_tcpci_partner_src.h"
#include "extpower.h"
#include "hooks.h"
#include "system.h"
#include "task.h"
#include "tcpm/tcpci.h"
#include "test/drivers/stubs.h"
#include "test/drivers/test_state.h"
#include "test/drivers/utils.h"
#include "usb_pd.h"
#include "usb_sm.h"
#include "usb_tc_sm.h"

#include <zephyr/fff.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/ztest.h>

#define TEST_PORT 0
#define DEFAULT_VBUS_MV 5000

FAKE_VALUE_FUNC(int, mock_debug_detach, int);

struct usb_tc_fixture {
	const struct emul *tcpci_emul;
	const struct emul *charger_emul;
	struct tcpci_partner_data partner_emul;
	struct tcpci_snk_emul_data snk_ext;
	struct tcpci_src_emul_data src_ext;
	const struct tcpm_drv *saved_tcpm_drv;
	struct tcpm_drv mock_tcpm_drv;
};

static void *usb_tc_setup(void)
{
	static struct usb_tc_fixture fixture;

	fixture.tcpci_emul = EMUL_GET_USBC_BINDING(TEST_PORT, tcpc);
	fixture.charger_emul = EMUL_GET_USBC_BINDING(TEST_PORT, chg);

	return &fixture;
}

static void usb_tc_before(void *fixture_data)
{
	struct usb_tc_fixture *fixture = (struct usb_tc_fixture *)fixture_data;

	RESET_FAKE(mock_debug_detach);

	/* Reset partner emulator */
	tcpci_partner_init(&fixture->partner_emul, PD_REV20);
	fixture->partner_emul.extensions = tcpci_snk_emul_init(
		&fixture->snk_ext, &fixture->partner_emul, NULL);

	zassert_ok(tcpc_config[TEST_PORT].drv->init(TEST_PORT));
	pd_set_suspend(TEST_PORT, false);
	zassert_ok(tcpci_emul_disconnect_partner(fixture->tcpci_emul));

	test_set_chipset_to_s0();
	k_sleep(K_MSEC(100));
}

static void usb_tc_after(void *fixture_data)
{
	struct usb_tc_fixture *fixture = (struct usb_tc_fixture *)fixture_data;

	if (fixture->saved_tcpm_drv != NULL) {
		tcpc_config[TEST_PORT].drv = fixture->saved_tcpm_drv;
		fixture->saved_tcpm_drv = NULL;
	}

	tcpci_emul_disconnect_partner(fixture->tcpci_emul);
	isl923x_emul_set_adc_vbus(fixture->charger_emul, 0);
	tcpci_emul_set_vbus_level(fixture->tcpci_emul, VBUS_SAFE0V);
	tc_try_src_override(TRY_SRC_NO_OVERRIDE);
	pd_set_dual_role(TEST_PORT, PD_DRP_TOGGLE_ON);
	pd_set_suspend(TEST_PORT, false);
	k_sleep(K_MSEC(100));
}

/* =========================================================================
 * Helper and Configuration Tests
 * ========================================================================= */

ZTEST(usb_tc, test_tc_polarity_detection)
{
	/* Test CC1 Standard Polarities */
	zassert_equal(POLARITY_CC1, get_snk_polarity(TYPEC_CC_VOLT_RP_DEF,
						     TYPEC_CC_VOLT_OPEN));
	zassert_equal(POLARITY_CC1, get_snk_polarity(TYPEC_CC_VOLT_RP_1_5,
						     TYPEC_CC_VOLT_OPEN));
	zassert_equal(POLARITY_CC1, get_snk_polarity(TYPEC_CC_VOLT_RP_3_0,
						     TYPEC_CC_VOLT_OPEN));

	/* Test CC2 Standard Polarities */
	zassert_equal(POLARITY_CC2, get_snk_polarity(TYPEC_CC_VOLT_OPEN,
						     TYPEC_CC_VOLT_RP_DEF));
	zassert_equal(POLARITY_CC2, get_snk_polarity(TYPEC_CC_VOLT_OPEN,
						     TYPEC_CC_VOLT_RP_1_5));
	zassert_equal(POLARITY_CC2, get_snk_polarity(TYPEC_CC_VOLT_OPEN,
						     TYPEC_CC_VOLT_RP_3_0));

	/* Test DTS Cable Polarity on CC1 */
	zassert_equal(POLARITY_CC1_DTS, get_snk_polarity(TYPEC_CC_VOLT_RP_3_0,
							 TYPEC_CC_VOLT_RP_1_5));
	zassert_equal(POLARITY_CC1_DTS, get_snk_polarity(TYPEC_CC_VOLT_RP_1_5,
							 TYPEC_CC_VOLT_RP_DEF));
	zassert_equal(POLARITY_CC1_DTS, get_snk_polarity(TYPEC_CC_VOLT_RP_3_0,
							 TYPEC_CC_VOLT_RP_DEF));

	/* Test DTS Cable Polarity on CC2 */
	zassert_equal(POLARITY_CC2_DTS, get_snk_polarity(TYPEC_CC_VOLT_RP_1_5,
							 TYPEC_CC_VOLT_RP_3_0));
	zassert_equal(POLARITY_CC2_DTS, get_snk_polarity(TYPEC_CC_VOLT_RP_DEF,
							 TYPEC_CC_VOLT_RP_1_5));
	zassert_equal(POLARITY_CC2_DTS, get_snk_polarity(TYPEC_CC_VOLT_RP_DEF,
							 TYPEC_CC_VOLT_RP_3_0));
}

ZTEST(usb_tc, test_tc_try_src_override)
{
	enum try_src_override_t orig = tc_get_try_src_override();

	tc_try_src_override(TRY_SRC_OVERRIDE_ON);
	zassert_equal(TRY_SRC_OVERRIDE_ON, tc_get_try_src_override());

	tc_try_src_override(TRY_SRC_OVERRIDE_OFF);
	zassert_equal(TRY_SRC_OVERRIDE_OFF, tc_get_try_src_override());

	tc_try_src_override(TRY_SRC_NO_OVERRIDE);
	zassert_equal(TRY_SRC_NO_OVERRIDE, tc_get_try_src_override());

	tc_try_src_override(orig);
}

ZTEST(usb_tc, test_tc_debug_levels)
{
	/* Verify Type-C debug level setter handles all debug levels */
	tc_set_debug_level(DEBUG_DISABLE);
	tc_set_debug_level(DEBUG_LEVEL_1);
	tc_set_debug_level(DEBUG_LEVEL_2);
	tc_set_debug_level(DEBUG_LEVEL_3);
	tc_set_debug_level(DEBUG_LEVEL_1);
}

ZTEST(usb_tc, test_tc_state_and_roles)
{
	tc_pd_connection(TEST_PORT, 1);
	zassert_true(pd_capable(TEST_PORT));
	tc_pd_connection(TEST_PORT, 0);
	zassert_false(pd_capable(TEST_PORT));

	tc_set_power_role(TEST_PORT, PD_ROLE_SOURCE);
	zassert_equal(PD_ROLE_SOURCE, pd_get_power_role(TEST_PORT));
	tc_set_power_role(TEST_PORT, PD_ROLE_SINK);
	zassert_equal(PD_ROLE_SINK, pd_get_power_role(TEST_PORT));

	tc_set_data_role(TEST_PORT, PD_ROLE_DFP);
	zassert_equal(PD_ROLE_DFP, pd_get_data_role(TEST_PORT));
	tc_set_data_role(TEST_PORT, PD_ROLE_UFP);
	zassert_equal(PD_ROLE_UFP, pd_get_data_role(TEST_PORT));

	tc_set_msg_header_data_role(TEST_PORT, PD_ROLE_DFP);
	tc_set_msg_header_data_role(TEST_PORT, PD_ROLE_UFP);
}

ZTEST(usb_tc, test_tc_power_and_vconn_controls)
{
	/* Verify power and vconn control routines execute in unattached state
	 */
	zassert_equal(0, tc_src_power_on(TEST_PORT));
	tc_src_power_off(TEST_PORT);
	tc_snk_power_off(TEST_PORT);

	pd_request_vconn_swap_on(TEST_PORT);
	pd_request_vconn_swap_off(TEST_PORT);

	zassert_true(tc_check_vconn_swap(TEST_PORT));
	zassert_equal(0, tc_is_vconn_src(TEST_PORT));

	tc_hard_reset_request(TEST_PORT);

	tc_request_power_swap(TEST_PORT);
	tc_pr_swap_complete(TEST_PORT, true);
	tc_pr_swap_complete(TEST_PORT, false);

	tc_prs_src_snk_assert_rd(TEST_PORT);
	tc_prs_snk_src_assert_rp(TEST_PORT);

	tc_update_pd_sleep_mask(TEST_PORT);
	tc_usb_firmware_fw_update_run(TEST_PORT);
}

ZTEST(usb_tc, test_tc_state_queries)
{
	const char *state_name = tc_get_current_state(TEST_PORT);

	zassert_not_null(state_name);
	zassert_false(tc_is_attached_snk(TEST_PORT));
	zassert_false(tc_is_attached_src(TEST_PORT));
	zassert_equal(PD_PLUG_FROM_DFP_UFP, tc_get_cable_plug(TEST_PORT));
	zassert_false(tc_get_pd_enabled(TEST_PORT));
	zassert_false(pd_alt_mode_capable(TEST_PORT));
	zassert_equal(EC_RES_SUCCESS, pd_fetch_acc_log_entry(TEST_PORT));
}

/* =========================================================================
 * Sink Tests
 * ========================================================================= */

ZTEST_F(usb_tc, test_tc_attach_as_sink)
{
	/* Partner connects as Source (Rp + VBUS) -> EC attaches as Sink */
	tcpci_partner_init(&fixture->partner_emul, PD_REV20);
	fixture->partner_emul.extensions = tcpci_src_emul_init(
		&fixture->src_ext, &fixture->partner_emul, NULL);

	isl923x_emul_set_adc_vbus(fixture->charger_emul, DEFAULT_VBUS_MV);
	zassert_ok(tcpci_partner_connect_to_tcpci(&fixture->partner_emul,
						  fixture->tcpci_emul));
	k_sleep(K_SECONDS(1));

	zassert_true(tc_is_attached_snk(TEST_PORT));
	zassert_false(tc_is_attached_src(TEST_PORT));
	zassert_equal(PD_ROLE_SINK, pd_get_power_role(TEST_PORT));
	zassert_true(tc_get_pd_enabled(TEST_PORT));
	zassert_true(pd_alt_mode_capable(TEST_PORT));

	zassert_ok(tcpci_emul_disconnect_partner(fixture->tcpci_emul));
	isl923x_emul_set_adc_vbus(fixture->charger_emul, 0);
	k_sleep(K_SECONDS(1));
	zassert_false(tc_is_attached_snk(TEST_PORT));
	zassert_false(tc_get_pd_enabled(TEST_PORT));
	zassert_false(pd_alt_mode_capable(TEST_PORT));
}

static int tc_disconnect_hook_count;

static void tc_disconnect_hook_handler(void)
{
	if (TASK_ID_TO_PD_PORT(task_get_current()) == TEST_PORT)
		tc_disconnect_hook_count++;
}
DECLARE_HOOK(HOOK_USB_PD_DISCONNECT, tc_disconnect_hook_handler,
	     HOOK_PRIO_DEFAULT);

ZTEST_F(usb_tc, test_tc_attach_wait_bounce_no_disconnect_hook)
{
	/*
	 * Connect a Source partner with Rp asserted but VBUS at 0 mV so the
	 * port enters AttachWait.SNK without attaching, then disconnect.
	 * Verify no HOOK_USB_PD_DISCONNECT fires on the unattached bounce,
	 * both when bouncing to Unattached.SRC (DRP toggle) and Unattached.SNK
	 * (forced sink).
	 */
	tcpci_partner_init(&fixture->partner_emul, PD_REV20);
	fixture->partner_emul.extensions = tcpci_src_emul_init(
		&fixture->src_ext, &fixture->partner_emul, NULL);

	tc_disconnect_hook_count = 0;
	isl923x_emul_set_adc_vbus(fixture->charger_emul, 0);

	/* 1. Bounce AttachWait.SNK -> Unattached.SRC (DRP toggle) */
	zassert_ok(tcpci_partner_connect_to_tcpci(&fixture->partner_emul,
						  fixture->tcpci_emul));
	zassert_ok(tcpci_emul_set_vbus_level(fixture->tcpci_emul, VBUS_SAFE0V));
	k_sleep(K_MSEC(250));
	zassert_equal(0, strcmp(tc_get_current_state(TEST_PORT),
				"AttachWait.SNK"));
	zassert_false(tc_is_attached_snk(TEST_PORT));

	zassert_ok(tcpci_emul_disconnect_partner(fixture->tcpci_emul));
	k_sleep(K_MSEC(250));
	zassert_false(tc_is_attached_snk(TEST_PORT));
	zassert_equal(0, tc_disconnect_hook_count);

	/* 2. Bounce AttachWait.SNK -> Unattached.SNK (PD_DRP_FORCE_SINK) */
	pd_set_dual_role(TEST_PORT, PD_DRP_FORCE_SINK);
	k_sleep(K_MSEC(100));
	zassert_ok(tcpci_partner_connect_to_tcpci(&fixture->partner_emul,
						  fixture->tcpci_emul));
	zassert_ok(tcpci_emul_set_vbus_level(fixture->tcpci_emul, VBUS_SAFE0V));
	k_sleep(K_MSEC(250));
	zassert_equal(0, strcmp(tc_get_current_state(TEST_PORT),
				"AttachWait.SNK"));

	zassert_ok(tcpci_emul_disconnect_partner(fixture->tcpci_emul));
	k_sleep(K_MSEC(250));
	pd_set_dual_role(TEST_PORT, PD_DRP_TOGGLE_ON);
	k_sleep(K_MSEC(100));
	zassert_false(tc_is_attached_snk(TEST_PORT));
	zassert_equal(0, tc_disconnect_hook_count);

	/* 3. Real attach followed by detach fires HOOK_USB_PD_DISCONNECT once
	 */
	isl923x_emul_set_adc_vbus(fixture->charger_emul, DEFAULT_VBUS_MV);
	zassert_ok(tcpci_partner_connect_to_tcpci(&fixture->partner_emul,
						  fixture->tcpci_emul));
	k_sleep(K_SECONDS(1));
	zassert_true(tc_is_attached_snk(TEST_PORT));
	zassert_equal(0, tc_disconnect_hook_count);

	zassert_ok(tcpci_emul_disconnect_partner(fixture->tcpci_emul));
	isl923x_emul_set_adc_vbus(fixture->charger_emul, 0);
	zassert_ok(tcpci_emul_set_vbus_level(fixture->tcpci_emul, VBUS_SAFE0V));
	k_sleep(K_SECONDS(1));
	zassert_false(tc_is_attached_snk(TEST_PORT));
	zassert_equal(1, tc_disconnect_hook_count);
}

ZTEST_F(usb_tc, test_tc_unattached_no_debug_detach)
{
	/*
	 * Hook debug_detach in the TCPM driver to count invocations.
	 */
	fixture->saved_tcpm_drv = tcpc_config[TEST_PORT].drv;
	fixture->mock_tcpm_drv = *fixture->saved_tcpm_drv;
	fixture->mock_tcpm_drv.debug_detach = mock_debug_detach;
	tcpc_config[TEST_PORT].drv = &fixture->mock_tcpm_drv;

	RESET_FAKE(mock_debug_detach);

	tcpci_partner_init(&fixture->partner_emul, PD_REV20);
	fixture->partner_emul.extensions = tcpci_src_emul_init(
		&fixture->src_ext, &fixture->partner_emul, NULL);

	/*
	 * Switching between Unattached.SNK and Unattached.SRC should NOT call
	 * debug_detach because no partner was attached.
	 */
	pd_set_dual_role(TEST_PORT, PD_DRP_FORCE_SINK);
	k_sleep(K_MSEC(100));
	RESET_FAKE(mock_debug_detach);

	pd_set_dual_role(TEST_PORT, PD_DRP_FORCE_SOURCE);
	k_sleep(K_MSEC(100));
	pd_set_dual_role(TEST_PORT, PD_DRP_FORCE_SINK);
	k_sleep(K_MSEC(100));
	zassert_equal(0, mock_debug_detach_fake.call_count);

	/*
	 * Connect partner to enter AttachWait.SNK, then disconnect before
	 * debounce expires and an attach occurs. Transition back to
	 * Unattached.SNK SHOULD call debug_detach.
	 */
	zassert_ok(tcpci_partner_connect_to_tcpci(&fixture->partner_emul,
						  fixture->tcpci_emul));
	k_sleep(K_MSEC(50));
	zassert_equal(0, strcmp(tc_get_current_state(TEST_PORT),
				"AttachWait.SNK"));

	zassert_ok(tcpci_emul_disconnect_partner(fixture->tcpci_emul));
	k_sleep(K_MSEC(50));
	zassert_false(tc_is_attached_snk(TEST_PORT));
	zassert_equal(1, mock_debug_detach_fake.call_count);
}

ZTEST_F(usb_tc, test_tc_dts_debug_accessory_cc1)
{
	/* CC1 DTS Partner connection.
	 *
	 * Note: emul_tcpci.c sets TCPC_REG_CC_STATUS_SET(term, cc2_v, cc1_v),
	 * swapping CC1 and CC2 in the hardware status register. Setting
	 * (cc1=RP_1_5, cc2=RP_3_0) causes the emulator to present CC1 > CC2
	 * to the state machine, evaluating to POLARITY_CC1_DTS.
	 */
	tcpci_partner_init(&fixture->partner_emul, PD_REV20);
	fixture->partner_emul.extensions = NULL;
	fixture->partner_emul.cc1 = TYPEC_CC_VOLT_RP_1_5;
	fixture->partner_emul.cc2 = TYPEC_CC_VOLT_RP_3_0;
	fixture->partner_emul.power_role = PD_ROLE_SOURCE;
	isl923x_emul_set_adc_vbus(fixture->charger_emul, DEFAULT_VBUS_MV);

	zassert_ok(tcpci_partner_connect_to_tcpci(&fixture->partner_emul,
						  fixture->tcpci_emul));
	k_sleep(K_SECONDS(1));

	zassert_true(tc_is_attached_snk(TEST_PORT));
	zassert_equal(POLARITY_CC1_DTS, tc_get_polarity(TEST_PORT));
	pd_set_external_voltage_limit(TEST_PORT, CONFIG_USB_PD_MAX_VOLTAGE_MV);

	zassert_ok(tcpci_emul_disconnect_partner(fixture->tcpci_emul));
	isl923x_emul_set_adc_vbus(fixture->charger_emul, 0);
	zassert_ok(tcpci_emul_set_vbus_level(fixture->tcpci_emul, VBUS_SAFE0V));
	k_sleep(K_SECONDS(1));
}

ZTEST_F(usb_tc, test_tc_dts_debug_accessory_cc2)
{
	/* CC2 DTS Partner connection.
	 *
	 * Note: emul_tcpci.c swaps CC1/CC2 in the TCPCI status register.
	 * Setting (cc1=RP_3_0, cc2=RP_1_5) causes CC2 > CC1 in the register,
	 * evaluating to POLARITY_CC2_DTS.
	 */
	tcpci_partner_init(&fixture->partner_emul, PD_REV20);
	fixture->partner_emul.extensions = NULL;
	fixture->partner_emul.cc1 = TYPEC_CC_VOLT_RP_3_0;
	fixture->partner_emul.cc2 = TYPEC_CC_VOLT_RP_1_5;
	fixture->partner_emul.power_role = PD_ROLE_SOURCE;
	isl923x_emul_set_adc_vbus(fixture->charger_emul, DEFAULT_VBUS_MV);

	zassert_ok(tcpci_partner_connect_to_tcpci(&fixture->partner_emul,
						  fixture->tcpci_emul));
	k_sleep(K_SECONDS(1));

	zassert_true(tc_is_attached_snk(TEST_PORT));
	zassert_equal(POLARITY_CC2_DTS, tc_get_polarity(TEST_PORT));

	zassert_ok(tcpci_emul_disconnect_partner(fixture->tcpci_emul));
	isl923x_emul_set_adc_vbus(fixture->charger_emul, 0);
	zassert_ok(tcpci_emul_set_vbus_level(fixture->tcpci_emul, VBUS_SAFE0V));
	k_sleep(K_SECONDS(1));
}

ZTEST_F(usb_tc, test_tc_dts_debug_accessory_symmetric)
{
	/* Symmetric Rp DTS Partner connection (3.0A on both CC lines) */
	tcpci_partner_init(&fixture->partner_emul, PD_REV20);
	fixture->partner_emul.extensions = NULL;
	fixture->partner_emul.cc1 = TYPEC_CC_VOLT_RP_3_0;
	fixture->partner_emul.cc2 = TYPEC_CC_VOLT_RP_3_0;
	fixture->partner_emul.power_role = PD_ROLE_SOURCE;
	isl923x_emul_set_adc_vbus(fixture->charger_emul, DEFAULT_VBUS_MV);

	zassert_ok(tcpci_partner_connect_to_tcpci(&fixture->partner_emul,
						  fixture->tcpci_emul));
	k_sleep(K_SECONDS(1));

	zassert_true(tc_is_attached_snk(TEST_PORT));

	zassert_ok(tcpci_emul_disconnect_partner(fixture->tcpci_emul));
	isl923x_emul_set_adc_vbus(fixture->charger_emul, 0);
	zassert_ok(tcpci_emul_set_vbus_level(fixture->tcpci_emul, VBUS_SAFE0V));
	k_sleep(K_SECONDS(1));
}

ZTEST_F(usb_tc, test_tc_audio_accessory)
{
	/* Audio Accessory connection: Ra on both CC lines */
	tcpci_partner_init(&fixture->partner_emul, PD_REV20);
	fixture->partner_emul.extensions = NULL;
	fixture->partner_emul.cc1 = TYPEC_CC_VOLT_RA;
	fixture->partner_emul.cc2 = TYPEC_CC_VOLT_RA;

	zassert_ok(tcpci_partner_connect_to_tcpci(&fixture->partner_emul,
						  fixture->tcpci_emul));
	k_sleep(K_SECONDS(1));

	/* Verify audio accessory is not attached as normal sink or source */
	zassert_false(tc_is_attached_snk(TEST_PORT));
	zassert_false(tc_is_attached_src(TEST_PORT));

	zassert_ok(tcpci_emul_disconnect_partner(fixture->tcpci_emul));
	k_sleep(K_SECONDS(1));

	zassert_false(tc_is_attached_snk(TEST_PORT));
	zassert_false(tc_is_attached_src(TEST_PORT));

	/* Audio Accessory connection from Unattached.SRC */
	pd_set_dual_role(TEST_PORT, PD_DRP_FORCE_SOURCE);
	k_sleep(K_MSEC(100));

	tcpci_partner_init(&fixture->partner_emul, PD_REV20);
	fixture->partner_emul.extensions = NULL;
	fixture->partner_emul.cc1 = TYPEC_CC_VOLT_RA;
	fixture->partner_emul.cc2 = TYPEC_CC_VOLT_RA;

	zassert_ok(tcpci_partner_connect_to_tcpci(&fixture->partner_emul,
						  fixture->tcpci_emul));
	k_sleep(K_SECONDS(1));

	zassert_false(tc_is_attached_snk(TEST_PORT));
	zassert_false(tc_is_attached_src(TEST_PORT));

	zassert_ok(tcpci_emul_disconnect_partner(fixture->tcpci_emul));
	pd_set_dual_role(TEST_PORT, PD_DRP_TOGGLE_ON);
	k_sleep(K_SECONDS(1));
}

/* =========================================================================
 * Source & Try.SRC Tests
 * ========================================================================= */

ZTEST_F(usb_tc, test_tc_attach_as_source)
{
	uint16_t power_reg_val;

	/* Turn on VBUS detection and safe0V */
	zassert_ok(tcpci_emul_get_reg(fixture->tcpci_emul,
				      TCPC_REG_POWER_STATUS, &power_reg_val));
	zassert_ok(tcpci_emul_set_reg(
		fixture->tcpci_emul, TCPC_REG_POWER_STATUS,
		power_reg_val | TCPC_REG_POWER_STATUS_VBUS_DET));
	zassert_ok(tcpci_emul_set_reg(fixture->tcpci_emul, TCPC_REG_EXT_STATUS,
				      TCPC_REG_EXT_STATUS_SAFE0V));

	/* Partner connects as Sink (Rd) -> EC attaches as Source */
	tcpci_partner_init(&fixture->partner_emul, PD_REV20);
	fixture->partner_emul.extensions = tcpci_snk_emul_init(
		&fixture->snk_ext, &fixture->partner_emul, NULL);

	zassert_ok(tcpci_partner_connect_to_tcpci(&fixture->partner_emul,
						  fixture->tcpci_emul));
	k_sleep(K_SECONDS(1));

	zassert_true(tc_is_attached_src(TEST_PORT));
	zassert_false(tc_is_attached_snk(TEST_PORT));
	zassert_equal(PD_ROLE_SOURCE, pd_get_power_role(TEST_PORT));
	zassert_equal(POLARITY_CC2, tc_get_polarity(TEST_PORT));

	zassert_ok(tcpci_emul_disconnect_partner(fixture->tcpci_emul));
	k_sleep(K_SECONDS(1));
	zassert_false(tc_is_attached_src(TEST_PORT));
}

ZTEST_F(usb_tc, test_tc_try_src_flow)
{
	tc_try_src_override(TRY_SRC_OVERRIDE_ON);
	tc_disconnect_hook_count = 0;

	/* Connect source partner with Rp */
	tcpci_partner_init(&fixture->partner_emul, PD_REV20);
	fixture->partner_emul.extensions = tcpci_src_emul_init(
		&fixture->src_ext, &fixture->partner_emul, NULL);

	isl923x_emul_set_adc_vbus(fixture->charger_emul, DEFAULT_VBUS_MV);
	zassert_ok(tcpci_partner_connect_to_tcpci(&fixture->partner_emul,
						  fixture->tcpci_emul));
	/* Allow Try.SRC -> TryWait.SNK -> Attached.SNK transition */
	k_sleep(K_SECONDS(2));

	zassert_true(tc_is_attached_snk(TEST_PORT));
	zassert_false(tc_is_attached_src(TEST_PORT));
	zassert_equal(PD_ROLE_SINK, pd_get_power_role(TEST_PORT));
	zassert_equal(0, tc_disconnect_hook_count);

	zassert_ok(tcpci_emul_disconnect_partner(fixture->tcpci_emul));
	isl923x_emul_set_adc_vbus(fixture->charger_emul, 0);
	tc_try_src_override(TRY_SRC_NO_OVERRIDE);
	k_sleep(K_SECONDS(1));
}

ZTEST_F(usb_tc, test_tc_try_src_disabled)
{
	tc_try_src_override(TRY_SRC_OVERRIDE_OFF);

	/* Connect source partner with Rp and VBUS */
	tcpci_partner_init(&fixture->partner_emul, PD_REV20);
	fixture->partner_emul.extensions = tcpci_src_emul_init(
		&fixture->src_ext, &fixture->partner_emul, NULL);

	isl923x_emul_set_adc_vbus(fixture->charger_emul, DEFAULT_VBUS_MV);
	zassert_ok(tcpci_partner_connect_to_tcpci(&fixture->partner_emul,
						  fixture->tcpci_emul));
	k_sleep(K_SECONDS(1));

	zassert_true(tc_is_attached_snk(TEST_PORT));
	zassert_false(tc_is_attached_src(TEST_PORT));
	zassert_equal(PD_ROLE_SINK, pd_get_power_role(TEST_PORT));

	zassert_ok(tcpci_emul_disconnect_partner(fixture->tcpci_emul));
	isl923x_emul_set_adc_vbus(fixture->charger_emul, 0);
	tc_try_src_override(TRY_SRC_NO_OVERRIDE);
	k_sleep(K_SECONDS(1));
}

ZTEST_F(usb_tc, test_tc_attached_src_try_src_detach)
{
	uint16_t power_reg_val;

	tc_try_src_override(TRY_SRC_OVERRIDE_ON);

	/* Turn on VBUS detection and safe0V */
	zassert_ok(tcpci_emul_get_reg(fixture->tcpci_emul,
				      TCPC_REG_POWER_STATUS, &power_reg_val));
	zassert_ok(tcpci_emul_set_reg(
		fixture->tcpci_emul, TCPC_REG_POWER_STATUS,
		power_reg_val | TCPC_REG_POWER_STATUS_VBUS_DET));
	zassert_ok(tcpci_emul_set_reg(fixture->tcpci_emul, TCPC_REG_EXT_STATUS,
				      TCPC_REG_EXT_STATUS_SAFE0V));

	/* Partner connects as Sink (Rd) -> EC attaches as Source */
	tcpci_partner_init(&fixture->partner_emul, PD_REV20);
	fixture->partner_emul.extensions = tcpci_snk_emul_init(
		&fixture->snk_ext, &fixture->partner_emul, NULL);

	zassert_ok(tcpci_partner_connect_to_tcpci(&fixture->partner_emul,
						  fixture->tcpci_emul));
	k_sleep(K_SECONDS(1));

	zassert_true(tc_is_attached_src(TEST_PORT));
	zassert_false(tc_is_attached_snk(TEST_PORT));
	zassert_equal(PD_ROLE_SOURCE, pd_get_power_role(TEST_PORT));

	/* Disconnect partner while Try.SRC is active (Attached.SRC ->
	 * TryWait.SNK -> Unattached.SNK) */
	tc_disconnect_hook_count = 0;
	zassert_ok(tcpci_emul_disconnect_partner(fixture->tcpci_emul));
	k_sleep(K_SECONDS(1));
	zassert_false(tc_is_attached_src(TEST_PORT));
	zassert_equal(1, tc_disconnect_hook_count);

	tc_try_src_override(TRY_SRC_NO_OVERRIDE);
}

ZTEST_F(usb_tc, test_tc_try_src_partner_switches)
{
	tc_try_src_override(TRY_SRC_OVERRIDE_ON);

	/* Connect source partner with Rp and VBUS */
	tcpci_partner_init(&fixture->partner_emul, PD_REV20);
	fixture->partner_emul.extensions = tcpci_src_emul_init(
		&fixture->src_ext, &fixture->partner_emul, NULL);

	isl923x_emul_set_adc_vbus(fixture->charger_emul, DEFAULT_VBUS_MV);
	zassert_ok(tcpci_partner_connect_to_tcpci(&fixture->partner_emul,
						  fixture->tcpci_emul));
	/* Allow state machine to enter Try.SRC (asserting Rp) */
	k_sleep(K_MSEC(100));

	/* Partner yields to Try.SRC by dropping VBUS and switching to Rd */
	isl923x_emul_set_adc_vbus(fixture->charger_emul, 0);
	zassert_ok(tcpci_emul_set_vbus_level(fixture->tcpci_emul, VBUS_SAFE0V));
	tcpci_partner_init(&fixture->partner_emul, PD_REV20);
	fixture->partner_emul.extensions = tcpci_snk_emul_init(
		&fixture->snk_ext, &fixture->partner_emul, NULL);
	zassert_ok(tcpci_partner_connect_to_tcpci(&fixture->partner_emul,
						  fixture->tcpci_emul));

	/* Wait for tCCDebounce to elapse; EC transitions to Attached.SRC */
	k_sleep(K_SECONDS(1));

	zassert_true(tc_is_attached_src(TEST_PORT));
	zassert_false(tc_is_attached_snk(TEST_PORT));
	zassert_equal(PD_ROLE_SOURCE, pd_get_power_role(TEST_PORT));

	zassert_ok(tcpci_emul_disconnect_partner(fixture->tcpci_emul));
	tc_try_src_override(TRY_SRC_NO_OVERRIDE);
	k_sleep(K_SECONDS(1));
}

ZTEST_F(usb_tc, test_tc_error_recovery_and_suspend)
{
	struct i2c_common_emul_data *common_data =
		emul_tcpci_generic_get_i2c_common_data(fixture->tcpci_emul);

	/* Error recovery entrypoint (PD_T_ERROR_RECOVERY is 240ms) */
	pd_set_error_recovery(TEST_PORT);
	k_sleep(K_MSEC(300));

	/* Suspend port */
	pd_set_suspend(TEST_PORT, true);
	k_sleep(K_MSEC(100));

	/* Resume port into Unattached.SRC and exercise hard reset request */
	pd_set_dual_role(TEST_PORT, PD_DRP_FORCE_SOURCE);
	pd_set_suspend(TEST_PORT, false);
	k_sleep(K_MSEC(20));
	tc_hard_reset_request(TEST_PORT);
	k_sleep(K_MSEC(20));
	zassert_equal(PD_ROLE_DFP, pd_get_data_role(TEST_PORT));

	/* Suspend and resume port into Unattached.SNK and exercise hard reset
	 */
	pd_set_suspend(TEST_PORT, true);
	k_sleep(K_MSEC(100));
	pd_set_dual_role(TEST_PORT, PD_DRP_TOGGLE_ON);
	pd_set_suspend(TEST_PORT, false);
	k_sleep(K_MSEC(10));
	tc_hard_reset_request(TEST_PORT);
	k_sleep(K_MSEC(20));
	zassert_equal(PD_ROLE_UFP, pd_get_data_role(TEST_PORT));

	/*
	 * Trigger RX read failure during TCPC init on resume so tcpc_alert
	 * calls pd_set_suspend(TEST_PORT, 1) from the PD task itself, then
	 * wait for pd_deferred_resume (5s) to re-enable the port.
	 */
	pd_set_suspend(TEST_PORT, true);
	k_sleep(K_MSEC(100));
	tcpci_emul_set_reg(fixture->tcpci_emul, TCPC_REG_ALERT,
			   TCPC_REG_ALERT_RX_STATUS);
	i2c_common_emul_set_read_fail_reg(common_data, TCPC_REG_RX_BUFFER);
	i2c_common_emul_set_write_fail_reg(common_data, TCPC_REG_ALERT);
	pd_set_suspend(TEST_PORT, false);
	k_sleep(K_MSEC(100));
	i2c_common_emul_set_read_fail_reg(common_data,
					  I2C_COMMON_EMUL_NO_FAIL_REG);
	i2c_common_emul_set_write_fail_reg(common_data,
					   I2C_COMMON_EMUL_NO_FAIL_REG);
	tcpci_emul_set_reg(fixture->tcpci_emul, TCPC_REG_ALERT, 0);
	zassert_false(pd_is_port_enabled(TEST_PORT));
	k_sleep(K_MSEC(5100));
	zassert_true(pd_is_port_enabled(TEST_PORT));
}

ZTEST(usb_tc, test_tc_state_init_battery_not_ready)
{
	struct sbat_emul_bat_data *bat =
		sbat_emul_get_bat_data(EMUL_DT_GET(DT_NODELABEL(battery)));
	uint32_t saved_reset_flags = system_get_reset_flags();
	bool saved_ac = extpower_is_present();

	/*
	 * Clear power-on/brownout flags so tc_state_init() starts in
	 * ErrorRecovery when the battery is ready.
	 */
	system_clear_reset_flags(EC_RESET_FLAG_POWER_ON |
				 EC_RESET_FLAG_BROWNOUT);
	set_ac_enabled(true);
	hook_notify(HOOK_AC_CHANGE);
	zassert_true(WAIT_FOR(battery_is_ready(), USEC_PER_SEC, k_msleep(50)));
	zassert_true(pd_is_battery_capable());

	/* With a ready battery, soft reset enters ErrorRecovery. */
	task_set_event(TASK_ID_PD_C0, TASK_EVENT_RESET_DONE);
	k_msleep(5);
	zassert_equal(0,
		      strcmp(tc_get_current_state(TEST_PORT), "ErrorRecovery"));
	/* Allow ErrorRecovery (PD_T_ERROR_RECOVERY = 240ms) to finish. */
	k_msleep(300);

	/*
	 * Cut off the battery while the smart battery emulator stays
	 * responsive (pd_is_battery_capable() remains true) so tc_state_init()
	 * exercises the !battery_is_ready() guard and skips ErrorRecovery.
	 */
	zassert_ok(shell_execute_cmd(get_ec_shell(), "cutoff"));
	zassert_true(battery_cutoff_in_progress());
	zassert_false(battery_is_ready());
	zassert_true(WAIT_FOR(battery_is_cut_off(), 2105000, k_msleep(50)));
	zassert_false(battery_is_ready());
	zassert_true(pd_is_battery_capable());

	task_set_event(TASK_ID_PD_C0, TASK_EVENT_RESET_DONE);
	k_msleep(5);
	zassert_equal(0, strcmp(tc_get_current_state(TEST_PORT),
				"Unattached.SNK"));

	/*
	 * Restore default design_mv before clearing cutoff so the static
	 * battery info refresh on recovery keeps EC_MEMMAP_BATT_DVLT matching
	 * the emulator default for subsequent suites (e.g., virtual_battery).
	 */
	bat->design_mv = bat->default_design_mv;
	set_ac_enabled(true);
	hook_notify(HOOK_AC_CHANGE);
	zassert_true(WAIT_FOR(battery_is_ready(), USEC_PER_SEC, k_msleep(50)));
	if (!saved_ac) {
		set_ac_enabled(false);
		hook_notify(HOOK_AC_CHANGE);
	}
	system_set_reset_flags(saved_reset_flags);
}

FAKE_VALUE_FUNC(int, mock_tcpc_enter_lpm, int);
FAKE_VALUE_FUNC(int, mock_tcpc_set_cc, int, int);
FAKE_VALUE_FUNC(int, mock_tcpc_set_msg_header, int, int, int);

static int mock_tcpc_get_cc_open(int port, enum tcpc_cc_voltage_status *cc1,
				 enum tcpc_cc_voltage_status *cc2)
{
	ARG_UNUSED(port);
	*cc1 = TYPEC_CC_VOLT_OPEN;
	*cc2 = TYPEC_CC_VOLT_OPEN;
	return EC_SUCCESS;
}

ZTEST_F(usb_tc, test_tc_low_power_mode_dual_role_exit_resumes_loop)
{
	RESET_FAKE(mock_tcpc_enter_lpm);
	pd_set_suspend(TEST_PORT, true);

	fixture->saved_tcpm_drv = tcpc_config[TEST_PORT].drv;
	fixture->mock_tcpm_drv = *fixture->saved_tcpm_drv;
	fixture->mock_tcpm_drv.get_cc = mock_tcpc_get_cc_open;
	fixture->mock_tcpm_drv.set_cc = mock_tcpc_set_cc;
	fixture->mock_tcpm_drv.set_msg_header = mock_tcpc_set_msg_header;
	fixture->mock_tcpm_drv.enter_low_power_mode = mock_tcpc_enter_lpm;
	fixture->mock_tcpm_drv.wake_low_power_mode = NULL;
	fixture->mock_tcpm_drv.drp_toggle = NULL;
	tcpc_config[TEST_PORT].drv = &fixture->mock_tcpm_drv;

	/* Enter LowPowerMode as forced source until the loop pauses. */
	pd_set_dual_role(TEST_PORT, PD_DRP_FORCE_SOURCE);
	pd_set_suspend(TEST_PORT, false);
	zassert_true(WAIT_FOR(mock_tcpc_enter_lpm_fake.call_count > 0 &&
				      tc_event_loop_is_paused(TEST_PORT),
			      USEC_PER_SEC, k_sleep(K_MSEC(5))));

	/*
	 * Exit LowPowerMode via a dual-role change and verify DRP toggling
	 * resumes without any TCPC I2C wake side effect.
	 */
	pd_set_dual_role(TEST_PORT, PD_DRP_FORCE_SINK);
	zassert_true(WAIT_FOR(host_cmd_typec_status(TEST_PORT).power_role ==
				      PD_ROLE_SINK,
			      USEC_PER_SEC, k_sleep(K_MSEC(5))));

	pd_set_dual_role(TEST_PORT, PD_DRP_TOGGLE_ON);
	zassert_true(WAIT_FOR(host_cmd_typec_status(TEST_PORT).power_role ==
				      PD_ROLE_SOURCE,
			      USEC_PER_SEC, k_sleep(K_MSEC(5))));
}

ZTEST_SUITE(usb_tc, drivers_predicate_post_main, usb_tc_setup, usb_tc_before,
	    usb_tc_after, NULL);

struct usb_tc_lpm_fixture {
	const struct emul *tcpci_emul;
	const struct emul *charger_emul;
	struct tcpci_partner_data src_partner;
	struct tcpci_src_emul_data src_ext;
};

static void *usb_tc_lpm_setup(void)
{
	static struct usb_tc_lpm_fixture fixture;

	fixture.tcpci_emul = EMUL_GET_USBC_BINDING(TEST_PORT, tcpc);
	fixture.charger_emul = EMUL_GET_USBC_BINDING(TEST_PORT, chg);

	tcpci_partner_init(&fixture.src_partner, PD_REV20);
	fixture.src_partner.extensions = tcpci_src_emul_init(
		&fixture.src_ext, &fixture.src_partner, NULL);

	return &fixture;
}

static void usb_tc_lpm_before(void *fixture_data)
{
	struct usb_tc_lpm_fixture *fixture = fixture_data;
	struct ec_response_typec_status status;

	test_set_chipset_to_s0();
	pd_set_dual_role(TEST_PORT, PD_DRP_TOGGLE_ON);
	pd_set_suspend(TEST_PORT, false);
	connect_source_to_port(&fixture->src_partner, &fixture->src_ext, 0,
			       fixture->tcpci_emul, fixture->charger_emul);
	status = host_cmd_typec_status(TEST_PORT);
	zassert_true(status.sop_connected);
	zassert_equal(PD_ROLE_SINK, status.power_role);
}

static void usb_tc_lpm_after(void *fixture_data)
{
	struct usb_tc_lpm_fixture *fixture = fixture_data;

	pd_set_dual_role(TEST_PORT, PD_DRP_TOGGLE_ON);
	pd_set_suspend(TEST_PORT, false);
	disconnect_source_from_port(fixture->tcpci_emul, fixture->charger_emul);
	tcpci_emul_set_vbus_level(fixture->tcpci_emul, VBUS_SAFE0V);
}

ZTEST_F(usb_tc_lpm, test_tc_low_power_mode_drp_toggle_bounce)
{
	struct ec_response_typec_status status;
	uint16_t cc_status;
	uint16_t role_ctrl;
	uint16_t cmd;

	/*
	 * Disconnect the attached Source partner without sleeping past
	 * PD_LPM_DEBOUNCE_US before the bounce can be injected.
	 */
	disconnect_source_from_port_no_wait(fixture->tcpci_emul,
					    fixture->charger_emul);

	zassert_true(WAIT_FOR(
		tcpci_emul_get_reg(fixture->tcpci_emul, TCPC_REG_CC_STATUS,
				   &cc_status) == 0 &&
			TCPC_REG_CC_STATUS_LOOK4CONNECTION(cc_status),
		USEC_PER_SEC, k_sleep(K_MSEC(2))));

	/*
	 * Transitioning from Unattached.SNK (Rd) to DRP auto-toggle configures
	 * ROLE_CTRL with DRP=1 and TYPEC_CC_RP on both CC lines.
	 */
	zassert_ok(tcpci_emul_get_reg(fixture->tcpci_emul, TCPC_REG_ROLE_CTRL,
				      &role_ctrl));
	zassert_true(TCPC_REG_ROLE_CTRL_DRP(role_ctrl));
	zassert_equal(TYPEC_CC_RP, TCPC_REG_ROLE_CTRL_CC1(role_ctrl));
	zassert_equal(TYPEC_CC_RP, TCPC_REG_ROLE_CTRL_CC2(role_ctrl));

	zassert_ok(tcpci_emul_get_reg(fixture->tcpci_emul, TCPC_REG_COMMAND,
				      &cmd));
	zassert_equal(TCPC_REG_COMMAND_LOOK4CONNECTION, cmd);

	/*
	 * Simulate a transient CC bounce during the PD_LPM_DEBOUNCE_US window
	 * before I2CIDLE is sent. The bounce aborts DRP auto-toggle in the
	 * TCPC (clearing LOOK4CONNECTION) while leaving the port presenting Rp
	 * and returning both CC lines to OPEN.
	 */
	zassert_ok(tcpci_emul_connect_partner(
		fixture->tcpci_emul, PD_ROLE_SINK, TYPEC_CC_VOLT_RD,
		TYPEC_CC_VOLT_OPEN, POLARITY_CC1));
	zassert_ok(tcpci_emul_disconnect_partner(fixture->tcpci_emul));

	/*
	 * Detecting LOOK4CONNECTION == 0 wakes the PD task via PD_EVENT_CC so
	 * the TCPM re-arms LOOK4CONNECTION before committing to I2CIDLE.
	 */
	zassert_true(WAIT_FOR(tcpci_emul_get_reg(fixture->tcpci_emul,
						 TCPC_REG_COMMAND, &cmd) == 0 &&
				      cmd == TCPC_REG_COMMAND_I2CIDLE,
			      USEC_PER_SEC, k_sleep(K_MSEC(2))));

	zassert_ok(tcpci_emul_get_reg(fixture->tcpci_emul, TCPC_REG_CC_STATUS,
				      &cc_status));
	zassert_true(TCPC_REG_CC_STATUS_LOOK4CONNECTION(cc_status));

	/*
	 * Reconnect the Source partner and verify externally observable PD
	 * Sink power negotiation succeeds. Without re-arming LOOK4CONNECTION,
	 * the TCPC remains presenting Rp against the Source's Rp (seeing OPEN
	 * on both CC lines) and never negotiates power.
	 */
	connect_source_to_port(&fixture->src_partner, &fixture->src_ext, 0,
			       fixture->tcpci_emul, fixture->charger_emul);

	status = host_cmd_typec_status(TEST_PORT);
	zassert_true(status.sop_connected);
	zassert_equal(PD_ROLE_SINK, status.power_role);
}

ZTEST_F(usb_tc_lpm, test_tc_low_power_mode_drp_toggle_alternates_pull)
{
	struct ec_response_typec_status status;
	uint16_t role_ctrl;
	uint16_t cmd;
	int cc_val;

	disconnect_source_from_port(fixture->tcpci_emul, fixture->charger_emul);
	zassert_ok(tcpci_emul_get_reg(fixture->tcpci_emul, TCPC_REG_COMMAND,
				      &cmd));
	zassert_equal(TCPC_REG_COMMAND_I2CIDLE, cmd);

	zassert_ok(tcpci_emul_get_reg(fixture->tcpci_emul, TCPC_REG_ROLE_CTRL,
				      &role_ctrl));
	zassert_true(TCPC_REG_ROLE_CTRL_DRP(role_ctrl));
	zassert_equal(TYPEC_CC_RP, TCPC_REG_ROLE_CTRL_CC1(role_ctrl));
	zassert_equal(TYPEC_CC_RP, TCPC_REG_ROLE_CTRL_CC2(role_ctrl));

	/*
	 * Waking from low power mode while LOOK4CONNECTION remains set should
	 * restart DRP toggling with the opposite starting CC termination (RD)
	 * before returning to I2CIDLE.
	 */
	zassert_ok(tcpc_read(TEST_PORT, TCPC_REG_CC_STATUS, &cc_val));
	zassert_true(WAIT_FOR(
		tcpci_emul_get_reg(fixture->tcpci_emul, TCPC_REG_ROLE_CTRL,
				   &role_ctrl) == 0 &&
			TCPC_REG_ROLE_CTRL_DRP(role_ctrl) &&
			TCPC_REG_ROLE_CTRL_CC1(role_ctrl) == TYPEC_CC_RD &&
			TCPC_REG_ROLE_CTRL_CC2(role_ctrl) == TYPEC_CC_RD,
		USEC_PER_SEC, k_sleep(K_MSEC(2))));
	zassert_true(WAIT_FOR(tcpci_emul_get_reg(fixture->tcpci_emul,
						 TCPC_REG_COMMAND, &cmd) == 0 &&
				      cmd == TCPC_REG_COMMAND_I2CIDLE,
			      USEC_PER_SEC, k_sleep(K_MSEC(2))));

	/* A subsequent LPM wake alternates back to RP. */
	zassert_ok(tcpc_read(TEST_PORT, TCPC_REG_CC_STATUS, &cc_val));
	zassert_true(WAIT_FOR(
		tcpci_emul_get_reg(fixture->tcpci_emul, TCPC_REG_ROLE_CTRL,
				   &role_ctrl) == 0 &&
			TCPC_REG_ROLE_CTRL_DRP(role_ctrl) &&
			TCPC_REG_ROLE_CTRL_CC1(role_ctrl) == TYPEC_CC_RP &&
			TCPC_REG_ROLE_CTRL_CC2(role_ctrl) == TYPEC_CC_RP,
		USEC_PER_SEC, k_sleep(K_MSEC(2))));
	zassert_true(WAIT_FOR(tcpci_emul_get_reg(fixture->tcpci_emul,
						 TCPC_REG_COMMAND, &cmd) == 0 &&
				      cmd == TCPC_REG_COMMAND_I2CIDLE,
			      USEC_PER_SEC, k_sleep(K_MSEC(2))));

	connect_source_to_port(&fixture->src_partner, &fixture->src_ext, 0,
			       fixture->tcpci_emul, fixture->charger_emul);

	status = host_cmd_typec_status(TEST_PORT);
	zassert_true(status.sop_connected);
	zassert_equal(PD_ROLE_SINK, status.power_role);
}

ZTEST_F(usb_tc_lpm, test_tc_low_power_mode_drp_toggle_from_unattached_src)
{
	struct ec_response_typec_status status;
	uint16_t role_ctrl;
	uint16_t cmd;

	disconnect_source_from_port(fixture->tcpci_emul, fixture->charger_emul);

	/*
	 * Force Unattached.SRC (DRP=0, CC1/CC2=Rp), then switch back to
	 * PD_DRP_TOGGLE_ON so the TC state machine hands off from
	 * Unattached.SRC (Rp) to TC_DRP_AUTO_TOGGLE with Rd first.
	 */
	pd_set_dual_role(TEST_PORT, PD_DRP_FORCE_SOURCE);
	zassert_true(WAIT_FOR(
		tcpci_emul_get_reg(fixture->tcpci_emul, TCPC_REG_ROLE_CTRL,
				   &role_ctrl) == 0 &&
			!TCPC_REG_ROLE_CTRL_DRP(role_ctrl) &&
			TCPC_REG_ROLE_CTRL_CC1(role_ctrl) == TYPEC_CC_RP &&
			TCPC_REG_ROLE_CTRL_CC2(role_ctrl) == TYPEC_CC_RP,
		USEC_PER_SEC, k_sleep(K_MSEC(2))));

	pd_set_dual_role(TEST_PORT, PD_DRP_TOGGLE_ON);
	zassert_true(WAIT_FOR(
		tcpci_emul_get_reg(fixture->tcpci_emul, TCPC_REG_ROLE_CTRL,
				   &role_ctrl) == 0 &&
			TCPC_REG_ROLE_CTRL_DRP(role_ctrl) &&
			TCPC_REG_ROLE_CTRL_CC1(role_ctrl) == TYPEC_CC_RD &&
			TCPC_REG_ROLE_CTRL_CC2(role_ctrl) == TYPEC_CC_RD,
		2 * USEC_PER_SEC, k_sleep(K_MSEC(2))));
	zassert_true(WAIT_FOR(tcpci_emul_get_reg(fixture->tcpci_emul,
						 TCPC_REG_COMMAND, &cmd) == 0 &&
				      cmd == TCPC_REG_COMMAND_I2CIDLE,
			      USEC_PER_SEC, k_sleep(K_MSEC(2))));

	connect_source_to_port(&fixture->src_partner, &fixture->src_ext, 0,
			       fixture->tcpci_emul, fixture->charger_emul);

	status = host_cmd_typec_status(TEST_PORT);
	zassert_true(status.sop_connected);
	zassert_equal(PD_ROLE_SINK, status.power_role);
}

ZTEST_SUITE(usb_tc_lpm, drivers_predicate_post_main, usb_tc_lpm_setup,
	    usb_tc_lpm_before, usb_tc_lpm_after, NULL);
