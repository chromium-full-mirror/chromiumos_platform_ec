/* Copyright 2017 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "assert.h"
#include "atomic.h"
#include "clock.h"
#include "common.h"
#include "compile_time_macros.h"
#include "console.h"
#include "crypto/cleanse_wrapper.h"
#include "ec_commands.h"
#include "fpsensor/fpsensor.h"
#include "fpsensor/fpsensor_auth_commands.h"
#include "fpsensor/fpsensor_btn_ign_out.h"
#include "fpsensor/fpsensor_console.h"
#include "fpsensor/fpsensor_crypto.h"
#include "fpsensor/fpsensor_detect.h"
#include "fpsensor/fpsensor_led.h"
#include "fpsensor/fpsensor_modes.h"
#include "fpsensor/fpsensor_state.h"
#include "fpsensor/fpsensor_utils.h"
#include "fpsensor/fpsensor_vendor_data.h"
#include "gpio.h"
#include "host_command.h"
#include "link_defs.h"
#include "mkbp_event.h"
#include "openssl/mem.h"
#include "overflow.h"
#include "scoped_fast_cpu.h"
#include "sha256.h"
#include "spi.h"
#include "system.h"
#include "task.h"
#include "trng.h"
#include "util.h"
#include "watchdog.h"

#include <algorithm>
#include <array>
#include <variant>

#ifdef CONFIG_ZEPHYR
#include <zephyr/kernel.h>
#include <zephyr/pm/policy.h>
#include <zephyr/shell/shell.h>
#endif

#if !defined(CONFIG_RNG)
#error "fpsensor requires RNG"
#endif

#if defined(CONFIG_CROS_EC_RO)
#error "fpsensor code should not be in RO image."
#endif

/* Ready to encrypt a template. */
static timestamp_t encryption_deadline;

/* Delay between 2 s of the sensor to detect finger removal */
#define FINGER_POLLING_DELAY (100 * MSEC)

namespace
{
/* Timing and match statistics reported by EC_CMD_FP_STATS. */
struct FpStats {
	timestamp_t overall_t0{};
	uint32_t capture_time_us = 0;
	uint32_t matching_time_us = 0;
	uint32_t overall_time_us = 0;
	uint8_t timestamps_invalid = 0;
	/*
	 * Last matched template index, persisted for telemetry.
	 * Unlike global_context, this is not cleared when the secret is read.
	 */
	int8_t template_matched = 0;
};
FpStats fp_stats;
} // namespace

BUILD_ASSERT(sizeof(struct ec_fp_template_encryption_metadata) % 4 == 0);

#ifndef CONFIG_ZEPHYR
/* Define the PM functions for compatibility with EC-legacy. */
static inline void pm_policy_state_all_lock_get(void)
{
}

static inline void pm_policy_state_all_lock_put(void)
{
}
#endif

/* Interrupt line from the fingerprint sensor */
extern "C" void fps_event(enum gpio_signal signal)
{
	task_set_event(TASK_ID_FPSENSOR, TASK_EVENT_SENSOR_IRQ);
}

static void send_mkbp_event(fp_event_t event)
{
	atomic_or(&global_context.fp_events, event);
	mkbp_send_event(EC_MKBP_EVENT_FINGERPRINT);
}

#ifdef HAVE_FP_PRIVATE_DRIVER

/*
 * Non-zero if a finger enrollment is on-going. It is used to detect the
 * ENROLL_SESSION transition when sensor_mode is updated by the host.
 *
 * Only fp_task writes it. It is atomic because EC_CMD_FP_ESTABLISH_SESSION
 * reads it from the host command task: the host can clear
 * FP_MODE_ENROLL_SESSION in sensor_mode at any time, but the enrollment stays
 * open until fp_task calls fp_enrollment_finish().
 */
static atomic_t enrollment_active;

/*
 * Non-zero while fp_task handles an event (mode change, sensor IRQ or timer).
 * Only fp_task writes it. EC_CMD_FP_ESTABLISH_SESSION reads it from the host
 * command task and refuses to reset the context while it is set, since the
 * host can clear sensor_mode with FP_MODE(0) at any time and fp_task would
 * otherwise act on, or write, state from the previous session after the reset
 * (e.g. a captured frame, a template or the positive match secret).
 */
static atomic_t fp_task_busy;

namespace
{
/* Sets fp_task_busy for its lifetime. */
class ScopedFpTaskBusy {
    public:
	ScopedFpTaskBusy()
	{
		atomic_set(&fp_task_busy, 1);
	}
	~ScopedFpTaskBusy()
	{
		atomic_set(&fp_task_busy, 0);
	}
	ScopedFpTaskBusy(const ScopedFpTaskBusy &) = delete;
	ScopedFpTaskBusy &operator=(const ScopedFpTaskBusy &) = delete;
};
} // namespace

#ifdef CONFIG_PLATFORM_EC_FP_VENDOR_DATA
/*
 * Vendor data (e.g. APNS calibration) modified by the sensor library is
 * written back to flash by fp_task once it has been idle for a while, so the
 * flash access does not delay the match/enroll flow with the host (MKBP
 * event, template encryption and download). The timer only posts an event;
 * the sync itself runs on fp_task, which is the only user of the cache.
 */
static void vendor_data_sync_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	task_set_event(TASK_ID_FPSENSOR, TASK_EVENT_VENDOR_DATA_SYNC);
}

static K_WORK_DELAYABLE_DEFINE(vendor_data_sync_dwork,
			       vendor_data_sync_handler);

static void vendor_data_sync_schedule(void)
{
	if (!fp_vendor_data_pending())
		return;

	/*
	 * Restart the countdown on every fp_task activity and discard any sync
	 * event that may have fired while fp_task was busy.
	 */
	k_work_reschedule(
		&vendor_data_sync_dwork,
		K_MSEC(CONFIG_PLATFORM_EC_FP_VENDOR_DATA_SYNC_DELAY_MS));
	task_wait_event_mask(TASK_EVENT_VENDOR_DATA_SYNC, 0);
}

static void vendor_data_sync_cancel(void)
{
	k_work_cancel_delayable(&vendor_data_sync_dwork);
	task_wait_event_mask(TASK_EVENT_VENDOR_DATA_SYNC, 0);
}

