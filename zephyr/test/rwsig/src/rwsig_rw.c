/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "console.h"
#include "ec_commands.h"
#include "flash.h"
#include "host_command.h"
#include "rsa.h"
#include "rwsig.h"
#include "vb21_struct.h"
#include "vboot.h"

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/shell/shell_dummy.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

/* 2 * (key_bits / 8) for n and rr + 8 bytes for size and n0inv. */
#define RSA2048_PUBLIC_KEY_SIZE 520
#define RSA3072_PUBLIC_KEY_SIZE 776
#define TEST_VB2_SIG_RSA3072_EXP3 7
#define TEST_VB2_HASH_SHA256 2
#define TEST_KEY_VERSION 1

BUILD_ASSERT(!IS_ENABLED(CONFIG_PLATFORM_EC_RSA),
	     "RW build should not require CONFIG_PLATFORM_EC_RSA");
BUILD_ASSERT(!IS_ENABLED(CONFIG_PLATFORM_EC_RWSIG_VERIFY),
	     "RW build should not enable CONFIG_PLATFORM_EC_RWSIG_VERIFY");
BUILD_ASSERT(CONFIG_RSA_KEY_SIZE == 3072,
	     "CONFIG_RSA_KEY_SIZE must match CONFIG_PLATFORM_EC_RSA_KEY_SIZE");
BUILD_ASSERT(sizeof(struct rsa_public_key) == RSA3072_PUBLIC_KEY_SIZE);

static const struct vb21_packed_key rsa3072_key_header = {
	.c = {
		.magic = VB21_MAGIC_PACKED_KEY,
		.struct_version_major = VB21_PACKED_KEY_VERSION_MAJOR,
		.struct_version_minor = VB21_PACKED_KEY_VERSION_MINOR,
		.total_size =
			sizeof(struct vb21_packed_key) + RSA3072_PUBLIC_KEY_SIZE,
		.fixed_size = sizeof(struct vb21_packed_key),
		.desc_size = 0,
	},
	.key_offset = sizeof(struct vb21_packed_key),
	.key_size = RSA3072_PUBLIC_KEY_SIZE,
	.sig_alg = TEST_VB2_SIG_RSA3072_EXP3,
	.hash_alg = TEST_VB2_HASH_SHA256,
	.key_version = TEST_KEY_VERSION,
	.id = {
		.raw = {
			0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
			0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10,
			0x11, 0x12, 0x13, 0x14,
		},
	},
};

static struct vb21_packed_key make_packed_key_with_size(uint32_t key_size)
{
	struct vb21_packed_key key = rsa3072_key_header;

	key.key_size = key_size;
	key.c.total_size = sizeof(struct vb21_packed_key) + key_size;
	return key;
}

static void *rwsig_rw_setup(void)
{
	zassert_true(
		WAIT_FOR(shell_ready(get_ec_shell()), 1000000, k_msleep(1)));
	return NULL;
}

ZTEST(rwsig_rw, test_vb21_is_packed_key_valid_rsa3072)
{
	zassert_equal(vb21_is_packed_key_valid(&rsa3072_key_header),
		      EC_SUCCESS);
}

ZTEST(rwsig_rw, test_vb21_is_packed_key_valid_wrong_key_size)
{
	const uint32_t invalid_sizes[] = {
		RSA2048_PUBLIC_KEY_SIZE,
		RSA3072_PUBLIC_KEY_SIZE - 1,
		RSA3072_PUBLIC_KEY_SIZE + 1,
	};

	for (size_t i = 0; i < ARRAY_SIZE(invalid_sizes); i++) {
		struct vb21_packed_key key =
			make_packed_key_with_size(invalid_sizes[i]);

		zassert_equal(vb21_is_packed_key_valid(&key),
			      EC_ERROR_VBOOT_KEY_SIZE);
	}
}

ZTEST(rwsig_rw, test_hostcmd_rwsig_info_valid_rsa3072)
{
	struct ec_response_rwsig_info response;
	struct host_cmd_handler_args args;

	memset(&response, 0xaa, sizeof(response));
	zassert_ok(crec_flash_physical_write(
		CONFIG_RO_PUBKEY_STORAGE_OFF, sizeof(rsa3072_key_header),
		(const char *)&rsa3072_key_header));

	zassert_ok(ec_cmd_rwsig_info(&args, &response));
	zassert_equal(args.response_size, sizeof(response));
	zassert_equal(response.sig_alg, rsa3072_key_header.sig_alg);
	zassert_equal(response.hash_alg, rsa3072_key_header.hash_alg);
	zassert_equal(response.key_version, rsa3072_key_header.key_version);
	zassert_equal(response.key_is_valid, 1);
	zassert_mem_equal(response.key_id, rsa3072_key_header.id.raw,
			  sizeof(response.key_id));
}

