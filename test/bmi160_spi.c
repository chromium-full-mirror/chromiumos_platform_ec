/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 *
 * Test BMI160 SPI 16-bit register reads and irq_handler() loop termination.
 */

#include "accelgyro.h"
#include "common.h"
#include "driver/accelgyro_bmi160.h"
#include "driver/accelgyro_bmi_common.h"
#include "motion_sense.h"
#include "spi.h"
#include "task.h"
#include "test_util.h"
#include "util.h"

#include <string.h>

static mutex_t g_base_mutex;
static struct bmi_drv_data_t g_bmi160_data;

struct motion_sensor_t motion_sensors[] = {
	[BASE_ACCEL] = {
		.name = "Accel",
		.active_mask = SENSOR_ACTIVE_S0_S3,
		.chip = MOTIONSENSE_CHIP_BMI160,
		.type = MOTIONSENSE_TYPE_ACCEL,
		.location = MOTIONSENSE_LOC_BASE,
		.drv = &bmi160_drv,
		.mutex = &g_base_mutex,
		.drv_data = &g_bmi160_data,
		.port = CONFIG_SPI_ACCEL_PORT,
		.i2c_spi_addr_flags =
			ACCEL_MK_SPI_ADDR_FLAGS(CONFIG_SPI_ACCEL_PORT),
	},
};
const unsigned int motion_sensor_count = ARRAY_SIZE(motion_sensors);

static int mock_spi_rv;
static uint16_t mock_int_status_seq[4];
static int mock_int_status_len;
static int int_status_reads;
static int fifo_flushes;

int spi_transaction(const struct spi_device_t *spi_device,
		    const uint8_t *txdata, int txlen, uint8_t *rxdata,
		    int rxlen)
{
	uint8_t reg;

	if (mock_spi_rv != EC_SUCCESS) {
		if (rxdata && rxlen > 0)
			memset(rxdata, 0xff, rxlen);
		return mock_spi_rv;
	}

	if (txlen == 1 && rxdata && rxlen > 0) {
		reg = txdata[0] & 0x7f;
		memset(rxdata, 0, rxlen);
		if (reg == BMI160_INT_STATUS_0 && rxlen == 2) {
			uint16_t val = 0;

			if (int_status_reads < mock_int_status_len)
				val = mock_int_status_seq[int_status_reads];
			int_status_reads++;
			rxdata[0] = val & 0xff;
			rxdata[1] = (val >> 8) & 0xff;
		} else if (reg == BMI160_CHIP_ID && rxlen == 1) {
			rxdata[0] = BMI160_CHIP_ID_MAJOR;
		}
	} else if (txlen == 2 && txdata[0] == BMI160_CMD_REG &&
		   txdata[1] == BMI160_CMD_FIFO_FLUSH) {
		fifo_flushes++;
	}

	return EC_SUCCESS;
}

void before_test(void)
{
	mock_spi_rv = EC_SUCCESS;
	mock_int_status_len = 0;
	int_status_reads = 0;
	fifo_flushes = 0;
	memset(&g_bmi160_data, 0, sizeof(g_bmi160_data));
}

test_static int test_bmi_read16_zero_extends(void)
{
	int val;
	int rv;

	mock_int_status_seq[0] = 0x0000;
	mock_int_status_seq[1] = BMI160_FWM_INT;
	mock_int_status_seq[2] = BMI160_NOMO_INT | BMI160_D_TAP_INT;
	mock_int_status_len = 3;

	/* Upper 16 bits must be cleared when SPI reads 2 bytes into int. */
	val = 0x2000abcd;
	rv = bmi_read16(CONFIG_SPI_ACCEL_PORT,
			ACCEL_MK_SPI_ADDR_FLAGS(CONFIG_SPI_ACCEL_PORT),
			BMI160_INT_STATUS_0, &val);
	TEST_EQ(rv, EC_SUCCESS, "%d");
	TEST_EQ(val, 0x0000, "0x%08x");

	val = 0x08031234;
	rv = bmi_read16(CONFIG_SPI_ACCEL_PORT,
			ACCEL_MK_SPI_ADDR_FLAGS(CONFIG_SPI_ACCEL_PORT),
			BMI160_INT_STATUS_0, &val);
	TEST_EQ(rv, EC_SUCCESS, "%d");
	TEST_EQ(val, BMI160_FWM_INT, "0x%08x");

	val = 0xdead0000;
	rv = bmi_read16(CONFIG_SPI_ACCEL_PORT,
			ACCEL_MK_SPI_ADDR_FLAGS(CONFIG_SPI_ACCEL_PORT),
			BMI160_INT_STATUS_0, &val);
	TEST_EQ(rv, EC_SUCCESS, "%d");
	TEST_EQ(val, BMI160_NOMO_INT | BMI160_D_TAP_INT, "0x%08x");

	/* Failed SPI read must leave *data_ptr untouched. */
	mock_spi_rv = EC_ERROR_TIMEOUT;
	val = 0x12345678;
	rv = bmi_read16(CONFIG_SPI_ACCEL_PORT,
			ACCEL_MK_SPI_ADDR_FLAGS(CONFIG_SPI_ACCEL_PORT),
			BMI160_INT_STATUS_0, &val);
	TEST_EQ(rv, EC_ERROR_TIMEOUT, "%d");
	TEST_EQ(val, 0x12345678, "0x%08x");

	return EC_SUCCESS;
}

/*
 * Poison stack slots below our frame with non-zero high halfwords (matching
 * STM32 SRAM/Flash addresses seen in BMI160 irq 0x20000000 / 0x08030000).
 */
static __attribute__((noinline)) void poison_stack(void)
{
	volatile uint32_t buf[64];

	for (size_t i = 0; i < ARRAY_SIZE(buf); i++)
		buf[i] = 0x2000dead;
}

test_static int test_bmi160_irq_handler_no_stuck_loop(void)
{
	struct motion_sensor_t *ms = &motion_sensors[BASE_ACCEL];
	uint32_t event = CONFIG_ACCELGYRO_BMI160_INT_EVENT;
	int rv;

	g_bmi160_data.flags =
		1 << (MOTIONSENSE_TYPE_ACCEL + BMI_FIFO_FLAG_OFFSET);
	mock_int_status_seq[0] = BMI160_FWM_INT;
	mock_int_status_seq[1] = 0x0000;
	mock_int_status_len = 2;

	poison_stack();
	rv = ms->drv->irq_handler(ms, &event);
	TEST_EQ(rv, EC_SUCCESS, "%d");
	TEST_EQ(int_status_reads, 2, "%d");
	TEST_EQ(fifo_flushes, 0, "%d");

	return EC_SUCCESS;
}

void run_test(int argc, const char **argv)
{
	test_reset();

	RUN_TEST(test_bmi_read16_zero_extends);
	RUN_TEST(test_bmi160_irq_handler_no_stuck_loop);

	test_print_result();
}
