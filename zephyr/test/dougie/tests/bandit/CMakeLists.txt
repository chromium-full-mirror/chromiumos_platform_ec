# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

target_sources_ifdef(CONFIG_TEST_PROJECT_BANDIT_SENSOR app PRIVATE
  src/sensor.c
  ${PLATFORM_EC_PROGRAM_DIR}/dougie/bandit/src/sensor.c
)
