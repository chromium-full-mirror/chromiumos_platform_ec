# Copyright 2024 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

# Zephyr cmake system looks into ${TOOLCHAIN_ROOT}, but we just send
# this out to the copy in ${ZEPHYR_BASE}.
include("${ZEPHYR_BASE}/cmake/linker/lld/linker_libraries.cmake")

set_property(TARGET linker PROPERTY link_order_library "")
if(CONFIG_CPP
   AND NOT CONFIG_MINIMAL_LIBCPP
   AND NOT CONFIG_NATIVE_LIBRARY
   AND NOT CONFIG_EXTERNAL_LIBCPP
   # When new link principle is fully introduced, then the below condition can
   # be removed, and instead the external module c++ should use:
   # set_property(TARGET linker PROPERTY c++_library  "<external_c++_lib>")
   AND NOT CONFIG_EXTERNAL_MODULE_LIBCPP
)
  set_property(TARGET linker PROPERTY link_order_library "c++")
endif()

if(NOT CONFIG_MINIMAL_LIBC)
  set_property(TARGET linker APPEND PROPERTY link_order_library "rt;c")
else()
  set_property(TARGET linker APPEND PROPERTY link_order_library "rt")
endif()
