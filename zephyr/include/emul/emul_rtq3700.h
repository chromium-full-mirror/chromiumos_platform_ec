/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

/**
 * @file
 * @brief Emulator for Richtek RTQ3700FH IMVP9.3 PWM Controller
 */

#ifndef PLATFORM_EC_ZEPHYR_INCLUDE_EMUL_EMUL_RTQ3700_H_
#define PLATFORM_EC_ZEPHYR_INCLUDE_EMUL_EMUL_RTQ3700_H_

#include <zephyr/drivers/emul.h>

/**
 * @brief Read register byte from rtq3700 emulator
 *
 * The MFR_ID (0x99) / MFR_MODEL (0x9A) registers are modelled as PMBus block
 * reads, MFR_NVM_CHECKSUM (0xF0) as a 32-bit read and NVM Status_0 (0xED) as
 * a plain byte. Other registers on the currently selected page return the
 * value last written to them.
 *
 * @param emul Pointer to I2C rtq3700 emulator
 * @param reg Address of register
 * @param val Pointer where byte to read should be stored
 *
 * @return 0 on success
 * @return -EINVAL when val is NULL or the page is out of range
 */
int rtq3700_emul_read_reg(const struct emul *emul, int reg, uint8_t *val);

/**
 * @brief Reset all registers of the rtq3700 emulator to their default values.
 *
 * @param emul Pointer to I2C rtq3700 emulator
 */
void rtq3700_emul_reset_regs(const struct emul *emul);

/**
 * @brief Set the NVM Status_0 value (page 0x50, register 0xED) reported by the
 *        emulator. Used by tests to simulate NVM programming/reload failures.
 *
 * @param emul Pointer to I2C rtq3700 emulator
 * @param stat Status value to report (0xE0 is a healthy part)
 */
void rtq3700_emul_set_nvm_stat(const struct emul *emul, uint8_t stat);

/**
 * @brief Set the MFR_ID value returned as a PMBus block read.
 *
 * @param emul Pointer to I2C rtq3700 emulator
 * @param id Two-character identifier, low byte first (0x5452 == "RT")
 */
void rtq3700_emul_set_mfr_id(const struct emul *emul, uint16_t id);

/**
 * @brief Set the MFR_MODEL value returned as a PMBus block read.
 *
 * @param emul Pointer to I2C rtq3700 emulator
 * @param model Two-character identifier, low byte first (0x4846 == "FH")
 */
void rtq3700_emul_set_mfr_model(const struct emul *emul, uint16_t model);

/**
 * @brief Set the checksum currently loaded from NVM (MFR_NVM_CHECKSUM).
 *
 * @param emul Pointer to I2C rtq3700 emulator
 * @param checksum 32-bit value reported by register 0xF0
 */
void rtq3700_emul_set_checksum(const struct emul *emul, uint32_t checksum);

/**
 * @brief Set the checksum that becomes active after STORE_USER_ALL (0x15).
 *
 * Since the emulator does not decode the NVM image, tests use this to model
 * the checksum the part reports once the image has been committed.
 *
 * @param emul Pointer to I2C rtq3700 emulator
 * @param checksum 32-bit value reported by register 0xF0 after a store
 */
void rtq3700_emul_set_program_checksum(const struct emul *emul,
				       uint32_t checksum);

/**
 * @brief Read the checksum currently reported by parse MFR_NVM_CHECKSUM.
 *
 * @param emul Pointer to I2C rtq3700 emulator
 *
 * @return 32-bit value reported by register 0xF0
 */
uint32_t rtq3700_emul_get_checksum(const struct emul *emul);

/**
 * @brief Report whether the emulator NVM bank is currently unlocked.
 *
 * @param emul Pointer to I2C rtq3700 emulator
 *
 * @return true if the correct password was written last, false otherwise
 */
bool rtq3700_emul_is_unlocked(const struct emul *emul);

/**
 * @brief Return the number of bytes written to the NVM bank (pages 0x50-0x58)
 *        since the last reset, useful to confirm the image was replayed.
 *
 * @param emul Pointer to I2C rtq3700 emulator
 *
 * @return Count of accepted NVM bank data bytes
 */
uint32_t rtq3700_emul_get_nvm_write_bytes(const struct emul *emul);

/**
 * @brief Inject a number of transient I2C write NACKs.
 *
 * The emulator NACKs the next @p nacks register data writes with -EIO, then
 * resumes normal operation. Used to exercise the driver's write retry path.
 *
 * @param emul Pointer to I2C rtq3700 emulator
 * @param nacks Number of writes to fail before recovering
 */
void rtq3700_emul_set_write_nacks(const struct emul *emul, unsigned int nacks);

/**
 * @brief Return the number of injected write NACKs not yet consumed.
 *
 * @param emul Pointer to I2C rtq3700 emulator
 *
 * @return Remaining injected NACKs
 */
