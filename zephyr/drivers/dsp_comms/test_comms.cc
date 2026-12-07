/* Copyright 2024 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include <gtest/gtest.h>
#include <pb_decode.h>
#include <pb_encode.h>
#include <stdint.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/kernel.h>

#include <cstring>
#include <limits>

#include "ap_power/ap_power_events.h"
#include "cros/dsp/client.h"
#include "cros_board_info.h"
#include "drivers/dsp_client.h"
#include "hooks.h"
#include "lid_switch.h"
#include "proto/ec_dsp.pb.h"
#include "pw_assert/check.h"
#include "pw_transport/proto/transport.pb.h"
#include "service/include/cros/dsp/service/driver.hh"
#include "tablet_mode.h"
#include "write_protect.h"

// DECLARE_FAKE_VALUE_FUNC(int, crec_flash_unprotected_read, int, int, char *);

namespace {
constexpr const struct device* kClient =
    DEVICE_DT_GET_OR_NULL(DT_ALIAS(test_dsp_client));
static_assert(DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(test_dsp_client)),
              "Missing alias 'test_dsp_client'");

constexpr const struct i2c_dt_spec kClientBusSpec =
    I2C_DT_SPEC_GET(DT_ALIAS(test_dsp_client));

constexpr const struct gpio_dt_spec kLidOpenInterruptSpec = {
    .port =
        DEVICE_DT_GET(DT_GPIO_CTLR_BY_IDX(DT_ALIAS(test_lid_open), gpios, 0)),
    .pin = DT_GPIO_PIN_BY_IDX(DT_ALIAS(test_lid_open), gpios, 0),
    .dt_flags = 0,
};
constexpr const struct gpio_dt_spec KTabletModeInterruptSpec = {
    .port = DEVICE_DT_GET(
        DT_GPIO_CTLR_BY_IDX(DT_ALIAS(test_tablet_mode), gpios, 0)),
    .pin = DT_GPIO_PIN_BY_IDX(DT_ALIAS(test_tablet_mode), gpios, 0),
    .dt_flags = 0,
};

constexpr const struct gpio_dt_spec kClientInterruptSpec =
    GPIO_DT_SPEC_GET(DT_ALIAS(test_dsp_client), int_gpios);
constexpr const struct gpio_dt_spec kServiceInterruptSpec =
    GPIO_DT_SPEC_GET(DT_ALIAS(test_dsp_service), int_gpios);

constexpr const uint32_t kDefaultBoardVersion = 0x12345678;
constexpr const uint32_t kDefaultOemId = 0x23456789;
constexpr const uint32_t kDefaultSkuId = 0x3456789a;
constexpr const uint32_t kDefaultModelId = 0x456789ab;
constexpr const uint32_t kDefaultFwConfig = 0x56789abc;
constexpr const uint32_t kDefaultPcbSupplier = 0x6789abcd;
constexpr const uint32_t kDefaultSsfc = 0x789abcde;
constexpr const uint64_t kDefaultReworkId = 0x89abcdef01234567;
constexpr const uint32_t kDefaultFactoryCalibrationData = 0x9abcdef0;
constexpr const char* kDefaultDramPartNum = "DRAM-123";
constexpr const char* kDefaultOemName = "Google";
constexpr const uint32_t kDefaultUfsc[] = {
    0x11223344, 0x55667788, 0x99aabbcc, 0xddeeff00};

#define SUSPEND() k_usleep(1)

inline bool IsFlagSet(const pw_transport_Status& status, uint64_t bit) {
  return ((status.flags_mask[bit / 8] >> (bit % 8)) & 0x1) == 1;
}

class DspComms : public ::testing::Test {
 private:
  static void OneTimeInit() {
    static bool is_initialized = false;
    if (is_initialized) {
      return;
    }
    ap_power_ev_send_callbacks(AP_POWER_STARTUP);
    PW_ASSERT(0 == device_init(kClient));
    // We have to poke any CBI value to make sure that it was
    // initialized
    uint32_t ver;
    cbi_get_board_version(&ver);
    is_initialized = true;
  }

 protected:
  DspComms() = default;

  void SetUp() override {
    // RESET_FAKE(crec_flash_unprotected_read);

    // crec_flash_unprotected_read_fake.custom_fake =
    // crec_flash_physical_read; FFF_RESET_HISTORY(); Set default
    // values

    OneTimeInit();
    cbi_create();

    const struct gpio_dt_spec* wp = GPIO_DT_FROM_ALIAS(gpio_wp);
    // wp_l is active-low: physical 1 = WP disabled for deterministic setup.
    ASSERT_EQ(0, gpio_emul_input_set(wp->port, wp->pin, 1));
    dsp_service_update_wp_status();

    ClearTransport();

    SUSPEND();
    ASSERT_EQ(0,
              cbi_set_board_info(
                  CBI_TAG_BOARD_VERSION,
                  reinterpret_cast<const uint8_t*>(&kDefaultBoardVersion),
                  static_cast<uint8_t>(sizeof(kDefaultBoardVersion))));

    ASSERT_EQ(
        0,
        cbi_set_board_info(CBI_TAG_OEM_ID,
                           reinterpret_cast<const uint8_t*>(&kDefaultOemId),
                           static_cast<uint8_t>(sizeof(kDefaultOemId))));

    ASSERT_EQ(
        0,
        cbi_set_board_info(CBI_TAG_SKU_ID,
                           reinterpret_cast<const uint8_t*>(&kDefaultSkuId),
                           static_cast<uint8_t>(sizeof(kDefaultSkuId))));

    ASSERT_EQ(
        0,
        cbi_set_board_info(CBI_TAG_MODEL_ID,
                           reinterpret_cast<const uint8_t*>(&kDefaultModelId),
                           static_cast<uint8_t>(sizeof(kDefaultModelId))));

    ASSERT_EQ(
        0,
        cbi_set_board_info(CBI_TAG_FW_CONFIG,
                           reinterpret_cast<const uint8_t*>(&kDefaultFwConfig),
                           static_cast<uint8_t>(sizeof(kDefaultFwConfig))));

    ASSERT_EQ(0,
              cbi_set_board_info(
                  CBI_TAG_PCB_SUPPLIER,
                  reinterpret_cast<const uint8_t*>(&kDefaultPcbSupplier),
                  static_cast<uint8_t>(sizeof(kDefaultPcbSupplier))));

    ASSERT_EQ(
        0,
        cbi_set_board_info(CBI_TAG_SSFC,
                           reinterpret_cast<const uint8_t*>(&kDefaultSsfc),
                           static_cast<uint8_t>(sizeof(kDefaultSsfc))));

    ASSERT_EQ(
        0,
        cbi_set_board_info(CBI_TAG_REWORK_ID,
                           reinterpret_cast<const uint8_t*>(&kDefaultReworkId),
                           static_cast<uint8_t>(sizeof(kDefaultReworkId))));

    ASSERT_EQ(
        0,
        cbi_set_board_info(
            CBI_TAG_FACTORY_CALIBRATION_DATA,
            reinterpret_cast<const uint8_t*>(&kDefaultFactoryCalibrationData),
            static_cast<uint8_t>(sizeof(kDefaultFactoryCalibrationData))));

    ASSERT_EQ(0,
              cbi_set_board_info(
                  CBI_TAG_DRAM_PART_NUM,
                  reinterpret_cast<const uint8_t*>(kDefaultDramPartNum),
                  static_cast<uint8_t>(std::strlen(kDefaultDramPartNum))));

    ASSERT_EQ(
        0,
        cbi_set_board_info(CBI_TAG_OEM_NAME,
                           reinterpret_cast<const uint8_t*>(kDefaultOemName),
                           static_cast<uint8_t>(std::strlen(kDefaultOemName))));

    ASSERT_EQ(0,
              cbi_set_board_info(CBI_TAG_UFSC,
                                 reinterpret_cast<const uint8_t*>(kDefaultUfsc),
                                 static_cast<uint8_t>(sizeof(kDefaultUfsc))));

    gpio_callbacks_.handler = [](const struct device* port,
                                 struct gpio_callback*,
                                 gpio_port_pins_t pins) {
      while (pins != 0) {
        int pin = __builtin_ctz(pins);
        int value = gpio_emul_output_get(port, pin);
        SUSPEND();
        gpio_emul_input_set(
            kClientInterruptSpec.port, kClientInterruptSpec.pin, value);

        SUSPEND();
        pins &= ~BIT(pin);
      }
    };
    gpio_callbacks_.pin_mask = BIT(kServiceInterruptSpec.pin);

    int current_service_pin_value = gpio_emul_output_get(
        kServiceInterruptSpec.port, kServiceInterruptSpec.pin);

    gpio_emul_input_set(kClientInterruptSpec.port,
                        kClientInterruptSpec.pin,
                        current_service_pin_value);
    ASSERT_EQ(0,
              gpio_add_callback_dt(&kServiceInterruptSpec, &gpio_callbacks_));
  }

  void TearDown() override {
    gpio_remove_callback_dt(&kServiceInterruptSpec, &gpio_callbacks_);
    ClearTransport();
    tablet_reset();
    k_msleep(DSP_SERVICE_MODE_HANDLE_DELAY_MS * 5);
  }

  void ClearTransport() {
    uint8_t data[CONFIG_PLATFORM_EC_DSP_RESPONSE_BUFFER_SIZE];

    k_msleep(1);
    i2c_read_dt(&kClientBusSpec, data, sizeof(data));
    i2c_read_dt(&kClientBusSpec, data, sizeof(data));
  }

  int SendServiceRequest(const cros_dsp_comms_EcService& service) {
    uint8_t buffer[cros_dsp_comms_EcService_size];
    pb_ostream_t stream = pb_ostream_from_buffer(buffer, sizeof(buffer));

    PW_CHECK(pb_encode(&stream, cros_dsp_comms_EcService_fields, &service));

    printk("Writing %zu bytes\n", stream.bytes_written);
    return i2c_write_dt(&kClientBusSpec, buffer, stream.bytes_written);
  }

  pw_transport_Status ReadStatus() {
    pw_transport_Status status;
    uint8_t status_buffer[pw_transport_Status_size + 4] = {0};
    PW_CHECK_INT_EQ(
        0, i2c_read_dt(&kClientBusSpec, status_buffer, sizeof(status_buffer)));
    pb_istream_t istream =
        pb_istream_from_buffer(status_buffer, ARRAY_SIZE(status_buffer));
    PW_CHECK(
        pb_decode_delimited(&istream, pw_transport_Status_fields, &status));
    return status;
  }

  struct gpio_callback gpio_callbacks_ = {};
};

TEST_F(DspComms, ReadUnsupportedTag) {
  uint32_t out;
  uint8_t size = static_cast<uint8_t>(sizeof(out));

  ASSERT_EQ(-EINVAL,
            cbi_remote_get_board_info(
                CBI_TAG_COUNT, reinterpret_cast<uint8_t*>(&out), &size));
}

TEST_F(DspComms, FailToReadSmallBuffer) {
  uint8_t out;
  uint8_t size = static_cast<uint8_t>(sizeof(out));

  EXPECT_EQ(
      -ENOMEM,
      cbi_remote_get_board_info(
          CBI_TAG_BOARD_VERSION, reinterpret_cast<uint8_t*>(&out), &size));

  EXPECT_EQ(-ENOMEM,
            cbi_remote_get_board_info(
                CBI_TAG_REWORK_ID, reinterpret_cast<uint8_t*>(&out), &size));

  EXPECT_EQ(
      -ENOMEM,
      cbi_remote_get_board_info(
          CBI_TAG_DRAM_PART_NUM, reinterpret_cast<uint8_t*>(&out), &size));
}

TEST_F(DspComms, TimeoutReadCbiValue) {
  uint32_t out;
  uint8_t size = static_cast<uint8_t>(sizeof(out));

  TearDown();
  ASSERT_EQ(
      -EAGAIN,
      cbi_remote_get_board_info(
          CBI_TAG_BOARD_VERSION, reinterpret_cast<uint8_t*>(&out), &size));
  k_msleep(CONFIG_PLATFORM_EC_DSP_CLIENT_TIMEOUT_MS * 2);
}

TEST_F(DspComms, SendTwoRequests) {
  cros_dsp_comms_EcService service = {
      .which_request = cros_dsp_comms_EcService_get_cbi_flags_tag,
      .request =
          {
              .get_cbi_flags =
                  {
                      .which = cros_dsp_comms_CbiFlag_VERSION,
                  },
          },
  };

  ASSERT_EQ(0, SendServiceRequest(service));
  ASSERT_EQ(-EIO, SendServiceRequest(service));
}

TEST_F(DspComms, ProcessingError) {
  // Create an invalid service request.
  ASSERT_EQ(-EINVAL,
            dsp_client_get_cbi_flags(
                kClient, static_cast<cros_dsp_comms_CbiFlag>(99), nullptr));
}

TEST_F(DspComms, ResponseLengthExceedsBufferSize) {
  gpio_remove_callback_dt(&kServiceInterruptSpec, &gpio_callbacks_);

  struct gpio_callback custom_cb;
  custom_cb.handler =
      [](const struct device*, struct gpio_callback*, gpio_port_pins_t) {
        auto* data = static_cast<struct dsp_client_data*>(kClient->data);
        data->pending_response_length = sizeof(data->response_buffer) + 1;
        k_event_post(&data->response_ready_event, 1);
      };
  custom_cb.pin_mask = BIT(kServiceInterruptSpec.pin);
  ASSERT_EQ(0, gpio_add_callback_dt(&kServiceInterruptSpec, &custom_cb));

  cros_dsp_comms_GetCbiFlagsResponse response;
  EXPECT_EQ(-EMSGSIZE,
            dsp_client_get_cbi_flags(
                kClient, cros_dsp_comms_CbiFlag_VERSION, &response));

  gpio_remove_callback_dt(&kServiceInterruptSpec, &custom_cb);
}

TEST_F(DspComms, ReadCbiVersion) {
  uint32_t out;
  uint8_t size = static_cast<uint8_t>(sizeof(out));

  ASSERT_EQ(
      0,
      cbi_remote_get_board_info(
          CBI_TAG_BOARD_VERSION, reinterpret_cast<uint8_t*>(&out), &size));
  ASSERT_EQ(kDefaultBoardVersion, out);
  ASSERT_EQ(size, static_cast<uint8_t>(sizeof(out)));
}

TEST_F(DspComms, ReadCbiOemId) {
  uint32_t out;
  uint8_t size = static_cast<uint8_t>(sizeof(out));

  ASSERT_EQ(0,
            cbi_remote_get_board_info(
                CBI_TAG_OEM_ID, reinterpret_cast<uint8_t*>(&out), &size));
  ASSERT_EQ(kDefaultOemId, out);
  ASSERT_EQ(size, static_cast<uint8_t>(sizeof(out)));
}

TEST_F(DspComms, ReadCbiSkuId) {
  uint32_t out;
  uint8_t size = static_cast<uint8_t>(sizeof(out));

  ASSERT_EQ(0,
            cbi_remote_get_board_info(
                CBI_TAG_SKU_ID, reinterpret_cast<uint8_t*>(&out), &size));
  ASSERT_EQ(kDefaultSkuId, out);
  ASSERT_EQ(size, static_cast<uint8_t>(sizeof(out)));
}

TEST_F(DspComms, ReadCbiModelId) {
  uint32_t out;
  uint8_t size = static_cast<uint8_t>(sizeof(out));

  ASSERT_EQ(0,
            cbi_remote_get_board_info(
                CBI_TAG_MODEL_ID, reinterpret_cast<uint8_t*>(&out), &size));
  ASSERT_EQ(kDefaultModelId, out);
  ASSERT_EQ(size, static_cast<uint8_t>(sizeof(out)));
}

TEST_F(DspComms, ReadCbiFwConfig) {
  uint32_t out;
  uint8_t size = static_cast<uint8_t>(sizeof(out));

  ASSERT_EQ(0,
            cbi_remote_get_board_info(
                CBI_TAG_FW_CONFIG, reinterpret_cast<uint8_t*>(&out), &size));
  ASSERT_EQ(kDefaultFwConfig, out);
  ASSERT_EQ(size, static_cast<uint8_t>(sizeof(out)));
}

TEST_F(DspComms, ReadCbiPcbSupplier) {
  uint32_t out;
  uint8_t size = static_cast<uint8_t>(sizeof(out));

  ASSERT_EQ(0,
            cbi_remote_get_board_info(
                CBI_TAG_PCB_SUPPLIER, reinterpret_cast<uint8_t*>(&out), &size));
  ASSERT_EQ(kDefaultPcbSupplier, out);
  ASSERT_EQ(size, static_cast<uint8_t>(sizeof(out)));
}

TEST_F(DspComms, ReadCbiSsfc) {
  uint32_t out;
  uint8_t size = static_cast<uint8_t>(sizeof(out));

  ASSERT_EQ(0,
            cbi_remote_get_board_info(
                CBI_TAG_SSFC, reinterpret_cast<uint8_t*>(&out), &size));
  ASSERT_EQ(kDefaultSsfc, out);
  ASSERT_EQ(size, static_cast<uint8_t>(sizeof(out)));
}

TEST_F(DspComms, ReadCbiReworkId) {
  uint64_t out;
  uint8_t size = static_cast<uint8_t>(sizeof(out));

  ASSERT_EQ(0,
            cbi_remote_get_board_info(
                CBI_TAG_REWORK_ID, reinterpret_cast<uint8_t*>(&out), &size));
  ASSERT_EQ(kDefaultReworkId, out);
  ASSERT_EQ(size, static_cast<uint8_t>(sizeof(out)));
}

TEST_F(DspComms, ReadCbiFactoryCalibrationData) {
  uint32_t out;
  uint8_t size = static_cast<uint8_t>(sizeof(out));

  ASSERT_EQ(0,
            cbi_remote_get_board_info(CBI_TAG_FACTORY_CALIBRATION_DATA,
                                      reinterpret_cast<uint8_t*>(&out),
                                      &size));
  ASSERT_EQ(kDefaultFactoryCalibrationData, out);
  ASSERT_EQ(size, static_cast<uint8_t>(sizeof(out)));
}

TEST_F(DspComms, ReadCbiDramPartNum) {
  char out[80];
  uint8_t size = sizeof(out);

  ASSERT_EQ(0,
            cbi_remote_get_board_info(
                CBI_TAG_DRAM_PART_NUM, reinterpret_cast<uint8_t*>(out), &size));
  ASSERT_STREQ(kDefaultDramPartNum, out);
  ASSERT_LE(size, sizeof(out));
}

TEST_F(DspComms, ReadCbiOemName) {
  char out[80];
  uint8_t size = sizeof(out);

  ASSERT_EQ(0,
            cbi_remote_get_board_info(
                CBI_TAG_OEM_NAME, reinterpret_cast<uint8_t*>(out), &size));
  ASSERT_STREQ(kDefaultOemName, out);
  ASSERT_LE(size, sizeof(out));
}

TEST_F(DspComms, ReadCbiUfsc) {
  uint32_t out[4];
  uint8_t size = sizeof(out);

  ASSERT_EQ(0,
            cbi_remote_get_board_info(
                CBI_TAG_UFSC, reinterpret_cast<uint8_t*>(out), &size));
  ASSERT_EQ(0, memcmp(out, kDefaultUfsc, sizeof(out)));
  ASSERT_EQ(size, static_cast<uint8_t>(sizeof(out)));
}

TEST_F(DspComms, LidPosition) {
  // Remove the callbacks for the GPIO. These callbacks forward the interrupt
  // from the service to the client. In this test, we want to manually do the
  // status read and assert the status values.
  gpio_remove_callback_dt(&kServiceInterruptSpec, &gpio_callbacks_);
  // Emulate lid open
  gpio_emul_input_set(kLidOpenInterruptSpec.port, kLidOpenInterruptSpec.pin, 1);
  // Emulate clamshell mode (uses a low active)
  gpio_emul_input_set(
      KTabletModeInterruptSpec.port, KTabletModeInterruptSpec.pin, 1);
  hook_notify(HOOK_INIT);
  auto status = ReadStatus();
  ASSERT_TRUE(
      IsFlagSet(status, cros_dsp_comms_StatusFlag_STATUS_FLAG_LID_OPEN));
  ASSERT_FALSE(
      IsFlagSet(status, cros_dsp_comms_StatusFlag_STATUS_FLAG_TABLET_MODE));
}

#ifdef CONFIG_PLATFORM_EC_DSP_REMOTE_LID_ANGLE
TEST_F(DspComms, LidAnglePeripheralEnableIsNoOp) {
  // Verify lid_angle_peripheral_enable can be called with enable=1
  // This is a no-op function when DSP handles lid angle
  lid_angle_peripheral_enable(1);

  // Verify lid_angle_peripheral_enable can be called with enable=0
  // This is a no-op function when DSP handles lid angle
  lid_angle_peripheral_enable(0);

  // No assertions needed - the function is a no-op
  // The test verifies that the function exists and can be called without errors
}
#endif /* CONFIG_PLATFORM_EC_DSP_REMOTE_LID_ANGLE */