static void vendor_data_sync(void)
{
	int res;

	/*
	 * On failure the data stays dirty in the cache, but the timer is not
	 * re-armed here, so a persistent flash problem does not turn into a
	 * retry loop. The next fp_task activity re-arms it and retries.
	 */
	res = fp_vendor_data_sync();
	if (res != 0)
		CPRINTS("Vendor data sync failed: %d", res);
}
#endif /* CONFIG_PLATFORM_EC_FP_VENDOR_DATA */

static fp_event_t fp_process_enroll(void)
{
	int percent = 0;

	/* Prevent enrollment if we have reached max capacity. */
	if (global_context.templ_valid >= FP_MAX_FINGER_COUNT) {
		CPRINTS("Error: Max templates reached.");
		fp_enrollment_finish(nullptr);
		global_context.sensor_mode &= ~FP_MODE_ENROLL_SESSION;
		atomic_set(&enrollment_active, 0);
		return EC_MKBP_FP_ENROLL |
		       EC_MKBP_FP_ERRCODE(EC_MKBP_FP_ERR_ENROLL_INTERNAL);
	}

	if (global_context.template_newly_enrolled != FP_NO_SUCH_TEMPLATE)
		CPRINTS("Warning: previously enrolled template has not been "
			"read yet.");

	/* begin/continue enrollment */
	CPRINTS("[%d]Enrolling ...", global_context.templ_valid);
	int res = fp_finger_enroll(fp_buffer, &percent);
	CPRINTS("[%d]Enroll =>%d (%d%%)", global_context.templ_valid, res,
		percent);
	if (res < 0)
		return EC_MKBP_FP_ENROLL |
		       EC_MKBP_FP_ERRCODE(EC_MKBP_FP_ERR_ENROLL_INTERNAL);
	if (percent == 100) {
		res = fp_enrollment_finish(
			fp_template[global_context.templ_valid]);
		if (res) {
			res = EC_MKBP_FP_ERR_ENROLL_INTERNAL;
		} else {
			global_context.templ_dirty |=
				BIT(global_context.templ_valid);
			global_context.template_newly_enrolled =
				global_context.templ_valid;

			/*
			 * In the classic flow, enable the positive match secret
			 * for host readback and immediately activate this
			 * template for matching (templ_valid is incremented).
			 *
			 * In the Fingerprint Auth flow we must reliably inform
			 * Trusted Application that the template was enrolled.
			 * To achieve this, we will not use this template for
			 * matching, until Trusted Application sends us a signed
			 * confirmation.
			 */
			if (!fingerprint_auth_enabled()) {
				fp_enable_positive_match_secret(
					global_context.templ_valid,
					&global_context
						 .positive_match_secret_state);
				global_context.templ_valid++;
			}
		}
		global_context.sensor_mode &= ~FP_MODE_ENROLL_SESSION;
		atomic_set(&enrollment_active, 0);
	}
	return EC_MKBP_FP_ENROLL | EC_MKBP_FP_ERRCODE(res) |
	       (percent << EC_MKBP_FP_ENROLL_PROGRESS_OFFSET);
}

static fp_event_t fp_process_match(void)
{
	timestamp_t t0 = get_time();
	int res = -1;
	uint32_t updated = 0;
	uint32_t matched_idx = FP_NO_SUCH_TEMPLATE;
	fp_stats.timestamps_invalid = 0;
	fp_stats.template_matched = static_cast<int8_t>(FP_NO_SUCH_TEMPLATE);

	/* match finger against current templates */
	fp_disable_positive_match_secret(
		&global_context.positive_match_secret_state);

	const uint16_t templ_count = global_context.templ_valid;

	CPRINTS("Matching/%d ...", templ_count);
	if (templ_count > FP_MAX_FINGER_COUNT) {
		CPRINTS("Error: Invalid template count %d", templ_count);
		res = EC_MKBP_FP_ERR_MATCH_NO_INTERNAL;
		fp_stats.timestamps_invalid |= FPSTATS_MATCHING_INV;
	} else if (templ_count) {
		int32_t fgr = FP_NO_SUCH_TEMPLATE;
		res = fp_finger_match(fp_template[0], templ_count, fp_buffer,
				      !(global_context.sensor_mode &
					FP_MODE_MATCH_NO_TEMPLATE_UPDATE),
				      &fgr, &updated);
		CPRINTS("Match =>%d (finger %d)", res, fgr);

		if (fp_match_success(res)) {
			/*
			 * Match succeded! Let's check if template number
			 * is valid. If it is not valid, overwrite result
			 * with EC_MKBP_FP_ERR_MATCH_NO_INTERNAL.
			 */
			if (fgr >= 0 && fgr < templ_count) {
				matched_idx = static_cast<uint32_t>(fgr);
				fp_stats.template_matched = fgr;
				fp_enable_positive_match_secret(
					fgr,
					&global_context
						 .positive_match_secret_state);
			} else {
				res = EC_MKBP_FP_ERR_MATCH_NO_INTERNAL;
				fp_stats.timestamps_invalid |=
					FPSTATS_MATCHING_INV;
			}
		} else if (res < 0) {
			/*
			 * Negative result means that there is a problem with
			 * code responsible for matching. Overwrite it with
			 * MATCH_NO_INTERNAL to let upper layers know what
			 * happened.
			 */
			res = EC_MKBP_FP_ERR_MATCH_NO_INTERNAL;
			fp_stats.timestamps_invalid |= FPSTATS_MATCHING_INV;
		}

		fp_led::update_match(fp_match_success(res));

		if (res == EC_MKBP_FP_ERR_MATCH_YES_UPDATED)
			global_context.templ_dirty |= updated;
	} else {
		CPRINTS("No enrolled templates");
		res = EC_MKBP_FP_ERR_MATCH_NO_TEMPLATES;
		fp_stats.timestamps_invalid |= FPSTATS_MATCHING_INV;
	}

	fp_stats.matching_time_us = time_since32(t0);
	return EC_MKBP_FP_MATCH | EC_MKBP_FP_ERRCODE(res) |
	       ((matched_idx << EC_MKBP_FP_MATCH_IDX_OFFSET) &
		EC_MKBP_FP_MATCH_IDX_MASK);
}

