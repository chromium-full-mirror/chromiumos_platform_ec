/* Copyright 2013 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

/* Power button module for Chrome EC */

#include "button.h"
#include "chipset.h"
#include "common.h"
#include "console.h"
#include "gpio.h"
#include "hooks.h"
#include "host_command.h"
#include "keyboard_scan.h"
#include "lid_switch.h"
#include "power_button.h"
#include "system.h"
#include "tablet_mode.h"
#include "task.h"
#include "timer.h"
#include "util.h"

#include <zephyr/irq.h>
#include <zephyr/shell/shell.h>

/* Console output macros */
#define CPUTS(outstr) cputs(CC_SWITCH, outstr)
#define CPRINTS(format, args...) cprints(CC_SWITCH, format, ##args)

/* By default the power button is active low */
#ifndef CONFIG_POWER_BUTTON_FLAGS
#define CONFIG_POWER_BUTTON_FLAGS 0
#endif

#define POWER_BUTTON_SHORTPRESS 200

#ifdef CONFIG_HOSTCMD_POWER_BUTTON_PRESS
/* Structure for storing power button double press parameters. */
static volatile struct press_config {
	/* Delay from the the first press to start of second press. */
	uint32_t second_press_delay_ms;
	uint16_t first_press_duration_ms;
	uint16_t second_press_duration_ms;
} pbtn_press;
#endif

/* Debounced power button state */
test_export_static int debounced_power_pressed;
static int simulate_power_pressed;
static volatile int power_button_is_stable = 1;

#ifdef CONFIG_PLATFORM_EC_POWER_BUTTON_KEYBOARD
static bool pb_suppress_active;
static bool eat_next_release;
static void update_pb_suppress_state(void);
#endif /* CONFIG_PLATFORM_EC_POWER_BUTTON_KEYBOARD */

static const struct button_config power_button = {
	.name = "power button",
	.gpio = GPIO_POWER_BUTTON_L,
	.debounce_us = BUTTON_DEBOUNCE_US,
#ifdef CONFIG_PLATFORM_EC_POWER_BUTTON_DEBOUNCE
	.debounce_us_ap_on = CONFIG_PLATFORM_EC_POWER_BUTTON_DEBOUNCE_AP_ON,
	.debounce_us_ap_off = CONFIG_PLATFORM_EC_POWER_BUTTON_DEBOUNCE_AP_OFF,
#endif
	.flags = CONFIG_POWER_BUTTON_FLAGS,
};

test_mockable int power_button_signal_asserted(void)
{
	return !!(
		gpio_get_level(power_button.gpio) ==
				(power_button.flags & BUTTON_FLAG_ACTIVE_HIGH) ?
			1 :
			0);
}

/**
 * Get raw power button signal state.
 *
 * @return 1 if power button is pressed, 0 if not pressed.
 */
static int raw_power_button_pressed(void)
{
	if (simulate_power_pressed)
		return 1;

#ifndef CONFIG_POWER_BUTTON_IGNORE_LID
	/*
	 * Always indicate power button released if the lid is closed.
	 * This prevents waking the system if the device is squashed enough to
	 * press the power button through the closed lid.
	 */
	if (!lid_is_open())
		return 0;
#endif

	return power_button_signal_asserted();
}

int power_button_is_pressed(void)
{
	return debounced_power_pressed;
}

int power_button_wait_for_release(int timeout_us)
{
	timestamp_t deadline;
	timestamp_t now = get_time();

	deadline.val = now.val + timeout_us;

	while (!power_button_is_stable || power_button_is_pressed()) {
		now = get_time();
		if (timeout_us >= 0 && timestamp_expired(deadline, &now)) {
			CPRINTS("%s not released in time", power_button.name);
			return EC_ERROR_TIMEOUT;
		}
		/*
		 * We use task_wait_event() instead of k_usleep() here. It
		 * will be woken up immediately if the power button is debouned
		 * and changed. However, it is not guaranteed, like the cases
		 * that the power button is debounced but not changed, or the
		 * power button has not been debounced.
		 */
		task_wait_event(
			min(power_button.debounce_us, deadline.val - now.val));
	}

	CPRINTS("%s released in time", power_button.name);
	return EC_SUCCESS;
}

/**
 * Handle power button initialization.
 */
