/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef DARTMONKEY_INIT_H__
#define DARTMONKEY_INIT_H__

#include <stdbool.h>

/*
 * Must run after GPIO controller drivers (CONFIG_GPIO_INIT_PRIORITY, 40) and
 * before SPI controller drivers (CONFIG_SPI_INIT_PRIORITY, 50).
 */
#define SPI_SELECT_INIT_PRIORITY 45

/**
 * @brief Check if the target is a development board or production hardware.
 *
 * Falls back to assuming production hardware if GPIO detection fails.
 *
 * @return true if production hardware (or on detection error), false if dev
 * board.
 */
bool is_board_prod_hw(void);

#endif /* DARTMONKEY_INIT_H__ */
