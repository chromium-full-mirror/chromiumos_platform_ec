/* Copyright 2025 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef PLATFORM_EC_ZEPHYR_INCLUDE_USBC_PDC_UTILS_H_
#define PLATFORM_EC_ZEPHYR_INCLUDE_USBC_PDC_UTILS_H_

#include "drivers/pdc.h"

#include <zephyr/devicetree.h>
#include <zephyr/sys/util.h>

#define __PDC_PORT_BIT(node) BIT(USBC_PORT_FROM_PDC_DRIVER_NODE(node))

#define __CCD_PORT_BIT(node) (DT_PROP(node, ccd) ? __PDC_PORT_BIT(node) : 0UL) |

#define __NON_CCD_PORT_BIT(node) \
	(!DT_PROP(node, ccd) ? __PDC_PORT_BIT(node) : 0UL) |

/**
 * @brief Bitmask of USB-C ports with at least one `ccd`-tagged PDC node under
 *        the provided compat string.
 */
#define CCD_PORT_MASK_BY_DT_DRV_COMPAT \
	(DT_FOREACH_STATUS_OKAY(DT_DRV_COMPAT, __CCD_PORT_BIT) 0UL)

/**
 * @brief Bitmask of USB-C ports with at least one non-`ccd` PDC node under the
 *        provided compat string.
 */
#define NON_CCD_PORT_MASK_BY_DT_DRV_COMPAT \
	(DT_FOREACH_STATUS_OKAY(DT_DRV_COMPAT, __NON_CCD_PORT_BIT) 0UL)

/**
 * @brief If PDC-driven CCD is used, exactly one USB-C port must have `ccd` set
 *        on its PDC driver node(s) for each driver compat, and every node of
 *        that compat on that port must have `ccd` set. Check the devicetree
 *        and trigger a build assert if this is not the case.
 */
#define CHECK_ONE_CCD_PORT_COUNT_FOR_DRIVER()                                  \
	BUILD_ASSERT(IS_POWER_OF_TWO(CCD_PORT_MASK_BY_DT_DRV_COMPAT),          \
		     "Exactly one USB-C port must have " STRINGIFY(            \
			     DT_DRV_COMPAT) " PDC node(s) tagged with the "    \
					    "`ccd` property");                 \
	BUILD_ASSERT((CCD_PORT_MASK_BY_DT_DRV_COMPAT &                         \
		      NON_CCD_PORT_MASK_BY_DT_DRV_COMPAT) == 0UL,              \
		     "All " STRINGIFY(                                         \
			     DT_DRV_COMPAT) " PDC nodes on the CCD USB-C port" \
					    " must be tagged with `ccd`")

#endif /* PLATFORM_EC_ZEPHYR_INCLUDE_USBC_PDC_UTILS_H_ */