TEST_F(DspComms, DspServiceNotebookMode) {
  // Send a notebook mode change request
  cros_dsp_comms_EcService service = {
      .which_request = cros_dsp_comms_EcService_notify_notebook_mode_change_tag,
      .request =
          {
              .notify_notebook_mode_change =
                  {
                      .new_mode =
                          cros_dsp_comms_NotebookMode_NOTEBOOK_MODE_NOTEBOOK,
                  },
          },
  };

  // Reset tablet mode to ensure clean state
  tablet_reset();

  ASSERT_EQ(0, SendServiceRequest(service));

  // Verify that mode_val is set to 0
  ASSERT_EQ(0, cros::dsp::service::driver.get_mode_val());

  k_msleep(DSP_SERVICE_MODE_HANDLE_DELAY_MS * 10);
  ASSERT_EQ(0, tablet_get_mode());
}

TEST_F(DspComms, DspServiceTabletMode) {
  // Send a tablet mode change request
  cros_dsp_comms_EcService service = {
      .which_request = cros_dsp_comms_EcService_notify_notebook_mode_change_tag,
      .request =
          {
              .notify_notebook_mode_change =
                  {
                      .new_mode =
                          cros_dsp_comms_NotebookMode_NOTEBOOK_MODE_TABLET,
                  },
          },
  };

  ASSERT_EQ(0, SendServiceRequest(service));

  // Verify that mode_val is set to 1
  ASSERT_EQ(1, cros::dsp::service::driver.get_mode_val());

  k_msleep(DSP_SERVICE_MODE_HANDLE_DELAY_MS * 10);
  ASSERT_EQ(1, tablet_get_mode());
}

