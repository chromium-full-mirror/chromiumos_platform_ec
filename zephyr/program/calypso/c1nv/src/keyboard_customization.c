/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "common.h"
#include "cros_cbi.h"
#include "gpio.h"
#include "hooks.h"
#include "keyboard_8042_sharedlib.h"
#include "keyboard_config.h"
#include "keyboard_customization.h"
#include "keyboard_protocol.h"
#include "keyboard_raw.h"
#include "keyboard_scan.h"

#define CPRINTS(format, args...) cprints(CC_SYSTEM, format, ##args)

struct keyboard_type key_typ = {
	.col_down = C1NV_KEYBOARD_COL_DOWN,
	.row_down = C1NV_KEYBOARD_ROW_DOWN,
	.col_esc = C1NV_KEYBOARD_COL_ESC,
	.row_esc = C1NV_KEYBOARD_ROW_ESC,
	.col_key_h = C1NV_KEYBOARD_COL_KEY_H,
	.row_key_h = C1NV_KEYBOARD_ROW_KEY_H,
	.col_key_r = C1NV_KEYBOARD_COL_KEY_R,
	.row_key_r = C1NV_KEYBOARD_ROW_KEY_R,
	.col_left_alt = C1NV_KEYBOARD_COL_LEFT_ALT,
	.row_left_alt = C1NV_KEYBOARD_ROW_LEFT_ALT,
	.col_refresh = C1NV_KEYBOARD_COL_REFRESH,
	.row_refresh = C1NV_KEYBOARD_ROW_REFRESH,
	.col_right_alt = C1NV_KEYBOARD_COL_RIGHT_ALT,
	.row_right_alt = C1NV_KEYBOARD_ROW_RIGHT_ALT,
	.col_left_shift = C1NV_KEYBOARD_COL_LEFT_SHIFT,
	.row_left_shift = C1NV_KEYBOARD_ROW_LEFT_SHIFT,
};

struct boot_key_entry boot_key_list[] = {
	[BOOT_KEY_ESC] = { C1NV_KEYBOARD_COL_ESC, C1NV_KEYBOARD_ROW_ESC },
	[BOOT_KEY_DOWN_ARROW] = { C1NV_KEYBOARD_COL_DOWN,
				  C1NV_KEYBOARD_ROW_DOWN },
	[BOOT_KEY_LEFT_SHIFT] = { C1NV_KEYBOARD_COL_LEFT_SHIFT,
				  C1NV_KEYBOARD_ROW_LEFT_SHIFT },
	[BOOT_KEY_REFRESH] = { C1NV_KEYBOARD_COL_REFRESH,
			       C1NV_KEYBOARD_ROW_REFRESH },
};
BUILD_ASSERT(ARRAY_SIZE(boot_key_list) == BOOT_KEY_COUNT);

static void key_choose(void)
{
	uint32_t board_version = 0;

	if (cbi_get_board_version(&board_version) == EC_SUCCESS) {
		if (board_version >= 3) {
			CPRINTS("Applying Matrix 2 config (board_ver >= 3)");

			key_typ.col_down = 16;
			key_typ.row_down = 5;

			key_typ.col_esc = 1;
			key_typ.row_esc = 1;

			key_typ.col_left_shift = 0;
			key_typ.row_left_shift = 1;

			key_typ.col_refresh = 2;
			key_typ.row_refresh = 3;

			key_typ.col_left_alt = 2;
			key_typ.row_left_alt = 6;

			key_typ.col_right_alt = 10;
			key_typ.row_right_alt = 0;

			key_typ.col_key_h = 11;
			key_typ.row_key_h = 5;

			key_typ.col_key_r = 6;
			key_typ.row_key_r = 7;

			set_vol_up_key(0, 12);

			boot_key_list[BOOT_KEY_DOWN_ARROW].col = 16;
			boot_key_list[BOOT_KEY_DOWN_ARROW].row = 5;

			boot_key_list[BOOT_KEY_ESC].col = 1;
			boot_key_list[BOOT_KEY_ESC].row = 1;

			boot_key_list[BOOT_KEY_LEFT_SHIFT].col = 0;
			boot_key_list[BOOT_KEY_LEFT_SHIFT].row = 1;

			boot_key_list[BOOT_KEY_REFRESH].col = 2;
			boot_key_list[BOOT_KEY_REFRESH].row = 3;
		}
	} else {
		CPRINTS("Error retrieving CBI board version");
	}
}

static void board_init(void)
{
	key_choose();
}
DECLARE_HOOK(HOOK_INIT, board_init, HOOK_PRIO_PRE_DEFAULT);