unsigned int rtq3700_emul_get_write_nacks(const struct emul *emul);

/**
 * @brief Inject message-level I2C write NACKs for a specific register.
 *
 * Unlike rtq3700_emul_set_write_nacks(), the fault is applied when the whole
 * write message starts, so the driver's internal retries all fail and the
 * error return paths become reachable. The emulator NACKs the write messages
 * addressed to @p reg, skipping the first @p skip of them, until @p count
 * NACKs have been issued. Set @p count to 0 to disable.
 *
 * @param emul Pointer to I2C rtq3700 emulator
 * @param reg Register (first message byte) to fail
 * @param skip Number of matching write messages to let through first
 * @param count Number of write messages to NACK
 */
void rtq3700_emul_set_write_nack(const struct emul *emul, int reg,
				 unsigned int skip, unsigned int count);

/**
 * @brief Inject message-level I2C read NACKs for a specific register.
 *
 * Same semantics as rtq3700_emul_set_write_nack(), applied to read
 * transactions (the register address write is not affected).
 *
 * @param emul Pointer to I2C rtq3700 emulator
 * @param reg Register (read address) to fail
 * @param skip Number of matching read messages to let through first
 * @param count Number of read messages to NACK
 */
void rtq3700_emul_set_read_nack(const struct emul *emul, int reg,
				unsigned int skip, unsigned int count);

/**
 * @brief Override the byte count reported by MFR_ID/MFR_MODEL block reads.
 *
 * Used to simulate a part returning a malformed (too short) identification
 * string, which the driver rejects with -EPROTO.
 *
 * @param emul Pointer to I2C rtq3700 emulator
 * @param len Byte count to report (normally 2, as the emulator's MFR strings
 *            are two characters long)
 */
void rtq3700_emul_set_mfr_str_len(const struct emul *emul, uint8_t len);

/**
 * @brief Set the MFR_REVISION value returned as a 2-byte block read (0x9B).
 *
 * @param emul Pointer to I2C rtq3700 emulator
 * @param revision 16-bit value reported by register 0x9B
 */
void rtq3700_emul_set_mfr_revision(const struct emul *emul, uint16_t revision);

/**
 * @brief Set the MFR_CONFIG_ID value returned as a 1-byte block read (0x9E).
 *
 * @param emul Pointer to I2C rtq3700 emulator
 * @param config_id 8-bit value reported by register 0x9E
 */
void rtq3700_emul_set_mfr_config_id(const struct emul *emul, uint8_t config_id);

/**
 * @brief Set the MFR_PROJECT_CODE returned as a 2-byte block read (0x9F).
 *
 * This also changes the value the part reports after STORE_USER_ALL, so a test
 * can model the project code being rewritten by the NVM image.
 *
 * @param emul Pointer to I2C rtq3700 emulator
 * @param code 16-bit value reported by register 0x9F
 */
void rtq3700_emul_set_mfr_project_code(const struct emul *emul, uint16_t code);

/**
 * @brief Set the MFR_PROJECT_CODE that becomes active after STORE_USER_ALL.
 *
 * Unlike rtq3700_emul_set_mfr_project_code(), the value currently reported at
 * 0x9F is left untouched, so a test can model an NVM image that programs a
 * project code different from the expected one.
 *
 * @param emul Pointer to I2C rtq3700 emulator
 * @param code 16-bit value reported by register 0x9F after a store
 */
void rtq3700_emul_set_program_project_code(const struct emul *emul,
					   uint16_t code);

/**
 * @brief Set the FW version currently reported at 0xEF (PMBus Read Word).
 *
 * @param emul Pointer to I2C rtq3700 emulator
 * @param version 16-bit value reported by register 0xEF
 */
void rtq3700_emul_set_fw_version(const struct emul *emul, uint16_t version);

/**
 * @brief Set the FW version that becomes active after STORE_USER_ALL (0x15).
 *
 * @param emul Pointer to I2C rtq3700 emulator
 * @param version 16-bit value reported by register 0xEF after a store
 */
void rtq3700_emul_set_program_fw_version(const struct emul *emul,
					 uint16_t version);

/**
 * @brief Override the byte count reported by the MFR_REVISION / MFR_CONFIG_ID
 *        / MFR_PROJECT_CODE block reads.
 *
 * Used to simulate a malformed block reply, which the driver rejects with
 * -EPROTO. 0 restores the register's real length.
 *
 * @param emul Pointer to I2C rtq3700 emulator
 * @param len Byte count to report
 */
void rtq3700_emul_set_mfr_block_len(const struct emul *emul, uint8_t len);

#endif /* PLATFORM_EC_ZEPHYR_INCLUDE_EMUL_EMUL_RTQ3700_H_ */
