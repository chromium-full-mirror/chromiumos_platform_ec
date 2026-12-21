#!/usr/bin/env vpython3
# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Unit tests for util/zephyr_check_testcase_yaml.py and util/preupload/lib."""

# [VPYTHON:BEGIN]
# python_version: "3.11"
# wheel: <
#   name: "infra/python/wheels/pyyaml-py3"
#   version: "version:5.3.1"
# >
# [VPYTHON:END]

from __future__ import annotations

import argparse
import contextlib
import io
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from unittest import mock

import preupload.lib
import zephyr_check_testcase_yaml


# pylint: disable=missing-function-docstring
class ZephyrCheckTestcaseYamlTest(unittest.TestCase):
    """Tests for zephyr_check_testcase_yaml and preupload.lib."""

    def _write_metadata_file(self, filename: str, content: str) -> Path:
        """Creates a temporary metadata file for pre-upload check tests.

        Args:
            filename: Basename of the metadata file to create.
            content: YAML text to write to the file.

        Returns:
            Path to the created temporary metadata file.
        """
        temporary_directory = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, temporary_directory)
        metadata_path = temporary_directory / filename
        metadata_path.write_text(content, encoding="utf-8")
        return metadata_path

    @mock.patch.object(subprocess, "run", autospec=True)
    def test_given_commit_when_populate_filenames_then_excludes_deleted(
        self, mock_run: mock.MagicMock
    ) -> None:
        mock_run.return_value = subprocess.CompletedProcess(
            args=[],
            returncode=0,
            stdout="zephyr/test/tasks/tests.yaml\0",
        )
        arguments = argparse.Namespace(commit="abc123", filename=[])

        preupload.lib.populate_default_filenames(arguments)

        self.assertEqual(
            arguments.filename, [Path("zephyr/test/tasks/tests.yaml")]
        )
        mock_run.assert_called_once_with(
            [
                "git",
                "diff-tree",
                "--no-commit-id",
                "--name-only",
                "--diff-filter=d",
                "-z",
                "-r",
                "abc123",
            ],
            check=True,
            stdout=subprocess.PIPE,
            encoding="utf-8",
        )

    def test_given_valid_tests_yaml_when_main_then_returns_zero(self) -> None:
        metadata_path = self._write_metadata_file(
            "tests.yaml",
            "tests:\n  tasks.default:\n    extra_conf_files:\n      - a.conf\n",
        )

        return_code = zephyr_check_testcase_yaml.main([str(metadata_path)])

        self.assertEqual(return_code, 0)

    def test_given_non_metadata_yaml_when_main_then_ignores_file(self) -> None:
        metadata_path = self._write_metadata_file(
            "broken_tests.yaml",
            'tests:\n  tasks.default:\n    extra_args: CONF_FILE="a.conf"\n',
        )

        return_code = zephyr_check_testcase_yaml.main([str(metadata_path)])

        self.assertEqual(return_code, 0)

    def test_given_blocked_field_in_tests_yaml_when_main_then_fails(
        self,
    ) -> None:
        metadata_path = self._write_metadata_file(
            "tests.yaml",
            'tests:\n  tasks.default:\n    extra_args: CONF_FILE="a.conf"\n',
        )
        stderr_buffer = io.StringIO()

        with contextlib.redirect_stderr(stderr_buffer):
            return_code = zephyr_check_testcase_yaml.main([str(metadata_path)])

        self.assertEqual(return_code, 1)
        self.assertIn("extra_conf_files", stderr_buffer.getvalue())

    def test_given_blocked_field_in_common_section_when_main_then_fails(
        self,
    ) -> None:
        metadata_path = self._write_metadata_file(
            "tests.yaml",
            'common:\n  extra_args: DTC_OVERLAY_FILE="a.overlay"\n',
        )
        stderr_buffer = io.StringIO()

        with contextlib.redirect_stderr(stderr_buffer):
            return_code = zephyr_check_testcase_yaml.main([str(metadata_path)])

        self.assertEqual(return_code, 1)
        self.assertIn("extra_dtc_overlay_files", stderr_buffer.getvalue())

    def test_given_legacy_testcase_yaml_when_main_then_fails(self) -> None:
        metadata_path = self._write_metadata_file(
            "testcase.yaml",
            "tests:\n  tasks.default: {}\n",
        )
        stderr_buffer = io.StringIO()

        with contextlib.redirect_stderr(stderr_buffer):
            return_code = zephyr_check_testcase_yaml.main([str(metadata_path)])

        self.assertEqual(return_code, 1)
        self.assertIn("rename it to 'tests.yaml'", stderr_buffer.getvalue())

    def test_given_legacy_sample_yaml_when_main_then_fails(self) -> None:
        metadata_path = self._write_metadata_file(
            "sample.yaml",
            "sample:\n  name: demo\n",
        )
        stderr_buffer = io.StringIO()

        with contextlib.redirect_stderr(stderr_buffer):
            return_code = zephyr_check_testcase_yaml.main([str(metadata_path)])

        self.assertEqual(return_code, 1)
        self.assertIn("rename it to 'tests.yaml'", stderr_buffer.getvalue())

    def test_given_legacy_and_bad_tests_yaml_when_main_then_reports_both(
        self,
    ) -> None:
        legacy_path = self._write_metadata_file(
            "testcase.yaml",
            "tests:\n  tasks.default: {}\n",
        )
        tests_yaml_path = self._write_metadata_file(
            "tests.yaml",
            'common:\n  extra_args: OVERLAY_CONFIG="a.conf"\n',
        )
        stderr_buffer = io.StringIO()

        with contextlib.redirect_stderr(stderr_buffer):
            return_code = zephyr_check_testcase_yaml.main(
                [str(legacy_path), str(tests_yaml_path)]
            )

        self.assertEqual(return_code, 1)
        stderr_text = stderr_buffer.getvalue()
        self.assertIn("rename it to 'tests.yaml'", stderr_text)
        self.assertIn("extra_overlay_confs", stderr_text)


if __name__ == "__main__":
    unittest.main()
