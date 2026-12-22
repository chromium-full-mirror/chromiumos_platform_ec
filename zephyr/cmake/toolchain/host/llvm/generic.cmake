# Copyright 2020 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

set(COMPILER clang)
set(LINKER lld)
set(BINTOOLS llvm)

if("${ARCH}" STREQUAL "posix")
set(LINKER ld)
endif()

set(TOOLCHAIN_HAS_LIBCXX ON CACHE BOOL "True if toolchain supports libc++")

if(NOT ("${BOARD_DIR}" MATCHES "boards/native")
   AND NOT ("${BOARD}" STREQUAL "unit_testing")
   AND (EXISTS "/usr/armv7m-cros-eabi/picolibc.cfg"
        OR EXISTS "/usr/riscv32-cros-elf/picolibc.cfg"
        OR EXISTS "/usr/i686-cros-elf/picolibc.cfg"))
  set(TOOLCHAIN_HAS_PICOLIBC ON CACHE BOOL "True if toolchain supports picolibc")
endif()

set(TOOLCHAIN_VARIANT_COMPILER llvm CACHE STRING "Variant compiler being used")