TEST_F(DspComms, DspServiceNotebookModeWhileLidClosed) {
  // Remove the GPIO callbacks to prevent spontaneous client interrupt
  // processing from colliding with manual service requests over the shared I2C
  // bus.
  gpio_remove_callback_dt(&kServiceInterruptSpec, &gpio_callbacks_);
  ClearTransport();

  // Ensure lid is initially open
  gpio_emul_input_set(kLidOpenInterruptSpec.port, kLidOpenInterruptSpec.pin, 1);
  k_msleep(100);
  hook_notify(HOOK_LID_CHANGE);
  ASSERT_TRUE(lid_is_open());

  // Enter tablet mode first
  cros_dsp_comms_EcService tablet_service = {
      .which_request = cros_dsp_comms_EcService_notify_notebook_mode_change_tag,
      .request =
          {
              .notify_notebook_mode_change =
                  {
                      .new_mode =
                          cros_dsp_comms_NotebookMode_NOTEBOOK_MODE_TABLET,
                  },
          },
  };
  ASSERT_EQ(0, SendServiceRequest(tablet_service));
  ASSERT_EQ(1, cros::dsp::service::driver.get_mode_val());
  k_msleep(DSP_SERVICE_MODE_HANDLE_DELAY_MS * 5);
  ASSERT_EQ(1, tablet_get_mode());

  // Simulate lid closing rapidly
  gpio_emul_input_set(kLidOpenInterruptSpec.port, kLidOpenInterruptSpec.pin, 0);
  k_msleep(100);
  hook_notify(HOOK_LID_CHANGE);
  ASSERT_FALSE(lid_is_open());

  // Send notebook mode change while lid is closed
  cros_dsp_comms_EcService notebook_service = {
      .which_request = cros_dsp_comms_EcService_notify_notebook_mode_change_tag,
      .request =
          {
              .notify_notebook_mode_change =
                  {
                      .new_mode =
                          cros_dsp_comms_NotebookMode_NOTEBOOK_MODE_NOTEBOOK,
                  },
          },
  };
  ASSERT_EQ(0, SendServiceRequest(notebook_service));
  ASSERT_EQ(0, cros::dsp::service::driver.get_mode_val());

  k_msleep(DSP_SERVICE_MODE_HANDLE_DELAY_MS * 5);
  ASSERT_EQ(0, tablet_get_mode());

  // Restore lid open state
  gpio_emul_input_set(kLidOpenInterruptSpec.port, kLidOpenInterruptSpec.pin, 1);
  k_msleep(100);
  hook_notify(HOOK_LID_CHANGE);
}

