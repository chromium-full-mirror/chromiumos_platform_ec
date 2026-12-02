/* Copyright 2018 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 *
 * Battery fuel gauge parameters
 */

#include "battery_fuel_gauge.h"
#include "battery_smart.h"
#include "builtin/assert.h"
#include "console.h"
#include "cros_board_info.h"
#include "hooks.h"
#include "i2c.h"
#include "timer.h"
#include "util.h"

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>

#define CPRINTS(format, args...) cprints(CC_CHARGER, format, ##args)
#define BCFGPRT(format, args...) cprints(CC_CHARGER, "BCFG " format, ##args)

#define BATTERY_INIT_TYPE_DEFERRED_RETRY_DELAY (500 * MSEC)
/*
 * Pointer to an active config. It's battery_conf_cache if a config is found
 * in CBI or board_battery_info[x] if a config is found in FW.
 */
test_export_static const struct batt_conf_embed *battery_conf;

static char batt_manuf_name[SBS_MAX_STR_OBJ_SIZE];
static char batt_device_name[SBS_MAX_STR_OBJ_SIZE];

static int battery_init_retry_count = 0;

/* Copies of config and strings of a matching battery found in CBI. */
static struct batt_conf_embed battery_conf_cache = {
	.manuf_name = batt_manuf_name,
	.device_name = batt_device_name,
};

/*
 * Authenticate the battery connected.
 *
 * Compare the manufacturer name read from the fuel gauge to the
 * manufacturer names defined in the board_battery_info table. If
 * a device name has been specified in the board_battery_info table,
 * then both the manufacturer and device name must match.
 */
test_export_static bool authenticate_battery_type(int index,
						  const char *manuf_name)
{
	const struct batt_conf_embed *const conf = &board_battery_info[index];
	int len = 0;

	/* check for valid index */
	if (index >= BATTERY_TYPE_COUNT)
		return false;

	/* manufacturer name mismatch */
	if (strcasecmp(manuf_name, conf->manuf_name))
		return false;

	/* device name is specified in table */
	if (conf->device_name != NULL) {
		/* If config specifies device name, battery must have one. */
		if (batt_device_name[0] == '\0')
			return false;

		len = strlen(conf->device_name);

		/* device name mismatch */
		if (strncasecmp(batt_device_name, conf->device_name, len))
			return false;
	}

	return true;
}

/**
 * Find a config for the battery from board_battery_info[].
 *
 * This is supposed to be called only if batt_manuf_name is populated.
 */
static int get_battery_type(void)
{
	int i;
	enum battery_type battery_type = BATTERY_TYPE_COUNT;

	for (i = 0; i < BATTERY_TYPE_COUNT; i++) {
		if (authenticate_battery_type(i, batt_manuf_name)) {
			battery_type = i;
			break;
		}
	}

	return battery_type;
}

__overridable int board_get_default_battery_type(void)
{
	return DEFAULT_BATTERY_TYPE;
}

static int bcfg_search_in_cbi(struct batt_conf_embed *batt)
{
	int tag = CBI_TAG_BATTERY_CONFIG;

	while (1) {
		uint8_t buf[BATT_CONF_MAX_SIZE];
		uint8_t size = sizeof(buf);
		uint16_t expected;
		uint8_t *p = buf;
		struct batt_conf_header *head;
		char *m, *d;
		int rv;

		rv = cbi_get_board_info(tag, buf, &size);
		if (rv) {
			return rv;
		}
		BCFGPRT("Checking config_cbi[%d] (size=%d)...",
			tag - CBI_TAG_BATTERY_CONFIG, size);
		tag++;

		head = (struct batt_conf_header *)buf;
		if (head->struct_version > EC_BATTERY_CONFIG_STRUCT_VERSION) {
			BCFGPRT("Version mismatch: 0x%x", head->struct_version);
			continue;
		}

		/* Check total size. */
		expected = sizeof(*head) + head->manuf_name_size +
			   head->device_name_size + sizeof(batt->config);
		if (size != expected) {
			BCFGPRT("Size mismatch: %u != %u", size, expected);
			continue;
		}

		/* Check manufacturer name. */
		p += sizeof(*head);
		m = (char *)p;
		/* Check length explicitly because 'm' isn't null terminated. */
		if (head->manuf_name_size != strlen(batt_manuf_name) ||
		    strncasecmp(m, batt_manuf_name, strlen(batt_manuf_name))) {
			BCFGPRT("Manuf mismatch: %.*s", head->manuf_name_size,
				m);
			continue;
		}

		/* (Optional) Check device name. */
		p += head->manuf_name_size;
		d = (char *)p;
		/*
		 * If config has no device name, it's a wild card.
		 *
		 * We do partial match. As long as the battery's device name
		 * starts with the config's device name, it's considered as a
		 * match. The characters in the battery's device name after that
		 * are ignored.
		 */
		if (head->device_name_size != 0 &&
		    strncasecmp(d, batt_device_name, head->device_name_size)) {
			BCFGPRT("Device name mismatch: %.*s",
				head->device_name_size, d);
			continue;
		}

		/* Save config in cache. */
		memset(batt->manuf_name, 0, SBS_MAX_STR_OBJ_SIZE);
		memset(batt->device_name, 0, SBS_MAX_STR_OBJ_SIZE);
		strncpy(batt->manuf_name, m, head->manuf_name_size);
		strncpy(batt->device_name, d, head->device_name_size);
		p += head->device_name_size;
		memcpy(&batt->config, p, sizeof(batt->config));

		return EC_SUCCESS;
	}
}

