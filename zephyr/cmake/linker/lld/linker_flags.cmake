# Copyright 2020 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

# Zephyr cmake system finds this file via ${TOOLCHAIN_ROOT}, but we just send
# this out to the copy in ${ZEPHYR_BASE}.
include("${ZEPHYR_BASE}/cmake/linker/lld/linker_flags.cmake")

# ld/linker_flags.cmake includes ${LINKER}/${COMPILER}/linker_flags.cmake but
# that doesn't exist for lld, so import the path that actually exists.
include("${ZEPHYR_BASE}/cmake/linker/ld/${COMPILER}/linker_flags.cmake" OPTIONAL)

# Add the -no-pie option to the linker flags to match the compilation options
set_property(TARGET linker PROPERTY no_position_independent "-no-pie")

if(NOT CONFIG_NATIVE_BUILD)
  # Repeat -Os/-Oz explicitly on TARGET linker so setting this property stops
  # INHERITED directory lookup from inheriting C/C++ compiler flags.
  set_property(TARGET linker PROPERTY optimization_size
    -Os
    ${LINKERFLAGPREFIX},-O2
    ${LINKERFLAGPREFIX},--icf=safe
  )
  set_property(TARGET linker PROPERTY optimization_size_aggressive
    -Oz
    ${LINKERFLAGPREFIX},-O2
    ${LINKERFLAGPREFIX},--icf=safe
  )
endif()