TEST_F(DspComms, WriteProtectStatusFlag) {
  const struct gpio_dt_spec* wp = GPIO_DT_FROM_ALIAS(gpio_wp);
  cros_dsp_comms_EcService reset_req = {
      .which_request = cros_dsp_comms_EcService_reset_connection_tag,
      .request = {},
  };
  gpio_remove_callback_dt(&kServiceInterruptSpec, &gpio_callbacks_);

  // Emulate write protect asserted (gpio_wp_l is active-low -> physical 0)
  // and verify ResetConnectionRequest populates STATUS_FLAG_WP_DISABLED=0.
  ASSERT_EQ(0, gpio_emul_input_set(wp->port, wp->pin, 0));
  ASSERT_TRUE(write_protect_is_asserted());
  ASSERT_EQ(0, SendServiceRequest(reset_req));
  auto status = ReadStatus();
  ASSERT_FALSE(
      IsFlagSet(status, cros_dsp_comms_StatusFlag_STATUS_FLAG_WP_DISABLED));

  // Emulate write protect disabled (gpio_wp_l is active-low -> physical 1)
  // and verify ResetConnectionRequest populates STATUS_FLAG_WP_DISABLED=1.
  ASSERT_EQ(0, gpio_emul_input_set(wp->port, wp->pin, 1));
  ASSERT_FALSE(write_protect_is_asserted());
  ASSERT_EQ(0, SendServiceRequest(reset_req));
  status = ReadStatus();
  ASSERT_TRUE(
      IsFlagSet(status, cros_dsp_comms_StatusFlag_STATUS_FLAG_WP_DISABLED));
}

