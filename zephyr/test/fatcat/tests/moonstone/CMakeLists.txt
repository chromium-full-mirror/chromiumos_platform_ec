# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

zephyr_include_directories(src)

target_sources_ifdef(CONFIG_TEST_PROJECT_TOUCH_PANEL app PRIVATE
	src/touch_panel.c
	${PLATFORM_EC_PROGRAM_DIR}/fatcat/moonstone/src/touch_panel.c
)
