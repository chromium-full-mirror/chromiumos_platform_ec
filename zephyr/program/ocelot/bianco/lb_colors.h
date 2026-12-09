/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef __CROS_EC_BIANCO_LB_COLORS_H
#define __CROS_EC_BIANCO_LB_COLORS_H

#include "drivers/led_colors_util.h"

/*
 * TODO(b/592817732): Golden colors are copied from ruby, which uses the same
 * lightbar module. Verify color, optical calibration and 100 mW power on
 * bianco hardware.
 */
#define LIGHTBAR_RED_GOLDEN 0x990601
#define LIGHTBAR_GREEN_GOLDEN 0x0b8700
#define LIGHTBAR_BLUE_GOLDEN 0x000799
#define LIGHTBAR_YELLOW_GOLDEN 0x994b00
#define LIGHTBAR_WHITE_GOLDEN 0x999965
#define LIGHTBAR_PURPLE_GOLDEN 0x4b0099

#define LIGHTBAR_RED_REF_PCT 60
#define LIGHTBAR_GREEN_REF_PCT 60
#define LIGHTBAR_BLUE_REF_PCT 60
#define LIGHTBAR_YELLOW_REF_PCT 60
#define LIGHTBAR_WHITE_REF_PCT 60
#define LIGHTBAR_PURPLE_REF_PCT 60

#define LIGHTBAR_RED_BASE LB_BASE_RESCALE(RED)
#define LIGHTBAR_GREEN_BASE LB_BASE_RESCALE(GREEN)
#define LIGHTBAR_BLUE_BASE LB_BASE_RESCALE(BLUE)
#define LIGHTBAR_YELLOW_BASE LB_BASE_RESCALE(YELLOW)
#define LIGHTBAR_WHITE_BASE LB_BASE_RESCALE(WHITE)
#define LIGHTBAR_PURPLE_BASE LB_BASE_RESCALE(PURPLE)

/* 43% perceptual brightness maps to 16% linear. */
#define LIGHTBAR_WHITE_DIM_PCT 43

#endif /* __CROS_EC_BIANCO_LB_COLORS_H */
