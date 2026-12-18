/* Copyright 2021 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "common.h"
#include "system.h"

#include <zephyr/devicetree.h>
#include <zephyr/sys/sys_io.h>
#include <zephyr/sys/util.h>

#if (defined(CONFIG_SOC_IT8XXX2) &&                  \
     DT_NODE_HAS_STATUS(DT_NODELABEL(ilm), okay)) || \
	defined(CONFIG_ZTEST)
/*
 * SCAR0H..SCAR15H: bit 3 (SCnEN) is active-low (1 = disabled / DLM mode,
 * 0 = enabled / ILM mode), bit 7 holds SCnA19, and bits 2:0 hold SCnA18-16.
 * SCAR16H..SCAR23H (256 KB SRAM parts): bit 7 (SCnEN) is active-high
 * (0 = disabled, 1 = enabled), and bits 3:0 hold SCnA19-16.
 */
#define IT8XXX2_SMFI_SCAR0_15_COUNT 16
#define IT8XXX2_SMFI_SCARH_DISABLE BIT(3)
#define IT8XXX2_SMFI_SCAR16H_ENABLE BIT(7)

test_export_static void
it8xxx2_disable_ilm_mappings(const uintptr_t *scar_h_addrs, size_t count)
{
	for (size_t i = 0; i < count; i++) {
		uintptr_t addr = scar_h_addrs[i];
		uint8_t val = sys_read8(addr);

		if (i < IT8XXX2_SMFI_SCAR0_15_COUNT) {
			if (val & IT8XXX2_SMFI_SCARH_DISABLE) {
				continue;
			}
			/*
			 * Read-modify-write so SCnA19 and SCnA18-16 are
			 * preserved while setting SCnEN=1; zeroing them would
			 * transiently remap an active ILM block to page
			 * 0x00X000, which can alias jump_to_image().
			 */
			sys_write8(val | IT8XXX2_SMFI_SCARH_DISABLE, addr);
		} else {
			if (!(val & IT8XXX2_SMFI_SCAR16H_ENABLE)) {
				continue;
			}
			sys_write8(val & ~IT8XXX2_SMFI_SCAR16H_ENABLE, addr);
		}
		/* Read back to flush the posted write across the SMFI bus. */
		(void)sys_read8(addr);
	}
#ifdef CONFIG_RISCV
	__asm__ volatile("fence.i" ::: "memory");
#endif
}
#endif /* (CONFIG_SOC_IT8XXX2 && ilm okay) || CONFIG_ZTEST */

#if defined(CONFIG_SOC_IT8XXX2) && DT_NODE_HAS_STATUS(DT_NODELABEL(ilm), okay)
#define SCAR_H_ADDR(idx, node_id) (DT_REG_ADDR_BY_IDX(node_id, idx) + 2)

void chip_pre_system_jump(void)
{
	/*
	 * Disable all ILM mappings before sysjump, otherwise the new image
	 * may attempt to execute stale code from the previous image.
	 * Bound by CONFIG_ILM_MAX_SIZE / 4 so 60 KB parts only touch
	 * SCAR0..SCAR14.
	 */
	static const uintptr_t scar_h_addrs[] = {
		LISTIFY(DT_NUM_REGS(DT_NODELABEL(ilm)), SCAR_H_ADDR, (, ),
			DT_NODELABEL(ilm)),
	};
	const size_t count = MIN(ARRAY_SIZE(scar_h_addrs),
				 (size_t)(CONFIG_ILM_MAX_SIZE / 4));

	it8xxx2_disable_ilm_mappings(scar_h_addrs, count);
}
#endif /* CONFIG_SOC_IT8XXX2 && DT_NODE_HAS_STATUS(DT_NODELABEL(ilm), okay) */

uintptr_t system_get_fw_reset_vector(uintptr_t base)
{
	/*
	 * Because our reset vector is at the beginning of image copy
	 * (see init.S). So I just need to return 'base' here and EC will jump
	 * to the reset vector.
	 */
	return base;
}
