/* Copyright 2022 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "ec_commands.h"
#include "hooks.h"
#include "host_command.h"
#include "sysjump.h"
#include "system.h"
#include "system_fake.h"

#include <setjmp.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#define TEST_BASIC_JUMP_TAG 0x9901
#define TEST_MISSING_JUMP_TAG 0x9902
#define TEST_MAX_JUMP_TAG 0x9903
#define TEST_TOO_BIG_JUMP_TAG 0x9904

#define TEST_JUMP_TAG_VERSION 1

#define SOME_STR_VAL "JumpTagTest"

static bool chip_pre_jump_called;
static bool arch_pre_jump_called;
static enum ec_image expected_hook_image_copy = EC_IMAGE_UNKNOWN;
static enum ec_image expected_post_hook_image_copy = EC_IMAGE_UNKNOWN;

void jump_to_image(uintptr_t init_addr, enum ec_image copy);

void (*add_tag_func)(void);

struct test_basic_jump_data_struct {
	char some_str[32];
};

struct test_max_jump_data_struct {
	char some_str[JUMP_TAG_MAX_SIZE];
};

struct test_too_big_jump_data_struct {
	char some_str[JUMP_TAG_MAX_SIZE + 1];
};

static void system_before(void *data)
{
	chip_pre_jump_called = false;
	arch_pre_jump_called = false;
	expected_hook_image_copy = EC_IMAGE_UNKNOWN;
	expected_post_hook_image_copy = EC_IMAGE_UNKNOWN;

	add_tag_func = NULL;
	system_common_pre_init();
	system_set_shrspi_image_copy(EC_IMAGE_RO);
}

static void run_fake_jump(enum ec_image target_image)
{
	jmp_buf env;
	enum ec_image source_image = system_get_image_copy();

	chip_pre_jump_called = false;
	arch_pre_jump_called = false;
	expected_hook_image_copy = source_image;
	expected_post_hook_image_copy =
		target_image == EC_IMAGE_UNKNOWN ? source_image : target_image;

	if (!setjmp(env)) {
		system_fake_setenv(&env);
		if (target_image == EC_IMAGE_UNKNOWN) {
			jump_to_image(system_get_lfw_address(),
				      EC_IMAGE_UNKNOWN);
		} else {
			system_run_image_copy(target_image);
		}
		zassert_unreachable();
	}

	zassert_true(chip_pre_jump_called);
	zassert_true(arch_pre_jump_called);
	zassert_equal(system_get_image_copy(), expected_post_hook_image_copy);
}

static void do_fake_sysjump(void)
{
	enum ec_image target_image = system_get_image_copy() == EC_IMAGE_RO ?
					     EC_IMAGE_RW :
					     EC_IMAGE_RO;

	run_fake_jump(target_image);
}

static void add_max_jump_tag(void)
{
	struct test_max_jump_data_struct max_tag = {
		.some_str = SOME_STR_VAL,
	};
	zassert_ok(system_add_jump_tag(TEST_MAX_JUMP_TAG, TEST_JUMP_TAG_VERSION,
				       sizeof(max_tag), &max_tag));
}

static void add_too_big_jump_tag(void)
{
	struct test_too_big_jump_data_struct too_big_tag = {
		.some_str = SOME_STR_VAL,
	};
	zassert_equal(system_add_jump_tag(TEST_TOO_BIG_JUMP_TAG,
					  TEST_JUMP_TAG_VERSION,
					  sizeof(too_big_tag), &too_big_tag),
		      EC_ERROR_INVAL);
}

static void add_too_many_jump_tags(void)
{
	int rv;
	struct test_max_jump_data_struct max_tag = {
		.some_str = SOME_STR_VAL,
	};
	/* Ensure at least one tag can be added, but not 10 */
	for (int i = 0; i < 10; i++) {
		rv = system_add_jump_tag(TEST_MAX_JUMP_TAG,
					 TEST_JUMP_TAG_VERSION, sizeof(max_tag),
					 &max_tag);
		if (rv != 0) {
			zassert_equal(rv, EC_ERROR_INVAL);
			zassert_true(i > 0);
			return;
		}
	}
	zassert_unreachable(
		"Adding too many jump tags failed to result in an error");
}

static void add_basic_jump_tag(void)
{
	struct test_basic_jump_data_struct basic_tag = {
		.some_str = SOME_STR_VAL,
	};
	zassert_ok(system_add_jump_tag(TEST_BASIC_JUMP_TAG,
				       TEST_JUMP_TAG_VERSION, sizeof(basic_tag),
				       &basic_tag));
}

