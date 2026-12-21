#!/usr/bin/env vpython3
# Copyright 2023 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Perform pre-submit checks on tests.yaml files."""

# [VPYTHON:BEGIN]
# python_version: "3.11"
# wheel: <
#   name: "infra/python/wheels/pyyaml-py3"
#   version: "version:5.3.1"
# >
# [VPYTHON:END]

import sys
from typing import List, Optional

import preupload.lib
import yaml  # pylint: disable=import-error


BLOCKED_FIELDS = {
    "CONF_FILE": "extra_conf_files",
    "OVERLAY_CONFIG": "extra_overlay_confs",
    "DTC_OVERLAY_FILE": "extra_dtc_overlay_files",
}

# Reject deprecated Twister metadata filenames in both local pre-upload and
# CQ fullcheckout-presubmit checks.
_LEGACY_TEST_METADATA_FILENAMES = frozenset(("sample.yaml", "testcase.yaml"))


def main(argv: Optional[List[str]] = None) -> Optional[int]:
    """Checks tests.yaml files for invalid fields and rejects legacy filenames.

    Args:
        argv: Command-line arguments passed to the pre-upload hook.

    Returns:
        Exit status code: 0 when all checked metadata files pass, 1 when any
        file uses a legacy metadata filename or a blocked ``extra_args`` field.
    """
    return_code = 0
    args = preupload.lib.parse_args(argv)
    for filename in args.filename:
        if filename.name in _LEGACY_TEST_METADATA_FILENAMES:
            print(
                f"error: {filename} uses legacy metadata filename "
                f"'{filename.name}'; rename it to 'tests.yaml'",
                file=sys.stderr,
            )
            return_code = 1
            continue
        if filename.name == "tests.yaml":
            lines = preupload.lib.cat_file(args, filename)
            data = yaml.load(lines, Loader=yaml.SafeLoader)

            def scan_section(section, filename):
                nonlocal return_code
                if "extra_args" in section:
                    for field, replacement in BLOCKED_FIELDS.items():
                        if field in section["extra_args"]:
                            print(
                                f"error: Don't specify {field} in "
                                f"`extra_args`. Use `{replacement}`: "
                                f"{filename}",
                                file=sys.stderr,
                            )
                            return_code = 1

            if "common" in data:
                scan_section(data["common"], filename)
            if "tests" in data:
                for section in data["tests"]:
                    scan_section(data["tests"][section], filename)
            continue

    return return_code


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
