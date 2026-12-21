/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef PLATFORM_EC_ZEPHYR_DRIVERS_IMVP_RTQ3700_H_
#define PLATFORM_EC_ZEPHYR_DRIVERS_IMVP_RTQ3700_H_

#include <zephyr/device.h>
#include <zephyr/sys/util.h>
#include <zephyr/types.h>

/* PMBus PAGE command (standard PMBus 0x00). */
#define RTQ3700_PAGE_REG 0x00

/* Global registers live on page 0x00. */
#define RTQ3700_PAGE_GLOBAL 0x00

/* NVM (user) pages programmed by the Richtek design tool output. */
#define RTQ3700_PAGE_NVM0 0x50
#define RTQ3700_PAGE_NVM_LAST 0x58

/* NVM Status_0, one copy per NVM page, at 0xED. */
#define RTQ3700_NVM_STATUS_REG 0xED
#define RTQ3700_NVM_STATUS_LOAD_DONE BIT(7)
#define RTQ3700_NVM_STATUS_PGM_DONE BIT(6)
#define RTQ3700_NVM_STATUS_PGM_ALLOW BIT(5)
#define RTQ3700_NVM_STATUS_OTP_OVERFLOW BIT(2)
#define RTQ3700_NVM_STATUS_PGM_FAIL BIT(1)
#define RTQ3700_NVM_STATUS_CHECKSUM_ERR BIT(0)
#define RTQ3700_NVM_STATUS_OK 0xE0

/* PMBus commands used by the NVM programming flow. */
#define RTQ3700_CMD_STORE_USER_ALL 0x15
#define RTQ3700_CMD_RESTORE_USER_ALL 0x16

/* Manufacturer / NVM registers, page 0x00. */
#define RTQ3700_MFR_ID_REG 0x99
#define RTQ3700_MFR_MODEL_REG 0x9A
#define RTQ3700_MFR_REVISION_REG 0x9B
#define RTQ3700_MFR_CONFIG_ID_REG 0x9E
#define RTQ3700_MFR_PROJECT_CODE_REG 0x9F
#define RTQ3700_MFR_FW_VERSION_REG 0xEF
#define RTQ3700_MFR_NVM_CHECKSUM_REG 0xF0
#define RTQ3700_NVM_PASSWORD_REG 0xFC

/* MFR_ID / MFR_MODEL are PMBus block reads of USASCII "RT" / "FH". */
#define RTQ3700_MFR_ID 0x5452
#define RTQ3700_MFR_MODEL_FH 0x4846

/*
 * NVM password.  0xFC is a 16-bit register (the key is the same width as
 * MFR_PASSWORD_SET_1), so it must be written as a PMBus Write Word; any value
 * other than the key locks the protected bank again.
 */
#define RTQ3700_NVM_PASSWORD 0x2454
#define RTQ3700_NVM_LOCK_VALUE 0x0000

/* Only the low 10 bits of MFR_NVM_CHECKSUM are the NVM checksum. */
#define RTQ3700_NVM_CHECKSUM_MASK 0x03FF

/* Auto calibration trigger, page 0x50 register 0x20. */
#define RTQ3700_REDO_AUTOK_REG 0x20
#define RTQ3700_REDO_AUTOK_START 0x01

#endif /* PLATFORM_EC_ZEPHYR_DRIVERS_IMVP_RTQ3700_H_ */