TEST_F(DspComms, RemoteWriteProtectPropagation) {
  const struct gpio_dt_spec* wp = GPIO_DT_FROM_ALIAS(gpio_wp);

  // Emulate write protect asserted -> HOOK_SECOND detects change and notifies
  ASSERT_EQ(0, gpio_emul_input_set(wp->port, wp->pin, 0));
  ASSERT_TRUE(write_protect_is_asserted());
  hook_notify(HOOK_SECOND);
  k_msleep(50);
  ASSERT_TRUE(remote_write_protect_is_asserted());

  // Repeated HOOK_SECOND with unchanged WP must not assert the interrupt pin
  // (service interrupt is active-low: physical 1 = CROS_DSP_GPIO_OFF).
  ASSERT_EQ(1,
            gpio_emul_output_get(kServiceInterruptSpec.port,
                                 kServiceInterruptSpec.pin));
  gpio_remove_callback_dt(&kServiceInterruptSpec, &gpio_callbacks_);
  hook_notify(HOOK_SECOND);
  ASSERT_EQ(1,
            gpio_emul_output_get(kServiceInterruptSpec.port,
                                 kServiceInterruptSpec.pin));
  ASSERT_EQ(0, gpio_add_callback_dt(&kServiceInterruptSpec, &gpio_callbacks_));

  // Emulate write protect disabled -> HOOK_SECOND detects change and notifies
  ASSERT_EQ(0, gpio_emul_input_set(wp->port, wp->pin, 1));
  ASSERT_FALSE(write_protect_is_asserted());
  hook_notify(HOOK_SECOND);
  k_msleep(50);
  ASSERT_FALSE(remote_write_protect_is_asserted());

  // Verify STATUS_FLAG_WP_DISABLED survives a CBI RPC response (kBitsToKeep)
  uint32_t ver = 0;
  uint8_t size = static_cast<uint8_t>(sizeof(ver));
  ASSERT_EQ(
      0,
      cbi_remote_get_board_info(
          CBI_TAG_BOARD_VERSION, reinterpret_cast<uint8_t*>(&ver), &size));
  ASSERT_EQ(kDefaultBoardVersion, ver);
  ASSERT_FALSE(remote_write_protect_is_asserted());

  // Re-assert write protect -> client must return to protected
  ASSERT_EQ(0, gpio_emul_input_set(wp->port, wp->pin, 0));
  ASSERT_TRUE(write_protect_is_asserted());
  hook_notify(HOOK_SECOND);
  k_msleep(50);
  ASSERT_TRUE(remote_write_protect_is_asserted());
}