static void fp_process_finger(void)
{
	timestamp_t t0 = get_time();
	enum fp_capture_type capture_type =
		FP_CAPTURE_TYPE(global_context.sensor_mode);
	global_context.current_capture_type = FP_CAPTURE_TYPE_INVALID;

	CPRINTS("Capturing ...");
	int res = fp_acquire_image(fp_buffer, capture_type);
	fp_stats.capture_time_us = time_since32(t0);
	if (res) {
		fp_stats.timestamps_invalid |= FPSTATS_CAPTURE_INV;
		return;
	}

	global_context.current_capture_type = capture_type;
	fp_event_t evt = EC_MKBP_FP_IMAGE_READY;

#ifndef CONFIG_ZEPHYR
	/* Clean up SPI before clocking up to avoid hang on the dsb
	 * in dma_go. Ignore the return value to let the WDT reboot
	 * the MCU (and avoid getting trapped in the loop).
	 * b/112781659 */
	res = spi_transaction_flush(&spi_devices[0]);
	if (res)
		CPRINTS("Failed to flush SPI: 0x%x", res);
#endif

	/* we need CPU power to do the computations */
	ScopedFastCpu fast_cpu;

	if (global_context.sensor_mode & FP_MODE_ENROLL_IMAGE)
		evt = fp_process_enroll();
	else if (global_context.sensor_mode & FP_MODE_MATCH)
		evt = fp_process_match();

	global_context.sensor_mode &=
		~(FP_MODE_ANY_CAPTURE | FP_MODE_CAPTURE_TYPE_MASK |
		  FP_MODE_MATCH_NO_TEMPLATE_UPDATE);
	fp_stats.overall_time_us = time_since32(fp_stats.overall_t0);
	send_mkbp_event(evt);
}

static enum ec_error_list encrypt_template(uint16_t fgr);
static enum ec_host_cmd_status
fp_commit_template(std::span<const uint8_t> context);

/*
 * Handles the events fp_task woke up for. Returns false if fp_task must go
 * back to waiting for events right away, without the vendor data write back.
 */
static bool fp_handle_event(uint32_t evt, int &timeout_us)
{
	/*
	 * Refuse EC_CMD_FP_ESTABLISH_SESSION until this event has been handled.
	 * The event is handled from the sensor_mode read under the guard, so a
	 * session established before it is taken only affects how the new mode
	 * is applied, never state from the previous session. The vendor data
	 * write back that may follow only touches the vendor data cache and
	 * flash, not any session state, so it is not covered.
	 */
	ScopedFpTaskBusy busy;

	if (evt & TASK_EVENT_UPDATE_CONFIG) {
		uint32_t mode = global_context.sensor_mode;
		/*
		 * TODO(b/316859625): Remove CONFIG_ZEPHYR block after
		 * migration to Zephyr is completed.
		 */
#ifdef CONFIG_ZEPHYR
		/*
		 * We are about to change sensor mode, so exit any
		 * previous states.
		 */
		fp_idle();
#else
		gpio_disable_interrupt(GPIO_FPS_INT);
#endif
		const bool enroll_requested = mode & FP_MODE_ENROLL_SESSION;
		if (enroll_requested != (atomic_get(&enrollment_active) != 0)) {
			int ret = 0;
			if (enroll_requested) {
				ret = fp_enrollment_begin();
				if (ret)
					global_context.sensor_mode &=
						~FP_MODE_ENROLL_SESSION;
			} else {
				fp_enrollment_finish(nullptr);
			}
			atomic_set(&enrollment_active,
				   (enroll_requested && !ret) ? 1 : 0);
		}
		if (!is_finger_needed(mode)) {
			enum fp_capture_type capture_type =
				FP_CAPTURE_TYPE(mode);
			global_context.current_capture_type =
				FP_CAPTURE_TYPE_INVALID;
			if (!fp_acquire_image(fp_buffer, capture_type)) {
				global_context.current_capture_type =
					capture_type;
			}
			global_context.sensor_mode &=
				~(FP_MODE_CAPTURE | FP_MODE_CAPTURE_TYPE_MASK);
			send_mkbp_event(EC_MKBP_FP_IMAGE_READY);
			return false;
		} else if (global_context.sensor_mode &
			   FP_MODE_ANY_DETECT_FINGER) {
			/* wait for a finger on the sensor */
			fp_configure_detect();
		}
		if (global_context.sensor_mode & FP_MODE_DEEPSLEEP)
			/* Shutdown the sensor */
			fp_sensor_low_power();
		if (global_context.sensor_mode & FP_MODE_FINGER_UP)
			/* Poll the sensor to detect finger removal */
			timeout_us = FINGER_POLLING_DELAY;
		else
			timeout_us = -1;
		if (mode & FP_MODE_ANY_DETECT_FINGER) {
			/*
			 * FP_MODE_ANY_WAIT_IRQ is a subset of
			 * FP_MODE_ANY_DETECT_FINGER. In Zephyr FPMCU
			 * interrupts are enabled by the sensor driver
			 * when configuring finger detection.
			 */
#ifndef CONFIG_ZEPHYR
			if (mode & FP_MODE_ANY_WAIT_IRQ) {
				gpio_clear_pending_interrupt(GPIO_FPS_INT);
				gpio_enable_interrupt(GPIO_FPS_INT);
			}
#endif
		} else if (mode & FP_MODE_RESET_SENSOR) {
			fp_reset_and_clear_context();
			global_context.sensor_mode &= ~FP_MODE_RESET_SENSOR;
		} else if (mode & FP_MODE_SENSOR_MAINTENANCE) {
			fp_maintenance();
			global_context.sensor_mode &=
				~FP_MODE_SENSOR_MAINTENANCE;
		} else if (mode & FP_MODE_ENCRYPT_TEMPLATE) {
			global_context.fp_encryption_status &=
				~FP_ENCRYPTED_TEMPLATE_READY;
			if (global_context.template_encrypted_id !=
			    FP_NO_SUCH_TEMPLATE) {
				ScopedFastCpu fast_cpu;

				if (encrypt_template(
					    global_context
						    .template_encrypted_id) ==
				    EC_SUCCESS) {
					global_context.fp_encryption_status |=
						FP_ENCRYPTED_TEMPLATE_READY;
				}
			}
			global_context.sensor_mode &= ~FP_MODE_ENCRYPT_TEMPLATE;
		} else if (mode & FP_MODE_DECRYPT_TEMPLATE) {
			ScopedFastCpu fast_cpu;

			enum ec_host_cmd_status res =
				fp_commit_template(global_context.user_id);
			atomic_set(&global_context.template_decryption_result,
				   res);
			global_context.sensor_mode &= ~FP_MODE_DECRYPT_TEMPLATE;
		} else {
			fp_sensor_low_power();
		}
	} else if (evt & (TASK_EVENT_SENSOR_IRQ | TASK_EVENT_TIMER)) {
		enum finger_state st = FINGER_NONE;

		fp_stats.overall_t0 = get_time();
		/*
		 * TODO(b/316859625): Remove CONFIG_ZEPHYR block after
		 * migration to Zephyr is completed.
		 */
#ifndef CONFIG_ZEPHYR
		gpio_disable_interrupt(GPIO_FPS_INT);
#endif
		if (global_context.sensor_mode & FP_MODE_ANY_DETECT_FINGER) {
			st = fp_finger_status();
			if (st == FINGER_PRESENT &&
			    global_context.sensor_mode & FP_MODE_FINGER_DOWN) {
				CPRINTS("Finger!");
				global_context.sensor_mode &=
					~FP_MODE_FINGER_DOWN;
				send_mkbp_event(EC_MKBP_FP_FINGER_DOWN);
			}
			if (st == FINGER_NONE &&
			    global_context.sensor_mode & FP_MODE_FINGER_UP) {
				global_context.sensor_mode &=
					~FP_MODE_FINGER_UP;
				timeout_us = -1;
				send_mkbp_event(EC_MKBP_FP_FINGER_UP);
			}
		}

		if (st == FINGER_PRESENT &&
		    (global_context.sensor_mode & FP_MODE_ANY_CAPTURE)) {
			CPRINTS("Finger down (capture mode)!");
			/*
			 * Send FINGER_DOWN immediately upon detection
			 * during a capture session so the host can
			 * accurately measure interaction latency.
			 */
			send_mkbp_event(EC_MKBP_FP_FINGER_DOWN);
			fp_process_finger();
		}

		if (global_context.sensor_mode & FP_MODE_ANY_WAIT_IRQ) {
			fp_configure_detect();

			/* In Zephyr FPMCU interrupts are enabled by the
			 * sensor driver when configuring finger
			 * detection.
			 */
#ifndef CONFIG_ZEPHYR
			gpio_clear_pending_interrupt(GPIO_FPS_INT);
			gpio_enable_interrupt(GPIO_FPS_INT);
#endif
		} else if (!(global_context.sensor_mode & FP_MODE_FINGER_UP)) {
			/*
			 * In Zephyr FPMCU interrupts are managed by
			 * the driver.
			 */
#ifndef CONFIG_ZEPHYR
			if (evt & (TASK_EVENT_SENSOR_IRQ))
				gpio_clear_pending_interrupt(GPIO_FPS_INT);
#endif
			fp_sensor_low_power();
		}
	}
	fp_btn_ign_out::update(global_context.sensor_mode);
	fp_led::update_mode(global_context.sensor_mode);

	return true;
}
#endif /* HAVE_FP_PRIVATE_DRIVER */