static void power_button_init(void)
{
	uint32_t boot_keys = keyboard_scan_get_boot_keys();

	if (raw_power_button_pressed())
		debounced_power_pressed = 1;

	/* Take care of release or press we missed during start-up. */
	if (((boot_keys & BIT(BOOT_KEY_POWER)) && !debounced_power_pressed) ||
	    (!(boot_keys & BIT(BOOT_KEY_POWER)) && debounced_power_pressed))
		hook_notify(HOOK_POWER_BUTTON_CHANGE);

#ifdef CONFIG_PLATFORM_EC_POWER_BUTTON_KEYBOARD
	CPRINTS("PB: keyboard power button configuration enabled");
	update_pb_suppress_state();
#endif

	/* Enable interrupts, now that we've initialized */
	gpio_enable_interrupt(power_button.gpio);
}
DECLARE_HOOK(HOOK_INIT, power_button_init, HOOK_PRIO_INIT_POWER_BUTTON);

#ifdef CONFIG_POWER_BUTTON_INIT_IDLE
/*
 * Set/clear AP_IDLE flag. It's set when the system gracefully shuts down and
 * it's cleared when the system boots up. The result is the system tries to
 * go back to the previous state upon AC plug-in. If the system uncleanly
 * shuts down, it boots immediately. If the system shuts down gracefully,
 * it'll stay at S5 and wait for power button press.
 */
static void pb_chipset_startup(void)
{
	chip_save_reset_flags(chip_read_reset_flags() & ~EC_RESET_FLAG_AP_IDLE);
	system_clear_reset_flags(EC_RESET_FLAG_AP_IDLE);
	CPRINTS("Cleared AP_IDLE flag");
}
DECLARE_HOOK(HOOK_CHIPSET_STARTUP, pb_chipset_startup, HOOK_PRIO_DEFAULT);

__overridable bool board_is_power_good(void)
{
	return true;
}

static void pb_chipset_shutdown(void)
{
	/* Don't set AP_IDLE if shutting down due to power failure. */
	if (chipset_get_shutdown_reason() == CHIPSET_SHUTDOWN_POWERFAIL ||
	    !board_is_power_good())
		return;

	chip_save_reset_flags(chip_read_reset_flags() | EC_RESET_FLAG_AP_IDLE);
	system_set_reset_flags(EC_RESET_FLAG_AP_IDLE);
	CPRINTS("Saved AP_IDLE flag");
}
DECLARE_HOOK(HOOK_CHIPSET_SHUTDOWN, pb_chipset_shutdown,
	     /*
	      * Slightly higher than handle_pending_reboot because
	      * it may clear AP_IDLE flag.
	      */
	     HOOK_PRIO_PRE_DEFAULT);
#endif

#ifdef CONFIG_PLATFORM_EC_BTN_IGN_IN
/* Protected by irq_lock() against concurrent resets. */
static timestamp_t ign_start_time;

static void btn_ign_in_chipset_inactive(void);

/**
 * Handle button ignore logic for power button.
 *
 * Must be called with irq_lock() held.
 *
 * @param should_ignore Whether the current press should be suppressed.
 * @return Remaining microseconds to ignore the press.
 */
static int btn_ign_in_get_remaining_time(bool should_ignore)
{
	int ignore_us = 0;

	if (should_ignore) {
		if (ign_start_time.val == 0) {
			ign_start_time = get_time();
		}

		ignore_us = CONFIG_PLATFORM_EC_BTN_IGN_IN_DELAY_MS * MSEC -
			    time_since32(ign_start_time);
	}

	if (ignore_us <= 0) {
		ign_start_time.val = 0;
	}

	return ignore_us;
}
#ifdef CONFIG_PLATFORM_EC_POWER_BUTTON_KEYBOARD
static void btn_ign_in_reset(void)
{
	uint32_t key = irq_lock();

	ign_start_time.val = 0;
	irq_unlock(key);
}
#endif
#elif defined(CONFIG_PLATFORM_EC_POWER_BUTTON_KEYBOARD)
static inline void btn_ign_in_reset(void)
{
}
#endif

/**
 * Handle debounced power button changing state.
 */
