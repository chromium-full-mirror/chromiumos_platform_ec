# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Define zmake projects for Calypso."""


def register_npcx9_project(
    project_name,
    dts_overlays=None,
    extra_kconfig_files=(),
    extra_modules=(),
):
    """Register an npcx9 based variant of mensa."""
    if dts_overlays is None:
        dts_overlays = [
            here / project_name / "project.overlay",
        ]
    register_npcx_project(
        project_name=project_name,
        boards=["calypso"],
        zephyr_board="npcx9/npcx9m7fb",
        dts_overlays=dts_overlays,
        kconfig_files=[
            # Common to all projects.
            here / "program.conf",
            # Project-specific KConfig customization.
            here / project_name / "project.conf",
            # Additional project-specific KConfig customization.
            *extra_kconfig_files,
        ],
        modules=["cmsis_6", "ec", *extra_modules],
    )


register_npcx9_project(
    project_name="mensa",
    extra_modules=["nanopb", "pigweed"],
)

register_npcx9_project(
    project_name="c1nv",
    dts_overlays=[
        here / "c1nv" / "project.overlay",
        here / "c1nv" / "keyboard.dtsi",
    ],
    extra_modules=["google-private", "nanopb", "pigweed"],
)

register_npcx9_project(
    project_name="c1nvs",
    dts_overlays=[
        here / "c1nv" / "project.overlay",
        here / "c1nvs" / "keyboard.dtsi",
    ],
    extra_modules=["google-private", "nanopb", "pigweed"],
)

# Note for reviews, do not let anyone edit these assertions, the addresses
# must not change after the first RO release.
assert_rw_fwid_DO_NOT_EDIT(project_name="mensa", addr=0x40144)
assert_rw_fwid_DO_NOT_EDIT(project_name="c1nv", addr=0x40144)
assert_rw_fwid_DO_NOT_EDIT(project_name="c1nvs", addr=0x40144)