extern "C" void fp_task(void)
{
	int timeout_us = -1;
	__maybe_unused bool pm_locked = true;

	/* Lock PM for initialization. */
	pm_policy_state_all_lock_get();
	CPRINTS("FP_SENSOR_SEL: %s",
		fp_sensor_type_to_str(fpsensor_detect_get_type()));

#ifdef HAVE_FP_PRIVATE_DRIVER
#ifdef CONFIG_PLATFORM_EC_FP_VENDOR_DATA
	/*
	 * Load the vendor data before the sensor library is initialized, it
	 * may read its data (e.g. calibration) during init. On failure the
	 * vendor data accessors return errors and the library falls back to
	 * running without it.
	 */
	int res = fp_vendor_data_init();
	if (res != 0)
		CPRINTS("Vendor data init failed: %d", res);
#endif

	/* Reset and initialize the sensor IC */
	fp_sensor_init();

	global_context.fp_image_frame_params_cache.populate_cache(
		sizeof(fp_buffer));

	while (1) {
		/* Unlock PM while waiting for an event except for an
		 * enrollment process.
		 */
		if (!(global_context.sensor_mode & FP_MODE_ENROLL_SESSION)) {
			pm_policy_state_all_lock_put();
			pm_locked = false;
		}
		/* Wait for a sensor IRQ or a new mode configuration */
		uint32_t evt = task_wait_event(timeout_us);

		/* Lock PM for any FP related actions, especially communication
		 * with a FP sensor.
		 */
		if (!pm_locked) {
			pm_policy_state_all_lock_get();
			pm_locked = true;
		}

		if (!fp_handle_event(evt, timeout_us))
			continue;

#ifdef CONFIG_PLATFORM_EC_FP_VENDOR_DATA
		/*
		 * Write back vendor data only when the sensor is idle, so the
		 * flash access can't delay a finger event or a host request,
		 * and only when it was the only thing requested in this
		 * iteration. Once fp_task has processed a mode, the only bit
		 * that can stay set is FP_MODE_DEEPSLEEP; any other bit means
		 * the sensor is waiting for a finger, enrolling, or a host
		 * request is pending (HOSTCMD may have changed the mode after
		 * this iteration's events were read), so cancel any pending
		 * write back. Any other event means fp_task is not idle: treat
		 * it as activity and (re)arm the deferred write back instead,
		 * so it fires only after fp_task has been idle for a while.
		 */
		if (!(global_context.sensor_mode & ~FP_MODE_DEEPSLEEP)) {
			if (evt == TASK_EVENT_VENDOR_DATA_SYNC)
				vendor_data_sync();
			else
				vendor_data_sync_schedule();
		} else {
			vendor_data_sync_cancel();
		}
#endif
	}
#else /* !HAVE_FP_PRIVATE_DRIVER */
	while (1) {
		uint32_t evt = task_wait_event(timeout_us);

		send_mkbp_event(evt);
	}
#endif /* !HAVE_FP_PRIVATE_DRIVER */
}

bool fp_task_session_busy()
{
#ifdef HAVE_FP_PRIVATE_DRIVER
	return atomic_get(&fp_task_busy) || atomic_get(&enrollment_active);
#else
	return false;
#endif
}

