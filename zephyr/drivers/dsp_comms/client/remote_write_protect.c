/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

#include "cros/dsp/client.h"
#include "drivers/dsp_client.h"

LOG_MODULE_DECLARE(dsp_client, CONFIG_DSP_COMMS_LOG_LEVEL);

/* Default to write-protected (fail closed) until EC reports WP is disabled. */
static atomic_t is_write_protect_asserted = ATOMIC_INIT(1);

void remote_write_protect_set(bool is_asserted) {
  LOG_DBG("remote_write_protect_set(%d)", is_asserted);
  atomic_set(&is_write_protect_asserted, is_asserted ? 1 : 0);
}

bool remote_write_protect_is_asserted(void) {
  return atomic_get(&is_write_protect_asserted) != 0;
}
