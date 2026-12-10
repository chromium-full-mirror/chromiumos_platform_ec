/* Copyright 2024 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "fpsensor/fpsensor_detect.h"
#include "init.h"

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/drivers/pinctrl.h>
#include <zephyr/fff.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/pm/device.h>
#include <zephyr/ztest.h>

#define TEST_EARLY_INIT_PRIORITY 41

BUILD_ASSERT(TEST_EARLY_INIT_PRIORITY > CONFIG_GPIO_INIT_PRIORITY,
	     "test_early_init must run after GPIO controller drivers");
BUILD_ASSERT(TEST_EARLY_INIT_PRIORITY < SPI_SELECT_INIT_PRIORITY,
	     "test_early_init must run before init_spi_select");

FAKE_VALUE_FUNC(int, pinctrl_configure_pins, const pinctrl_soc_pin_t *, uint8_t,
		uintptr_t);

extern bool checked_is_prod;
extern bool is_board_prod;

int init_spi_select(void);

static const struct gpio_dt_spec spi4_prod_gpios[] = { DT_FOREACH_PROP_ELEM_SEP(
	DT_PATH(zephyr_user), spi4_prod_gpios, GPIO_DT_SPEC_GET_BY_IDX, (, )) };

static const pinctrl_soc_pin_t expected_dev_default_pins[] = {
	DT_DEP_ORD(DT_NODELABEL(spi4_nss_pe11)),
	DT_DEP_ORD(DT_NODELABEL(spi4_sck_pe12)),
	DT_DEP_ORD(DT_NODELABEL(spi4_miso_pe13)),
	DT_DEP_ORD(DT_NODELABEL(spi4_mosi_pe14)),
};

static const pinctrl_soc_pin_t expected_dev_sleep_pins[] = {
	DT_DEP_ORD(DT_NODELABEL(gpio_out_high_pe11)),
	DT_DEP_ORD(DT_NODELABEL(gpio_out_low_pe12)),
	DT_DEP_ORD(DT_NODELABEL(gpio_out_low_pe13)),
	DT_DEP_ORD(DT_NODELABEL(gpio_out_low_pe14)),
};

static const pinctrl_soc_pin_t expected_prod_default_pins[] = {
	DT_DEP_ORD(DT_NODELABEL(spi4_nss_pe4)),
	DT_DEP_ORD(DT_NODELABEL(spi4_sck_pe2)),
	DT_DEP_ORD(DT_NODELABEL(spi4_miso_pe5)),
	DT_DEP_ORD(DT_NODELABEL(spi4_mosi_pe6)),
};

static const pinctrl_soc_pin_t expected_prod_sleep_pins[] = {
	DT_DEP_ORD(DT_NODELABEL(gpio_out_high_pe4)),
	DT_DEP_ORD(DT_NODELABEL(gpio_out_low_pe2)),
	DT_DEP_ORD(DT_NODELABEL(gpio_out_low_pe5)),
	DT_DEP_ORD(DT_NODELABEL(gpio_out_low_pe6)),
};

/* Snapshot of pinctrl calls performed by spi4 device init during boot */
#define MAX_BOOT_PINCTRL_CALLS 4
static unsigned int boot_pinctrl_call_count;
static const pinctrl_soc_pin_t *boot_pinctrl_pins[MAX_BOOT_PINCTRL_CALLS];
static uint8_t boot_pinctrl_pin_cnt[MAX_BOOT_PINCTRL_CALLS];

/*
 * Mock SPI4 device matching spi_stm32's pinctrl and PM lifecycle so we test
 * end-to-end boot init ordering (init_spi_select -> spi4 init -> init_gpios)
 * as well as device PM suspend/resume transitions.
 */
PINCTRL_DT_DEFINE(DT_NODELABEL(spi4));

static int test_spi4_pm_action(const struct device *dev,
			       enum pm_device_action action)
{
	const struct pinctrl_dev_config *pcfg = dev->config;
	int err;

	switch (action) {
	case PM_DEVICE_ACTION_RESUME:
		return pinctrl_apply_state(pcfg, PINCTRL_STATE_DEFAULT);
	case PM_DEVICE_ACTION_SUSPEND:
	case PM_DEVICE_ACTION_TURN_ON:
		err = pinctrl_apply_state(pcfg, PINCTRL_STATE_SLEEP);
		if (err == -ENOENT) {
			return 0;
		}
		return err;
	case PM_DEVICE_ACTION_TURN_OFF:
		return 0;
	default:
		return -ENOTSUP;
	}
}

