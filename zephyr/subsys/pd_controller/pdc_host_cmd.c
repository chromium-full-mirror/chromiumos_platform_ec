/* Copyright 2024 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "drivers/intel_altmode.h"
#include "ec_commands.h"
#include "usb_pd.h"
#include "usbc/pdc_power_mgmt.h"

#include <string.h>

#include <zephyr/device.h>
#include <zephyr/logging/log.h>

#include <drivers/pdc.h>

LOG_MODULE_REGISTER(pdc_host_cmd, CONFIG_USB_PDC_LOG_LEVEL);

#ifdef CONFIG_PLATFORM_EC_HOSTCMD_PD_CHIP_INFO
/* EC_CMD_PD_CHIP_INFO implementation when a PDC is used. */

static enum ec_host_cmd_status
hc_remote_pd_chip_info(struct ec_host_cmd_handler_args *args)
{
	const struct ec_params_pd_chip_info *p = args->input_buf;
	struct ec_response_pd_chip_info_v3 resp = { 0 };
	struct pdc_info_t pdc_info;
	int ret;

	/* Safety check to make sure the pdc_info_t struct and host command use
	 * the same project name length.
	 */
	BUILD_ASSERT(sizeof(resp.fw_name_str) == sizeof(pdc_info.project_name));

	ret = pdc_power_mgmt_get_info(p->port, &pdc_info, p->live);

	switch (ret) {
	case 0:
		break;
	case -ERANGE:
	case -EINVAL:
		return EC_HOST_CMD_INVALID_PARAM;
	case -EAGAIN:
		/* Signal to AP FW to try again later. This can occur if a non-
		 * live read is requested but no cached value is available yet.
		 */
		LOG_ERR("PD: No cached chip info for C%d", p->port);
		return EC_HOST_CMD_BUSY;
	default:
		LOG_ERR("PD: Cannot get chip info for C%d: %d", p->port, ret);
		return EC_HOST_CMD_ERROR;
	}

	resp.vendor_id = pdc_info.vid;
	resp.product_id = pdc_info.pid;

	/* Ver output is 3 bytes right-aligned in a 32-bit container. Map into
	 * the first three bytes of fw_version_string.
	 */

	resp.fw_version_string[2] = PDC_FWVER_GET_MAJOR(pdc_info.fw_version);
	resp.fw_version_string[1] = PDC_FWVER_GET_MINOR(pdc_info.fw_version);
	resp.fw_version_string[0] = PDC_FWVER_GET_PATCH(pdc_info.fw_version);

	/* Look up correct response size based on version. All support the
	 * basic fields set above.
	 */
	if (args->version == 0) {
		args->output_buf_size = sizeof(struct ec_response_pd_chip_info);

		/* All V0 fields populated above */
	} else if (args->version == 1) {
		args->output_buf_size =
			sizeof(struct ec_response_pd_chip_info_v1);

		/* PDC doesn't use the min_req_fw_version_string field added in
		 * V1.
		 */
	} else if (args->version >= 2) {
		args->output_buf_size =
			sizeof(struct ec_response_pd_chip_info_v2);

		/* Fill in V2-specific info. `fw_name_str` must be NUL-
		 * terminated
		 */
		if (pdc_info.no_fw_update) {
			resp.fw_update_flags |=
				USB_PD_CHIP_INFO_FWUP_FLAG_NO_UPDATE;
		}

		strncpy(resp.fw_name_str, pdc_info.project_name,
			sizeof(resp.fw_name_str));

		/* Save the fourth FW version byte in the most significant byte.
		 * For TI PDCs, this indicates production, release candidate, or
		 * test FW. For RTK PDCs this is unused and always zero. Host
		 * command callers only expecting three-byte version numbers may
		 * truncate this value to 32 bits. */
		resp.fw_version_string[7] =
			PDC_FWVER_GET_SERIES(pdc_info.fw_version);
		resp.fw_update_flags |=
			USB_PD_CHIP_INFO_FWUP_FLAG_HAS_FW_SERIES_BYTE;
	}
	if (args->version >= 3) {
		args->output_buf_size =
			sizeof(struct ec_response_pd_chip_info_v3);

		/* Fill in V3-specific info. `driver_name` must be NUL-
		 * terminated
		 */
		strncpy(resp.driver_name, pdc_info.driver_name,
			sizeof(resp.driver_name));
	}

	if (args->output_buf_max < args->output_buf_size)
		return EC_HOST_CMD_RESPONSE_TOO_BIG;

	memcpy(args->output_buf, &resp, args->output_buf_size);

	return EC_HOST_CMD_SUCCESS;
}

EC_HOST_CMD_HANDLER(EC_CMD_PD_CHIP_INFO, hc_remote_pd_chip_info,
		    EC_VER_MASK(0) | EC_VER_MASK(1) | EC_VER_MASK(2) |
			    EC_VER_MASK(3),
		    struct ec_params_pd_chip_info,
		    SMALLEST_TYPE(struct ec_response_pd_chip_info,
				  struct ec_response_pd_chip_info_v1,
				  struct ec_response_pd_chip_info_v2,
				  struct ec_response_pd_chip_info_v3));
#endif /* CONFIG_HOSTCMD_PD_CHIP_INFO */

static enum ec_host_cmd_status
hc_pd_ports(struct ec_host_cmd_handler_args *args)
{
	struct ec_response_usb_pd_ports *r = args->output_buf;

	r->num_ports = pdc_power_mgmt_get_usb_pd_port_count();
	args->output_buf_size = sizeof(*r);

	return EC_HOST_CMD_SUCCESS;
}
EC_HOST_CMD_HANDLER_RESP_ONLY(EC_CMD_USB_PD_PORTS, hc_pd_ports, EC_VER_MASK(0),
			      struct ec_response_usb_pd_ports);

#ifndef CONFIG_PDC_POWER_MGMT_USB_MUX
static enum ec_host_cmd_status
hc_usb_pd_mux_info(struct ec_host_cmd_handler_args *args)
{
	const struct ec_params_usb_pd_mux_info *p = args->input_buf;
	struct ec_response_usb_pd_mux_info *r = args->output_buf;
	int port = p->port, rv;
	union data_status_reg status;

	rv = pdc_power_mgmt_get_pch_data_status(port, status.raw_value);
	if (rv) {
		return rv;
	}

	r->flags = (pd_altmode_is_usb_enabled(status) ? USB_PD_MUX_USB_ENABLED :
							0) |
		   (status.dp ? USB_PD_MUX_DP_ENABLED : 0) |
		   (status.conn_ori ? USB_PD_MUX_POLARITY_INVERTED : 0) |
		   (status.dp_irq ? USB_PD_MUX_HPD_IRQ : 0) |
		   (status.hpd_lvl ? USB_PD_MUX_HPD_LVL : 0) |
		   (status.tbt ? USB_PD_MUX_TBT_COMPAT_ENABLED : 0) |
		   (status.usb4 ? USB_PD_MUX_USB4_ENABLED : 0);

	args->output_buf_size = sizeof(*r);
	return EC_HOST_CMD_SUCCESS;
}
EC_HOST_CMD_HANDLER(EC_CMD_USB_PD_MUX_INFO, hc_usb_pd_mux_info, EC_VER_MASK(0),
		    struct ec_params_usb_pd_mux_info,
		    struct ec_response_usb_pd_mux_info);
#endif /* CONFIG_PDC_POWER_MGMT_USB_MUX */

#if !defined(CONFIG_USB_PD_ALTMODE_INTEL)
uint8_t get_pd_control_flags(int port)
{
	/* To support EC_CMD_USB_PD_CONTROL  */
	return 0;
}
#endif
