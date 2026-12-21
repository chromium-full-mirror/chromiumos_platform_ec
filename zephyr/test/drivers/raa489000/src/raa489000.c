/* Copyright 2025 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "charge_state.h"
#include "driver/charger/isl923x.h"
#include "driver/charger/isl923x_public.h"
#include "driver/tcpm/raa489000.h"
#include "driver/tcpm/tcpci.h"
#include "ec_commands.h"
#include "emul/emul_common_i2c.h"
#include "emul/emul_isl923x.h"
#include "emul/tcpc/emul_raa489000.h"
#include "emul/tcpc/emul_tcpci.h"
#include "ocpc.h"
#include "test/drivers/charger_utils.h"
#include "test/drivers/tcpci_test_common.h"
#include "test/drivers/test_state.h"
#include "test/drivers/utils.h"
#include "usb_pd.h"
#include "usb_pd_tcpm.h"

#include <zephyr/drivers/emul.h>
#include <zephyr/fff.h>
#include <zephyr/ztest.h>

#define RAA489000_PORT 0
#define RAA489000_EMUL_NODE DT_NODELABEL(raa489000_emul)

FAKE_VALUE_FUNC(bool, pd_vbus_valid_for_bist, int);

ZTEST(tcpc_raa489000, test_check_vendor)
{
	int v;

	zassert_ok(tcpc_read16(RAA489000_PORT, TCPC_REG_VENDOR_ID, &v));
	zassert_equal(v, 0x45b);

	tcpm_dump_registers(RAA489000_PORT);
}

void raa489000_get_rx_message_raw(const struct emul *emul,
				  struct i2c_common_emul_data *common_data,
				  enum usbc_port port)
{
	const struct tcpm_drv *drv = tcpc_config[port].drv;
	struct tcpci_emul_msg msg;
	uint32_t payload[1];
	/* bist mode message header and payload
	 *
	 * TODO(b/359666332): A BIST Test Data message should have 7 data
	 * objects, although this should not affect the results of this test.
	 */
	uint16_t input_header = PD_HEADER(PD_DATA_BIST, PD_ROLE_SINK,
					  PD_ROLE_UFP, /*msg_id=*/0, /*cnt=*/1,
					  /*rev=*/PD_REV30,
					  /*ext=*/false);
	uint32_t input_bdo = BDO(BDO_MODE_TEST_DATA, 0);
	uint8_t buf[sizeof(input_header) + sizeof(input_bdo)];

	*(uint16_t *)buf = input_header;
	*(uint32_t *)(buf + sizeof(input_header)) = input_bdo;

	int head;
	bool bist_enabled;

	RESET_FAKE(pd_vbus_valid_for_bist);
	pd_vbus_valid_for_bist_fake.return_val = true;

	tcpci_emul_set_reg(emul, TCPC_REG_RX_DETECT,
			   TCPC_REG_RX_DETECT_SOP | TCPC_REG_RX_DETECT_SOPP);

	msg.buf = buf;
	msg.cnt = 31;
	msg.sop_type = TCPCI_MSG_SOP;
	zassert_equal(TCPCI_EMUL_TX_SUCCESS,
		      tcpci_emul_add_rx_msg(emul, &msg, true),
		      "Failed to setup emulator message");

	/* Test fail on reading message */
	i2c_common_emul_set_read_fail_reg(common_data, TCPC_REG_RX_BUFFER);
	zassert_equal(EC_ERROR_UNKNOWN,
		      drv->get_message_raw(port, payload, &head), NULL);
	i2c_common_emul_set_read_fail_reg(common_data,
					  I2C_COMMON_EMUL_NO_FAIL_REG);

	/* Test bist mode true */
	msg.buf = buf;
	msg.cnt = sizeof(buf);
	msg.sop_type = TCPCI_MSG_SOP;
	zassert_equal(TCPCI_EMUL_TX_SUCCESS,
		      tcpci_emul_add_rx_msg(emul, &msg, true),
		      "Failed to setup emulator message");

	zassert_equal(EC_SUCCESS, drv->set_bist_test_mode(port, false));
	zassert_equal(EC_SUCCESS, drv->get_message_raw(port, payload, &head),
		      NULL);
	zassert_equal(EC_SUCCESS, drv->get_bist_test_mode(port, &bist_enabled),
		      NULL);
	zassert_true(bist_enabled, "BIST mode should be enabled");

	/* Test bist mode already true */
	zassert_equal(TCPCI_EMUL_TX_SUCCESS,
		      tcpci_emul_add_rx_msg(emul, &msg, true),
		      "Failed to setup emulator message");

	zassert_equal(EC_SUCCESS, drv->set_bist_test_mode(port, true));
	zassert_equal(EC_SUCCESS, drv->get_message_raw(port, payload, &head),
		      NULL);
	zassert_equal(EC_SUCCESS, drv->get_bist_test_mode(port, &bist_enabled),
		      NULL);
	zassert_true(bist_enabled, "BIST mode should be enabled");
}

ZTEST(tcpc_raa489000, test_raa489000_get_rx_message_raw)
{
	const struct emul *raa489000_emul = EMUL_DT_GET(RAA489000_EMUL_NODE);
	struct i2c_common_emul_data *common_data =
		emul_tcpci_generic_get_i2c_common_data(raa489000_emul);

	/* set battery level to avoid entering low battery status */
	test_set_battery_level(75);

	raa489000_get_rx_message_raw(raa489000_emul, common_data,
				     RAA489000_PORT);
}

