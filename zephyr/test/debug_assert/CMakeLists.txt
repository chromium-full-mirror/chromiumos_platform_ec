# Copyright 2025 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

cmake_minimum_required(VERSION 3.13.1)
find_package(Zephyr REQUIRED HINTS "${ZEPHYR_BASE}")
project(debug_assert)

if (CONFIG_ASSERT)
  target_sources(app PRIVATE src/debug_assert.c)
else()
  target_sources(app PRIVATE src/no_assert.c)
endif()

add_subdirectory(${PLATFORM_EC}/zephyr/test/test_utils test_utils)