TEST_F(DspComms, WriteProtectUpdatedOnCbiProcessingError) {
  const struct gpio_dt_spec* wp = GPIO_DT_FROM_ALIAS(gpio_wp);

  // Sync client to WP-disabled state first.
  ASSERT_EQ(0, gpio_emul_input_set(wp->port, wp->pin, 0));
  hook_notify(HOOK_SECOND);
  k_msleep(50);
  ASSERT_TRUE(remote_write_protect_is_asserted());
  ASSERT_EQ(0, gpio_emul_input_set(wp->port, wp->pin, 1));
  hook_notify(HOOK_SECOND);
  k_msleep(50);
  ASSERT_FALSE(remote_write_protect_is_asserted());

  // Update service WP to asserted without forwarding the interrupt to the
  // client so the client still holds the stale WP-disabled state.
  gpio_remove_callback_dt(&kServiceInterruptSpec, &gpio_callbacks_);
  ASSERT_EQ(0, gpio_emul_input_set(wp->port, wp->pin, 0));
  ASSERT_TRUE(write_protect_is_asserted());
  dsp_service_update_wp_status();
  ClearTransport();
  ASSERT_EQ(0, gpio_add_callback_dt(&kServiceInterruptSpec, &gpio_callbacks_));
  ASSERT_FALSE(remote_write_protect_is_asserted());

  // Trigger a CBI request that returns STATUS_FLAG_PROCESSING_ERROR. The
  // client must still apply STATUS_FLAG_WP_DISABLED=0 from the status frame.
  ASSERT_EQ(-EINVAL,
            dsp_client_get_cbi_flags(
                kClient, static_cast<cros_dsp_comms_CbiFlag>(99), nullptr));
  ASSERT_TRUE(remote_write_protect_is_asserted());
}