/* The host command EC_CMD_BATTERY_GET_STATIC v0 and v1 truncate the battery
 * strings to 7 and 11 chars respectively. Since the battery names in CBI
 * will be set later, we don't know if 7 chars is enough for unique names in
 * the future. Therefore, always enable V2 if BCIC is enabled.
 */
#if defined(CONFIG_BATTERY_CONFIG_IN_CBI)
#if !defined(CONFIG_HOSTCMD_BATTERY_INFO)
#error CONFIG_HOSTCMD_BATTERY_INFO is required if \
CONFIG_BATTERY_CONFIG_IN_CBI is enabled.
#endif
#endif

DECLARE_DEFERRED(init_battery_type);
void init_battery_type(void)
{
	int type;
	int dflt = board_get_default_battery_type();
	int ret;

	ret = battery_manufacturer_name(batt_manuf_name,
					sizeof(batt_manuf_name));

	for (int i = 0; i < CONFIG_BATTERY_INIT_TYPE_RETRY_COUNT; i++) {
		if (ret == EC_SUCCESS) {
			break;
		}
		CPRINTS("Manuf name not found, wait 100ms then retry (attempt %d)",
			i);
		k_msleep(100);
		ret = battery_manufacturer_name(batt_manuf_name,
						sizeof(batt_manuf_name));
	}

	if (ret) {
		BCFGPRT("Manuf name not found");
		battery_conf = &board_battery_info[dflt];

		if (battery_init_retry_count <
		    CONFIG_BATTERY_INIT_TYPE_DEFERRED_RETRY_COUNT) {
			battery_init_retry_count++;
			BCFGPRT("Retry battery init (%d/%d)",
				battery_init_retry_count,
				CONFIG_BATTERY_INIT_TYPE_DEFERRED_RETRY_COUNT);
			hook_call_deferred(
				&init_battery_type_data,
				BATTERY_INIT_TYPE_DEFERRED_RETRY_DELAY);
		} else {
			battery_init_retry_count = 0;
		}
		return;
	}

	/* Don't carry over any previous name (in case i2c fail). */
	memset(batt_device_name, 0, sizeof(batt_device_name));
	ret = battery_device_name(batt_device_name, sizeof(batt_device_name));

	for (int i = 0; i < CONFIG_BATTERY_INIT_TYPE_RETRY_COUNT; i++) {
		if (ret == EC_SUCCESS) {
			break;
		}
		CPRINTS("Device name not found, wait 100ms then retry (attempt %d)",
			i);
		k_msleep(100);
		ret = battery_device_name(batt_device_name,
					  sizeof(batt_device_name));
	}

	if (ret) {
		BCFGPRT("Device name not found");
		memset(batt_device_name, 0, sizeof(batt_device_name));
		/* Battery name is optional. Proceed. */
	}

	BCFGPRT("Battery says %s,%s", batt_manuf_name, batt_device_name);

	type = get_battery_type();
	if (type != BATTERY_TYPE_COUNT) {
		BCFGPRT("Found config_fw[%d]", type);
		battery_conf = &board_battery_info[type];
		battery_init_retry_count = 0;
		hook_call_deferred(&init_battery_type_data, -1);
		return;
	}

	BCFGPRT("Config not found in FW");

	if (IS_ENABLED(CONFIG_BATTERY_CONFIG_IN_CBI)) {
		if (bcfg_search_in_cbi(&battery_conf_cache) == EC_SUCCESS) {
			BCFGPRT("Found config in CBI");
			battery_conf = &battery_conf_cache;
			battery_init_retry_count = 0;
			hook_call_deferred(&init_battery_type_data, -1);
			return;
		}
		BCFGPRT("Config not found in CBI");
	}

	/* Battery config isn't in CBI. */
	BCFGPRT("Fall back to config_fw[%d]", dflt);
	battery_conf = &board_battery_info[dflt];
}
DECLARE_HOOK(HOOK_INIT, init_battery_type, HOOK_PRIO_BATTERY_INIT);

