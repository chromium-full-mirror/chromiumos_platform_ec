# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

# Add source files
target_sources(app PRIVATE
  src/main.c
  ${PLATFORM_EC}/driver/nfc/ctn730.c
)
