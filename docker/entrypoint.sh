#!/bin/bash
# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.
set -e

# Adopt the owner of /workspace as the build user, then re-exec as that
# user. A bind mount exposes the host inode, so this recovers the UID and
# GID of whoever created the workspace directory, and build artifacts land
# on the host owned by that user.
#
# The gosu below re-enters this same script as hostuser, so the root test is
# also what stops the second pass from repeating the setup.
if [ "$(id -u)" = "0" ]; then
    HOST_UID="$(stat -c '%u' /workspace)"
    HOST_GID="$(stat -c '%g' /workspace)"
    if [ "${HOST_UID}" != "0" ]; then
        # Reuse the image's group if it already has one with this GID.
        if ! getent group "${HOST_GID}" >/dev/null; then
            groupadd -g "${HOST_GID}" hostuser
        fi
        # useradd warns when the UID is outside the range it assigns by
        # itself, as large host UIDs often are, so only show its output
        # if it fails.
        if ! USERADD_OUTPUT="$(useradd -u "${HOST_UID}" -g "${HOST_GID}" \
                -m -s /bin/bash hostuser 2>&1)"; then
            echo "${USERADD_OUTPUT}" >&2
            exit 1
        fi
        # Grant access to serial TTYs and USB devices for flashing/debug
        usermod -aG dialout,plugdev hostuser
        # Let the build user install the monitor binaries
        chown -R "${HOST_UID}:${HOST_GID}" /usr/share/ec-devutils
        exec gosu hostuser /bin/bash /entrypoint.sh "$@"
    fi
fi

echo "Entering Docker container..."

# Cache directory in the image
CACHE_BASE="/opt/repos"

# Populate a repository from the build-time cache if missing, leaving existing
# checkouts untouched.
setup_repo() {
    local target_dir="${1}"
    local repo_name="${2}"

    if [ ! -d "${target_dir}" ]; then
        local cached_dir="${target_dir//\/workspace/${CACHE_BASE}}"
        if [ ! -d "${cached_dir}" ]; then
            echo "Error: No ${repo_name} checkout in ${target_dir}" \
                 "or ${cached_dir}." >&2
            return 1
        fi
        echo "Populating ${repo_name} from build-time cache..."
        mkdir -p "$(dirname "${target_dir}")"
        cp -a "${cached_dir}" "${target_dir}"
    fi
}

# Set up the repositories in parallel. A bare "wait" returns 0 however the
# jobs exit, so remember which repository each job handles and wait on each.
declare -A REPO_JOBS=()
start_setup_repo() {
    setup_repo "$@" &
    REPO_JOBS[$!]="${2}"
}
start_setup_repo "/workspace/src/platform/ec" "EC firmware"
start_setup_repo "/workspace/src/platform/dagwood" "Dagwood"
start_setup_repo "/workspace/src/third_party/zephyrproject" "Zephyr Project"
start_setup_repo "/workspace/src/third_party/pigweed" "Pigweed"
start_setup_repo "/workspace/src/third_party/u-boot" "U-Boot"
start_setup_repo "/workspace/src/third_party/chromiumos-overlay" \
    "ChromiumOS Overlay"
REPO_SETUP_FAILED=""
for pid in "${!REPO_JOBS[@]}"; do
    if ! wait "${pid}"; then
        echo "Error: Failed to set up ${REPO_JOBS[${pid}]}." >&2
        REPO_SETUP_FAILED=1
    fi
done
if [ -n "${REPO_SETUP_FAILED}" ]; then
    exit 1
fi

# Set up python virtual environment if it doesn't exist
VENV_DIR="/workspace/.venv"
if [ ! -d "${VENV_DIR}" ]; then
    echo "Creating Python virtual environment..."
    python3 -m venv --system-site-packages "${VENV_DIR}"
fi

# Activate the virtual environment
echo "Activating virtual environment..."
# shellcheck disable=SC1091
source "${VENV_DIR}/bin/activate"

# Put U-Boot's binman tools on PATH.
export PATH="/workspace/src/third_party/u-boot/tools/binman:${PATH}"

# Set up Coreboot SDK cache directory symlink for the current user. The target
# lives under the bind-mounted workspace so that downloaded toolchains outlive
# the container. Create it before linking: nothing can write through a
# dangling symlink, so the SDK download would fail against a bare workspace.
mkdir -p /workspace/.cache/coreboot-sdk
mkdir -p "${HOME}/.cache"
ln -sfn /workspace/.cache/coreboot-sdk "${HOME}/.cache/coreboot-sdk"

# Function to compute sha256 hash of python requirement files
compute_reqs_hash() {
    local files=()
    local req_dir="/workspace/src/third_party/zephyrproject/zephyr/scripts"
    local vpython_file="/workspace/src/platform/ec/zephyr/zmake/.vpython3"

    if [ -d "${req_dir}" ]; then
        for f in "${req_dir}"/requirements*.txt; do
            [ -f "${f}" ] && files+=("${f}")
        done
    fi
    [ -f "${vpython_file}" ] && files+=("${vpython_file}")

    if [ ${#files[@]} -gt 0 ]; then
        sha256sum "${files[@]}" | sha256sum | awk '{print $1}'
    else
        echo "none"
    fi
}

# Install zmake package in editable mode inside virtualenv
HASH_FILE="${VENV_DIR}/.requirements.hash"
CURRENT_HASH="$(compute_reqs_hash)"
PAST_HASH=""
[ -f "${HASH_FILE}" ] && PAST_HASH="$(cat "${HASH_FILE}")"

if [ "${CURRENT_HASH}" != "none" ] && \
   [ "${CURRENT_HASH}" = "${PAST_HASH}" ]; then
    echo "Python dependencies up to date. Skipping zmake install."
else
    echo "Configuring zmake tool in virtualenv..."
    python3 -m pip install -q --no-deps \
        -e /workspace/src/platform/ec/zephyr/zmake

    echo "${CURRENT_HASH}" > "${HASH_FILE}"
fi

# Build, cache, and install a device monitor binary into /usr/share/ec-devutils.
setup_monitor_binary() {
    local target="${1}"
    local filename="${2}"
    local cache_bin="/workspace/.cache/${filename}"
    local build_bin="/workspace/src/platform/ec/build/zephyr/${target}"
    build_bin="${build_bin}/build-singleimage/${filename}"

    if [ ! -f "${cache_bin}" ]; then
        echo "Building ${target}..."
        # Keep starting for other targets; flashing this chip fails later in
        # flash.py or flash_ec when the binary is missing.
        if ! zmake --checkout /workspace build "${target}"; then
            echo "Warning: Failed to build ${target};" \
                 "flashing may not work." >&2
            return 0
        fi
        cp "${build_bin}" "${cache_bin}"
    fi

    cp "${cache_bin}" "/usr/share/ec-devutils/${filename}"
}

setup_monitor_binary rtk_flame rts5915_flash_upload.bin
setup_monitor_binary npcx_monitor npcx_monitor.bin

# Start in the EC checkout, where the EC tools expect to run, unless the
# caller requested another working directory with --workdir.
if [ "${PWD}" = "/workspace" ]; then
    cd /workspace/src/platform/ec
fi

# Run the requested command (if any), or drop to bash
if [ $# -eq 0 ]; then
    exec /bin/bash
else
    exec "$@"
fi
