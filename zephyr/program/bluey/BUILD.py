# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Define zmake projects for bluey."""


def register_npcx9_project(
    project_name,
    zephyr_board="npcx9/npcx9m7f",
    dts_overlays=None,
    kconfig_files=None,
    extra_kconfig_files=(),
    boards=None,
    extra_modules=(),
):
    """Register an npcx9 based variant of bluey."""
    if boards is None:
        boards = ["bluey"]
    if dts_overlays is None:
        dts_overlays = [
            here / project_name / "project.overlay",
        ]
    if kconfig_files is None:
        kconfig_files = [
            # Common to all projects.
            here / "program.conf",
            # Project-specific KConfig customization.
            here / project_name / "project.conf",
            # Additional project-specific KConfig customization.
            *extra_kconfig_files,
        ]

    return register_npcx_project(
        project_name=project_name,
        zephyr_board=zephyr_board,
        dts_overlays=dts_overlays,
        kconfig_files=kconfig_files,
        boards=boards,
        modules=["cmsis_6", "ec", *extra_modules],
    )


register_npcx9_project(
    project_name="bluey",
)

register_npcx9_project(
    project_name="quenbi",
)

register_npcx9_project(
    project_name="quartz",
    zephyr_board="npcx9/npcx9m7fb",
    extra_modules=["nanopb", "pigweed"],
)

register_npcx9_project(
    project_name="mica",
    zephyr_board="npcx9/npcx9m7fb",
    extra_modules=["nanopb", "pigweed"],
)

register_npcx9_project(
    project_name="annite",
    zephyr_board="npcx9/npcx9m7fb",
    extra_modules=["nanopb", "pigweed"],
)

register_npcx9_project(
    project_name="aneto",
    zephyr_board="npcx9/npcx9m7fb",
    extra_modules=["nanopb", "pigweed"],
)

register_npcx9_project(
    project_name="pic",
    zephyr_board="npcx9/npcx9m7fb",
    dts_overlays=[
        here / "pic" / "project.overlay",
        here / "pic" / "keyboard.dtsi",
    ],
    extra_modules=["nanopb", "pigweed"],
)

register_npcx9_project(
    project_name="pics",
    zephyr_board="npcx9/npcx9m7fb",
    dts_overlays=[
        here / "pic" / "project.overlay",
        here / "pics" / "keyboard.dtsi",
        here / "pics" / "lightbar.dtsi",
    ],
    kconfig_files=[
        here / "program.conf",
        here / "pic" / "project.conf",
        here / "pics" / "project.conf",
    ],
    extra_modules=["nanopb", "pigweed"],
)

register_npcx9_project(
    project_name="meru",
    zephyr_board="npcx9/npcx9m7fb",
    extra_modules=["nanopb", "pigweed"],
)

# Note for reviews, do not let anyone edit these assertions, the addresses
# must not change after the first RO release.
assert_rw_fwid_DO_NOT_EDIT(project_name="bluey", addr=0x80144)
assert_rw_fwid_DO_NOT_EDIT(project_name="quenbi", addr=0x80144)
assert_rw_fwid_DO_NOT_EDIT(project_name="quartz", addr=0x40144)
assert_rw_fwid_DO_NOT_EDIT(project_name="mica", addr=0x40144)
assert_rw_fwid_DO_NOT_EDIT(project_name="annite", addr=0x40144)
assert_rw_fwid_DO_NOT_EDIT(project_name="aneto", addr=0x40144)
assert_rw_fwid_DO_NOT_EDIT(project_name="pic", addr=0x40144)
assert_rw_fwid_DO_NOT_EDIT(project_name="pics", addr=0x40144)
assert_rw_fwid_DO_NOT_EDIT(project_name="meru", addr=0x40144)