static int test_spi4_init(const struct device *dev)
{
	int ret = pm_device_driver_init(dev, test_spi4_pm_action);

	boot_pinctrl_call_count = pinctrl_configure_pins_fake.call_count;
	for (unsigned int i = 0;
	     i < MIN(boot_pinctrl_call_count, MAX_BOOT_PINCTRL_CALLS); i++) {
		boot_pinctrl_pins[i] =
			pinctrl_configure_pins_fake.arg0_history[i];
		boot_pinctrl_pin_cnt[i] =
			pinctrl_configure_pins_fake.arg1_history[i];
	}

	return ret;
}

PM_DEVICE_DT_DEFINE(DT_NODELABEL(spi4), test_spi4_pm_action);
DEVICE_DT_DEFINE(DT_NODELABEL(spi4), test_spi4_init,
		 PM_DEVICE_DT_GET(DT_NODELABEL(spi4)), NULL,
		 PINCTRL_DT_DEV_CONFIG_GET(DT_NODELABEL(spi4)), POST_KERNEL,
		 CONFIG_SPI_INIT_PRIORITY, NULL);

static struct gpio_callback highside_cb;

static void highside_handler(const struct device *port,
			     struct gpio_callback *cb, gpio_port_pins_t pins)
{
	const struct device *spi_sel_gpio =
		DEVICE_DT_GET(DT_GPIO_CTLR(DT_NODELABEL(fp_spi_sel), gpios));
	const gpio_pin_t spi_sel_pin =
		DT_GPIO_PIN(DT_NODELABEL(fp_spi_sel), gpios);
	const gpio_pin_t highside_pin =
		DT_GPIO_PIN(DT_NODELABEL(div_highside), gpios);

	if (IS_ENABLED(CONFIG_TEST_BOARD_INIT_DEV) &&
	    gpio_emul_output_get(port, highside_pin) == 1) {
		gpio_emul_input_set(spi_sel_gpio, spi_sel_pin, 0);
	}
}

static int test_early_init(void)
{
	const struct device *spi_sel_gpio =
		DEVICE_DT_GET(DT_GPIO_CTLR(DT_NODELABEL(fp_spi_sel), gpios));
	const gpio_pin_t spi_sel_pin =
		DT_GPIO_PIN(DT_NODELABEL(fp_spi_sel), gpios);
	const struct device *highside_gpio =
		DEVICE_DT_GET(DT_GPIO_CTLR(DT_NODELABEL(div_highside), gpios));
	const gpio_pin_t highside_pin =
		DT_GPIO_PIN(DT_NODELABEL(div_highside), gpios);

	RESET_FAKE(pinctrl_configure_pins);
	checked_is_prod = false;

	gpio_pin_configure(spi_sel_gpio, spi_sel_pin, GPIO_INPUT);

	/*
	 * Simulate early factory EC RO leaving production SPI4 pins
	 * configured before sysjumping to RW.
	 */
	for (size_t i = 0; i < ARRAY_SIZE(spi4_prod_gpios); i++) {
		gpio_pin_configure_dt(&spi4_prod_gpios[i], GPIO_OUTPUT_HIGH);
	}

	if (IS_ENABLED(CONFIG_TEST_BOARD_INIT_PROD)) {
		gpio_emul_input_set(spi_sel_gpio, spi_sel_pin, 1);
	} else if (IS_ENABLED(CONFIG_TEST_BOARD_INIT_DEV)) {
		gpio_init_callback(&highside_cb, highside_handler,
				   BIT(highside_pin));
		gpio_add_callback(highside_gpio, &highside_cb);
		gpio_emul_input_set(spi_sel_gpio, spi_sel_pin, 0);
	}

	return 0;
}
SYS_INIT(test_early_init, POST_KERNEL, TEST_EARLY_INIT_PRIORITY);

static void init_before(void *fixture)
{
	ARG_UNUSED(fixture);
	RESET_FAKE(pinctrl_configure_pins);
	FFF_RESET_HISTORY();
}

ZTEST_SUITE(dartmonkey_init, NULL, NULL, init_before, NULL, NULL);

