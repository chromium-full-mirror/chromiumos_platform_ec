/* Copyright 2021 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#if defined(CONFIG_PLATFORM_EC) && !defined(CONFIG_ARCH_POSIX)
#if defined(CONFIG_SOC_IT8XXX2)
/*
 * GNU as/ld.bfd leaves a 4-byte trailing NOP after eflash_sig in vector.S.obj,
 * placing current_image_data at +0x94 (RW_FWID at +0x98). Keep that offset
 * under Clang/ld.lld so RW images stay compatible with RO FMAPs in the field
 * using integrated_fwid.dtsi.
 */
. = MAX(., __rom_start_address + 0x94);
#endif
/*
 * Put the current_image_data (.fixed.ver) at the beginning so that it won't
 * be displaced when other data are added.
 */
*(.fixed.ver)
*(.fixed.*)
#endif