const struct batt_conf_embed *get_batt_conf(void)
{
	return battery_conf;
}

test_export_static const struct board_batt_params *get_batt_params(void)
{
	return get_batt_conf() ? &get_batt_conf()->config : NULL;
}

const struct battery_info *battery_get_info(void)
{
	return &get_batt_params()->batt_info;
}

#ifndef CONFIG_FUEL_GAUGE
/**
 * Battery cut off command via SMBus write block.
 *
 * @param ship_mode		Battery ship mode information
 * @return non-zero if error
 */
static int cut_off_battery_block_write(const struct ship_mode_info *ship_mode)
{
	int rv;

	uint8_t cutdata[3] = {
		0x02,
		ship_mode->reg_data[0] & 0xFF,
		ship_mode->reg_data[0] >> 8,
	};

	/* SMBus protocols are block write, which include byte count
	 * byte. Byte count segments are required to communicate
	 * required action and the number of data bytes.
	 * Due to ship mode command requires writing data values twice
	 * to cutoff the battery, so byte count is 0x02.
	 */
	rv = sb_write_block(ship_mode->reg_addr, cutdata, sizeof(cutdata));
	if (rv)
		return rv;

	/* Use the next set of values */
	cutdata[1] = ship_mode->reg_data[1] & 0xFF;
	cutdata[2] = ship_mode->reg_data[1] >> 8;

	return sb_write_block(ship_mode->reg_addr, cutdata, sizeof(cutdata));
}

/**
 * Battery cut off command via SMBus write word.
 *
 * @param ship_mode		Battery ship mode information
 * @return non-zero if error
 */
static int cut_off_battery_sb_write(const struct ship_mode_info *ship_mode)
{
	int rv;

	/* Ship mode command requires writing 2 data values */
	rv = sb_write(ship_mode->reg_addr, ship_mode->reg_data[0]);
	if (rv)
		return rv;

	return sb_write(ship_mode->reg_addr, ship_mode->reg_data[1]);
}

int board_cut_off_battery(void)
{
	const struct board_batt_params *params = get_batt_params();
	int rv;

	/* If battery is unknown can't send ship mode command */
	if (!params)
		return EC_RES_ERROR;

	if (params->fuel_gauge.flags & FUEL_GAUGE_FLAG_WRITE_BLOCK)
		rv = cut_off_battery_block_write(&params->fuel_gauge.ship_mode);
	else
		rv = cut_off_battery_sb_write(&params->fuel_gauge.ship_mode);

	return rv ? EC_RES_ERROR : EC_RES_SUCCESS;
}

#ifdef CONFIG_PLATFORM_EC_BATTERY_WAKEUP_CUT_OFF
/**
 * Battery wakeup cut off command via SMBus write word.
 *
 * @param wakeup_ship_mode		Battery wakeup ship mode information
 * @return non-zero if error
 */
static int wakeup_cut_off_battery_sb_write(
	const struct wakeup_ship_mode_info *wakeup_ship_mode)
{
	int rv;

	/* wakeup ship mode command requires writing 2 data values */
	rv = sb_write(wakeup_ship_mode->reg_addr,
		      wakeup_ship_mode->reg_data[0]);
	if (rv)
		return rv;

	return sb_write(wakeup_ship_mode->reg_addr,
			wakeup_ship_mode->reg_data[1]);
}

