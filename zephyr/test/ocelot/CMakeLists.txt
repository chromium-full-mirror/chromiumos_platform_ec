# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

cmake_minimum_required(VERSION 3.13.1)
find_package(Zephyr REQUIRED HINTS "${ZEPHYR_BASE}")
project(ocelot)

zephyr_include_directories("${PLATFORM_EC_PROGRAM_DIR}/ocelot/include")

add_subdirectory(${PLATFORM_EC}/zephyr/test/test_utils test_utils)

target_sources_ifdef(CONFIG_TEST_OCELOT_RVP_BOARD_ID app PRIVATE
	${PLATFORM_EC_PROGRAM_DIR}/ocelot/src/rvp_board_id.c
	src/rvp_board_id_test.c
)

if(CONFIG_TEST_OCELOT_BLANC_BOARD)
	# CONFIG_PLATFORM_EC_CHARGER_BQ25720 is defined here rather than through
	# Kconfig so bq257x0_regs.h compiles without building the charger
	# driver: the test provides its own chg_chips[] table.
	target_compile_definitions(app PRIVATE
		CONFIG_PLATFORM_EC_CHARGER_BQ25720=1)

	target_sources(app PRIVATE
		${PLATFORM_EC_PROGRAM_DIR}/ocelot/blanc/src/board.c
		${PLATFORM_EC_PROGRAM_DIR}/ocelot/blanc/src/fan.c
		src/blanc_board_test.c
		src/blanc_fakes.c
		src/blanc_fan_test.c)
endif()

if(CONFIG_TEST_OCELOT_HEKLA_BOARD)
	zephyr_include_directories("include")

	target_sources(app PRIVATE
		${PLATFORM_EC_PROGRAM_DIR}/ocelot/hekla/src/board.c
		src/hekla_board_test.c)
endif()

target_sources_ifdef(CONFIG_TEST_OCELOT_BIANCO_KEYBOARD app PRIVATE
	${PLATFORM_EC_PROGRAM_DIR}/ocelot/bianco/src/keyboard_customization.c
	src/bianco_keyboard_test.c
)

# suspend_resume.c is #included by its test so its static functions are
# reachable, so only the test file is listed here.
target_sources_ifdef(CONFIG_TEST_OCELOT_BIANCO_SUSPEND_RESUME app PRIVATE
	src/bianco_suspend_resume_test.c
)

target_sources_ifdef(CONFIG_TEST_OCELOT_LIBRA_KEYBOARD app PRIVATE
	${PLATFORM_EC_PROGRAM_DIR}/ocelot/libra/src/keyboard_customization.c
	src/libra_keyboard_test.c
)

set_compiler_property(APPEND PROPERTY coverage -O0)
