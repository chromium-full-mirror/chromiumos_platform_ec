/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

/**
 * @file
 * @brief Public APIs for dsp_client
 */
#ifndef PLATFORM_EC_ZEPHYR_INCLUDE_DRIVERS_DSP_CLIENT_H_
#define PLATFORM_EC_ZEPHYR_INCLUDE_DRIVERS_DSP_CLIENT_H_

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Check the remote write protect state reported by the EC over DSP comms.
 *
 * Defaults to true (write-protected) until the EC explicitly reports that
 * write protect is disabled.
 *
 * @return true if write protect is asserted (or unknown), false if disabled.
 */
bool remote_write_protect_is_asserted(void);

#ifdef __cplusplus
}
#endif

#endif /* PLATFORM_EC_ZEPHYR_INCLUDE_DRIVERS_DSP_CLIENT_H_ */