test_export_static int board_wakeup_cutoff_battery(void)
{
	const struct board_batt_params *params = get_batt_params();
	int rv;

	/* If battery is unknown can't send wakeup ship mode command */
	if (!params)
		return EC_RES_ERROR;

	rv = wakeup_cut_off_battery_sb_write(
		&params->fuel_gauge.wakeup_ship_mode);

	return rv ? EC_RES_ERROR : EC_RES_SUCCESS;
}
#endif /* CONFIG_PLATFORM_EC_BATTERY_WAKEUP_CUT_OFF */
#endif /* !CONFIG_FUEL_GAUGE */

#ifndef TEST_BATTERY_CONFIG
enum ec_error_list battery_sleep_fuel_gauge(void)
{
	const struct board_batt_params *params = get_batt_params();
	const struct sleep_mode_info *sleep_command;

	/* Sleep entry command must be supplied as it will vary by gauge */
	if (!params)
		return EC_ERROR_UNKNOWN;

	sleep_command = &params->fuel_gauge.sleep_mode;

	if (!(params->fuel_gauge.flags & FUEL_GAUGE_FLAG_SLEEP_MODE))
		return EC_ERROR_UNIMPLEMENTED;

	return sb_write(sleep_command->reg_addr, sleep_command->reg_data);
}

static enum ec_error_list battery_get_fet_status_regval(int *regval)
{
	const struct board_batt_params *params = get_batt_params();
	uint8_t data[6];
	int read_len = 0;
	int rv;

	ASSERT(params);

	/* Read the status of charge/discharge FETs */
	if (params->fuel_gauge.flags & FUEL_GAUGE_FLAG_MFGACC) {
		if (params->fuel_gauge.flags & FUEL_GAUGE_FLAG_MFGACC_SMB_BLOCK)
			rv = sb_read_mfgacc_raw(PARAM_OPERATION_STATUS,
						SB_ALT_MANUFACTURER_ACCESS,
						true, data, sizeof(data),
						&read_len);
		else
			rv = sb_read_mfgacc_raw(PARAM_OPERATION_STATUS,
						SB_ALT_MANUFACTURER_ACCESS,
						false, data, sizeof(data),
						&read_len);
		if (rv)
			return rv;
		/*
		 * Get the lowest 16bits of the OperationStatus() data.
		 * First two bytes of the response echo the command, so
		 * make sure the response is long enough to hold the FET
		 * status.
		 */
		if (read_len < 4)
			return EC_ERROR_UNKNOWN;
		*regval = data[2] | data[3] << 8;
	} else {
		rv = sb_read_raw(params->fuel_gauge.fet.reg_addr, regval);
	}

	return rv;
}

__overridable bool board_battery_cutoff_succeeded(void)
{
	const struct board_batt_params *params = get_batt_params();
	int reg;

	/*
	 * Default: assume cutoff succeeds immediately after the command
	 * is accepted, unless D-FET cutoff verification is enabled.
	 */
	if (!IS_ENABLED(CONFIG_PLATFORM_EC_BATTERY_CUTOFF_DFET_RETRY))
		return true;

	if (!params) {
		CPRINTS("cutoff: no battery config");
		return false;
	}

	/*
	 * Read the FET status through raw i2c because sb_read*()
	 * wrappers deny battery access while a cutoff is in progress.
	 * The cutoff state machine polls this to verify whether the
	 * battery cut off and to re-send the cutoff command if not.
	 */
	if (battery_get_fet_status_regval(&reg)) {
		CPRINTS("cutoff: FET reg read failed");
		return false;
	}

	if ((reg & params->fuel_gauge.fet.reg_mask) ==
	    params->fuel_gauge.fet.disconnect_val) {
		CPRINTS("cutoff: D-FET off (reg=0x%04x)", reg);
		return true;
	}

	CPRINTS("cutoff: D-FET on (reg=0x%04x), re-send", reg);
	return false;
}

