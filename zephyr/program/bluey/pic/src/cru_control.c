/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

/*
 * PIC board battery CRU protection control.
 *
 * The BMS exposes a CRU protection function through the Alternate
 * Manufacturer Access register (SB_ALT_MANUFACTURER_ACCESS = 0x44).
 * When CRU is enabled, the BMS cuts off the D-FET when SMBus floats or is
 * pulled low (e.g. during EC hibernate / Z5), leaving the system in an
 * AC-only wake state. Permanently disable CRU once during initial EC boot
 * while the AP is off and the EC owns I2C_PORT_BATTERY (I2C_PORT_ADSP).
 *
 * Protocol (via SB_ALT_MANUFACTURER_ACCESS = 0x44):
 *   CRU control register: 0x008C
 *
 *   Read CRU status:
 *     SMBus Block Write 0x44: {0x02, 0x8C, 0x00}
 *     SMBus Block Read  0x44 (on wire):
 *       {count=0x04, 0x8C, 0x00, status_lsb, status_msb}
 *     sb_read_mfgacc_block() strips the leading SMBus byte count internally
 *     (via i2c_read_sized_block()) and validates the echoed register in
 *     data[0..1] (0x8C, 0x00), so the 16-bit status sits in data[2] (LSB)
 *     and data[3] (MSB):
 *       0x0000  Available and disabled
 *       0x0001  Available and enabled
 *       0x8000  Not available (CRU not supported)
 *
 *   Disable CRU:
 *     SMBus Block Write 0x44: {0x04, 0x8C, 0x00, 0x00, 0x00}
 */

#include "battery.h"
#include "battery_smart.h"
#include "chipset.h"
#include "common.h"
#include "hooks.h"

#include <string.h>

#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(cru_control, LOG_LEVEL_INF);

/* CRU control register inside the Alternate Manufacturer Access block */
#define PIC_CRU_REGISTER 0x008C

/* CRU status values */
#define PIC_CRU_STATUS_DISABLED 0x0000
#define PIC_CRU_STATUS_ENABLED 0x0001
#define PIC_CRU_STATUS_UNSUPPORTED 0x8000

/*
 * Status field offsets inside the payload returned by sb_read_mfgacc_block():
 *   data[0..1]: echoed command (0x8C, 0x00)
 *   data[2]:    status LSB
 *   data[3]:    status MSB
 */
#define PIC_CRU_STATUS_BYTE_LSB 2
#define PIC_CRU_STATUS_BYTE_MSB 3
#define PIC_CRU_READ_BUF_SIZE 8

/* SMBus block write byte count: 2-byte register + 2-byte value */
#define PIC_CRU_WRITE_BYTE_COUNT 4

static int pic_cru_read_status(uint16_t *status_out)
{
	int rv;
	uint8_t readback[PIC_CRU_READ_BUF_SIZE];

	/*
	 * Pre-fill with 0xFF so a truncated response (e.g. only the 2-byte
	 * echoed command) cannot be misread as PIC_CRU_STATUS_DISABLED
	 * (0x0000) or PIC_CRU_STATUS_UNSUPPORTED (0x8000).
	 */
	memset(readback, 0xFF, sizeof(readback));

	rv = sb_read_mfgacc_block(PIC_CRU_REGISTER, SB_ALT_MANUFACTURER_ACCESS,
				  readback, sizeof(readback));
	if (rv) {
		LOG_WRN("CRU: read status failed (%d)", rv);
		return rv;
	}

	*status_out = readback[PIC_CRU_STATUS_BYTE_LSB] |
		      ((uint16_t)readback[PIC_CRU_STATUS_BYTE_MSB] << 8);
	return EC_SUCCESS;
}

static int pic_cru_write_disable(void)
{
	const uint8_t write_buf[5] = {
		PIC_CRU_WRITE_BYTE_COUNT,     PIC_CRU_REGISTER & 0xFF,
		PIC_CRU_REGISTER >> 8,	      PIC_CRU_STATUS_DISABLED & 0xFF,
		PIC_CRU_STATUS_DISABLED >> 8,
	};
	int rv;

	rv = sb_write_block(SB_ALT_MANUFACTURER_ACCESS, write_buf,
			    sizeof(write_buf));
	if (rv) {
		LOG_ERR("CRU: disable write failed (%d)", rv);
		return rv;
	}

	return EC_SUCCESS;
}

static int pic_cru_disable(void)
{
	uint16_t status;
	int rv;

	rv = pic_cru_read_status(&status);
	if (rv) {
		LOG_WRN("CRU: cannot read status; attempting disable anyway");
	} else {
		LOG_INF("CRU: status = 0x%04X", status);

		if (status == PIC_CRU_STATUS_UNSUPPORTED) {
			LOG_INF("CRU: not supported by this battery");
			return EC_SUCCESS;
		}

		if (status == PIC_CRU_STATUS_DISABLED) {
			LOG_INF("CRU: already disabled");
			return EC_SUCCESS;
		}

		if (status != PIC_CRU_STATUS_ENABLED) {
			LOG_WRN("CRU: unexpected status 0x%04X, disabling anyway",
				status);
		}
	}

	rv = pic_cru_write_disable();
	if (rv) {
		return rv;
	}

	rv = pic_cru_read_status(&status);
	if (rv) {
		LOG_ERR("CRU: failed to verify post-disable status (%d)", rv);
		return rv;
	}

	if (status != PIC_CRU_STATUS_DISABLED) {
		LOG_ERR("CRU: post-disable status = 0x%04X (expected 0x%04X)",
			status, PIC_CRU_STATUS_DISABLED);
		return EC_ERROR_UNKNOWN;
	}

	LOG_INF("CRU: verified disabled");
	return EC_SUCCESS;
}

static void pic_cru_init(void)
{
	int rv;

	/*
	 * On pic, I2C_PORT_BATTERY shares I2C_PORT_ADSP and is only accessible
	 * by the EC when the AP is off (e.g. skip if late sysjump while AP is
	 * running).
	 */
	if (!chipset_in_state(CHIPSET_STATE_HARD_OFF)) {
		return;
	}

	if (battery_is_present() != BP_YES) {
		LOG_INF("CRU: battery not present, skipping init");
		return;
	}

	rv = pic_cru_disable();
	if (rv) {
		LOG_ERR("CRU: init disable failed (%d)", rv);
	}
}
DECLARE_HOOK(HOOK_INIT, pic_cru_init, HOOK_PRIO_POST_BATTERY_INIT);