test_export_static void power_button_change_deferred(void);
DECLARE_DEFERRED(power_button_change_deferred);
test_export_static void power_button_change_deferred(void)
{
	int new_pressed = raw_power_button_pressed();

#ifdef CONFIG_PLATFORM_EC_POWER_BUTTON_KEYBOARD
	update_pb_suppress_state();
	if (pb_suppress_active) {
		/*
		 * S0 Tablet Mode active:
		 * Power button presses are suppressed by forcing
		 * new_pressed to 0.
		 *
		 * Power button releases:
		 *   - If the corresponding press was suppressed (not
		 *     forwarded), we keep new_pressed as 0. Since
		 *     debounced_power_pressed is already 0, this results in
		 *     no state change (suppressed).
		 *   - If the press was forwarded, keeping new_pressed as 0
		 *     will trigger a transition from 1 to 0 (forwarded).
		 */
		if (new_pressed) {
			CPRINTS("PB suppressed: press");
		} else if (!debounced_power_pressed) {
			CPRINTS("PB suppressed: release");
		}
		new_pressed = 0;
	}

	/*
	 * If the power button was held during suspend, eat the first
	 * release event after resume to prevent waking the system
	 * immediately.
	 *
	 * We must manually re-enable keyboard scanning (which was disabled
	 * when the button was pressed) and return early to bypass forwarding
	 * the release event to the AP.
	 */
	if (!new_pressed && eat_next_release) {
		CPRINTS("PB suppressed: suspend release");
		eat_next_release = false;
		debounced_power_pressed = 0;
		btn_ign_in_reset();
		power_button_is_stable = 1;
		keyboard_scan_enable(1, KB_SCAN_DISABLE_POWER_BUTTON);
		return;
	}
#endif /* CONFIG_PLATFORM_EC_POWER_BUTTON_KEYBOARD */

#ifdef CONFIG_PLATFORM_EC_BTN_IGN_IN
	/*
	 * Only ignore presses while the AP is in S0 so a latched BTN_IGN signal
	 * cannot delay wake or power-on, and do not start ignoring a press that
	 * was already reported (e.g. started in S3/S0ix and still held on wake
	 * into S0).
	 */
	bool should_ignore =
		new_pressed && !debounced_power_pressed &&
		chipset_in_state(CHIPSET_STATE_ON) &&
		gpio_pin_get_dt(GPIO_DT_FROM_ALIAS(gpio_btn_ign_in)) == 1;
	uint32_t key = irq_lock();
	int ignore_us = btn_ign_in_get_remaining_time(should_ignore);

	if (ignore_us > 0) {
		hook_call_deferred(&power_button_change_deferred_data,
				   ignore_us);
	}
	irq_unlock(key);

	if (ignore_us > 0) {
		if (!chipset_in_state(CHIPSET_STATE_ON)) {
			btn_ign_in_chipset_inactive();
			return;
		}
		CPRINTS("%s ignored", power_button.name);
		return;
	}
#endif

	/* Re-enable keyboard scanning if power button is no longer pressed */
	if (!new_pressed)
		keyboard_scan_enable(1, KB_SCAN_DISABLE_POWER_BUTTON);

	/* If power button hasn't changed state, nothing to do */
	if (new_pressed == debounced_power_pressed) {
		power_button_is_stable = 1;
		return;
	}

	debounced_power_pressed = new_pressed;
	power_button_is_stable = 1;
#ifdef CONFIG_PLATFORM_EC_POWER_BUTTON_KEYBOARD
	if (new_pressed) {
		eat_next_release = false;
	}
#endif

	CPRINTS("%s %s", power_button.name,
		new_pressed ? "pressed" : "released");

	/* Call hooks */
	hook_notify(HOOK_POWER_BUTTON_CHANGE);

	/* Notify host if power button has been pressed */
	if (new_pressed)
		host_set_single_event(EC_HOST_EVENT_POWER_BUTTON);
}

#ifdef CONFIG_PLATFORM_EC_BTN_IGN_IN
static void btn_ign_in_chipset_inactive(void)
{
	uint32_t key = irq_lock();

	if (ign_start_time.val != 0) {
		ign_start_time.val = 0;
		hook_call_deferred(&power_button_change_deferred_data, -1);
	}
	irq_unlock(key);
}
DECLARE_HOOK(HOOK_CHIPSET_SUSPEND, btn_ign_in_chipset_inactive,
	     HOOK_PRIO_DEFAULT);