test_mockable int battery_is_charge_fet_disabled(void)
{
	const struct board_batt_params *params = get_batt_params();
	int rv;
	int reg;

	/* If battery type is not known, can't check CHG/DCHG FETs */
	if (!params) {
		/* Still don't know, so return here */
		return -1;
	}

	/*
	 * Don't wake the battery up after the cutoff completed, and
	 * don't interfere with the ship mode re-send while the cutoff
	 * is still in progress.
	 */
	if (sb_cutoff_or_in_progress())
		return -1;

	/*
	 * If the CFET mask hasn't been defined, assume that it's not disabled.
	 */
	if (!params->fuel_gauge.fet.cfet_mask)
		return 0;

	rv = battery_get_fet_status_regval(&reg);
	if (rv)
		return -1;

	return (reg & params->fuel_gauge.fet.cfet_mask) ==
	       params->fuel_gauge.fet.cfet_off_val;
}

/*
 * This function checks the charge/discharge FET status bits. Each battery type
 * supported provides the register address, mask, and disconnect value for these
 * 2 FET status bits. If the FET status matches the disconnected value, then
 * BATTERY_DISCONNECTED is returned. This function is required to handle the
 * cases when the fuel gauge is awake and will return a non-zero state of
 * charge, but is not able yet to provide power (i.e. discharge FET is not
 * active). By returning BATTERY_DISCONNECTED the AP will not be powered up
 * until either the external charger is able to provided enough power, or
 * the battery is able to provide power and thus prevent a brownout when the
 * AP is powered on by the EC.
 */

#ifdef CONFIG_PLATFORM_EC_BATTERY_WAKEUP_CUT_OFF
/*
 * Wakeup commands are sent while the battery stays in the disconnect state.
 * This function is called from many places (charge state machine, PD,
 * charger/PPC drivers, ...), so the wakeup command is sent at most once per
 * call, and only within CONFIG_PLATFORM_EC_BATTERY_WAKEUP_CUT_OFF_TIMEOUT_MSEC
 * after the disconnect state was first detected.
 */
static k_timepoint_t wakeup_cutoff_deadline;
static bool wakeup_cutoff_active;
#endif

enum battery_disconnect_state battery_get_disconnect_state(void)
{
	const struct board_batt_params *params = get_batt_params();
	int reg;

	/* If battery type is not known, can't check CHG/DCHG FETs */
	if (!params) {
		/* Still don't know, so return here */
		return BATTERY_DISCONNECT_ERROR;
	}

	/*
	 * Don't wake the battery up after the cutoff completed, and
	 * don't interfere with the ship mode re-send while the cutoff
	 * is still in progress.
	 */
	if (sb_cutoff_or_in_progress())
		return BATTERY_DISCONNECT_ERROR;

	if (battery_get_fet_status_regval(&reg))
		return BATTERY_DISCONNECT_ERROR;

	if ((reg & params->fuel_gauge.fet.reg_mask) ==
	    params->fuel_gauge.fet.disconnect_val) {
		CPRINTS("Batt disconnected: reg 0x%02x val 0x%04x mask 0x%04x disc 0x%04x",
			params->fuel_gauge.fet.reg_addr, reg,
			params->fuel_gauge.fet.reg_mask,
			params->fuel_gauge.fet.disconnect_val);

#ifdef CONFIG_PLATFORM_EC_BATTERY_WAKEUP_CUT_OFF
		if (!wakeup_cutoff_active) {
			/* Disconnect just detected: start window */
			wakeup_cutoff_active = true;
			wakeup_cutoff_deadline = sys_timepoint_calc(K_MSEC(
				CONFIG_PLATFORM_EC_BATTERY_WAKEUP_CUT_OFF_TIMEOUT_MSEC));
		}
		if (!sys_timepoint_expired(wakeup_cutoff_deadline))
			board_wakeup_cutoff_battery();
#endif

		return BATTERY_DISCONNECTED;
	}

#ifdef CONFIG_PLATFORM_EC_BATTERY_WAKEUP_CUT_OFF
	/* Battery is awake again, allow a new wakeup window */
	wakeup_cutoff_active = false;
#endif

	return BATTERY_NOT_DISCONNECTED;
}
#endif /* TEST_BATTERY_CONFIG */

__overridable int
board_battery_imbalance_mv(const struct board_batt_params *info)
{
	return 0;
}

int battery_imbalance_mv(void)
{
	return board_battery_imbalance_mv(get_batt_params());
}

