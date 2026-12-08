/* Copyright 2021 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef PLATFORM_EC_INCLUDE_POWER_QCOM_H_
#define PLATFORM_EC_INCLUDE_POWER_QCOM_H_

#if defined(CONFIG_CHIPSET_SC7180) || defined(CONFIG_CHIPSET_SC7280)
enum power_signal {
	SC7X80_AP_RST_ASSERTED = 0,
	SC7X80_PS_HOLD,
	SC7X80_POWER_GOOD,
	SC7X80_AP_SUSPEND,
#ifdef CONFIG_CHIPSET_SC7180
	SC7X80_WARM_RESET,
	SC7X80_DEPRECATED_AP_RST_REQ,
#endif
	POWER_SIGNAL_COUNT,
};
#endif

#if defined(CONFIG_CHIPSET_QC_EXP)
enum power_signal {
	QC_EXP_AP_RST_ASSERTED = 0,
	QC_EXP_PS_HOLD,
	QC_EXP_POWER_GOOD,
	QC_EXP_AP_SUSPEND,
	POWER_SIGNAL_COUNT,
};

/**
 * Return values for check_for_power_on_event().
 */
enum power_on_event_t {
	POWER_ON_CANCEL,
	POWER_ON_BY_AUTO_POWER_ON,
	POWER_ON_BY_AC_ON,
	POWER_ON_BY_LID_OPEN,
	POWER_ON_BY_LONG_WARM_RESET,
	POWER_ON_BY_POWER_BUTTON_PRESSED,
	POWER_ON_BY_POWER_REQ_ON,
	POWER_ON_BY_POWER_REQ_RESET,
	POWER_ON_BY_RTC_ALARM,

	POWER_ON_EVENT_COUNT,
};

enum power_on_event_t chipset_get_power_on_reason(void);
#endif

/* Swithcap functions */
void board_set_switchcap_power(int enable);
int board_is_switchcap_enabled(void);
int board_is_switchcap_power_good(void);
int board_is_switchcap_power_reset(void);

#if defined(CONFIG_PLATFORM_EC_PMIC_PASSTHRU_POWER_SIGNALS)
/*
 * chipset_in_state() mask for passing AC and lid status through to the PMIC:
 * S5 through S0, but not G3, G3S5 or S5G3. !chipset_in_state(HARD_OFF) is not
 * equivalent: chipset_in_state(HARD_OFF) returns 0 during POWER_G3S5 and
 * POWER_S5G3, which lets an ACOK edge during set_system_power(1) assert CBLPWR
 * before set_pmic_pwron(1) runs.
 */
#define CHIPSET_STATE_PMIC_PASSTHRU \
	(CHIPSET_STATE_SOFT_OFF | CHIPSET_STATE_ANY_SUSPEND | CHIPSET_STATE_ON)

void passthru_lid_open_to_pmic(void);
void passthru_ac_on_to_pmic(void);
void reset_all_passthru_pmic_signal(void);
void chipset_acok_passthru_interrupt(enum gpio_signal signal);
void reset_ac_passthru_pmic_signal(void);
#endif

#endif /* PLATFORM_EC_INCLUDE_POWER_QCOM_H_ */
