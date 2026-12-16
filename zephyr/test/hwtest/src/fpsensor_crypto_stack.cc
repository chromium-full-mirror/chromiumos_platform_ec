/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "common.h"
#include "ec_commands.h"
#include "host_command.h"
#include "mock/otpi_mock.h"
#include "otp_key.h"

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/ztest.h>

#include <algorithm>
#include <cstddef>

/*
 * In production builds (CONFIG_ZTEST=n), host commands run on the main thread
 * (CONFIG_MAIN_STACK_SIZE). In hardware test builds (CONFIG_ZTEST=y),
 * host_command_process() runs synchronously on the ztest thread
 * (CONFIG_ZTEST_STACK_SIZE + CONFIG_TEST_EXTRA_STACK_SIZE).
 *
 * Ensure the test exercises the exact production HOSTCMD stack size.
 */
BUILD_ASSERT(CONFIG_ZTEST_STACK_SIZE + CONFIG_TEST_EXTRA_STACK_SIZE ==
		     CONFIG_MAIN_STACK_SIZE,
	     "ZTEST stack size must match production MAIN stack size");
BUILD_ASSERT(!IS_ENABLED(CONFIG_OTP_KEY) || IS_ENABLED(CONFIG_MOCK_OTP),
	     "OTP-enabled boards must provide MOCK_OTP for this test");

namespace
{

/*
 * Minimum required unused stack headroom (in bytes) after executing the
 * heaviest fingerprint cryptographic paths on the HOSTCMD task.
 */
constexpr size_t kMinRequiredStackHeadroomBytes = 512;

void check_thread_watermark(const char *label, const struct k_thread *thread,
			    size_t expected_size)
{
	zassert_not_null(thread, "Missing %s thread", label);

	size_t unused = 0;
	zassert_ok(k_thread_stack_space_get(thread, &unused));

	const size_t size = thread->stack_info.size;
	const size_t used = size - unused;

	printk("%-8s stack: size=%zu used=%zu unused=%zu (min required=%zu)\n",
	       label, size, used, unused, kMinRequiredStackHeadroomBytes);

	zassert_equal(size, expected_size, "Unexpected %s stack size: %zu",
		      label, size);
	/* Sanity-check that stack usage was recorded (unused < size). */
	zassert_true(used > 0, "%s stack usage not recorded", label);
	zassert_true(unused >= kMinRequiredStackHeadroomBytes,
		     "%s stack headroom too low: %zu B unused of %zu B "
		     "(used %zu B, need >= %zu B unused)",
		     label, unused, size, used, kMinRequiredStackHeadroomBytes);
}

void *setup_suite()
{
	if (IS_ENABLED(CONFIG_OTP_KEY)) {
		std::ranges::copy(default_fake_otp_key,
				  mock_otp.otp_key_buffer);
	}
	return nullptr;
}

} /* namespace */

ZTEST_SUITE(fpsensor_crypto_stack, nullptr, setup_suite, nullptr, nullptr,
	    nullptr);

ZTEST(fpsensor_crypto_stack, test_hostcmd_crypto_stack_watermark)
{
	/*
	 * Exercise HOSTCMD task stack with ECDH P-256 key generation,
	 * ECDH shared-secret derivation, HKDF-SHA256, AES-GCM key wrapping
	 * / unwrapping, and BoringSSL CTR-DRBG RAND_bytes() calls.
	 *
	 * Keeping the request/response structs on the ztest stack rather than
	 * in static buffers (as production ec_host_cmd_thread uses) keeps the
	 * test stateless and errs slightly conservative on stack usage.
	 */
	struct ec_response_fp_establish_pairing_key_keygen keygen_resp{};
	zassert_ok(
		ec_cmd_fp_establish_pairing_key_keygen(nullptr, &keygen_resp));

	struct ec_params_fp_establish_pairing_key_wrap wrap_params = {
		.peers_pubkey = keygen_resp.pubkey,
	};
	struct ec_response_fp_establish_pairing_key_wrap wrap_resp{};
	zassert_ok(ec_cmd_fp_establish_pairing_key_wrap(nullptr, &wrap_params,
							&wrap_resp));

	ec_params_fp_load_pairing_key load_params = {
		.encrypted_pairing_key = wrap_resp.encrypted_pairing_key,
	};
	zassert_ok(ec_cmd_fp_load_pairing_key(nullptr, &load_params));

	struct ec_response_fp_generate_nonce nonce_resp{};
	zassert_ok(ec_cmd_fp_generate_nonce(nullptr, &nonce_resp));

	/*
	 * Exercise EC_CMD_FP_ESTABLISH_SESSION (HMAC-SHA256 session key
	 * derivation + AES-256-GCM open on HOSTCMD thread). Dummy ciphertext is
	 * rejected by the GCM tag check after full cryptographic execution.
	 */
	struct ec_params_fp_establish_session session_params{};
	zassert_equal(ec_cmd_fp_establish_session(nullptr, &session_params),
		      EC_RES_ERROR);

	check_thread_watermark("HOSTCMD", k_current_get(),
			       CONFIG_MAIN_STACK_SIZE);
}