static enum ec_host_cmd_status
fp_command_info(struct ec_host_cmd_handler_args *args)
{
	struct ec_response_fp_info_v3 *r =
		static_cast<ec_response_fp_info_v3 *>(args->output_buf);
	size_t response_size =
		sizeof(struct ec_response_fp_info_v3) +
		FP_MAX_CAPTURE_TYPES * sizeof(struct fp_image_frame_params_v2);

	if (response_size > args->output_buf_max)
		return EC_HOST_CMD_OVERFLOW;

	/*
	 * The sensor may have fewer than FP_MAX_CAPTURE_TYPES number of
	 * captures, in which case the buffer will only be partially written. We
	 * want to make sure the rest of the buffer does not leak any data.
	 */
	memset(r, 0, response_size);

#ifdef HAVE_FP_PRIVATE_DRIVER
	if (fp_sensor_get_info(r, response_size) < 0)
#endif
		return EC_HOST_CMD_UNAVAILABLE;

	r->template_info.template_size = FP_ALGORITHM_ENCRYPTED_TEMPLATE_SIZE;
	r->template_info.template_max = FP_MAX_FINGER_COUNT;
	r->template_info.template_valid = global_context.templ_valid;
	r->template_info.template_dirty = global_context.templ_dirty;
	r->template_info.template_version = FP_TEMPLATE_FORMAT_VERSION;

	args->output_buf_size = response_size;

	return EC_HOST_CMD_SUCCESS;
}
EC_HOST_CMD_HANDLER_RESP_ONLY(EC_CMD_FP_INFO, fp_command_info, EC_VER_MASK(3),
			      struct ec_response_fp_info_v3);

BUILD_ASSERT(FP_CONTEXT_NONCE_BYTES == 12);

static enum ec_error_list encrypt_template(uint16_t fgr)
{
	enum ec_error_list ret;

	/* Encrypted template is after the metadata. */
	std::span templ = fp_enc_buffer.fp_template;
	/* Positive match salt is after the template. */
	std::span positive_match_salt = fp_enc_buffer.positive_match_salt;
	std::span encrypted_template_and_positive_match_salt(
		templ.data(),
		templ.size_bytes() + positive_match_salt.size_bytes());

	fp_enc_buffer = {};

	if (fgr >= FP_MAX_FINGER_COUNT)
		return EC_ERROR_INVAL;

	if (fgr >= global_context.templ_valid)
		return EC_ERROR_UNAVAILABLE;

	/*
	 * The beginning of the buffer contains nonce, encryption_salt
	 * and tag.
	 */
	struct ec_fp_template_encryption_metadata *enc_info =
		&fp_enc_buffer.metadata;

	CleanseWrapper<std::array<uint8_t, FP_CONTEXT_NONCE_BYTES> > nonce{};
	CleanseWrapper<std::array<uint8_t, FP_CONTEXT_ENCRYPTION_SALT_BYTES> >
		encryption_salt{};
	CleanseWrapper<std::array<uint8_t, FP_CONTEXT_TAG_BYTES> > tag{};

	trng_init();
	trng_rand_bytes(nonce.data(), nonce.size());
	trng_rand_bytes(encryption_salt.data(), encryption_salt.size());
	trng_exit();

	if (fgr == global_context.template_newly_enrolled) {
		/*
		 * Newly enrolled templates need new positive match
		 * salt, new positive match secret and new validation
		 * value.
		 */
		global_context.template_newly_enrolled = FP_NO_SUCH_TEMPLATE;
		trng_init();
		trng_rand_bytes(global_context.fp_positive_match_salt[fgr],
				FP_POSITIVE_MATCH_SALT_BYTES);
		trng_exit();
	}

	FpEncryptionKey key;
	ret = derive_encryption_key(key, encryption_salt,
				    global_context.user_id,
				    global_context.tpm_seed);
	if (ret != EC_SUCCESS) {
		CPRINTS("fgr%d: Failed to derive key", fgr);
		return EC_ERROR_UNAVAILABLE;
	}

	/*
	 * Copy the payload to |fp_enc_buffer| where it will be
	 * encrypted in-place.
	 */
	std::ranges::copy(fp_template[fgr], templ.begin());
	std::ranges::copy(global_context.fp_positive_match_salt[fgr],
			  positive_match_salt.begin());

	/* Encrypt the secret blob in-place. */
	ret = aes_128_gcm_encrypt(key,
				  encrypted_template_and_positive_match_salt,
				  encrypted_template_and_positive_match_salt,
				  nonce, tag);
	if (ret != EC_SUCCESS) {
		OPENSSL_cleanse(&fp_enc_buffer, sizeof(fp_enc_buffer));
		CPRINTS("fgr%d: Failed to encrypt template", fgr);
		return EC_ERROR_UNAVAILABLE;
	}

	enc_info->struct_version = FP_TEMPLATE_FORMAT_VERSION;
	std::ranges::copy(nonce, enc_info->nonce);
	std::ranges::copy(encryption_salt, enc_info->encryption_salt);
	std::ranges::copy(tag, enc_info->tag);

	global_context.templ_dirty &= ~BIT(fgr);

	return EC_SUCCESS;
}

test_export_static enum ec_status get_frame(uint32_t offset, uint32_t size,
					    uint8_t *output)
{
	enum ec_error_list ret;

	if (system_is_locked())
		return EC_RES_ACCESS_DENIED;

	if (global_context.current_capture_type == FP_CAPTURE_TYPE_INVALID) {
		return EC_RES_INVALID_PARAM;
	}

	uint32_t current_frame_size =
		global_context.fp_image_frame_params_cache.get_frame_size(
			global_context.current_capture_type);

	if (current_frame_size > sizeof(fp_buffer)) {
		return EC_RES_INVALID_PARAM;
	}

	ret = validate_fp_buffer_offset(current_frame_size, offset, size);
	if (ret != EC_SUCCESS)
		return EC_RES_INVALID_PARAM;

	/*
	 * Checks if the capture type is one where we only care about
	 * the embedded/offset image bytes, like simple, pattern0,
	 * pattern1, and reset_test.
	 */
	if (skip_image_offset(global_context.current_capture_type)) {
		uint32_t adjusted_offset;

		if (check_add_overflow(
			    offset,
			    static_cast<uint32_t>(FP_SENSOR_IMAGE_OFFSET),
			    &adjusted_offset)) {
			return EC_RES_INVALID_PARAM;
		}

		ret = validate_fp_buffer_offset(sizeof(fp_buffer),
						adjusted_offset, size);
		if (ret != EC_SUCCESS)
			return EC_RES_INVALID_PARAM;

		offset = adjusted_offset;
	}

	memcpy(output, fp_buffer + offset, size);

	return EC_RES_SUCCESS;
}

