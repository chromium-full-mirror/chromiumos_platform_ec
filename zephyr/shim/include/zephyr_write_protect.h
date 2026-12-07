/* Copyright 2022 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef PLATFORM_EC_ZEPHYR_SHIM_INCLUDE_ZEPHYR_WRITE_PROTECT_H_
#define PLATFORM_EC_ZEPHYR_SHIM_INCLUDE_ZEPHYR_WRITE_PROTECT_H_

#include "drivers/dsp_client.h"
#include "gpio/gpio_int.h"
#include "gpio_signal.h"
#include "wp_external.h"

#include <stdbool.h>

#include <zephyr/drivers/gpio.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Check the WP state. The function depends on the alias 'gpio_wp'. It is used
 * to replace the enum-name.
 *
 * @return true if the WP is active, false otherwise.
 */
static inline bool write_protect_is_asserted(void)
{
#ifdef CONFIG_WP_ALWAYS
	return true;
#elif defined(CONFIG_PLATFORM_EC_WP_EXTERNAL)
	return write_protect_is_asserted_external();
#elif defined(CONFIG_PLATFORM_EC_DSP_REMOTE_WRITE_PROTECT) && \
	!defined(CONFIG_PLATFORM_EC_DSP_SERVICE)
	return remote_write_protect_is_asserted();
#elif !DT_NODE_EXISTS(DT_ALIAS(gpio_wp)) && defined(CONFIG_SOC_FAMILY_INTEL_ISH)
	/*
	 * ISH targets without DSP comms or a local WP GPIO have no WP source;
	 * default to write-protected (fail closed).
	 */
	return true;
#else
	/*
	 * Read write protect GPIO. Return the protected state (more safe) in
	 * case of any error.
	 */
	return gpio_pin_get_dt(GPIO_DT_FROM_ALIAS(gpio_wp)) != 0;
#endif
}

#ifdef __cplusplus
}
#endif

#endif /* PLATFORM_EC_ZEPHYR_SHIM_INCLUDE_ZEPHYR_WRITE_PROTECT_H_ */
