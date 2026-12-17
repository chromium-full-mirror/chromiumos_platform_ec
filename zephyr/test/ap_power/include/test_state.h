/* Copyright 2022 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef PLATFORM_EC_ZEPHYR_TEST_AP_POWER_INCLUDE_TEST_STATE_H_
#define PLATFORM_EC_ZEPHYR_TEST_AP_POWER_INCLUDE_TEST_STATE_H_

#include <stdbool.h>

struct test_state {
	bool ec_app_main_run;
};

bool ap_power_predicate_pre_main(const void *state);

bool ap_power_predicate_post_main(const void *state);

/* Non-driver AP power sequence helpers used in tests. */
void pwr_seq_set_initial_state(void);
void board_ap_power_action_g3_s5(void);

#endif /* PLATFORM_EC_ZEPHYR_TEST_AP_POWER_INCLUDE_TEST_STATE_H_ */
