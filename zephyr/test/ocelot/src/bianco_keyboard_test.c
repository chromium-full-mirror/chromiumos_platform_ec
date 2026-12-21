/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "keyboard_8042_sharedlib.h"
#include "keyboard_config.h"

#include <zephyr/ztest.h>

struct bianco_keyboard_fixture {
	/* Snapshot of the default keycap labels, indexed as [row][col]. */
	uint8_t labels[KEYBOARD_ROWS][KEYBOARD_COLS_MAX];
};

static void *bianco_keyboard_setup(void)
{
	static struct bianco_keyboard_fixture fixture;

	for (int row = 0; row < KEYBOARD_ROWS; row++) {
		for (int col = 0; col < KEYBOARD_COLS_MAX; col++) {
			fixture.labels[row][col] = get_keycap_label(row, col);
		}
	}

	return &fixture;
}

static void bianco_keyboard_after(void *data)
{
	struct bianco_keyboard_fixture *fixture = data;

	/* set_keycap_label() modifies the table, so restore the defaults. */
	for (int row = 0; row < KEYBOARD_ROWS; row++) {
		for (int col = 0; col < KEYBOARD_COLS_MAX; col++) {
			set_keycap_label(row, col, fixture->labels[row][col]);
		}
	}
}

ZTEST_SUITE(bianco_keyboard, NULL, bianco_keyboard_setup, NULL,
	    bianco_keyboard_after, NULL);

ZTEST(bianco_keyboard, test_get_keycap_label)
{
	/* Printable keys. The table is indexed as [col][row]. */
	zassert_equal(get_keycap_label(0, 0), 'i');
	zassert_equal(get_keycap_label(5, 1), '\\');
	zassert_equal(get_keycap_label(3, 16), '5');

	/* Special keys across several columns. */
	zassert_equal(get_keycap_label(1, 0), KLLI_L_SHT);
	zassert_equal(get_keycap_label(4, 0), KLLI_R_CTR);
	zassert_equal(get_keycap_label(1, 1), KLLI_ESC);
	zassert_equal(get_keycap_label(2, 11), KLLI_UP);
	zassert_equal(get_keycap_label(5, 16), KLLI_DOWN);
	zassert_equal(get_keycap_label(0, 15), KLLI_LEFT);
	zassert_equal(get_keycap_label(1, 17), KLLI_RIGHT);
	zassert_equal(get_keycap_label(3, 15), KLLI_SEARC);

	/* Last valid row/column. */
	zassert_equal(get_keycap_label(KEYBOARD_ROWS - 1,
				       KEYBOARD_COLS_MAX - 1),
		      KLLI_ENTER);

	/* A position with no key. */
	zassert_equal(get_keycap_label(2, 0), KLLI_UNKNO);
}

ZTEST(bianco_keyboard, test_get_keycap_label_out_of_range)
{
	zassert_equal(get_keycap_label(KEYBOARD_ROWS, 0), KLLI_UNKNO);
	zassert_equal(get_keycap_label(0, KEYBOARD_COLS_MAX), KLLI_UNKNO);
	zassert_equal(get_keycap_label(KEYBOARD_ROWS, KEYBOARD_COLS_MAX),
		      KLLI_UNKNO);
	zassert_equal(get_keycap_label(0xff, 0xff), KLLI_UNKNO);
}

ZTEST(bianco_keyboard, test_set_keycap_label)
{
	/* An empty position becomes a labelled key and reads back. */
	zassert_equal(get_keycap_label(2, 0), KLLI_UNKNO);
	set_keycap_label(2, 0, KLLI_SEARC);
	zassert_equal(get_keycap_label(2, 0), KLLI_SEARC);

	/* An existing label can be overwritten. */
	zassert_equal(get_keycap_label(0, 0), 'i');
	set_keycap_label(0, 0, KLLI_F15);
	zassert_equal(get_keycap_label(0, 0), KLLI_F15);

	/* The last valid position is writable. */
	set_keycap_label(KEYBOARD_ROWS - 1, KEYBOARD_COLS_MAX - 1, KLLI_TAB);
	zassert_equal(get_keycap_label(KEYBOARD_ROWS - 1,
				       KEYBOARD_COLS_MAX - 1),
		      KLLI_TAB);
}

ZTEST(bianco_keyboard, test_set_keycap_label_out_of_range)
{
	/*
	 * An unguarded write to keycap_label[0][KEYBOARD_ROWS] would land on
	 * keycap_label[1][0], i.e. the (row 0, col 1) key.
	 */
	zassert_equal(get_keycap_label(0, 1), ']');
	set_keycap_label(KEYBOARD_ROWS, 0, KLLI_F15);
	zassert_equal(get_keycap_label(0, 1), ']');
	zassert_equal(get_keycap_label(KEYBOARD_ROWS, 0), KLLI_UNKNO);

	set_keycap_label(0, KEYBOARD_COLS_MAX, KLLI_F15);
	zassert_equal(get_keycap_label(0, KEYBOARD_COLS_MAX), KLLI_UNKNO);

	set_keycap_label(0xff, 0xff, KLLI_F15);
	zassert_equal(get_keycap_label(0xff, 0xff), KLLI_UNKNO);
}