static enum ec_host_cmd_status
hc_battery_config(struct ec_host_cmd_handler_args *args)
{
	struct batt_conf_header *r = args->output_buf;
	const struct batt_conf_embed *batt = get_batt_conf();
	size_t manuf_name_size = strlen(batt->manuf_name);
	size_t device_name_size =
		batt->device_name ? strlen(batt->device_name) : 0;
	size_t resp_size = sizeof(*r) + manuf_name_size + device_name_size +
			   sizeof(batt->config);
	uint8_t *p = (void *)r;

	if (resp_size > args->output_buf_max)
		return EC_HOST_CMD_OVERFLOW;

	r->struct_version = EC_BATTERY_CONFIG_STRUCT_VERSION;
	r->manuf_name_size = manuf_name_size;
	r->device_name_size = device_name_size;
	p += sizeof(*r);
	memcpy(p, batt->manuf_name, manuf_name_size);
	p += manuf_name_size;
	if (device_name_size > 0)
		memcpy(p, batt->device_name, device_name_size);
	p += device_name_size;
	memcpy(p, &batt->config, sizeof(batt->config));

	args->output_buf_size = resp_size;

	return EC_HOST_CMD_SUCCESS;
}
EC_HOST_CMD_HANDLER_RESP_ONLY(EC_CMD_BATTERY_CONFIG, hc_battery_config,
			      EC_VER_MASK(0), struct batt_conf_header);

#ifdef CONFIG_CMD_BATTERY_CONFIG

static void batt_conf_dump(const struct shell *sh,
			   const struct batt_conf_embed *conf)
{
	const struct board_batt_params *info = &conf->config;
	const struct fuel_gauge_info *fg = &info->fuel_gauge;
	const struct ship_mode_info *ship = &info->fuel_gauge.ship_mode;
	const struct sleep_mode_info *sleep = &info->fuel_gauge.sleep_mode;
	const struct fet_info *fet = &info->fuel_gauge.fet;
	const struct battery_info *batt = &info->batt_info;

	shell_print(sh, ".manuf_name = \"%s\",", conf->manuf_name);
	shell_print(sh, ".device_name= \"%s\",", conf->device_name);
	shell_print(sh, ".fuel_gauge = {");
	shell_print(sh, "\t.flags = 0x%x,", fg->flags);

	shell_print(sh, "\t.ship_mode = {");
	shell_print(sh, "\t\t.reg_addr = 0x%02x,", ship->reg_addr);
	shell_print(sh, "\t\t.reg_data = { 0x%04x, 0x%04x },",
		    ship->reg_data[0], ship->reg_data[1]);
	shell_print(sh, "\t},");

	shell_print(sh, "\t.sleep_mode = {");
	shell_print(sh, "\t\t.reg_addr = 0x%02x,", sleep->reg_addr);
	shell_print(sh, "\t\t.reg_data = 0x%04x,", sleep->reg_data);
	shell_print(sh, "\t},");

	shell_print(sh, "\t.fet = {");
	shell_print(sh, "\t\t.reg_addr = 0x%02x,", fet->reg_addr);
	shell_print(sh, "\t\t.reg_mask = 0x%04x,", fet->reg_mask);
	shell_print(sh, "\t\t.disconnect_val = 0x%04x,", fet->disconnect_val);
	shell_print(sh, "\t\t.cfet_mask = 0x%04x,", fet->cfet_mask);
	shell_print(sh, "\t\t.cfet_off_val = 0x%04x,", fet->cfet_off_val);
	shell_print(sh, "\t},");

	shell_print(sh, "},"); /* end of fuel_gauge */

	shell_print(sh, ".batt_info = {");
	shell_print(sh, "\t.voltage_max = %d,", batt->voltage_max);
	shell_print(sh, "\t.voltage_normal = %d,", batt->voltage_normal);
	shell_print(sh, "\t.voltage_min = %d,", batt->voltage_min);
	shell_print(sh, "\t.precharge_voltage= %d,", batt->precharge_voltage);
	shell_print(sh, "\t.precharge_current = %d,", batt->precharge_current);
	shell_print(sh, "\t.start_charging_min_c = %d,",
		    batt->start_charging_min_c);
	shell_print(sh, "\t.start_charging_max_c = %d,",
		    batt->start_charging_max_c);
	shell_print(sh, "\t.charging_min_c = %d,", batt->charging_min_c);
	shell_print(sh, "\t.charging_max_c = %d,", batt->charging_max_c);
	shell_print(sh, "\t.discharging_min_c = %d,", batt->discharging_min_c);
	shell_print(sh, "\t.discharging_max_c = %d,", batt->discharging_max_c);
	shell_print(sh, "},"); /* end of batt_info */
}