ZTEST(dartmonkey_init, test_boot_init_spi_select)
{
	const struct device *highside_gpio =
		DEVICE_DT_GET(DT_GPIO_CTLR(DT_NODELABEL(div_highside), gpios));
	const gpio_pin_t highside_pin =
		DT_GPIO_PIN(DT_NODELABEL(div_highside), gpios);
	const struct device *spi_sel_gpio =
		DEVICE_DT_GET(DT_GPIO_CTLR(DT_NODELABEL(fp_spi_sel), gpios));
	const gpio_pin_t spi_sel_pin =
		DT_GPIO_PIN(DT_NODELABEL(fp_spi_sel), gpios);
	const struct pinctrl_dev_config *pcfg =
		PINCTRL_DT_DEV_CONFIG_GET(DT_NODELABEL(spi4));
	const pinctrl_soc_pin_t *expected_default =
		IS_ENABLED(CONFIG_TEST_BOARD_INIT_PROD) ?
			expected_prod_default_pins :
			expected_dev_default_pins;
	const pinctrl_soc_pin_t *expected_sleep =
		IS_ENABLED(CONFIG_TEST_BOARD_INIT_PROD) ?
			expected_prod_sleep_pins :
			expected_dev_sleep_pins;
	const struct pinctrl_state *state;
	gpio_flags_t flags;

	zassert_true(device_is_ready(DEVICE_DT_GET(DT_NODELABEL(spi4))));

	/*
	 * Verify that init_spi_select() updated spi4's pinctrl states BEFORE
	 * spi4 initialized at CONFIG_SPI_INIT_PRIORITY.
	 */
	if (IS_ENABLED(CONFIG_PINCTRL_KEEP_SLEEP_STATE)) {
		zassert_equal(pcfg->state_cnt, 2);
		zassert_equal(boot_pinctrl_call_count, 2,
			      "Expected TURN_ON (sleep) + RESUME (default)");

		zassert_equal(boot_pinctrl_pin_cnt[0],
			      ARRAY_SIZE(expected_dev_sleep_pins));
		zassert_mem_equal(boot_pinctrl_pins[0], expected_sleep,
				  sizeof(expected_dev_sleep_pins),
				  "Boot sleep pins mismatch");

		zassert_equal(boot_pinctrl_pin_cnt[1],
			      ARRAY_SIZE(expected_dev_default_pins));
		zassert_mem_equal(boot_pinctrl_pins[1], expected_default,
				  sizeof(expected_dev_default_pins),
				  "Boot default pins mismatch");

		zassert_ok(pinctrl_lookup_state(pcfg, PINCTRL_STATE_SLEEP,
						&state));
		zassert_equal(state->pin_cnt,
			      ARRAY_SIZE(expected_dev_sleep_pins));
		zassert_mem_equal(state->pins, expected_sleep,
				  sizeof(expected_dev_sleep_pins));
	} else {
		zassert_equal(pcfg->state_cnt, 1);
		zassert_equal(boot_pinctrl_call_count, 1,
			      "Expected RESUME (default) only without sleep");

		zassert_equal(boot_pinctrl_pin_cnt[0],
			      ARRAY_SIZE(expected_dev_default_pins));
		zassert_mem_equal(boot_pinctrl_pins[0], expected_default,
				  sizeof(expected_dev_default_pins),
				  "Boot default pins mismatch");

		zassert_equal(pinctrl_lookup_state(pcfg, PINCTRL_STATE_SLEEP,
						   &state),
			      -ENOENT);
	}

	zassert_ok(pinctrl_lookup_state(pcfg, PINCTRL_STATE_DEFAULT, &state));
	zassert_equal(state->pin_cnt, ARRAY_SIZE(expected_dev_default_pins));
	zassert_mem_equal(state->pins, expected_default,
			  sizeof(expected_dev_default_pins));

	/*
	 * Verify div_highside and fp_spi_sel remain disconnected after
	 * named-gpios init_gpios() ran at
	 * CONFIG_PLATFORM_EC_GPIO_INIT_PRIORITY.
	 */
	zassert_ok(gpio_emul_flags_get(highside_gpio, highside_pin, &flags));
	zassert_equal(flags, GPIO_DISCONNECTED,
		      "div_highside should remain disconnected");

	zassert_ok(gpio_emul_flags_get(spi_sel_gpio, spi_sel_pin, &flags));
	zassert_equal(flags, GPIO_DISCONNECTED,
		      "fp_spi_sel should remain disconnected");

	/*
	 * On dev boards, init_spi_select() must disconnect the unused
	 * production SPI4 pins; on prod boards it must not disconnect them.
	 */
	for (size_t i = 0; i < ARRAY_SIZE(spi4_prod_gpios); i++) {
		zassert_ok(gpio_emul_flags_get(spi4_prod_gpios[i].port,
					       spi4_prod_gpios[i].pin, &flags));
		if (IS_ENABLED(CONFIG_TEST_BOARD_INIT_DEV)) {
			zassert_equal(flags, GPIO_DISCONNECTED,
				      "Unused prod SPI4 GPIO %zu should be "
				      "disconnected on dev board",
				      i);
		} else {
			zassert_not_equal(flags, GPIO_DISCONNECTED,
					  "Prod SPI4 GPIO %zu should not be "
					  "disconnected on prod board",
					  i);
		}
	}

	/* Subsequent calls to is_board_prod_hw() must return cached result */
	zassert_equal(is_board_prod_hw(),
		      IS_ENABLED(CONFIG_TEST_BOARD_INIT_PROD));

	/* Dartmonkey only supports SPI host commands without transport_sel */
	zassert_equal(get_fp_transport_type(), FP_TRANSPORT_TYPE_SPI);
}

