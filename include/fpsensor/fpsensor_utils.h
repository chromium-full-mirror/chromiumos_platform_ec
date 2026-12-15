/* Copyright 2023 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

/* Misc utilities for fingerprint management */

#ifndef PLATFORM_EC_INCLUDE_FPSENSOR_FPSENSOR_UTILS_H_
#define PLATFORM_EC_INCLUDE_FPSENSOR_FPSENSOR_UTILS_H_

#include "common.h"
#include "ec_commands.h"

#include <cstdint>
#include <string>

/**
 * Test that size+offset does not exceed buffer_size
 *
 * Returns:
 *   EC_ERROR_OVERFLOW: if size+offset does not fit in uint32_t
 *   EC_ERROR_INVAL: if size+offset > buffer_size
 *   EC_SUCCESS: otherwise
 */
enum ec_error_list validate_fp_buffer_offset(uint32_t buffer_size,
					     uint32_t offset, uint32_t size);

/**
 * @param match_result match result code from fp_finger_match
 * @return true if match_result indicates a positive fingerprint match
 */
constexpr bool fp_match_success(int match_result)
{
	return match_result == EC_MKBP_FP_ERR_MATCH_YES ||
	       match_result == EC_MKBP_FP_ERR_MATCH_YES_UPDATED ||
	       match_result == EC_MKBP_FP_ERR_MATCH_YES_UPDATE_FAILED;
}

/**
 * @param mode sensor mode
 * @return true if the mode is a test capture that requires finger touch.
 */
[[nodiscard]] constexpr bool is_finger_needed(uint32_t mode) noexcept
{
	if (!(mode & FP_MODE_CAPTURE)) {
		return true;
	}

	switch (FP_CAPTURE_TYPE(mode)) {
	case FP_CAPTURE_DEFECT_PXL_TEST:
	case FP_CAPTURE_ABNORMAL_TEST:
	case FP_CAPTURE_NOISE_TEST:
	case FP_CAPTURE_PATTERN0:
	case FP_CAPTURE_PATTERN1:
	case FP_CAPTURE_RESET_TEST:
	case FP_CAPTURE_PATTERN2:
		return false;
	default:
		return true;
	}
}

/**
 * @param capture_type current capture type
 * @return true if the capture type is the one where we only care about the
 * embedded/offset image bytes to be returned over EC_CMD_FRAME.
 * Some capture types (simple, pattern0, pattern1, and reset_test) are only
 * interested in the height*width*bpp image bytes that are offset inside the
 * frame. Other modes require the full frame.
 */
[[nodiscard]] constexpr bool
skip_image_offset(fp_capture_type capture_type) noexcept
{
	return !(capture_type == FP_CAPTURE_VENDOR_FORMAT ||
		 capture_type == FP_CAPTURE_QUALITY_TEST);
}

/**
 * Format an unsigned int FOURCC value as a printable string.
 *
 * If the character is unprintable, we will print '.', instead.
 * This is similar to hexdump's behavior.
 */
const std::string fourcc_to_string(uint32_t value);

#endif /* PLATFORM_EC_INCLUDE_FPSENSOR_FPSENSOR_UTILS_H_ */
