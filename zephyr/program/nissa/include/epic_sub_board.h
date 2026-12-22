/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

/* Epic sub-board declarations */

#ifndef PLATFORM_EC_ZEPHYR_PROGRAM_NISSA_INCLUDE_EPIC_SUB_BOARD_H_
#define PLATFORM_EC_ZEPHYR_PROGRAM_NISSA_INCLUDE_EPIC_SUB_BOARD_H_

#include <zephyr/devicetree.h>

enum epic_sub_board_type {
	EPIC_SB_UNKNOWN = -1, /* Uninitialised */
	EPIC_SB_NONE = 0, /* No board defined */
	EPIC_SB_C_A = 1, /* USB type C, USB type A */
	EPIC_SB_C_A_LTE = 2, /* USB type C, USB type A, WWAN LTE */
	EPIC_SB_A = 3, /* USB type A */
	EPIC_SB_A_HDMI = 5, /* HDMI, USB type A */
	EPIC_SB_HDMI_A_LTE = 6, /* HDMI, USB type A, WWAN LTE */
};

enum epic_sub_board_type epic_get_sb_type(void);

#endif /* PLATFORM_EC_ZEPHYR_PROGRAM_NISSA_INCLUDE_EPIC_SUB_BOARD_H_ */