TEST_F(DspComms, WriteProtectPollDuringHasResponse) {
  const struct gpio_dt_spec* wp = GPIO_DT_FROM_ALIAS(gpio_wp);
  cros_dsp_comms_EcService cbi_req = {
      .which_request = cros_dsp_comms_EcService_get_cbi_flags_tag,
      .request =
          {
              .get_cbi_flags =
                  {
                      .which = cros_dsp_comms_CbiFlag_VERSION,
                  },
          },
  };
  gpio_remove_callback_dt(&kServiceInterruptSpec, &gpio_callbacks_);

  // Stage a CBI response and read the status header so the transport enters
  // HAS_RESPONSE while the response body is still unread.
  ASSERT_EQ(0, SendServiceRequest(cbi_req));
  k_msleep(20);
  auto status = ReadStatus();
  ASSERT_TRUE(
      IsFlagSet(status, cros_dsp_comms_StatusFlag_STATUS_FLAG_RESPONSE_READY));
  ASSERT_TRUE(
      IsFlagSet(status, cros_dsp_comms_StatusFlag_STATUS_FLAG_WP_DISABLED));
  ASSERT_GT(status.response_length, 0u);

  // Toggle WP during HAS_RESPONSE: SetStatusBit() invokes
  // NotifyClientCallback(false) without giving data_processing_semaphore_,
  // so PollWpStatus() must release it before returning.
  ASSERT_EQ(0, gpio_emul_input_set(wp->port, wp->pin, 0));
  ASSERT_TRUE(write_protect_is_asserted());
  hook_notify(HOOK_SECOND);

  // Reading the staged CBI response must still succeed (semaphore not leaked)
  // and transition HAS_RESPONSE -> HAS_STATUS with the updated WP bit.
  uint8_t resp_buf[CONFIG_PLATFORM_EC_DSP_RESPONSE_BUFFER_SIZE] = {0};
  ASSERT_LE(status.response_length, sizeof(resp_buf));
  ASSERT_EQ(0, i2c_read_dt(&kClientBusSpec, resp_buf, status.response_length));
  cros_dsp_comms_GetCbiFlagsResponse resp =
      cros_dsp_comms_GetCbiFlagsResponse_init_zero;
  pb_istream_t istream =
      pb_istream_from_buffer(resp_buf, status.response_length);
  ASSERT_TRUE(
      pb_decode(&istream, cros_dsp_comms_GetCbiFlagsResponse_fields, &resp));
  ASSERT_EQ(cros_dsp_comms_GetCbiFlagsResponse_flags_32_tag, resp.which_flags);
  ASSERT_EQ(kDefaultBoardVersion, resp.flags.flags_32);

  status = ReadStatus();
  ASSERT_FALSE(
      IsFlagSet(status, cros_dsp_comms_StatusFlag_STATUS_FLAG_WP_DISABLED));
}