#ifdef CONFIG_PM_DEVICE
ZTEST(dartmonkey_init, test_spi4_pm_suspend_resume)
{
	const struct device *spi4_dev = DEVICE_DT_GET(DT_NODELABEL(spi4));
	const pinctrl_soc_pin_t *expected_default =
		IS_ENABLED(CONFIG_TEST_BOARD_INIT_PROD) ?
			expected_prod_default_pins :
			expected_dev_default_pins;
	const pinctrl_soc_pin_t *expected_sleep =
		IS_ENABLED(CONFIG_TEST_BOARD_INIT_PROD) ?
			expected_prod_sleep_pins :
			expected_dev_sleep_pins;

	/* Suspend should apply the variant's sleep state */
	zassert_ok(pm_device_action_run(spi4_dev, PM_DEVICE_ACTION_SUSPEND));
	zassert_equal(pinctrl_configure_pins_fake.call_count, 1);
	zassert_equal(pinctrl_configure_pins_fake.arg1_val,
		      ARRAY_SIZE(expected_dev_sleep_pins));
	zassert_mem_equal(pinctrl_configure_pins_fake.arg0_val, expected_sleep,
			  sizeof(expected_dev_sleep_pins),
			  "Suspend did not apply expected sleep pins");

	RESET_FAKE(pinctrl_configure_pins);

	/* Resume should re-apply the variant's default state */
	zassert_ok(pm_device_action_run(spi4_dev, PM_DEVICE_ACTION_RESUME));
	zassert_equal(pinctrl_configure_pins_fake.call_count, 1);
	zassert_equal(pinctrl_configure_pins_fake.arg1_val,
		      ARRAY_SIZE(expected_dev_default_pins));
	zassert_mem_equal(pinctrl_configure_pins_fake.arg0_val,
			  expected_default, sizeof(expected_dev_default_pins),
			  "Resume did not apply expected default pins");
}
#endif /* CONFIG_PM_DEVICE */

ZTEST(dartmonkey_init, test_error_paths)
{
	const struct device *spi_sel_gpio =
		DEVICE_DT_GET(DT_GPIO_CTLR(DT_NODELABEL(fp_spi_sel), gpios));
	const struct device *highside_gpio =
		DEVICE_DT_GET(DT_GPIO_CTLR(DT_NODELABEL(div_highside), gpios));
	struct pinctrl_dev_config *pcfg =
		PINCTRL_DT_DEV_CONFIG_GET(DT_NODELABEL(spi4));
	bool saved_checked = checked_is_prod;
	bool saved_is_prod = is_board_prod;
	uint8_t saved_state_cnt = pcfg->state_cnt;
	const struct pinctrl_state *saved_states = pcfg->states;

	/* 1. spi_sel GPIO controller not ready -> falls back to prod (true) */
	checked_is_prod = false;
	is_board_prod = true;
	spi_sel_gpio->state->initialized = false;
	zassert_true(is_board_prod_hw());
	spi_sel_gpio->state->initialized = true;

	/* 2. highside GPIO controller not ready -> falls back to prod (true) */
	checked_is_prod = false;
	is_board_prod = true;
	highside_gpio->state->initialized = false;
	zassert_true(is_board_prod_hw());
	highside_gpio->state->initialized = true;

	/* 3. pinctrl_update_states() failure (state count mismatch) */
	checked_is_prod = true;
	is_board_prod = true;
	pcfg->state_cnt = 0;
	zassert_equal(init_spi_select(), -EINVAL);

	/* Restore original state */
	pcfg->state_cnt = saved_state_cnt;
	pcfg->states = saved_states;
	checked_is_prod = saved_checked;
	is_board_prod = saved_is_prod;
}
