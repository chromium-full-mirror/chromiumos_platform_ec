/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "common.h"
#include "ec_commands.h"
#include "rsa.h"
#include "rwsig.h"
#include "vb21_struct.h"
#include "vboot.h"

#include <inttypes.h>
#include <stdint.h>

#include <zephyr/mgmt/ec_host_cmd/ec_host_cmd.h>
#include <zephyr/ztest.h>

ZTEST_SUITE(rwsig_info, NULL, NULL, NULL, NULL, NULL);

static const struct vb21_signature *get_rw_signature(void)
{
	return (const struct vb21_signature *)(CONFIG_MAPPED_STORAGE_BASE +
					       CONFIG_RW_SIG_OFF);
}

/**
 * Verify that the RO public key read from KEY_RO is valid and matches the
 * signature header stored in SIG_RW.
 *
 * When Zephyr RW runs on top of a shipped RO image (such as legacy ECOS RO),
 * any mismatch between Zephyr's devicetree KEY_RO offset and the RO image's
 * actual KEY_RO offset causes vb21_get_packed_key() to read erased flash or
 * unrelated data and fail validation.
 */
ZTEST(rwsig_info, test_packed_key_matches_rw_sig)
{
	const struct vb21_packed_key *key = vb21_get_packed_key();
	const struct vb21_signature *sig = get_rw_signature();

	zassert_not_null(key);
	zassert_equal(vb21_is_packed_key_valid(key), EC_SUCCESS,
		      "Invalid KEY_RO at 0x%x (magic=0x%08" PRIx32
		      ", key_size=%" PRIu32 ", expected=%zu)",
		      (unsigned int)CONFIG_RO_PUBKEY_OFF, key->c.magic,
		      key->key_size, sizeof(struct rsa_public_key));
	zassert_equal(vb21_is_signature_valid(sig, key), EC_SUCCESS,
		      "Invalid SIG_RW at 0x%x (magic=0x%08" PRIx32
		      ", sig_size=%" PRIu32 ", alg=%u/%u)",
		      (unsigned int)CONFIG_RW_SIG_OFF, sig->c.magic,
		      sig->sig_size, sig->sig_alg, sig->hash_alg);
	zassert_mem_equal(key->id.raw, sig->id.raw, sizeof(key->id.raw),
			  "RO key ID does not match RW signature key ID");
}

/**
 * Verify that the EC_CMD_RWSIG_INFO host command reports a valid key matching
 * the RO public key and RW signature header.
 */
ZTEST(rwsig_info, test_hostcmd_rwsig_info)
{
	const struct vb21_packed_key *key = vb21_get_packed_key();
	const struct vb21_signature *sig = get_rw_signature();
	struct ec_response_rwsig_info response;
	struct ec_host_cmd_handler_args args = {
		.command = EC_CMD_RWSIG_INFO,
		.version = EC_VER_RWSIG_INFO,
		.output_buf = &response,
		.output_buf_max = sizeof(response),
	};

	zassert_equal(ec_host_cmd_process(&args), EC_HOST_CMD_SUCCESS);
	zassert_equal(args.output_buf_size, sizeof(response));
	zassert_equal(response.key_is_valid, 1,
		      "EC_CMD_RWSIG_INFO reported invalid key");
	zassert_equal(response.sig_alg, sig->sig_alg,
		      "sig_alg mismatch: got %u, expected %u", response.sig_alg,
		      sig->sig_alg);
	zassert_equal(response.hash_alg, sig->hash_alg,
		      "hash_alg mismatch: got %u, expected %u",
		      response.hash_alg, sig->hash_alg);
	zassert_equal(response.key_version, key->key_version);
	zassert_not_equal(response.key_version, UINT32_MAX,
			  "key_version looks like erased flash");
	zassert_mem_equal(response.key_id, sig->id.raw, sizeof(response.key_id),
			  "EC_CMD_RWSIG_INFO key_id does not match SIG_RW");
}
