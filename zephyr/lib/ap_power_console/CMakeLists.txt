# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

zephyr_library_sources_ifdef(CONFIG_AP_POWER_CONSOLE ap_power_console.c)
zephyr_library_sources_ifdef(CONFIG_AP_POWER_CONSOLE_POWERINFO powerinfo.c)
