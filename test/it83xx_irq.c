/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 *
 * Unit tests for IT83xx IRQ bounds checking (b/573688658, b/573687699).
 */

#include "common.h"
#include "test_util.h"
#include "util.h"

#include <string.h>

#define CHIP_EC_INTC_BASE 0x00f03f00UL
#undef REG8
#define REG8(addr) (*(volatile uint8_t *)(uintptr_t)(addr))
#include "../chip/it83xx/registers.h"

#define IT83XX_INTC_REG_SPACE 0x100
#define IT83XX_AIVCT_VECTOR_OFFSET 0x10
#define IT83XX_UNMAPPED_CPU_INT 0xff

volatile int ec_int;
static volatile uint8_t mock_aivct;
static uint8_t mock_intc_regs[IT83XX_INTC_REG_SPACE];

#undef IT83XX_INTC_AIVCT
#undef IT83XX_INTC_REG
#define IT83XX_INTC_AIVCT (mock_aivct)
#define IT83XX_INTC_REG(n) (mock_intc_regs[(n)])

#include "../chip/it83xx/irq.c"

#define IT83XX_GROUP0_IER_OFF 0x04
#define IT83XX_GROUP0_ISR_OFF 0x00
#define IT83XX_GROUP28_IER_OFF 0xa5
#define IT83XX_GROUP28_ISR_OFF 0xa4
#define IT83XX_GROUP28_GPR5_BIT (IT83XX_IRQ_GPR5 % 8)

static void reset_mock_regs(uint8_t fill)
{
	memset(mock_intc_regs, fill, sizeof(mock_intc_regs));
	mock_aivct = 0;
	ec_int = 0;
}

static int test_intc_group_and_trigger_bounds(void)
{
	/* Valid and unmapped slots within [0, IT83XX_IRQ_COUNT). */
	TEST_EQ(chip_get_intc_group(IT83XX_IRQ_WKO20), 2, "%d");
	TEST_EQ(chip_get_intc_group(0), IT83XX_UNMAPPED_CPU_INT, "%d");
	TEST_EQ(chip_get_intc_group(IT83XX_IRQ_COUNT - 1), 2, "%d");

	TEST_EQ(chip_trigger_irq(IT83XX_IRQ_WKO20), 2, "%d");
	TEST_EQ(chip_trigger_irq(IT83XX_IRQ_COUNT - 1), 2, "%d");
	TEST_EQ(chip_trigger_irq(0), -1, "%d");

	/* Negative and >= IT83XX_IRQ_COUNT IRQs must return -1. */
	TEST_EQ(chip_get_intc_group(-1), -1, "%d");
	TEST_EQ(chip_get_intc_group(-2), -1, "%d");
	TEST_EQ(chip_get_intc_group(-8), -1, "%d");
	TEST_EQ(chip_get_intc_group(IT83XX_IRQ_COUNT), -1, "%d");
	TEST_EQ(chip_get_intc_group(ARRAY_SIZE(irq_groups) * 8), -1, "%d");

	TEST_EQ(chip_trigger_irq(-1), -1, "%d");
	TEST_EQ(chip_trigger_irq(-2), -1, "%d");
	TEST_EQ(chip_trigger_irq(-8), -1, "%d");
	TEST_EQ(chip_trigger_irq(IT83XX_IRQ_COUNT), -1, "%d");
	TEST_EQ(chip_trigger_irq(ARRAY_SIZE(irq_groups) * 8), -1, "%d");

	return EC_SUCCESS;
}