/* TODO(b/471160577): Remove FP_FRAME v0 after migration is completed. */
static enum ec_host_cmd_status
fp_command_frame_v0(struct ec_host_cmd_handler_args *args)
{
	const auto *params =
		static_cast<const struct ec_params_fp_frame *>(args->input_buf);
	void *out = args->output_buf;
	uint16_t idx = FP_FRAME_GET_BUFFER_INDEX(params->offset);
	uint32_t offset = params->offset & FP_FRAME_OFFSET_MASK;
	uint32_t size = params->size;
	enum ec_error_list ret;

	if (size > args->output_buf_max)
		return EC_HOST_CMD_INVALID_PARAM;

	if (idx == FP_FRAME_INDEX_RAW_IMAGE) {
		/* The host requested a frame. */
		enum ec_status ret = get_frame(offset, size, (uint8_t *)out);
		if (ret != EC_RES_SUCCESS) {
			return static_cast<enum ec_host_cmd_status>(ret);
		}

		args->output_buf_size = size;
		return EC_HOST_CMD_SUCCESS;
	}

	/* The host requested a template. */

	/*
	 * Reject template operations if a cryptographic operation or an
	 * enrollment session is in progress.
	 */
	if (global_context.sensor_mode &
	    (FP_MODES_CRYPTO_IN_PROGRESS | FP_MODE_ENROLL_SESSION)) {
		return EC_HOST_CMD_BUSY;
	}

	/* Templates are numbered from 1 in this host request. */
	uint16_t fgr = idx - FP_FRAME_INDEX_TEMPLATE;

	if (fgr >= FP_MAX_FINGER_COUNT)
		return EC_HOST_CMD_INVALID_PARAM;
	if (fgr >= global_context.templ_valid)
		return EC_HOST_CMD_UNAVAILABLE;
	ret = validate_fp_buffer_offset(sizeof(fp_enc_buffer), offset, size);
	if (ret != EC_SUCCESS)
		return EC_HOST_CMD_INVALID_PARAM;

	if (!offset) {
		/* Host has requested the first chunk, do the encryption. */
		timestamp_t now = get_time();

		/* b/114160734: Not more than 1 encrypted message per second. */
		if (!timestamp_expired(encryption_deadline, &now))
			return EC_HOST_CMD_BUSY;
		encryption_deadline.val = now.val + (1 * SECOND);

		ScopedFastCpu fast_cpu;

		if (encrypt_template(fgr) != EC_SUCCESS) {
			return EC_HOST_CMD_UNAVAILABLE;
		}
	}
	memcpy(out, reinterpret_cast<uint8_t *>(&fp_enc_buffer) + offset, size);
	args->output_buf_size = size;

	return EC_HOST_CMD_SUCCESS;
}

/*
 * We are modifying variables in the global_context from this function running
 * in the HOSTCMD task and encrypt_template() running in the FPSENSOR task,
 * without protecting these data.
 *
 * This works because:
 * - We use single-core MCUs
 * - HOSTCMD task has higher priority than FPSENSOR task.
 * - There could be only one host command running at the time.
 * - Host commands cannot be interrupted by other tasks.
 * - We are checking only one bit in global_context.sensor_mode,
 *   so we are not prone to partial (non-atomic) writes/reads.
 *
 * TODO(b/479824917): Unfortunately, lack of any synchronization is a general
 * problem with FPSENSOR architecture. All fingerprint related work should be
 * done by FPSENSOR task, HOSTCMD role should be limited to validating input
 * (if possible), posting work to FPSENSOR task and waiting for result, if
 * needed.
 */
static enum ec_host_cmd_status
fp_command_frame_v1(struct ec_host_cmd_handler_args *args)
{
	const auto *params = static_cast<const struct ec_params_fp_frame_v1 *>(
		args->input_buf);
	if (args->input_buf_size < sizeof(*params))
		return EC_HOST_CMD_REQUEST_TRUNCATED;

	void *out = args->output_buf;
	uint32_t offset = params->offset;
	uint32_t size = params->size;
	enum ec_error_list ret;
	enum ec_status status;

	if (size > args->output_buf_max)
		return EC_HOST_CMD_INVALID_PARAM;

	switch (params->cmd) {
	case FP_FRAME_GET_RAW_IMAGE:
		/* The host requested a frame. */
		status = get_frame(offset, size, (uint8_t *)out);
		if (status != EC_RES_SUCCESS) {
			return static_cast<enum ec_host_cmd_status>(status);
		}

		args->output_buf_size = size;
		return EC_HOST_CMD_SUCCESS;
	case FP_FRAME_ENCRYPT_TEMPLATE: {
		timestamp_t now;
		uint32_t mode_output;

		/*
		 * Do not change the content of fp_enc_buffer if a cryptographic
		 * operation or an enrollment session is in progress.
		 */
		if (global_context.sensor_mode &
		    (FP_MODES_CRYPTO_IN_PROGRESS | FP_MODE_ENROLL_SESSION)) {
			return EC_HOST_CMD_BUSY;
		}

		if (params->index >= FP_MAX_FINGER_COUNT)
			return EC_HOST_CMD_INVALID_PARAM;
		if (params->index >= global_context.templ_valid)
			return EC_HOST_CMD_UNAVAILABLE;

		now = get_time();

		/* b/114160734: Not more than 1 encrypted message per second. */
		if (!timestamp_expired(encryption_deadline, &now))
			return EC_HOST_CMD_BUSY;
		encryption_deadline.val = now.val + (1 * SECOND);

		global_context.fp_encryption_status &=
			~FP_ENCRYPTED_TEMPLATE_READY;
		global_context.template_encrypted_id = params->index;
		status = fp_set_sensor_mode(FP_MODE_ENCRYPT_TEMPLATE,
					    &mode_output, std::nullopt);
		if (status != EC_RES_SUCCESS) {
			return EC_HOST_CMD_ERROR;
		}
		break;
	}
	case FP_FRAME_GET_ENCRYPTED_TEMPLATE:
		/* Encryption or decryption is still running */
		if (global_context.sensor_mode & FP_MODES_CRYPTO_IN_PROGRESS) {
			return EC_HOST_CMD_BUSY;
		}

		/*
		 * Encrypted template not available (or encryption finished
		 * with error)
		 */
		if (!(global_context.fp_encryption_status &
		      FP_ENCRYPTED_TEMPLATE_READY)) {
			return EC_HOST_CMD_UNAVAILABLE;
		}

		/* Validate data request */
		ret = validate_fp_buffer_offset(sizeof(fp_enc_buffer), offset,
						size);
		if (ret != EC_SUCCESS)
			return EC_HOST_CMD_INVALID_PARAM;

		/* Encryption succeeded */
		memcpy(out,
		       reinterpret_cast<uint8_t *>(&fp_enc_buffer) + offset,
		       size);
		args->output_buf_size = size;

		break;
	}

	return EC_HOST_CMD_SUCCESS;
}

