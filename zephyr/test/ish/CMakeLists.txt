# Copyright 2024 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

cmake_minimum_required(VERSION 3.13.1)
find_package(Zephyr REQUIRED HINTS "${ZEPHYR_BASE}")
project(ish)

if(CONFIG_TEST_ISH_HECI_CORE)
	# Required by heci_system_state.c for sedi_driver_pm.h even with
	# CONFIG_PM=n.
	zephyr_include_directories(
		${ZEPHYR_HAL_INTEL_MODULE_DIR}/bsp_sedi/include/driver
		${ZEPHYR_HAL_INTEL_MODULE_DIR}/bsp_sedi/soc/intel_ish/include
	)
	target_include_directories(app PRIVATE
		${PLATFORM_EC}/zephyr/subsys/host_service/heci
	)
	target_sources(app PRIVATE src/test_heci_core.c)
else()
	add_subdirectory(${PLATFORM_EC}/zephyr/test/test_utils test_utils)

	if(CONFIG_TEST_ISH_HECI)
		target_include_directories(app PRIVATE
			${PLATFORM_EC}/zephyr/include/host_service
		)
		target_sources(app PRIVATE
			src/test_host_command_heci.c
			${PLATFORM_EC}/zephyr/shim/src/host_command_heci.c
			${PLATFORM_EC}/zephyr/shim/src/ish_system.c
		)
	else()
		target_sources(app PRIVATE src/nb_mode.c)
	endif()
endif()
