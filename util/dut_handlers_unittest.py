#!/usr/bin/env python3
# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Unit tests for util/dut_handlers."""

import argparse
from pathlib import Path
import sys
import unittest
from unittest import mock


# pylint: disable=wrong-import-position
sys.path.insert(0, str(Path(__file__).resolve().parent))
from dut_handlers import AlosHandler
from dut_handlers import CrosHandler


# pylint: enable=wrong-import-position


class TestDutHandlersFlashEcRo(unittest.TestCase):
    """Tests for flash_ec_ro() in CrOS and ALOS DUT handlers."""

    def setUp(self):
        self.details = {
            "dut_hostname": "dut-host",
            "model": "brox",
            "board": "brox",
            "servo_hostname": "servo-host",
            "servo_port": "9999",
            "servo_serial": "SERIAL",
        }
        self.args = argparse.Namespace()

    def test_cros_flash_ec_ro_uses_ec_ro(self):
        """CrosHandler.flash_ec_ro flashes only EC_RO without full-chip jump."""
        handler = CrosHandler(self.details, self.args, "/ec")
        with (
            mock.patch.object(handler, "_copy_ec_ro_bin_to_dut") as mock_copy,
            mock.patch.object(handler, "_dut_ssh") as mock_ssh,
            mock.patch.object(
                handler, "_delete_ec_ro_bin_from_dut"
            ) as mock_delete,
        ):
            handler.flash_ec_ro("/tmp/ec.bin")

        mock_copy.assert_called_once_with("/tmp/ec.bin")
        self.assertEqual(
            mock_ssh.call_args_list,
            [
                mock.call("flashrom -p ec -i EC_RO -N -w /tmp/ec_ro_brox.bin"),
                mock.call("ectool reboot_ec", check=False),
            ],
        )
        mock_delete.assert_called_once_with()

    def test_alos_flash_ec_ro_uses_ec_ro(self):
        """AlosHandler.flash_ec_ro flashes EC_RO directly via flashrom."""
        handler = AlosHandler(self.details, self.args, "/ec")
        with (
            mock.patch.object(
                AlosHandler,
                "adb_target",
                new_callable=mock.PropertyMock,
                return_value="dut-host:5555",
            ),
            mock.patch.object(handler, "_ensure_adb_connected") as mock_conn,
            mock.patch.object(handler, "_adb_push") as mock_push,
            mock.patch.object(handler, "_adb_shell") as mock_shell,
        ):
            handler.flash_ec_ro("/tmp/ec.bin")

        mock_conn.assert_called_once_with()
        mock_push.assert_called_once_with(
            "/tmp/ec.bin", "/data/local/tmp/ec_ro_brox.bin"
        )
        self.assertEqual(
            mock_shell.call_args_list,
            [
                mock.call(
                    "flashrom -p ec -i EC_RO -N -w "
                    "/data/local/tmp/ec_ro_brox.bin"
                ),
                mock.call("ectool reboot_ec", check=False),
                mock.call("rm -f /data/local/tmp/ec_ro_brox.bin", check=False),
            ],
        )

    def test_flash_ec_ro_none_noop(self):
        """Both handlers return early without flashing when path is None."""
        cros = CrosHandler(self.details, self.args, "/ec")
        alos = AlosHandler(self.details, self.args, "/ec")
        with (
            mock.patch.object(cros, "_copy_ec_ro_bin_to_dut") as mock_cros_copy,
            mock.patch.object(alos, "_ensure_adb_connected") as mock_alos_conn,
        ):
            cros.flash_ec_ro(None)
            alos.flash_ec_ro(None)

        mock_cros_copy.assert_not_called()
        mock_alos_conn.assert_not_called()


if __name__ == "__main__":
    unittest.main()