ZTEST(tcpc_raa489000, test_init_error)
{
	const struct emul *raa489000_emul = EMUL_DT_GET(RAA489000_EMUL_NODE);
	struct i2c_common_emul_data *common_data =
		emul_tcpci_generic_get_i2c_common_data(raa489000_emul);
	const struct tcpm_drv *drv = tcpc_config[RAA489000_PORT].drv;

	/* Fail reading POWER_STATUS during tcpci_tcpm_init to test error path
	 */
	i2c_common_emul_set_read_fail_reg(common_data, TCPC_REG_POWER_STATUS);
	zassert_not_equal(EC_SUCCESS, drv->init(RAA489000_PORT));
	i2c_common_emul_set_read_fail_reg(common_data,
					  I2C_COMMON_EMUL_NO_FAIL_REG);
}

ZTEST(tcpc_raa489000, test_get_actual_current_read_error)
{
	const struct emul *emul = EMUL_DT_GET(DT_NODELABEL(isl923x_emul));
	struct i2c_common_emul_data *common =
		emul_isl923x_get_i2c_common_data(emul);
	const int chgnum = get_charger_num(&isl923x_drv);
	int current = -1;

	isl923x_emul_reset_registers(emul);

	/* A failed ADC read must not update the output current. */
	i2c_common_emul_set_read_fail_reg(common,
					  RAA489000_REG_ADC_CHARGE_CURRENT);
	zassert_equal(EC_ERROR_INVAL,
		      isl923x_drv.get_actual_current(chgnum, &current));
	zassert_equal(current, -1);

	i2c_common_emul_set_read_fail_reg(common, I2C_COMMON_EMUL_NO_FAIL_REG);
	zassert_ok(isl923x_drv.get_actual_current(chgnum, &current));
	zassert_equal(current, 0);
}

ZTEST(tcpc_raa489000, test_enable_linear_charge_read_error)
{
	const struct emul *emul = EMUL_DT_GET(DT_NODELABEL(isl923x_emul));
	struct i2c_common_emul_data *common =
		emul_isl923x_get_i2c_common_data(emul);
	const int prev_chg = charge_get_active_chg_chip();

	isl923x_emul_reset_registers(emul);
	charge_set_active_chg_chip(CHARGER_SECONDARY);

	/* A failed read must not write CONTROL2 back. */
	i2c_common_emul_set_read_fail_reg(common, ISL923X_REG_CONTROL2);
	zassert_equal(EC_ERROR_UNKNOWN,
		      isl923x_drv.enable_linear_charge(CHARGER_PRIMARY, true));
	zassert_equal(isl923x_emul_peek_reg(emul, ISL923X_REG_CONTROL2), 0);

	i2c_common_emul_set_read_fail_reg(common, I2C_COMMON_EMUL_NO_FAIL_REG);
	zassert_ok(isl923x_drv.enable_linear_charge(CHARGER_PRIMARY, true));
	zassert_equal(isl923x_emul_peek_reg(emul, ISL923X_REG_CONTROL2),
		      GENMASK(15, 13));

	charge_set_active_chg_chip(prev_chg);
}

ZTEST(tcpc_raa489000, test_init_clears_psys_when_disabled)
{
	const struct emul *emul = EMUL_DT_GET(DT_NODELABEL(isl923x_emul));
	const int chgnum = get_charger_num(&isl923x_drv);
	uint16_t control1;

	isl923x_emul_reset_registers(emul);
	zassert_ok(
		isl923x_drv.set_option(chgnum, ISL923X_C1_ENABLE_PSYS << 16));
	zassert_true(isl923x_emul_peek_reg(emul, ISL923X_REG_CONTROL1) &
		     ISL923X_C1_ENABLE_PSYS);

	isl923x_drv.init(chgnum);

	control1 = isl923x_emul_peek_reg(emul, ISL923X_REG_CONTROL1);
	zassert_false(control1 & ISL923X_C1_ENABLE_PSYS,
		      "ISL923X_C1_ENABLE_PSYS should be cleared (0x%04x)",
		      control1);
}

ZTEST(tcpc_raa489000, test_set_vsys_compensation_read_error)
{
	const struct emul *emul = EMUL_DT_GET(DT_NODELABEL(isl923x_emul));
	const struct emul *sec_emul =
		EMUL_DT_GET(DT_NODELABEL(isl923x_sec_emul));
	struct i2c_common_emul_data *common =
		emul_isl923x_get_i2c_common_data(emul);
	struct ocpc_data ocpc = {
		.rsys_mo = 52,
		.rbatt_mo = 40,
	};

	isl923x_emul_reset_registers(emul);
	isl923x_emul_reset_registers(sec_emul);
	isl923x_emul_set_device_id(sec_emul, RAA489000_DEV_ID_B0);

	/* A failed read must not write the primary CONTROL10 back. */
	i2c_common_emul_set_read_fail_reg(common, RAA489000_REG_CONTROL10);
	zassert_equal(EC_ERROR_UNKNOWN,
		      isl923x_drv.set_vsys_compensation(CHARGER_SECONDARY,
							&ocpc, 1000, 4200));
	zassert_equal(isl923x_emul_peek_reg(emul, RAA489000_REG_CONTROL10), 0);

	i2c_common_emul_set_read_fail_reg(common, I2C_COMMON_EMUL_NO_FAIL_REG);
	zassert_equal(EC_ERROR_UNIMPLEMENTED,
		      isl923x_drv.set_vsys_compensation(CHARGER_SECONDARY,
							&ocpc, 1000, 4200));
	zassert_equal(isl923x_emul_peek_reg(emul, RAA489000_REG_CONTROL10),
		      RAA489000_C10_ENABLE_DVC_CHARGE_MODE);
}

ZTEST_SUITE(tcpc_raa489000, drivers_predicate_post_main, NULL, NULL, NULL,
	    NULL);
