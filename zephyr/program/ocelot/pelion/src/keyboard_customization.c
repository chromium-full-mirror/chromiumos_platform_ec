/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "common.h"
#include "gpio.h"
#include "keyboard_8042_sharedlib.h"
#include "keyboard_config.h"
#include "keyboard_protocol.h"
#include "keyboard_raw.h"

#include <zephyr/drivers/gpio.h>

#ifdef CONFIG_KEYBOARD_DEBUG
static uint8_t keycap_label[KEYBOARD_COLS_MAX][KEYBOARD_ROWS] = {
	/* C0: 24(I), 44(LShift), ---, ---, 64(RCtrl), ---, 63(Fn), --- */
	{ 'i', KLLI_L_SHT, KLLI_UNKNO, KLLI_UNKNO, KLLI_R_CTR, KLLI_UNKNO,
	  KLLI_UNKNO, KLLI_UNKNO },
	/* C1: 28(]), 110(Esc), 58(LCtrl), ---, ---, 29(\), T14(F14), --- */
	{ ']', KLLI_ESC, KLLI_L_CTR, KLLI_UNKNO, KLLI_UNKNO, '\\', KLLI_F14,
	  KLLI_UNKNO },
	/* C2: T1(F1), ---, ---, T2(F2), 128(Assistant), ---, 60(LAlt), --- */
	{ KLLI_F1, KLLI_UNKNO, KLLI_UNKNO, KLLI_F2, KLLI_UNKNO, KLLI_UNKNO,
	  KLLI_L_ALT, KLLI_UNKNO },
	/* C3: 45(ISO \), ---, T6(F6), 55(/), ---, 61(Space), ---, --- */
	{ KLLI_UNKNO, KLLI_UNKNO, KLLI_F6, '/', KLLI_UNKNO, KLLI_SPACE,
	  KLLI_UNKNO, KLLI_UNKNO },
	/* C4: 51(N), 26(P), ---, 39(L), 42(\), 8(7), 5(4), 18(W) */
	{ 'n', 'p', KLLI_UNKNO, 'l', KLLI_UNKNO, '7', '4', 'w' },
	/* C5: 15(Bksp), ---, 4(3), 65(102), ---, 47(X), ---, 7(6) */
	{ KLLI_B_SPC, KLLI_UNKNO, '3', KLLI_UNKNO, KLLI_UNKNO, 'x', KLLI_UNKNO,
	  '6' },
	/* C6: T15(F15), ---, 9(8), ---, ---, 32(S), ---, 20(R) */
	{ KLLI_F15, KLLI_UNKNO, '8', KLLI_UNKNO, KLLI_UNKNO, 's', KLLI_UNKNO,
	  'r' },
	/* C7: T7(F7), ---, ---, 21(T), 31(A), 23(U), T13(F13), 54(.) */
	{ KLLI_F7, KLLI_UNKNO, KLLI_UNKNO, 't', 'a', 'u', KLLI_F13, '.' },
	/* C8: T9(F9), ---, 35(G), 12(-), ---, 19(E), 14(IntlYen), 11(0) */
	{ KLLI_F9, KLLI_UNKNO, 'g', '-', KLLI_UNKNO, 'e', KLLI_UNKNO, '0' },
	/* C9: T5(F5), ---, 3(2), Lock, 37(J), ---, 53(,), 46(Z) */
	{ KLLI_F5, KLLI_UNKNO, '2', KLLI_UNKNO, 'j', KLLI_UNKNO, ',', 'z' },
	/* C10: 62(RAlt), ---, 10(9), ---, ---, 34(F), 40(;), 49(V) */
	{ KLLI_R_ALT, KLLI_UNKNO, '9', KLLI_UNKNO, KLLI_UNKNO, 'f', ';', 'v' },
	/* C11: T11(F11), ---, 83(Up), ---, 76(DEL), 36(H), 1(~), 13(=) */
	{ KLLI_F11, KLLI_UNKNO, KLLI_UP, KLLI_UNKNO, KLLI_UNKNO, 'h', '~',
	  '=' },
	/* C12: T12(F12), 25(O), 81(END), T8(F8), ---, ---, 17(Q), --- */
	{ KLLI_F12, 'o', KLLI_UNKNO, KLLI_F8, KLLI_UNKNO, KLLI_UNKNO, 'q',
	  KLLI_UNKNO },
	/* C13: 22(Y), T4(F4), ---, ---, ---, 52(M), 41('), 48(C) */
	{ 'y', KLLI_F4, KLLI_UNKNO, KLLI_UNKNO, KLLI_UNKNO, 'm', '\'', 'c' },
	/* C14: 33(D), ---, 50(B), 2(1), ---, ---, 106(KP+), 56(Ro) */
	{ 'd', KLLI_UNKNO, 'b', '1', KLLI_UNKNO, KLLI_UNKNO, KLLI_UNKNO,
	  KLLI_UNKNO },
	/* C15: 79(Left), ---, ---, 30(Search), T10(F10), 16(Tab), ---, T3(F3)
	 */
	{ KLLI_LEFT, KLLI_UNKNO, KLLI_UNKNO, KLLI_SEARC, KLLI_F10, KLLI_TAB,
	  KLLI_UNKNO, KLLI_F3 },
	/* C16: ---, ---, 27([), 6(5), 127(SysRq), 84(Down), ---, 38(K) */
	{ KLLI_UNKNO, KLLI_UNKNO, '[', '5', KLLI_UNKNO, KLLI_DOWN, KLLI_UNKNO,
	  'k' },
	/* C17: ---, 89(Right), ---, ---, ---, ---, 57(RShift), 43(Enter) */
	{ KLLI_UNKNO, KLLI_RIGHT, KLLI_UNKNO, KLLI_UNKNO, KLLI_UNKNO,
	  KLLI_UNKNO, KLLI_R_SHT, KLLI_ENTER },
};

uint8_t get_keycap_label(uint8_t row, uint8_t col)
{
	if (col < KEYBOARD_COLS_MAX && row < KEYBOARD_ROWS) {
		return keycap_label[col][row];
	}
	return KLLI_UNKNO;
}

void set_keycap_label(uint8_t row, uint8_t col, uint8_t val)
{
	if (col < KEYBOARD_COLS_MAX && row < KEYBOARD_ROWS) {
		keycap_label[col][row] = val;
	}
}
#endif
