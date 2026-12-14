# syntax=docker/dockerfile:1.14
# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

# Use a suitable base image, e.g., Ubuntu
FROM ubuntu:24.04

# Prevent interactive prompts during package installation and allow pip to
# break system packages
ENV DEBIAN_FRONTEND=noninteractive \
    PIP_BREAK_SYSTEM_PACKAGES=1

# Install necessary dependencies for building EC firmware
RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential \
    git \
    curl \
    wget \
    python3 \
    python3-dev \
    python3-pip \
    python3-venv \
    libftdi-dev \
    libusb-1.0-0-dev \
    pkg-config \
    cmake \
    ninja-build \
    gcc-multilib \
    libc6-dev-i386 \
    device-tree-compiler \
    clang \
    llvm \
    libc++-dev \
    libc++abi-dev \
    zstd \
    u-boot-tools \
    python3-libfdt \
    jq \
    libssl-dev \
    uuid-dev \
    libyaml-dev \
    vim \
    gosu \
    openocd \
    dfu-util \
    lcov \
    && apt-get clean \
    && rm -rf /var/lib/apt/lists/*

# Set the working directory
WORKDIR /workspace

# Create directory for cached repos
RUN mkdir -p /opt/repos/src/platform /opt/repos/src/third_party

ARG REPO_BASE=https://chromium.googlesource.com/chromiumos

# Clone repos at build time
RUN git clone --depth 1 \
    ${REPO_BASE}/platform/ec \
    /opt/repos/src/platform/ec
RUN git clone --depth 1 \
    ${REPO_BASE}/platform/dagwood \
    /opt/repos/src/platform/dagwood
# Sparse checkout for zephyrproject
RUN git clone --depth 1 --no-checkout \
        ${REPO_BASE}/third_party/zephyrproject \
        /opt/repos/src/third_party/zephyrproject && \
    cd /opt/repos/src/third_party/zephyrproject && \
    git sparse-checkout set --no-cone \
        /zephyr/ \
        /modules/hal/cmsis_6/ \
        /modules/hal/stm32/ \
        /modules/lib/picolibc/ \
        /modules/lib/nanopb/ && \
    git checkout
RUN git clone --depth 1 \
    ${REPO_BASE}/third_party/pigweed/pigweed \
    /opt/repos/src/third_party/pigweed
# Sparse checkout for u-boot (match chromiumos/manifest branch)
RUN git clone --depth 1 -b chromeos-v2023.10-next --no-checkout \
        ${REPO_BASE}/third_party/u-boot \
        /opt/repos/src/third_party/u-boot && \
    cd /opt/repos/src/third_party/u-boot && \
    git sparse-checkout set --no-cone \
        /tools/binman/ \
        /tools/dtoc/ \
        /tools/patman/ \
        /tools/buildman/ && \
    git checkout

# Sparse checkout for chromiumos-overlay
RUN git clone --depth 1 --no-checkout \
        ${REPO_BASE}/overlays/chromiumos-overlay \
        /opt/repos/src/third_party/chromiumos-overlay && \
    cd /opt/repos/src/third_party/chromiumos-overlay && \
    git sparse-checkout set --no-cone \
        /eclass/coreboot-sdk-ec-dependencies.eclass && \
    git checkout

# Pre-install python dependencies to speed up runtime setup
# Install Zephyr build/run test dependencies
RUN ZEPHYR_REQS_DIR="/opt/repos/src/third_party/zephyrproject/zephyr/scripts" \
    && if [ -d "$ZEPHYR_REQS_DIR" ]; then \
        python3 -m pip install \
            --no-cache-dir \
            --break-system-packages \
            --ignore-installed \
            -r "$ZEPHYR_REQS_DIR/requirements.txt"; \
    fi

# Install zmake dependencies from .vpython3 in a single batch
RUN VPYTHON_FILE="/opt/repos/src/platform/ec/zephyr/zmake/.vpython3" && \
    if [ -f "$VPYTHON_FILE" ]; then \
        packages=$(grep -o 'infra/python/wheels/[a-zA-Z0-9_-]*' \
            "$VPYTHON_FILE" | \
            sed 's|infra/python/wheels/||g; s|-py2_py3||g; s|-py3||g' | \
            sort -u); \
        to_install=""; \
        for pkg in $packages; do \
            case "$pkg" in \
                "pyyaml") pkg="PyYAML" ;; \
                "python-dateutil") pkg="python-dateutil" ;; \
                "ruamel_yaml") pkg="ruamel.yaml" ;; \
                "ruamel_yaml_clib"|"coverage"|"pytest"| \
                "hypothesis"|"testfixtures") continue ;; \
            esac; \
            to_install="${to_install} ${pkg}"; \
        done; \
        if [ -n "${to_install}" ]; then \
            python3 -m pip install --no-cache-dir \
                --break-system-packages --ignore-installed ${to_install}; \
        fi; \
    fi

# Build and install rtkupdate host utility
RUN g++ -O2 -Wall -o /usr/bin/rtkupdate \
    /opt/repos/src/platform/ec/util/rtkupdate.cc \
    /opt/repos/src/platform/ec/util/uart_utils.cc \
    -I/opt/repos/src/platform/ec/util

# Build and install itecomdbgr host utility
RUN g++ -O2 -Wall -o /usr/bin/itecomdbgr \
    /opt/repos/src/platform/ec/util/itecomdbgr.cc \
    /opt/repos/src/platform/ec/util/uart_utils.cc \
    -I/opt/repos/src/platform/ec/util

# Build and install uartupdatetool host utility
RUN g++ -O2 -Wall -DHOST_TOOLS_BUILD -o /usr/bin/uartupdatetool \
    /opt/repos/src/platform/ec/util/uut/main.cc \
    /opt/repos/src/platform/ec/util/uut/cmd.cc \
    /opt/repos/src/platform/ec/util/uut/opr.cc \
    /opt/repos/src/platform/ec/util/uut/l_com_port.cc \
    /opt/repos/src/platform/ec/util/uut/lib_crc.cc \
    -I/opt/repos/src/platform/ec/util \
    -I/opt/repos/src/platform/ec/include

# Build and install futility (which provides dump_fmap)
RUN git clone --depth 1 \
    ${REPO_BASE}/platform/vboot_reference \
    /tmp/vboot_reference && \
    cd /tmp/vboot_reference && \
    make -j$(nproc) futil WERROR= USE_FLASHROM=0 && \
    make futil_install WERROR= USE_FLASHROM=0 && \
    cd / && \
    rm -rf /tmp/vboot_reference

COPY --chmod=u=rwx,go=rx vpython3 /usr/local/bin/vpython3

# The entrypoint installs the monitor binaries here.
RUN mkdir -p /usr/share/ec-devutils

# The entrypoint creates the build user with the workspace owner's UID. Free
# UID 1000, which the base image assigns to an unused "ubuntu" user.
RUN userdel -r ubuntu

# Copy the entrypoint script
COPY --chmod=u=rwx,go=rx entrypoint.sh /entrypoint.sh

# Set the entrypoint
ENTRYPOINT ["/entrypoint.sh"]
