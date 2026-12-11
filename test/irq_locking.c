/* Copyright 2020 The Chromium OS Authors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "task.h"
#include "test_util.h"

static uint32_t interrupt_disable_count;
static uint32_t interrupt_enable_count;

/** Mock implementation of interrupt_disable. */
void interrupt_disable(void)
{
	++interrupt_disable_count;
}

/** Mock implementation of interrupt_enable. */
void interrupt_enable(void)
{
	++interrupt_enable_count;
}

static void before_test(void)
{
	interrupt_disable_count = 0;
	interrupt_enable_count = 0;
}

static int test_simple_lock_unlock(void)
{
	uint32_t key;

	before_test();
	key = irq_lock();

	irq_unlock(key);

	TEST_ASSERT(interrupt_disable_count == 1);
	TEST_ASSERT(interrupt_enable_count == 1);

	return EC_SUCCESS;
}

static int test_unlock_when_all_keys_removed(void)
{
	uint32_t key0, key1;

	before_test();
	key0 = irq_lock();
	key1 = irq_lock();

	TEST_ASSERT(interrupt_disable_count == 2);

	irq_unlock(key1);

	TEST_ASSERT(interrupt_enable_count == 0);

	irq_unlock(key0);

	TEST_ASSERT(interrupt_enable_count == 1);

	return EC_SUCCESS;
}

static int test_unlock_from_root_key(void)
{
	uint32_t key0, key1;

	before_test();
	key0 = irq_lock();
	key1 = irq_lock();

	TEST_ASSERT(key0 != key1);
	TEST_ASSERT(interrupt_disable_count == 2);

	irq_unlock(key0);
	TEST_ASSERT(interrupt_enable_count == 1);

	return EC_SUCCESS;
}

void run_test(void)
{
	test_reset();

	RUN_TEST(test_simple_lock_unlock);
	RUN_TEST(test_unlock_when_all_keys_removed);
	RUN_TEST(test_unlock_from_root_key);

	test_print_result();
}
