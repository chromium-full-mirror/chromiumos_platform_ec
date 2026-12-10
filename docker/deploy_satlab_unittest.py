#!/usr/bin/env python3
# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Unit tests for deploy_satlab.py."""

import contextlib
import io
import os
import subprocess
import sys
import unittest
from unittest import mock

import deploy_satlab


def _make_popen_mock(save_rc: int = 0, gzip_rc: int = 0):
    """Creates a Popen side effect that tracks the temporary tar path."""
    state = {"tar_path": None}

    def _popen(cmd, **kwargs):
        proc = mock.MagicMock()
        proc.__enter__.return_value = proc
        if cmd[0] == "docker":
            proc.returncode = save_rc
        elif cmd[0] == "gzip":
            proc.returncode = gzip_rc
            state["tar_path"] = kwargs["stdout"].name
        else:
            raise AssertionError(f"Unexpected Popen command: {cmd}")
        return proc

    return _popen, state


def _make_fail_run(fail_token: str):
    """Creates a subprocess.run side effect that fails when fail_token hits."""

    def _run(cmd, **_kwargs):
        if fail_token in cmd:
            raise subprocess.CalledProcessError(1, cmd)
        return mock.MagicMock()

    return _run


class RemoteTarTests(unittest.TestCase):
    """Tests remote image transfer and cleanup in deploy_satlab."""

    def test_pull_skips_remote_tar_cleanup(self):
        """Pull deployments skip tar transfer and remote tar removal."""
        with (
            mock.patch.object(
                sys, "argv", ["deploy_satlab.py", "satlab", "--pull"]
            ),
            mock.patch("deploy_satlab.subprocess.Popen") as mock_popen,
            mock.patch("deploy_satlab.subprocess.run") as mock_run,
            contextlib.redirect_stdout(io.StringIO()),
        ):
            ret = deploy_satlab.main()

        self.assertEqual(ret, 0)
        mock_popen.assert_not_called()

        cmds = [call.args[0] for call in mock_run.call_args_list]
        self.assertIn("pull", cmds[0])
        self.assertIn(
            f"{deploy_satlab.DEFAULT_REGISTRY_IMAGE}:release", cmds[0]
        )
        self.assertIn("tag", cmds[1])
        self.assertEqual(cmds[2][0], "scp")
        self.assertEqual(
            cmds[3],
            [
                "ssh",
                "satlab",
                "PATH=/usr/local/bin:$PATH",
                "/tmp/setup_satlab.sh",
                f"{deploy_satlab.DEFAULT_REGISTRY_IMAGE}:release",
            ],
        )
        self.assertEqual(
            cmds[4],
            [
                "ssh",
                "satlab",
                "PATH=/usr/local/bin:$PATH",
                "rm",
                "-f",
                "/tmp/setup_satlab.sh",
            ],
        )
        self.assertFalse(mock_run.call_args_list[4].kwargs["check"])
        self.assertFalse(
            any(
                "/tmp/ec-builder_image.tar.gz" in arg
                for cmd in cmds
                for arg in cmd
            )
        )

    def test_local_deploy_cleans_local_and_remote_tar(self):
        """Local deployments load the image and delete both tar copies."""
        popen_fn, state = _make_popen_mock()
        with (
            mock.patch("deploy_satlab.subprocess.Popen", side_effect=popen_fn),
            mock.patch("deploy_satlab.subprocess.run") as mock_run,
            contextlib.redirect_stdout(io.StringIO()),
        ):
            ret = deploy_satlab.deploy_remote("satlab", None)

        self.assertEqual(ret, 0)
        tar_path = state["tar_path"]
        self.assertIsNotNone(tar_path)
        self.assertFalse(os.path.exists(tar_path))

        cmds = [call.args[0] for call in mock_run.call_args_list]
        self.assertEqual(
            cmds[0], ["scp", tar_path, "satlab:/tmp/ec-builder_image.tar.gz"]
        )
        self.assertEqual(
            cmds[1],
            [
                "ssh",
                "satlab",
                "PATH=/usr/local/bin:$PATH",
                "docker",
                "load",
                "-i",
                "/tmp/ec-builder_image.tar.gz",
            ],
        )
        self.assertEqual(
            cmds[2],
            [
                "ssh",
                "satlab",
                "PATH=/usr/local/bin:$PATH",
                "rm",
                "-f",
                "/tmp/ec-builder_image.tar.gz",
            ],
        )
        self.assertFalse(mock_run.call_args_list[2].kwargs["check"])
        self.assertEqual(
            cmds[4],
            [
                "ssh",
                "satlab",
                "PATH=/usr/local/bin:$PATH",
                "/tmp/setup_satlab.sh",
            ],
        )
        self.assertEqual(
            cmds[5],
            [
                "ssh",
                "satlab",
                "PATH=/usr/local/bin:$PATH",
                "rm",
                "-f",
                "/tmp/setup_satlab.sh",
            ],
        )

    def test_save_or_gzip_failure_skips_remote_tar_cleanup(self):
        """Pipeline failures remove the local tar and skip SSH cleanup."""
        for save_rc, gzip_rc in ((1, 0), (0, 1)):
            with self.subTest(save_rc=save_rc, gzip_rc=gzip_rc):
                popen_fn, state = _make_popen_mock(
                    save_rc=save_rc, gzip_rc=gzip_rc
                )
                with (
                    mock.patch(
                        "deploy_satlab.subprocess.Popen", side_effect=popen_fn
                    ),
                    mock.patch("deploy_satlab.subprocess.run") as mock_run,
                    contextlib.redirect_stdout(io.StringIO()),
                ):
                    with self.assertRaises(RuntimeError):
                        deploy_satlab.deploy_remote("satlab", None)

                tar_path = state["tar_path"]
                self.assertIsNotNone(tar_path)
                self.assertFalse(os.path.exists(tar_path))
                mock_run.assert_not_called()

    def test_transfer_or_load_failure_cleans_local_and_remote_tar(self):
        """Failures in scp or docker load still clean up both tarballs."""
        for fail_token in ("scp", "load"):
            with self.subTest(fail_token=fail_token):
                popen_fn, state = _make_popen_mock()
                with (
                    mock.patch(
                        "deploy_satlab.subprocess.Popen", side_effect=popen_fn
                    ),
                    mock.patch(
                        "deploy_satlab.subprocess.run",
                        side_effect=_make_fail_run(fail_token),
                    ) as mock_run,
                    contextlib.redirect_stdout(io.StringIO()),
                    contextlib.redirect_stderr(io.StringIO()),
                ):
                    with self.assertRaises(subprocess.CalledProcessError):
                        deploy_satlab.deploy_remote("satlab", None)

                tar_path = state["tar_path"]
                self.assertIsNotNone(tar_path)
                self.assertFalse(os.path.exists(tar_path))

                rm_calls = [
                    call
                    for call in mock_run.call_args_list
                    if "/tmp/ec-builder_image.tar.gz" in call.args[0]
                    and "rm" in call.args[0]
                ]
                self.assertEqual(len(rm_calls), 1)
                self.assertFalse(rm_calls[0].kwargs["check"])


if __name__ == "__main__":
    unittest.main()