DECLARE_HOOK(HOOK_CHIPSET_SHUTDOWN, btn_ign_in_chipset_inactive,
	     HOOK_PRIO_DEFAULT);
#endif

static void power_button_simulate_deferred(void)
{
	CPRINTS("Simulating %s release.", power_button.name);
	simulate_power_pressed = 0;
	power_button_is_stable = 0;
	power_button_change_deferred();
}
DECLARE_DEFERRED(power_button_simulate_deferred);

void power_button_interrupt(enum gpio_signal signal)
{
	/*
	 * If power button is pressed, disable the matrix scan as soon as
	 * possible to reduce the risk of false-reboot triggered by those keys
	 * on the same column with refresh key.
	 */
	if (raw_power_button_pressed())
		keyboard_scan_enable(0, KB_SCAN_DISABLE_POWER_BUTTON);

	/* Reset power button debounce time */
	power_button_is_stable = 0;

#ifdef CONFIG_PLATFORM_EC_POWER_BUTTON_DEBOUNCE
	if (chipset_in_state(CHIPSET_STATE_ANY_OFF)) {
		hook_call_deferred(&power_button_change_deferred_data,
				   power_button.debounce_us_ap_off);
	} else {
		hook_call_deferred(&power_button_change_deferred_data,
				   power_button.debounce_us_ap_on);
	}
#else
	hook_call_deferred(&power_button_change_deferred_data,
			   power_button.debounce_us);
#endif /* CONFIG_PLATFORM_EC_POWER_BUTTON_DEBOUNCE */
}

void power_button_simulate_press(unsigned int duration)
{
	CPRINTS("Simulating %d ms %s press.", duration, power_button.name);
	simulate_power_pressed = 1;
	power_button_is_stable = 0;
	power_button_change_deferred();
	hook_call_deferred(&power_button_simulate_deferred_data,
			   duration * MSEC);
}

#ifdef CONFIG_POWER_BUTTON
__overridable int power_button_is_eating_release(void)
{
	return 0;
}
#endif

/*****************************************************************************/
/* Console commands */

static int command_powerbtn(const struct shell *sh, size_t argc, char **argv)
{
	int ms = POWER_BUTTON_SHORTPRESS; /* Press duration in ms */
	char *e;

	ARG_UNUSED(sh);

	if (argc > 1) {
		ms = strtoi(argv[1], &e, 0);
		if (*e || ms < 0)
			return -EINVAL;
	}

	power_button_simulate_press(ms);
	return 0;
}
SHELL_CMD_ARG_REGISTER(powerbtn, NULL,
		       SHELL_HELP("Simulate power button press", "[msec]"),
		       command_powerbtn, 1, 1);

/*****************************************************************************/
/* Host commands */

#ifdef CONFIG_HOSTCMD_POWER_BUTTON_PRESS
static void power_button_press_deferred(void);
DECLARE_DEFERRED(power_button_press_deferred);
static void power_button_press_deferred(void)
{
	unsigned int press_duration =
		pbtn_press.second_press_delay_ms > 0 ?
			pbtn_press.first_press_duration_ms :
			pbtn_press.second_press_duration_ms;
	/* Trigger button press. */
	power_button_simulate_press(press_duration);
	/* And if needed, defer the second press. */
	if (pbtn_press.second_press_delay_ms > 0) {
		hook_call_deferred(&power_button_press_deferred_data,
				   pbtn_press.second_press_delay_ms * MSEC);
		pbtn_press.second_press_delay_ms = 0;
	}
}

/**
 * Host command to schedule 2 delayed power button short presses.
 */