static enum ec_host_cmd_status
fp_command_frame(struct ec_host_cmd_handler_args *args)
{
	if (args->version == 1) {
		return fp_command_frame_v1(args);
	}

	return fp_command_frame_v0(args);
}
EC_HOST_CMD_HANDLER_REQ_ONLY(EC_CMD_FP_FRAME, fp_command_frame,
			     EC_VER_MASK(0) | EC_VER_MASK(1),
			     SMALLEST_TYPE(struct ec_params_fp_frame,
					   struct ec_params_fp_frame_v1));

static enum ec_host_cmd_status
fp_command_stats(struct ec_host_cmd_handler_args *args)
{
	auto *r = static_cast<struct ec_response_fp_stats *>(args->output_buf);

	r->capture_time_us = fp_stats.capture_time_us;
	r->matching_time_us = fp_stats.matching_time_us;
	r->overall_time_us = fp_stats.overall_time_us;
	r->overall_t0.lo = fp_stats.overall_t0.le.lo;
	r->overall_t0.hi = fp_stats.overall_t0.le.hi;
	r->timestamps_invalid = fp_stats.timestamps_invalid;
	r->template_matched = fp_stats.template_matched;

	args->output_buf_size = sizeof(*r);
	return EC_HOST_CMD_SUCCESS;
}
EC_HOST_CMD_HANDLER_RESP_ONLY(EC_CMD_FP_STATS, fp_command_stats, EC_VER_MASK(0),
			      struct ec_response_fp_stats);

static enum ec_host_cmd_status
validate_template_format(struct ec_fp_template_encryption_metadata *enc_info)
{
	if (enc_info->struct_version != FP_TEMPLATE_FORMAT_VERSION) {
		CPRINTS("Invalid template format %d", enc_info->struct_version);
		return EC_HOST_CMD_INVALID_PARAM;
	}
	return EC_HOST_CMD_SUCCESS;
}

static enum ec_host_cmd_status
fp_commit_template(std::span<const uint8_t> context)
{
	ScopedFastCpu fast_cpu;

	uint16_t idx = global_context.templ_valid;

	if (idx >= FP_MAX_FINGER_COUNT)
		return EC_HOST_CMD_OVERFLOW;

	/*
	 * The complete encrypted template has been received, start
	 * decryption.
	 */
	fp_clear_finger_context(idx);
	/*
	 * The beginning of the buffer contains nonce, encryption_salt
	 * and tag.
	 */
	struct ec_fp_template_encryption_metadata *enc_info =
		&fp_enc_buffer.metadata;
	enum ec_host_cmd_status res = validate_template_format(enc_info);
	if (res != EC_HOST_CMD_SUCCESS) {
		CPRINTS("fgr%d: Template format not supported", idx);
		return EC_HOST_CMD_INVALID_PARAM;
	}

	/* Encrypted template is after the metadata. */
	std::span templ = fp_enc_buffer.fp_template;
	/* Positive match salt is after the template. */
	std::span positive_match_salt = fp_enc_buffer.positive_match_salt;
	std::span encrypted_template_and_positive_match_salt(
		templ.data(),
		templ.size_bytes() + positive_match_salt.size_bytes());

	FpEncryptionKey key;
	enum ec_error_list ret =
		derive_encryption_key(key, enc_info->encryption_salt, context,
				      global_context.tpm_seed);
	if (ret != EC_SUCCESS) {
		CPRINTS("fgr%d: Failed to derive key", idx);
		return EC_HOST_CMD_UNAVAILABLE;
	}

	/* Decrypt the secret blob in-place. */
	ret = aes_128_gcm_decrypt(key,
				  encrypted_template_and_positive_match_salt,
				  encrypted_template_and_positive_match_salt,
				  enc_info->nonce, enc_info->tag);
	if (ret != EC_SUCCESS) {
		/* Don't leave partially decrypted data in the buffer! */
		OPENSSL_cleanse(&fp_enc_buffer, sizeof(fp_enc_buffer));
		CPRINTS("fgr%d: Failed to decipher template", idx);
		return EC_HOST_CMD_UNAVAILABLE;
	}

	if (bytes_are_trivial(positive_match_salt.data(),
			      positive_match_salt.size_bytes())) {
		/* Don't leave decrypted data in the buffer! */
		OPENSSL_cleanse(&fp_enc_buffer, sizeof(fp_enc_buffer));
		CPRINTS("fgr%d: Trivial positive match salt.", idx);
		return EC_HOST_CMD_INVALID_PARAM;
	}

	std::ranges::copy(templ, fp_template[idx]);
	std::ranges::copy(positive_match_salt,
			  global_context.fp_positive_match_salt[idx]);

	/* Don't leave decrypted data in the buffer! */
	OPENSSL_cleanse(&fp_enc_buffer, sizeof(fp_enc_buffer));

	global_context.templ_valid++;
	return EC_HOST_CMD_SUCCESS;
}

static enum ec_host_cmd_status
fp_command_template_v0(struct ec_host_cmd_handler_args *args)
{
	/*
	 * Disable legacy synchronous v0 template requests (both chunk loads
	 * and commits) when fingerprint auth is enabled; callers must use the
	 * asynchronous v1 command instead.
	 */
	if (fingerprint_auth_enabled())
		return EC_HOST_CMD_ACCESS_DENIED;

	const auto *params = static_cast<const struct ec_params_fp_template *>(
		args->input_buf);
	uint32_t size = params->size & ~FP_TEMPLATE_COMMIT;
	bool xfer_complete = params->size & FP_TEMPLATE_COMMIT;
	uint32_t offset = params->offset;
	uint16_t idx = global_context.templ_valid;

	/* Can we store one more template ? */
	if (idx >= FP_MAX_FINGER_COUNT)
		return EC_HOST_CMD_OVERFLOW;

	/*
	 * Reject template operations if a cryptographic operation or an
	 * enrollment session is in progress.
	 */
	if (global_context.sensor_mode &
	    (FP_MODES_CRYPTO_IN_PROGRESS | FP_MODE_ENROLL_SESSION)) {
		return EC_HOST_CMD_BUSY;
	}

	if (args->input_buf_size !=
	    size + offsetof(struct ec_params_fp_template, data))
		return EC_HOST_CMD_INVALID_PARAM;
	enum ec_error_list ret =
		validate_fp_buffer_offset(sizeof(fp_enc_buffer), offset, size);
	if (ret != EC_SUCCESS)
		return EC_HOST_CMD_INVALID_PARAM;

	memcpy(reinterpret_cast<uint8_t *>(&fp_enc_buffer) + offset,
	       params->data, size);

	if (xfer_complete) {
		return fp_commit_template(global_context.user_id);
	}

	return EC_HOST_CMD_SUCCESS;
}

