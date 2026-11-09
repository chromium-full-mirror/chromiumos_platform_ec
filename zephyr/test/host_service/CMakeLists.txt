# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

cmake_minimum_required(VERSION 3.13.1)
find_package(Zephyr REQUIRED HINTS "${ZEPHYR_BASE}")
project(host_service)

zephyr_include_directories(
	"${PLATFORM_EC}/zephyr/subsys/host_service"
	"${PLATFORM_EC}/zephyr/subsys/host_service/heci"
	"${ZEPHYR_HAL_INTEL_MODULE_DIR}/bsp_sedi/include/driver"
	"${ZEPHYR_HAL_INTEL_MODULE_DIR}/bsp_sedi/soc/intel_ish/include"
)

# Build ipm_intf.c directly so unit tests exercise it against the fake ipmhost
# device without enabling hardware-only CONFIG_IPM_SEDI via CONFIG_HECI_INTF_IPM.
target_sources(app PRIVATE
	src/main.c
	${PLATFORM_EC}/zephyr/subsys/host_service/heci/intfs/ipm_intf.c
)
