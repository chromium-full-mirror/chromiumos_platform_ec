# Copyright 2021 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""This module defines helpers accessible to all BUILD.py files."""

import os

from zmake import signers  # pylint: disable=unused-import
import zmake.modules
import zmake.output_packers
import zmake.util


def has_internal_chre() -> bool:
    """Return True if the internal CHRE checkout is available and enabled."""
    if os.environ.get("PLATFORM_EC_USE_INTERNAL_CHRE", "").lower() in (
        "0",
        "false",
        "no",
    ):
        return False
    try:
        checkout = zmake.util.locate_cros_checkout()
        return (
            checkout
            / "src"
            / "third_party"
            / "android"
            / "platform"
            / "system"
            / "chre_internal"
        ).exists()
    except (KeyError, OSError, RuntimeError):
        return False


def _register_project(**kwargs):
    kwargs.setdefault("project_dir", globals()["here"])
    return register_project(  # noqa: F821 pylint: disable=undefined-variable
        **kwargs
    )


#
# Note - the "ec" module must always be last in the list of modules.
# This permits the EC code to access any public APIs from the included modules.
#


def register_host_project(**kwargs):
    """Register a project that runs on a posix host."""
    kwargs.setdefault("zephyr_board", "native_sim")
    kwargs.setdefault("supported_toolchains", ["host/llvm", "host/gnu"])
    kwargs.setdefault("output_packer", zmake.output_packers.ElfPacker)
    return _register_project(**kwargs)


def register_raw_project(**kwargs):
    """Register a project that uses RawBinPacker."""
    kwargs.setdefault("supported_toolchains", ["coreboot-sdk", "zephyr"])
    kwargs.setdefault("output_packer", zmake.output_packers.RawBinPacker)
    return _register_project(**kwargs)


# TODO: b/303828221 - Validate tokenizing with ITE
def register_binman_project(**kwargs):
    """Register a project that uses BinmanPacker."""
    kwargs.setdefault("output_packer", zmake.output_packers.BinmanPacker)
    return register_raw_project(**kwargs)


def register_npcx_project(**kwargs):
    """Register a project that uses NpcxPacker."""
    kwargs.setdefault(
        "supported_toolchains", ["coreboot-sdk", "zephyr", "host/llvm"]
    )
    kwargs.setdefault("output_packer", zmake.output_packers.NpcxPacker)
    kwargs.setdefault("modules", ["cmsis_6", "ec"])
    return register_binman_project(**kwargs)


def register_mchp_project(**kwargs):
    """Register a project that uses MchpPacker."""
    kwargs.setdefault("output_packer", zmake.output_packers.MchpPacker)
    kwargs.setdefault("modules", ["cmsis_6", "ec"])
    return register_binman_project(**kwargs)


def register_ish_project(**kwargs):
    """Register a project that uses IshBinPacker."""
    kwargs.setdefault("supported_toolchains", ["coreboot-sdk", "zephyr"])
    kwargs.setdefault("output_packer", zmake.output_packers.IshBinPacker)
    kwargs.setdefault(
        "modules",
        ["ec", "cmsis_6", "hal_intel_public", "pigweed", "nanopb"],
    )
    # TODO: remove once upstream fixes the RAM map for ISH
    kwargs["dts_overlays"].append(
        globals()["here"]
        / ".."
        / ".."
        / "include"
        / "cros"
        / "intel"
        / "ish.overlay"
    )
    return _register_project(**kwargs)


def register_rtk_project(**kwargs):
    """Register a project that uses RawBinPacker."""
    kwargs.setdefault("output_packer", zmake.output_packers.RTKBinmanPacker)
    kwargs.setdefault("modules", ["cmsis_6", "ec"])
    return register_raw_project(**kwargs)


def register_mtkscp_project(**kwargs):
    """Register a MediaTek SCP project loaded by the AP as an ELF image."""
    kwargs.setdefault("supported_toolchains", ["coreboot-sdk", "zephyr"])
    kwargs.setdefault("output_packer", zmake.output_packers.ElfPacker)
    kwargs.setdefault("modules", ["mtk_scp", "ec"])
    # Public checkouts lack the SCP SoC and drivers. Keep explicit builds
    # registered so zmake can report the missing module by name.
    try:
        checkout = zmake.util.locate_cros_checkout()
        module = zmake.modules.third_party_module("mtk_scp", checkout)
        available = (module / "zephyr" / "module.yml").is_file()
    except FileNotFoundError:
        available = False
    kwargs.setdefault("skip_build_all", not available)
    return _register_project(**kwargs)
