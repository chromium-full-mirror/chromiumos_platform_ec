/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 *
 * Shared protocol constants and CRC-32 helper for the Realtek RTS5915
 * rtk_flame RAM monitor and the host rtkupdate utility.
 */

#ifndef PLATFORM_EC_ZEPHYR_CHIP_RTK_FLAME_RTK_FLAME_PROTOCOL_H_
#define PLATFORM_EC_ZEPHYR_CHIP_RTK_FLAME_RTK_FLAME_PROTOCOL_H_

#include <stddef.h>
#include <stdint.h>

#define RTS_MONITOR_UUT_TAG 0x4352544Bul
#define RTS_MONITOR_HEADER_ADDR 0x20010000ul
#define RTS_TEMP_DATA_ADDR 0x20020000ul
#define RTS_MAX_ROUND_SIZE 0x1000ul
#define RTS_CMD_SEL_ADDR 0x2005F000ul
#define RTS_CMD_CRC_ADDR 0x2005F004ul
#define RTS_SPI_PROGRAMMING_FLAG 0x20018000ul

#define RTS_CMD_FLASH_READ 0xA5A5A5A5ul
#define RTS_CMD_ERASE_ONLY 0x5A5A5A5Aul
#define RTS_CMD_WRITE_CRC32 0x3C3C3C3Cul
#define RTS_CMD_ERASE_ONLY_CRC32 0xC3C3C3C3ul
#define RTS_CMD_PROBE_CAP_OFFSET 0x50524F42ul
#define RTS_CMD_PROBE_CAP_SIZE 0x00000000ul

#define RTK_FLAME_FEATURE_ERASE_ONLY (1u << 0)
#define RTK_FLAME_FEATURE_CRC32 (1u << 1)
#define RTK_FLAME_METADATA_MAGIC 0x464C414Dul

#define WRITE_TO_FLASH_COMPLETE (1u << 0)
#define WRITE_TO_FLASH_VERIFIED (1u << 1)
#define FLASH_READ_COMPLETE (1u << 2)
/*
 * Set on verified CRC-32 rounds so success returns 0x0B instead of legacy 0x03.
 * (The early bad-tag path assigns 0x08 alone and returns -1.)
 */
#define WRITE_TO_FLASH_CRC_VERIFIED (1u << 3)

#define WRITE_TO_FLASH_ERASE_ERROR 0x10u
#define WRITE_TO_FLASH_WRITE_ERROR 0x20u
#define WRITE_TO_FLASH_NOT_ERASED_ERROR 0x30u
#define WRITE_TO_FLASH_STATUS_REG_ERROR 0x40u
#define WRITE_TO_FLASH_CRC_ERROR 0x50u
#define WRITE_TO_FLASH_CRC_STATUS \
	(WRITE_TO_FLASH_CRC_ERROR | WRITE_TO_FLASH_COMPLETE)

static inline void rtk_flame_put_le32(uint8_t *dst, uint32_t val)
{
	dst[0] = (uint8_t)(val & 0xFFu);
	dst[1] = (uint8_t)((val >> 8) & 0xFFu);
	dst[2] = (uint8_t)((val >> 16) & 0xFFu);
	dst[3] = (uint8_t)((val >> 24) & 0xFFu);
}

static inline uint32_t rtk_flame_crc32_update(uint32_t crc, const uint8_t *buf,
					      size_t len)
{
	size_t i;
	int b;

	for (i = 0; i < len; i++) {
		crc ^= buf[i];
		for (b = 0; b < 8; b++) {
			crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
		}
	}
	return crc;
}

/* IEEE 802.3 CRC-32 over little-endian (cmd, spi_offset, sz_image) + data. */
static inline uint32_t compute_round_crc32(uint32_t cmd, uint32_t spi_offset,
					   uint32_t sz_image,
					   const uint8_t *data)
{
	uint8_t hdr[12];
	uint32_t crc;

	rtk_flame_put_le32(&hdr[0], cmd);
	rtk_flame_put_le32(&hdr[4], spi_offset);
	rtk_flame_put_le32(&hdr[8], sz_image);
	crc = rtk_flame_crc32_update(0xFFFFFFFFu, hdr, sizeof(hdr));
	if (data != NULL) {
		crc = rtk_flame_crc32_update(crc, data, sz_image);
	}
	return crc ^ 0xFFFFFFFFu;
}

#endif /* PLATFORM_EC_ZEPHYR_CHIP_RTK_FLAME_RTK_FLAME_PROTOCOL_H_ */