static int cmd_bcfg_get(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t buf[BATT_CONF_MAX_SIZE];
	struct batt_conf_header *head = (void *)buf;
	struct batt_conf_embed conf = {};
	char manuf_name[SBS_MAX_STR_OBJ_SIZE] = {};
	char device_name[SBS_MAX_STR_OBJ_SIZE] = {};
	uint8_t size = sizeof(buf);
	uint8_t *p;
	int index;
	int rv;
	char *e;

	ARG_UNUSED(argc);

	index = strtoi(argv[1], &e, 0);
	if (*e)
		return -EINVAL;

	rv = cbi_get_board_info(index + CBI_TAG_BATTERY_CONFIG, buf, &size);
	if (rv) {
		shell_print(sh, "#%d not found (rv=%d)", index, rv);
		return -ENOENT;
	}
	if (size < sizeof(*head)) {
		shell_print(sh, "Invalid header size: %u", size);
		return -EINVAL;
	}
	if (size != sizeof(*head) + head->manuf_name_size +
			    head->device_name_size + sizeof(conf.config)) {
		shell_print(sh, "Size mismatch: %u", size);
		return -EINVAL;
	}
	p = buf + sizeof(*head);
	memcpy(manuf_name, p,
	       MIN(head->manuf_name_size, sizeof(manuf_name) - 1));
	p += head->manuf_name_size;
	memcpy(device_name, p,
	       MIN(head->device_name_size, sizeof(device_name) - 1));
	p += head->device_name_size;
	conf.manuf_name = manuf_name;
	conf.device_name = device_name;
	memcpy(&conf.config, p, sizeof(conf.config));

	shell_print(sh, "struct_ver = 0x%02x", head->struct_version);
	shell_print(sh, "manuf = \"%s\"", manuf_name);
	shell_print(sh, "name = \"%s\"", device_name);
	shell_print(sh, "size = %u", size);
	batt_conf_dump(sh, &conf);

	return 0;
}

static int cmd_bcfg_set(const struct shell *sh, size_t argc, char **argv)
{
	const struct batt_conf_embed *conf = get_batt_conf();
	uint8_t buf[BATT_CONF_MAX_SIZE];
	struct batt_conf_header *head = (void *)buf;
	uint8_t *p = buf;
	uint8_t size;
	int index;
	int rv;
	char *e;

	ARG_UNUSED(argc);

	index = strtoi(argv[1], &e, 0);
	if (*e)
		return -EINVAL;

	head->struct_version = EC_BATTERY_CONFIG_STRUCT_VERSION;
	head->manuf_name_size = strlen(conf->manuf_name);
	head->device_name_size = conf->device_name ? strlen(conf->device_name) :
						     0;
	p += sizeof(*head);
	memcpy(p, conf->manuf_name, head->manuf_name_size);
	p += head->manuf_name_size;
	if (head->device_name_size > 0)
		memcpy(p, conf->device_name, head->device_name_size);
	p += head->device_name_size;
	memcpy(p, &conf->config, sizeof(conf->config));
	size = p - buf + sizeof(conf->config);

	rv = cbi_set_board_info(index + CBI_TAG_BATTERY_CONFIG, buf, size);
	if (rv) {
		shell_print(sh, "Failed to write #%d (rv=%d)", index, rv);
		return -EIO;
	}

	return 0;
}

static int cc_bcfg(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	batt_conf_dump(sh, get_batt_conf());
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(
	sub_bcfg_cmds,
	SHELL_CMD_ARG(get, NULL, "Dump config #<index> in CBI", cmd_bcfg_get, 2,
		      0),
	SHELL_CMD_ARG(set, NULL, "Write effective battery config to CBI",
		      cmd_bcfg_set, 2, 0),
	SHELL_SUBCMD_SET_END);

SHELL_CMD_ARG_REGISTER(
	bcfg, &sub_bcfg_cmds,
	SHELL_HELP("Dump effective battery config or config #<index> in CBI.\n"
		   "Read from or write to CBI effective battery config.",
		   "[get/set <index>]"),
	cc_bcfg, 1, 0);
#endif /* CONFIG_CMD_BATTERY_CONFIG */
