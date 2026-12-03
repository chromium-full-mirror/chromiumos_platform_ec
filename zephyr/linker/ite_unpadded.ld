/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef _ITE_UNPADDED_LD_
#define _ITE_UNPADDED_LD_

#include <zephyr/linker/linker-tool.h>

/*
 * Capture final ROM/RAM positions here instead of forward-referencing
 * __rom_region_size / _image_ram_size, which lld rejects in dot assignments.
 * Outer ABSOLUTE(...) around ABSOLUTE(a) - ABSOLUTE(b) preserves forceAbsolute
 * under lld, while plain `. += sym;` avoids adding the section VMA under bfd.
 * ASSERT(...) omits trailing semicolons because lld rejects `;` after ASSERT
 * inside SECTIONS.
 */

.ite_unpadded_rom_end (NOLOAD) :
{
	__ite_unpadded_rom_end = .;
} > ROMABLE_REGION

/* TODO: Calculate the padding needed for the start of the ILM flash region */

/* Calculate the padding needed for end of ILM flash alignment */
__ilm_flash_end_padding = ABSOLUTE(ABSOLUTE(__text_region_end) - ABSOLUTE(__ilm_flash_end));
__ite_unpadded_rom_size = ABSOLUTE(ABSOLUTE(__ite_unpadded_rom_end) - ABSOLUTE(__rom_region_start));
ASSERT(__ilm_flash_end_padding >= 0, "ilm_flash_end_padding is negative")
ASSERT(__ilm_flash_end_padding <  __ite_unpadded_rom_size, "ilm_flash_end_padding is larger than ROM region")
__ite_rom_unpadded_len = ABSOLUTE(__ite_unpadded_rom_size - __ilm_flash_end_padding);

.rom_unpadded (NOLOAD) :
{
	/* Calculate the unpadded size of the ROM region */
	. += __ite_rom_unpadded_len;
} > ROM_UNPADDED

.ite_unpadded_ram_end (NOLOAD) :
{
	__ite_unpadded_ram_end = .;
} > RAMABLE_REGION

/* Calculate the padding needed for h2ram_pool alignment */
#ifdef CONFIG_ESPI_IT8XXX2
__h2ram_pool_padding = ABSOLUTE(ABSOLUTE(_h2ram_pool_start) - ABSOLUTE(__data_region_end));
#else
__h2ram_pool_padding = 0;
#endif
__ilm_ram_size = ABSOLUTE(ABSOLUTE(__ilm_ram_end) - ABSOLUTE(__ilm_ram_start));
__ite_image_ram_size = ABSOLUTE(ABSOLUTE(__ite_unpadded_ram_end) - ABSOLUTE(_image_ram_start));
ASSERT(__h2ram_pool_padding >= 0, "h2ram_pool_padding is negative")
ASSERT(__h2ram_pool_padding <  __ite_image_ram_size, "h2ram_pool_padding is larger than RAM region")
__ite_ram_unpadded_len = ABSOLUTE(__ite_image_ram_size + __ilm_ram_size - __h2ram_pool_padding);

.ram_unpadded (NOLOAD) :
{
	. += __ite_ram_unpadded_len;
} > RAM_UNPADDED

#endif /* _ITE_UNPADDED_LD_ */