static int test_get_ec_int_bounds(void)
{
	reset_mock_regs(0);

	/* Valid vector (ec_int = 1, cpu_int = 2). */
	mock_aivct = IT83XX_AIVCT_VECTOR_OFFSET + IT83XX_IRQ_WKO20;
	TEST_EQ(chip_get_ec_int(), IT83XX_IRQ_WKO20, "%d");

	/* Unmapped vector (ec_int = 0, cpu_int = 255 >= 16). */
	mock_aivct = IT83XX_AIVCT_VECTOR_OFFSET;
	TEST_EQ(chip_get_ec_int(), -1, "%d");

	/* Spurious vectors below 0x10 (ec_int < 0 -> intc_group == -1). */
	mock_aivct = 0;
	TEST_EQ(chip_get_ec_int(), -1, "%d");
	mock_aivct = IT83XX_AIVCT_VECTOR_OFFSET - 2;
	TEST_EQ(chip_get_ec_int(), -1, "%d");
	mock_aivct = IT83XX_AIVCT_VECTOR_OFFSET - 1;
	TEST_EQ(chip_get_ec_int(), -1, "%d");

	/* Vector at IT83XX_IRQ_COUNT upper bound. */
	mock_aivct = IT83XX_AIVCT_VECTOR_OFFSET + IT83XX_IRQ_COUNT;
	TEST_EQ(chip_get_ec_int(), -1, "%d");

	return EC_SUCCESS;
}

static int test_enable_disable_clear_irq_bounds(void)
{
	/* Valid enable, disable, and clear-pending operations. */
	reset_mock_regs(0);
	chip_enable_irq(IT83XX_IRQ_WKO20);
	chip_enable_irq(IT83XX_IRQ_GPR5);
	TEST_EQ(mock_intc_regs[IT83XX_GROUP0_IER_OFF], BIT(IT83XX_IRQ_WKO20),
		"0x%02x");
	TEST_EQ(mock_intc_regs[IT83XX_GROUP28_IER_OFF],
		BIT(IT83XX_GROUP28_GPR5_BIT), "0x%02x");

	chip_disable_irq(IT83XX_IRQ_WKO20);
	TEST_EQ(mock_intc_regs[IT83XX_GROUP0_IER_OFF], 0, "0x%02x");
	TEST_EQ(mock_intc_regs[IT83XX_GROUP28_IER_OFF],
		BIT(IT83XX_GROUP28_GPR5_BIT), "0x%02x");

	chip_clear_pending_irq(IT83XX_IRQ_KBC_OUT);
	chip_clear_pending_irq(IT83XX_IRQ_GPR5);
	TEST_EQ(mock_intc_regs[IT83XX_GROUP0_ISR_OFF], BIT(IT83XX_IRQ_KBC_OUT),
		"0x%02x");
	TEST_EQ(mock_intc_regs[IT83XX_GROUP28_ISR_OFF],
		BIT(IT83XX_GROUP28_GPR5_BIT), "0x%02x");

	/* Invalid IRQs must not set any bit in INTC registers. */
	reset_mock_regs(0);
	chip_enable_irq(-1);
	chip_enable_irq(-8);
	chip_enable_irq(IT83XX_IRQ_COUNT);
	chip_enable_irq(ARRAY_SIZE(irq_groups) * 8);
	chip_clear_pending_irq(-1);
	chip_clear_pending_irq(-8);
	chip_clear_pending_irq(IT83XX_IRQ_COUNT);
	chip_clear_pending_irq(ARRAY_SIZE(irq_groups) * 8);
	TEST_ASSERT_MEMSET(mock_intc_regs, 0, sizeof(mock_intc_regs));

	/* Invalid IRQs must not clear any bit in INTC registers. */
	reset_mock_regs(0xff);
	chip_disable_irq(-1);
	chip_disable_irq(-8);
	chip_disable_irq(IT83XX_IRQ_COUNT);
	chip_disable_irq(ARRAY_SIZE(irq_groups) * 8);
	TEST_ASSERT_MEMSET(mock_intc_regs, 0xff, sizeof(mock_intc_regs));

	return EC_SUCCESS;
}

void run_test(int argc, const char **argv)
{
	test_reset();

	RUN_TEST(test_intc_group_and_trigger_bounds);
	RUN_TEST(test_get_ec_int_bounds);
	RUN_TEST(test_enable_disable_clear_irq_bounds);

	test_print_result();
}