static enum ec_host_cmd_status
hc_power_button_press(struct ec_host_cmd_handler_args *args)
{
	const struct ec_params_power_button_press *p = args->input_buf;

	/* Arm the (double) press defaults */
	pbtn_press.second_press_delay_ms = p->second_press_delay_ms;
	pbtn_press.first_press_duration_ms = p->first_press_duration_ms;
	pbtn_press.second_press_duration_ms = p->second_press_duration_ms;

	/* Fixup parameters to match the deferred flow. */
	if (pbtn_press.second_press_delay_ms > 0) {
		pbtn_press.second_press_delay_ms =
			p->second_press_delay_ms - p->first_press_delay_ms;
	} else {
		/* First press becomes the last. */
		pbtn_press.second_press_duration_ms =
			p->first_press_duration_ms;
	}
	/* Fixup default durations. */
	if (pbtn_press.first_press_duration_ms == 0)
		pbtn_press.first_press_duration_ms = POWER_BUTTON_SHORTPRESS;
	if (pbtn_press.second_press_duration_ms == 0)
		pbtn_press.second_press_duration_ms = POWER_BUTTON_SHORTPRESS;

	/* Command is invalid if 2 presses are requested but:
	 * - Second press is requested before first one.
	 * - Duration of the first press overlaps with the second press.
	 */
	if (p->second_press_delay_ms != 0 &&
	    (p->second_press_delay_ms <= p->first_press_delay_ms ||
	     (p->first_press_delay_ms + pbtn_press.first_press_duration_ms >=
	      p->second_press_delay_ms)))
		return EC_HOST_CMD_INVALID_PARAM;

	/* Schedule first press */
	hook_call_deferred(&power_button_press_deferred_data,
			   p->first_press_delay_ms * MSEC);

	return EC_HOST_CMD_SUCCESS;
}
EC_HOST_CMD_HANDLER_REQ_ONLY(EC_CMD_POWER_BUTTON_PRESS, hc_power_button_press,
			     EC_VER_MASK(0),
			     struct ec_params_power_button_press);
#endif

#ifdef CONFIG_PLATFORM_EC_POWER_BUTTON_KEYBOARD
#define PB_KEYBOARD_NODE \
	DT_COMPAT_GET_ANY_STATUS_OKAY(cros_ec_power_button_keyboard)
#define PB_SUPPRESS_EN_GPIO \
	GPIO_DT_FROM_NODE(DT_PHANDLE(PB_KEYBOARD_NODE, suppress_enable_pin))

/*
 * Monitor the power button state during suspend transition.
 *
 * If the button is physically held during suspend, we arm the
 * eat_next_release flag so that the subsequent release event on resume
 * is swallowed (preventing a wake loop).
 *
 * We check raw state via power_button_signal_asserted() because S0 tablet
 * mode suppression overrides the debounced state to 0 (released).
 */
static void power_button_suspend(void)
{
	if (power_button_signal_asserted()) {
		CPRINTS("PB held during suspend, eating next release");
		eat_next_release = true;
	}
}
DECLARE_HOOK(HOOK_CHIPSET_SUSPEND, power_button_suspend, HOOK_PRIO_DEFAULT);

static void update_pb_suppress_state(void)
{
	bool new_state = chipset_in_state(CHIPSET_STATE_ON) &&
			 tablet_get_mode() &&
			 (gpio_pin_get_dt(PB_SUPPRESS_EN_GPIO) == 1);

	if (eat_next_release && !power_button_signal_asserted()) {
		CPRINTS("PB release missed during suspend, clearing eat_next_release");
		eat_next_release = false;
		debounced_power_pressed = 0;
		btn_ign_in_reset();
	}

	if (new_state != pb_suppress_active) {
		pb_suppress_active = new_state;
		CPRINTS("PB suppress: %s",
			pb_suppress_active ? "active" : "inactive");
	}
}
DECLARE_HOOK(HOOK_TABLET_MODE_CHANGE, update_pb_suppress_state,
	     HOOK_PRIO_DEFAULT);
DECLARE_HOOK(HOOK_CHIPSET_RESUME, update_pb_suppress_state, HOOK_PRIO_DEFAULT);
DECLARE_HOOK(HOOK_CHIPSET_STARTUP, update_pb_suppress_state, HOOK_PRIO_DEFAULT);

static void pb_suppress_chipset_inactive(void)
{
	if (pb_suppress_active) {
		pb_suppress_active = false;
		CPRINTS("PB suppress: inactive");
	}
}
DECLARE_HOOK(HOOK_CHIPSET_SUSPEND, pb_suppress_chipset_inactive,
	     HOOK_PRIO_DEFAULT);
DECLARE_HOOK(HOOK_CHIPSET_SHUTDOWN, pb_suppress_chipset_inactive,
	     HOOK_PRIO_DEFAULT);
#endif /* CONFIG_PLATFORM_EC_POWER_BUTTON_KEYBOARD */
