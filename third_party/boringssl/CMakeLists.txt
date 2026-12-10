# Copyright (c) 2023 The ChromiumOS Authors.
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

if(CONFIG_BORINGSSL_CRYPTO)

zephyr_interface_library_named(boringssl)

# Currently BoringSSL is not as a module, so we need to provide a path to
# sources.

# Look for BoringSSL sources in MODULES_DIR if provided.
if (DEFINED ENV{MODULES_DIR})
	set(BORINGSSL_SOURCES $ENV{MODULES_DIR}/boringssl)
# If MODULES_DIR is not available, look for BoringSSL in modules/boringssl
elseif(EXISTS ${ZEPHYR_BASE}/../../modules/boringssl)
	set(BORINGSSL_SOURCES ${ZEPHYR_BASE}/../../modules/boringssl)
# When releasing FPMCU firmware, the directory structure is
#    |_ zephyr-base/
#    |_ modules/
#    |   |_ boringssl/
#
# Check ${ZEPHYR_BASE}/../modules/boringssl for BoringSSL sources.
elseif(EXISTS ${ZEPHYR_BASE}/../modules/boringssl)
	set(BORINGSSL_SOURCES ${ZEPHYR_BASE}/../modules/boringssl)
# Finally, look for BoringSSL in third_part/boringssl which should be correct
# when running in cros_sdk.
else()
	set(BORINGSSL_SOURCES ${ZEPHYR_BASE}/../../boringssl)
endif()

# Enable BoringSSL's checks if assert is enabled.
if (DEFINED CONFIG_ASSERT)
	set(CMAKE_BUILD_TYPE RelWithAsserts)
else()
	set(CMAKE_BUILD_TYPE Release)
endif()

# We are not going to install BoringSSL, so don't generate install rules.
set(CMAKE_SKIP_INSTALL_RULES YES)

# We don't use generated assembly for now.
set(OPENSSL_NO_ASM "1")

# BoringSSL's top-level CMakeLists.txt includes CTest, which defaults
# BUILD_TESTING to ON. With BUILD_TESTING enabled, BoringSSL configures its
# test tree, including the bundled third_party/benchmark (Google Benchmark),
# whose CMakeLists.txt calls find_package(Threads REQUIRED). Zephyr's
# FindThreads module only reports Threads as found when CONFIG_POSIX_THREADS is
# set, so on platforms without it (e.g. native_sim for the fingerprint tests)
# CMake fails with "Could NOT find Threads". We only link the 'crypto' library
# and never build BoringSSL's tests or benchmarks, so force BUILD_TESTING off
# before adding BoringSSL. FORCE is required because a prior configure may have
# cached it as ON.
set(BUILD_TESTING OFF CACHE BOOL "Build the testing tree." FORCE)

zephyr_include_directories(${BORINGSSL_SOURCES}/include)
zephyr_include_directories(include)

# Add CMakeLists.txt from BoringSSL. This directory is out-of-tree, so we need
# to specify binary directory also. BoringSSL defines many CMake targets which
# we don't want to compile (e.g. tests), so we provide EXCLUDE_FROM_ALL
# argument also. EXCLUDE_FROM_ALL also excludes 'crypto' target, but CMake
# will build it because we will set dependency on that.
add_subdirectory(${BORINGSSL_SOURCES} build EXCLUDE_FROM_ALL)

# Link 'crypto' library into boringssl library.
zephyr_library_link_libraries(crypto)
add_dependencies(crypto zephyr_generated_headers)

# Add compile options required by BoringSSL.
# -D_POSIX_C_SOURCE=200809L is needed because BoringSSL uses strdup() function
# is guarded by __POSIX_VISIBLE >=200809 in Newlib's string.h file.
#
# -fno-common disables merging tentative definitions (uninitialized global
# variables) into pre-existing definition (initialized global variable).
# Recommended by BoringSSL.
set(BORINGSSL_COMPILE_OPTIONS
	-D_POSIX_C_SOURCE=200809L
	-fno-common
)

# platform/ec sets -mno-unaligned-access globally for ARM targets because
# CONFIG_TRAP_UNALIGNED_ACCESS defaults to y:
# https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/zephyr/CMakeLists.txt;l=100-103;drc=b3d8a479398a702605cdc000b41c775e507b7cf4
# https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/zephyr/Kconfig.defaults-arm;l=7-8;drc=499e0ccc432a9851a09e8ad255a5465efff130c0
#
# ARMv7-M and ARMv8-M Mainline hardware supports unaligned ldr/str accesses to
# normal memory when trapping is disabled (CONFIG_TRAP_UNALIGNED_ACCESS=n,
# which clears SCB->CCR.UNALIGN_TRP). See:
# https://developer.arm.com/documentation/dui0552/a/cortex-m3-peripherals/system-control-block/configuration-and-control-register
#
# BoringSSL operates only on normal memory (no Device/MMIO accesses), so
# re-enable -munaligned-access here to avoid byte-by-byte expansions for
# unaligned word accesses. On chudow (Cortex-M4, -Oz), this alone reduces
# EC_CMD_FP_ASCP_ESTABLISH latency by ~7.9 ms (199.7 -> 191.9 ms cold,
# 193.8 -> 185.9 ms warm) and saves 1,732 B of RW flash (b/593473829#comment6).
if(DEFINED CONFIG_ARMV7_M_ARMV8_M_MAINLINE AND
   NOT DEFINED CONFIG_TRAP_UNALIGNED_ACCESS)
	list(APPEND BORINGSSL_COMPILE_OPTIONS -munaligned-access)
endif()

# Create interface library that specifies compile options required by
# BoringSSL. This is the same trick used by zephyr_library_compile_options()
# macro to make sure that order of compilation options is correct.
#
# We can't use the macro, because it uses target_link_libraries() with keyword
# signature (like we do for 'fipsmodule' below) and BoringSSL uses the plain
# signature for 'crypto' target. CMake forbids to mix plain signature and
# keyword signature for target. That's also the reason why we don't specify
# PUBLIC or PRIVATE when linking libraries to 'crypto' target.
add_library(boringssl_compile_options_lib INTERFACE)
target_compile_options(boringssl_compile_options_lib INTERFACE
	${BORINGSSL_COMPILE_OPTIONS})

# Target 'fipsmodule' is a object library. It compiles source files, but
# doesn't archive or link object files into library. Other targets should
# reference objects from this target with $<TARGET_OBJECTS:fipsmodule>.
# Sources from the target are compiled with the object library flags, not
# flags from target that reference objects. As a result we need to add compile
# options to 'fipsmodule' separately.
target_link_libraries(fipsmodule PUBLIC zephyr_interface)
target_link_libraries(fipsmodule PRIVATE boringssl_compile_options_lib)
add_dependencies(fipsmodule zephyr_generated_headers)

# Add recommended compile options for 'crypto' library.
target_link_libraries(crypto zephyr_interface boringssl_compile_options_lib)

# Enable LTO if enabled for 'app' library.
get_property(APP_LTO_PROPERTY TARGET app PROPERTY INTERPROCEDURAL_OPTIMIZATION)
set_property(TARGET boringssl PROPERTY INTERPROCEDURAL_OPTIMIZATION
	${APP_LTO_PROPERTY})
set_property(TARGET crypto PROPERTY INTERPROCEDURAL_OPTIMIZATION
	${APP_LTO_PROPERTY})
set_property(TARGET fipsmodule PROPERTY INTERPROCEDURAL_OPTIMIZATION
	${APP_LTO_PROPERTY})

endif()