static void test_sysjump_hook(void)
{
	/* Verify interrupts remain enabled during HOOK_SYSJUMP */
	zassert_true(arch_cpu_irqs_are_enabled(),
		     "HOOK_SYSJUMP executed with interrupts disabled!");
	zassert_false(chip_pre_jump_called);
	zassert_false(arch_pre_jump_called);
	if (expected_hook_image_copy != EC_IMAGE_UNKNOWN) {
		zassert_equal(
			system_get_image_copy(), expected_hook_image_copy,
			"system_get_image_copy() changed before HOOK_SYSJUMP");
	}

	if (add_tag_func)
		add_tag_func();
}
DECLARE_HOOK(HOOK_SYSJUMP, test_sysjump_hook, HOOK_PRIO_DEFAULT);

__override void chip_pre_system_jump(void)
{
	/*
	 * Verify interrupts are locked prior to chip_pre_system_jump()
	 * and that it runs before arch_pre_system_jump().
	 */
	zassert_false(
		arch_cpu_irqs_are_enabled(),
		"chip_pre_system_jump() executed with interrupts enabled!");
	zassert_false(chip_pre_jump_called);
	zassert_false(
		arch_pre_jump_called,
		"arch_pre_system_jump() executed before chip_pre_system_jump()!");
	chip_pre_jump_called = true;
	if (expected_post_hook_image_copy != EC_IMAGE_UNKNOWN) {
		zassert_equal(
			system_get_image_copy(), expected_post_hook_image_copy,
			"system_get_image_copy() not updated after HOOK_SYSJUMP");
	}
}

__override void arch_pre_system_jump(void)
{
	/*
	 * Verify interrupts are locked prior to arch_pre_system_jump()
	 * and that it runs after chip_pre_system_jump().
	 */
	zassert_false(
		arch_cpu_irqs_are_enabled(),
		"arch_pre_system_jump() executed with interrupts enabled!");
	zassert_true(
		chip_pre_jump_called,
		"arch_pre_system_jump() executed before chip_pre_system_jump()!");
	zassert_false(arch_pre_jump_called);
	arch_pre_jump_called = true;
}

static void check_for_jump_tag(int jump_tag, int expected_size)
{
	int version;
	int size;
	const unsigned char *data;

	data = system_get_jump_tag(jump_tag, &version, &size);
	zassert_equal(size, expected_size);
	zassert_equal(version, TEST_JUMP_TAG_VERSION);
	zassert_equal(strcmp(data, SOME_STR_VAL), 0);
}

ZTEST(jump_tags, test_get_missing_jump_tag)
{
	int version;
	int size;
	struct test_jump_data_struct *data;

	data = (struct test_jump_data_struct *)system_get_jump_tag(
		TEST_MISSING_JUMP_TAG, &version, &size);
	zassert_equal(data, NULL);
}

ZTEST(jump_tags, test_add_max_jump_tag)
{
	add_tag_func = add_max_jump_tag;
	do_fake_sysjump();
	check_for_jump_tag(TEST_MAX_JUMP_TAG,
			   sizeof(struct test_max_jump_data_struct));
}

ZTEST(jump_tags, test_too_big_jump_tag)
{
	add_tag_func = add_too_big_jump_tag;
	do_fake_sysjump();
}

ZTEST(jump_tags, test_too_many_jump_tags)
{
	add_tag_func = add_too_many_jump_tags;
	do_fake_sysjump();
	check_for_jump_tag(TEST_MAX_JUMP_TAG,
			   sizeof(struct test_max_jump_data_struct));
}

ZTEST(jump_tags, test_add_basic_jump_tag)
{
	add_tag_func = add_basic_jump_tag;
	do_fake_sysjump();
	check_for_jump_tag(TEST_BASIC_JUMP_TAG,
			   sizeof(struct test_basic_jump_data_struct));
}

ZTEST(jump_tags, test_image_copy_updated_after_hook)
{
	zassert_equal(system_get_image_copy(), EC_IMAGE_RO);
	do_fake_sysjump();
	zassert_equal(system_get_image_copy(), EC_IMAGE_RW);
	do_fake_sysjump();
	zassert_equal(system_get_image_copy(), EC_IMAGE_RO);
}

ZTEST(jump_tags, test_raw_addr_jump_preserves_image_copy)
{
	zassert_equal(system_get_image_copy(), EC_IMAGE_RO);
	run_fake_jump(EC_IMAGE_UNKNOWN);
}

ZTEST_SUITE(jump_tags, NULL, NULL, system_before, NULL, NULL);