ZTEST(rwsig_rw, test_hostcmd_rwsig_info_wrong_key_size)
{
	struct vb21_packed_key rsa2048_key =
		make_packed_key_with_size(RSA2048_PUBLIC_KEY_SIZE);
	struct ec_response_rwsig_info response;
	struct host_cmd_handler_args args;

	memset(&response, 0xaa, sizeof(response));
	zassert_ok(crec_flash_physical_write(CONFIG_RO_PUBKEY_STORAGE_OFF,
					     sizeof(rsa2048_key),
					     (const char *)&rsa2048_key));

	zassert_ok(ec_cmd_rwsig_info(&args, &response));
	zassert_equal(args.response_size, sizeof(response));
	zassert_equal(response.sig_alg, rsa2048_key.sig_alg);
	zassert_equal(response.hash_alg, rsa2048_key.hash_alg);
	zassert_equal(response.key_version, rsa2048_key.key_version);
	zassert_equal(response.key_is_valid, 0);
	zassert_mem_equal(response.key_id, rsa2048_key.id.raw,
			  sizeof(response.key_id));
}

ZTEST(rwsig_rw, test_hostcmd_rwsig_info_erased_flash)
{
	uint8_t erased[sizeof(struct vb21_packed_key)];
	struct ec_response_rwsig_info response;
	struct host_cmd_handler_args args;

	memset(erased, 0xff, sizeof(erased));
	memset(&response, 0xaa, sizeof(response));
	zassert_ok(crec_flash_physical_write(CONFIG_RO_PUBKEY_STORAGE_OFF,
					     sizeof(erased),
					     (const char *)erased));

	zassert_ok(ec_cmd_rwsig_info(&args, &response));
	zassert_equal(args.response_size, sizeof(response));
	zassert_equal(response.key_is_valid, 0);
}

ZTEST(rwsig_rw, test_console_rwsiginfo_valid_rsa3072)
{
	const struct shell *sh = get_ec_shell();
	const char *out;
	size_t out_size;

	zassert_ok(crec_flash_physical_write(
		CONFIG_RO_PUBKEY_STORAGE_OFF, sizeof(rsa3072_key_header),
		(const char *)&rsa3072_key_header));
	shell_backend_dummy_clear_output(sh);

	zassert_ok(shell_execute_cmd(sh, "rwsiginfo"));

	out = shell_backend_dummy_get_output(sh, &out_size);
	zassert_not_null(out);
	zassert_true(out_size > 0);
	zassert_true(out_size < CONFIG_SHELL_BACKEND_DUMMY_BUF_SIZE - 1,
		     "Shell output saturated buffer: %zu", out_size);
	zassert_not_null(strstr(out, "sig_alg: 7"), "Unexpected output:\n%s",
			 out);
	zassert_not_null(strstr(out, "key_version: 1"),
			 "Unexpected output:\n%s", out);
	zassert_not_null(strstr(out, "hash_alg: 2"), "Unexpected output:\n%s",
			 out);
	zassert_not_null(strstr(out, "key_is_valid: 1"),
			 "Unexpected output:\n%s", out);
}

ZTEST(rwsig_rw, test_console_rwsiginfo_wrong_key_size)
{
	struct vb21_packed_key rsa2048_key =
		make_packed_key_with_size(RSA2048_PUBLIC_KEY_SIZE);
	const struct shell *sh = get_ec_shell();
	const char *out;
	size_t out_size;

	zassert_ok(crec_flash_physical_write(CONFIG_RO_PUBKEY_STORAGE_OFF,
					     sizeof(rsa2048_key),
					     (const char *)&rsa2048_key));
	shell_backend_dummy_clear_output(sh);

	zassert_ok(shell_execute_cmd(sh, "rwsiginfo"));

	out = shell_backend_dummy_get_output(sh, &out_size);
	zassert_not_null(out);
	zassert_true(out_size > 0);
	zassert_true(out_size < CONFIG_SHELL_BACKEND_DUMMY_BUF_SIZE - 1,
		     "Shell output saturated buffer: %zu", out_size);
	zassert_not_null(strstr(out, "key_is_valid: 0"),
			 "Unexpected output:\n%s", out);
}

ZTEST_SUITE(rwsig_rw, NULL, rwsig_rw_setup, NULL, NULL, NULL);