static enum ec_host_cmd_status
fp_command_template_v1(struct ec_host_cmd_handler_args *args)
{
	const auto *params =
		static_cast<const struct ec_params_fp_template_v1 *>(
			args->input_buf);
	enum ec_status status;

	if (args->input_buf_size < sizeof(*params))
		return EC_HOST_CMD_REQUEST_TRUNCATED;

	switch (params->cmd) {
	case FP_TEMPLATE_LOAD: {
		uint32_t size = params->size;
		uint32_t offset = params->offset;

		/*
		 * Reject template operations if a cryptographic operation or an
		 * enrollment session is in progress.
		 */
		if (global_context.sensor_mode &
		    (FP_MODES_CRYPTO_IN_PROGRESS | FP_MODE_ENROLL_SESSION)) {
			return EC_HOST_CMD_BUSY;
		}

		/* Can we store one more template ? */
		if (global_context.templ_valid >= FP_MAX_FINGER_COUNT) {
			return EC_HOST_CMD_OVERFLOW;
		}

		if (args->input_buf_size !=
		    size + offsetof(struct ec_params_fp_template_v1, data)) {
			return EC_HOST_CMD_INVALID_PARAM;
		}
		enum ec_error_list ret = validate_fp_buffer_offset(
			sizeof(fp_enc_buffer), offset, size);
		if (ret != EC_SUCCESS) {
			return EC_HOST_CMD_INVALID_PARAM;
		}

		/*
		 * We are going to modify 'fp_enc_buffer', so clear
		 * FP_ENCRYPTED_TEMPLATE_READY bit and 'template_encrypted_id'.
		 */
		global_context.fp_encryption_status &=
			~FP_ENCRYPTED_TEMPLATE_READY;
		global_context.template_encrypted_id = FP_NO_SUCH_TEMPLATE;

		/* Copy part of the template to buffer. */
		memcpy(reinterpret_cast<uint8_t *>(&fp_enc_buffer) + offset,
		       params->data, size);

		return EC_HOST_CMD_SUCCESS;
	}
	case FP_TEMPLATE_DECRYPT: {
		uint32_t mode_output;

		/*
		 * Reject template operations if a cryptographic operation or an
		 * enrollment session is in progress.
		 */
		if (global_context.sensor_mode &
		    (FP_MODES_CRYPTO_IN_PROGRESS | FP_MODE_ENROLL_SESSION)) {
			return EC_HOST_CMD_BUSY;
		}

		/* Start template decryption. */
		status = fp_set_sensor_mode(FP_MODE_DECRYPT_TEMPLATE,
					    &mode_output, std::nullopt);
		if (status != EC_RES_SUCCESS) {
			atomic_set(&global_context.template_decryption_result,
				   EC_HOST_CMD_ERROR);
			return EC_HOST_CMD_ERROR;
		}

		atomic_set(&global_context.template_decryption_result,
			   EC_HOST_CMD_BUSY);

		return EC_HOST_CMD_SUCCESS;
	}
	case FP_TEMPLATE_GET_RESULT:
		/* Decryption is still running */
		if (global_context.sensor_mode & FP_MODE_DECRYPT_TEMPLATE) {
			return EC_HOST_CMD_BUSY;
		}

		return static_cast<enum ec_host_cmd_status>(
			atomic_get(&global_context.template_decryption_result));
	}

	return EC_HOST_CMD_INVALID_PARAM;
}

static enum ec_host_cmd_status
fp_command_template(struct ec_host_cmd_handler_args *args)
{
	if (args->version == 1) {
		return fp_command_template_v1(args);
	}

	return fp_command_template_v0(args);
}
EC_HOST_CMD_HANDLER_REQ_ONLY(EC_CMD_FP_TEMPLATE, fp_command_template,
			     EC_VER_MASK(0) | EC_VER_MASK(1),
			     SMALLEST_TYPE(struct ec_params_fp_template,
					   struct ec_params_fp_template_v1));

static enum ec_host_cmd_status
fp_command_confirm_template(struct ec_host_cmd_handler_args *args)
{
	const auto *params =
		static_cast<const struct ec_params_fp_confirm_template *>(
			args->input_buf);
	std::span<const uint8_t, FP_MAC_LENGTH> mac{ params->mac };

	/*
	 * The context for signing/verifying messages is Android user id
	 * which is 4 byte integer.
	 */
	static_assert(global_context.user_id.size() >= sizeof(uint32_t));
	std::span<const uint8_t> context{ global_context.user_id.data(),
					  sizeof(uint32_t) };

	/* The operation is just an "enroll_finish" string */
	static constexpr uint8_t operation_str[] = { 'e', 'n', 'r', 'o', 'l',
						     'l', '_', 'f', 'i', 'n',
						     'i', 's', 'h' };
	std::span<const uint8_t> operation{ operation_str };

	/*
	 * After successful enrollment, the 'template_newly_enrolled' (new
	 * template id) must be equal to 'templ_valid'.
	 */
	if (global_context.template_newly_enrolled !=
	    global_context.templ_valid) {
		return EC_HOST_CMD_ERROR;
	}

	if (validate_request(context, operation, mac) != EC_SUCCESS) {
		return EC_HOST_CMD_ACCESS_DENIED;
	}

	/* Add newly enrolled template to valid templates. */
	global_context.templ_valid++;

	return EC_HOST_CMD_SUCCESS;
}
EC_HOST_CMD_HANDLER_REQ_ONLY(EC_CMD_FP_CONFIRM_TEMPLATE,
			     fp_command_confirm_template, EC_VER_MASK(0),
			     struct ec_params_fp_confirm_template);