TEST_F(DspComms, WriteProtectFailsClosedOnStatusReadError) {
  const struct gpio_dt_spec* wp = GPIO_DT_FROM_ALIAS(gpio_wp);

  // Sync client to WP-disabled state first.
  ASSERT_EQ(0, gpio_emul_input_set(wp->port, wp->pin, 0));
  hook_notify(HOOK_SECOND);
  k_msleep(50);
  ASSERT_TRUE(remote_write_protect_is_asserted());
  ASSERT_EQ(0, gpio_emul_input_set(wp->port, wp->pin, 1));
  hook_notify(HOOK_SECOND);
  k_msleep(50);
  ASSERT_FALSE(remote_write_protect_is_asserted());

  // Drain any pending service status and pulse the client interrupt so
  // dsp_client_read_status() encounters an I2C read error; cached WP state
  // must fail closed instead of retaining stale unlocked state.
  gpio_remove_callback_dt(&kServiceInterruptSpec, &gpio_callbacks_);
  ClearTransport();
  ASSERT_EQ(0,
            gpio_emul_input_set(
                kClientInterruptSpec.port, kClientInterruptSpec.pin, 0));
  k_msleep(50);
  ASSERT_EQ(0,
            gpio_emul_input_set(
                kClientInterruptSpec.port, kClientInterruptSpec.pin, 1));
  ASSERT_TRUE(remote_write_protect_is_asserted());
}

}  // namespace
