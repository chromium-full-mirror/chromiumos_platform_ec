/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "system.h"

#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

extern void it8xxx2_disable_ilm_mappings(const uintptr_t *scar_h_addrs,
					 size_t count);

ZTEST_SUITE(it8xxx2_system, NULL, NULL, NULL, NULL, NULL);

/*
 * Regression test for b/573687699: disabling active SCAR0..15 entries must
 * preserve SCnA[19] (bit 7) and SCnA[18:16] (bits 2:0) while setting bit 3
 * (active-low SCnEN = 1), so an active ILM block is never transiently remapped
 * onto Flash page 0x00X000 where jump_to_image() executes.
 */
ZTEST(it8xxx2_system, test_disable_ilm_preserves_scar0_15_address_bits)
{
	uint8_t regs[16];
	uintptr_t addrs[ARRAY_SIZE(regs)];

	/* Populate active and already-disabled SCAR0H..SCAR15H entries. */
	for (size_t i = 0; i < ARRAY_SIZE(regs); i++) {
		regs[i] = 0x08; /* Default disabled */
		addrs[i] = (uintptr_t)&regs[i];
	}

	/* Active SCAR0 mapped to 0x80037000 (SC0A18-16 = 3, SC0EN = 0). */
	regs[0] = 0x03;
	/* Active SCAR1 mapped above 512 KB (SC1A19 = 1, SC1A18-16 = 5). */
	regs[1] = 0x85;
	/* Active SCAR2 mapped to 0x80000000 (SC2A19:16 = 0, SC2EN = 0). */
	regs[2] = 0x00;
	/* Already disabled SCAR3 with preserved address bits. */
	regs[3] = 0x8b;
	/* Sentinel at index 15 beyond a 60 KB (15-block) count bound. */
	regs[15] = 0x07;

	it8xxx2_disable_ilm_mappings(addrs, 15);

	zassert_equal(regs[0], 0x0b, "SCAR0H address bits clobbered: 0x%02x",
		      regs[0]);
	zassert_equal(regs[1], 0x8d, "SCAR1H address bits clobbered: 0x%02x",
		      regs[1]);
	zassert_equal(regs[2], 0x08, "SCAR2H not disabled: 0x%02x", regs[2]);
	zassert_equal(regs[3], 0x8b, "Disabled SCAR3H modified: 0x%02x",
		      regs[3]);
	for (size_t i = 4; i < 15; i++) {
		zassert_equal(regs[i], 0x08, "SCAR%zuH modified: 0x%02x", i,
			      regs[i]);
	}
	/* Index 15 must remain untouched when count == 15. */
	zassert_equal(regs[15], 0x07, "Out-of-range SCAR15H modified: 0x%02x",
		      regs[15]);
}

/*
 * On 256 KB SRAM parts (SCAR0..SCAR23), SCAR16H..SCAR23H use bit 7 as an
 * active-high enable (0 = disable, 1 = enable) and bits 3:0 for SCnA19-16.
 */
ZTEST(it8xxx2_system, test_disable_ilm_scar16_23_active_high_enable)
{
	uint8_t regs[24];
	uintptr_t addrs[ARRAY_SIZE(regs)];

	for (size_t i = 0; i < 16; i++) {
		regs[i] = 0x08;
		addrs[i] = (uintptr_t)&regs[i];
	}
	for (size_t i = 16; i < 24; i++) {
		regs[i] = 0x00;
		addrs[i] = (uintptr_t)&regs[i];
	}

	/* Active SCAR15 (bit 3 low) and active SCAR16/23 (bit 7 high). */
	regs[15] = 0x84;
	regs[16] = 0x8b;
	regs[17] = 0x05; /* Already disabled SCAR17 with address bits */
	regs[23] = 0x8f;

	it8xxx2_disable_ilm_mappings(addrs, ARRAY_SIZE(addrs));

	zassert_equal(regs[15], 0x8c, "SCAR15H expected 0x8c, got 0x%02x",
		      regs[15]);
	zassert_equal(regs[16], 0x0b, "SCAR16H expected 0x0b, got 0x%02x",
		      regs[16]);
	zassert_equal(regs[17], 0x05, "Disabled SCAR17H modified: 0x%02x",
		      regs[17]);
	zassert_equal(regs[23], 0x0f, "SCAR23H expected 0x0f, got 0x%02x",
		      regs[23]);
}

ZTEST(it8xxx2_system, test_system_get_fw_reset_vector)
{
	zassert_equal(system_get_fw_reset_vector(0x80060000), 0x80060000);
}
