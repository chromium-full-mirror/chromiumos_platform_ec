#!/usr/bin/env vpython3
# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Unit tests for Stm32UartFlasher and Stm32DfuFlasher."""

import subprocess
import time
import unittest
from unittest.mock import call
from unittest.mock import MagicMock
from unittest.mock import patch

from flash.servo_utils import ServoDriver
from flash.stm32_flasher import Stm32DfuFlasher
from flash.stm32_flasher import Stm32UartFlasher


class TestStm32UartFlasher(unittest.TestCase):
    """Tests for Stm32UartFlasher."""

    def setUp(self) -> None:
        self.servo = MagicMock(spec=ServoDriver)
        self.args = MagicMock()
        self.args.board = "bloonchipper"
        self.args.image = "/tmp/ec.bin"
        self.args.read = None
        self.args.verify = False
        self.args.no_preserve = True
        self.args.unprotect = False
        self.args.bitbang = False
        self.args.bitbang_rate = 57600
        self.args.baud = None
        self.args.logfile = None
        self.args.timeout = 60
        self.args.dry_run = False
        self.flasher = Stm32UartFlasher(self.servo, self.args)

    @patch("time.sleep")
    def test_prepare_and_cleanup_fpmcu(self, _mock_sleep: MagicMock) -> None:
        """Verify fpmcu boot_mode held on during prepare and released on cleanup."""
        self.servo.get.return_value = "servo_micro"
        self.flasher.prepare_dut()
        self.servo.set.assert_any_call("fpmcu_platform_uart_parity", "even")
        self.servo.set.assert_any_call("fpmcu_boot_mode", "on")
        self.servo.set.assert_any_call("fpmcu_reset", "on")
        self.flasher.cleanup_dut()
        self.servo.set.assert_any_call("fpmcu_boot_mode", "off")

    @patch("time.sleep")
    def test_prepare_and_cleanup_ccd(self, _mock_sleep: MagicMock) -> None:
        """Verify ccd_ec_boot_mode_bitbang and 57600 baudrate on CCD."""
        self.args.board = "hatch"
        self.servo.get.return_value = "ccd_cr50"
        self.flasher.prepare_dut()
        self.servo.set.assert_any_call("ccd_ec_boot_mode_bitbang", "on")
        self.servo.set.assert_any_call("ec_uart_baudrate", "57600")
        self.flasher.cleanup_dut()
        self.servo.set.assert_any_call("ccd_ec_boot_mode_bitbang", "off")

    @patch("time.sleep")
    def test_prepare_dut_custom_bitbang_rates(
        self, mock_sleep: MagicMock
    ) -> None:
        """Verify supported bitbang_rate values on CCD and --bitbang."""
        del mock_sleep
        self.args.board = "kukui"
        self.servo.get.return_value = "ccd_cr50"
        for rate in (9600, 19200, 38400, 57600):
            with self.subTest(rate=rate):
                self.servo.reset_mock()
                self.args.bitbang_rate = rate
                self.flasher.prepare_dut()
                self.servo.set.assert_any_call("ec_uart_baudrate", str(rate))

        # None bitbang_rate falls back to default 57600; explicit --baud wins.
        self.servo.reset_mock()
        self.args.bitbang_rate = None
        self.flasher.prepare_dut()
        self.servo.set.assert_any_call("ec_uart_baudrate", "57600")

        self.servo.reset_mock()
        self.args.bitbang_rate = 19200
        self.args.baud = 38400
        self.flasher.prepare_dut()
        self.servo.set.assert_any_call("ec_uart_baudrate", "38400")
        self.args.baud = None

        # Non-CCD hardware UART ignores bitbang_rate when --bitbang is False.
        self.servo.reset_mock()
        self.servo.get.return_value = "servo_v4"
        self.args.bitbang = False
        self.args.bitbang_rate = 19200
        self.flasher.prepare_dut()
        self.servo.set.assert_any_call("ec_uart_baudrate", "115200")

        # Explicit --bitbang on non-CCD uses bitbang_rate.
        self.servo.reset_mock()
        self.args.bitbang = True
        self.flasher.prepare_dut()
        self.servo.set.assert_any_call("ec_uart_baudrate", "19200")

    @patch("time.sleep")
    def test_prepare_dut_rejects_invalid_bitbang_rate(
        self, mock_sleep: MagicMock
    ) -> None:
        """Reject unsupported bitbang_rate values like bash flash_ec."""
        del mock_sleep
        self.args.board = "kukui"
        self.servo.get.return_value = "ccd_cr50"
        for bad_rate in (0, -1, 9599, 57601, 115200, True):
            with self.subTest(bad_rate=bad_rate):
                self.args.bitbang_rate = bad_rate
                with self.assertRaisesRegex(
                    ValueError, "is not a valid bit bang rate"
                ):
                    self.flasher.prepare_dut()

    @patch("os.path.exists", return_value=True)
    @patch("flash.stm32_flasher.locate_tool", return_value="/mock/stm32mon")
    @patch("subprocess.run")
    def test_execute_flash_with_logfile(
        self,
        mock_run: MagicMock,
        mock_locate: MagicMock,
        mock_exists: MagicMock,
    ) -> None:
        """Forward -L <logfile> to stm32mon on write and read operations."""
        del mock_locate, mock_exists
        self.servo.get.return_value = "/dev/pts/4"

        # Empty logfile string must not pass -L.
        self.args.logfile = ""
        self.flasher.execute_flash()
        self.assertNotIn("-L", mock_run.call_args.args[0])

        mock_run.reset_mock()
        self.args.logfile = "/tmp/stm32mon.log"
        self.flasher.execute_flash()
        mock_run.assert_called_once_with(
            [
                "sudo",
                "timeout",
                "-k",
                "10",
                "-s",
                "9",
                "60",
                "/mock/stm32mon",
                "-d",
                "/dev/pts/4",
                "-L",
                "/tmp/stm32mon.log",
                "-U",
                "-u",
                "-e",
                "-w",
                "/tmp/ec.bin",
            ],
            check=True,
        )

        mock_run.reset_mock()
        self.args.read = "/tmp/read.bin"
        self.flasher.execute_flash()
        mock_run.assert_called_once_with(
            [
                "sudo",
                "timeout",
                "-k",
                "10",
                "-s",
                "9",
                "60",
                "/mock/stm32mon",
                "-d",
                "/dev/pts/4",
                "-L",
                "/tmp/stm32mon.log",
                "-r",
                "/tmp/read.bin",
            ],
            check=True,
        )

    @patch("os.path.exists", return_value=True)
    @patch("flash.stm32_flasher.locate_tool", return_value="/mock/stm32mon")
    @patch("subprocess.run")
    def test_execute_flash_write(
        self,
        mock_run: MagicMock,
        _mock_locate: MagicMock,
        _mock_exists: MagicMock,
    ) -> None:
        """Verify stm32mon command invocation with -U -u -e -w."""
        self.servo.get.return_value = "/dev/pts/4"
        self.flasher.execute_flash()
        mock_run.assert_called_once_with(
            [
                "sudo",
                "timeout",
                "-k",
                "10",
                "-s",
                "9",
                "60",
                "/mock/stm32mon",
                "-d",
                "/dev/pts/4",
                "-U",
                "-u",
                "-e",
                "-w",
                "/tmp/ec.bin",
            ],
            check=True,
        )

    @patch("time.sleep")
    def test_c2d2_and_ccd_resets_only_the_ec(
        self, _mock_sleep: MagicMock
    ) -> None:
        """Use gsc_ec_reset on C2D2 and CCD so the GSC/AP is not rebooted."""
        self.args.board = "hatch"
        for servo_type in [
            "c2d2",
            "ccd_cr50",
            "ccd_ti50",
            "servo_v4p1_with_ccd_ti50",
        ]:
            with self.subTest(servo_type=servo_type):
                self.servo.reset_mock()
                self.servo.get.return_value = servo_type
                self.flasher.prepare_dut()
                self.flasher.cleanup_dut()
                self.servo.set.assert_any_call("gsc_ec_reset", "on")
                self.servo.set.assert_any_call("gsc_ec_reset", "off")
                self.assertNotIn(
                    "cold_reset",
                    [c.args[0] for c in self.servo.set.call_args_list],
                )

    @patch("os.path.exists", return_value=True)
    @patch("flash.stm32_flasher.locate_tool", return_value="/mock/stm32mon")
    @patch("subprocess.run")
    def test_execute_flash_read_does_not_unprotect(
        self,
        mock_run: MagicMock,
        _mock_locate: MagicMock,
        _mock_exists: MagicMock,
    ) -> None:
        """Read without -U, which would mass-erase a read-protected chip."""
        self.args.read = "/tmp/read.bin"
        self.servo.get.return_value = "/dev/pts/4"
        self.flasher.execute_flash()
        cmd = mock_run.call_args.args[0]
        self.assertEqual(cmd[-2:], ["-r", "/tmp/read.bin"])
        self.assertNotIn("-U", cmd)

    @patch.object(time, "sleep", autospec=True)
    def test_run_hold_reset_fpmcu(self, _mock_sleep: MagicMock) -> None:
        """Holds fpmcu_reset on FPMCU boards and skips cold_reset restore."""
        self.args.hold_reset = True
        self.args.try_apshutdown = False
        self.args.usbc_charging = False
        self.servo.get.return_value = "servo_micro"
        self.servo.has_control.return_value = True

        with patch.object(
            self.flasher, "execute_flash", autospec=True
        ) as mock_execute:
            self.flasher.run()

        mock_execute.assert_called_once_with()
        # prepare_dut pulses fpmcu_reset on/off once, then _hold_mcu_reset
        # asserts fpmcu_reset:on and cleanup clears fpmcu_boot_mode only.
        self.assertEqual(
            self.servo.set.call_args_list[-2:],
            [
                call("fpmcu_reset", "on"),
                call("fpmcu_boot_mode", "off"),
            ],
        )
        self.servo.restore_state.assert_called_once_with(
            skip_controls=frozenset({"fpmcu_reset", "cold_reset"})
        )

    @patch.object(time, "sleep", autospec=True)
    @patch.object(Stm32UartFlasher, "execute_flash", autospec=True)
    @patch.object(subprocess, "run", autospec=True)
    def test_run_hold_reset_fpmcu_real_servo_skips_cold_reset_off(
        self,
        mock_subprocess_run: MagicMock,
        _mock_execute: MagicMock,
        _mock_sleep: MagicMock,
    ) -> None:
        """Never emits cold_reset:off after FPMCU flash (aliases fpmcu_reset)."""

        def fake_run(cmd, **_kwargs):
            if "-o" in cmd and "servo_type" in cmd:
                return subprocess.CompletedProcess(
                    cmd, 0, stdout="servo_micro\n", stderr=""
                )
            return subprocess.CompletedProcess(
                cmd, 0, stdout="off\n", stderr=""
            )

        mock_subprocess_run.side_effect = fake_run
        self.args.hold_reset = True
        self.args.try_apshutdown = False
        self.args.usbc_charging = False

        Stm32UartFlasher(ServoDriver(), self.args).run()

        writes = [
            arg
            for call_args in mock_subprocess_run.call_args_list
            for arg in call_args.args[0][2:]
            if ":" in arg
        ]
        last_hold_idx = len(writes) - 1 - writes[::-1].index("fpmcu_reset:on")
        post_hold = writes[last_hold_idx:]
        self.assertIn("fpmcu_boot_mode:off", post_hold)
        self.assertNotIn("cold_reset:off", post_hold)
        self.assertNotIn("fpmcu_reset:off", post_hold)

    @patch.object(time, "sleep", autospec=True)
    def test_run_hold_reset_ccd_ec(self, _mock_sleep: MagicMock) -> None:
        """Holds gsc_ec_reset on CCD EC boards and skips reset release."""
        self.args.board = "hatch"
        self.args.hold_reset = True
        self.args.try_apshutdown = False
        self.args.usbc_charging = False
        self.servo.get.return_value = "servo_v4p1_with_ccd_ti50"
        self.servo.has_control.return_value = True

        with patch.object(
            self.flasher, "execute_flash", autospec=True
        ) as mock_execute:
            self.flasher.run()

        mock_execute.assert_called_once_with()
        self.assertEqual(
            self.servo.set.call_args_list[-2:],
            [
                call("gsc_ec_reset", "on"),
                call("ccd_ec_boot_mode_bitbang", "off"),
            ],
        )
        self.servo.restore_state.assert_called_once_with(
            skip_controls=frozenset({"cold_reset", "gsc_ec_reset"})
        )


class TestStm32DfuFlasher(unittest.TestCase):
    """Tests for Stm32DfuFlasher."""

    def setUp(self) -> None:
        self.args = MagicMock()
        self.args.board = "hammer"
        self.args.image = "/tmp/ec.bin"
        self.args.read = None
        self.args.offset = 0
        self.args.timeout = 60
        self.args.dry_run = False
        self.flasher = Stm32DfuFlasher(None, self.args)

    @patch("time.sleep")
    @patch("os.path.getsize", return_value=1024)
    @patch("os.path.exists", return_value=True)
    @patch("flash.stm32_flasher.locate_tool", return_value="/mock/dfu-util")
    @patch(
        "subprocess.check_output",
        return_value="Bus 001 Device 005: ID 0483:df11\n",
    )
    @patch("subprocess.run")
    def test_execute_flash(
        self,
        mock_run: MagicMock,
        _mock_check_output: MagicMock,
        _mock_locate: MagicMock,
        _mock_exists: MagicMock,
        _mock_getsize: MagicMock,
        _mock_sleep: MagicMock,
    ) -> None:
        """Verify dfu-util unprotect and write invocations."""
        self.flasher.execute_flash()
        self.assertEqual(mock_run.call_count, 2)

    def test_run_rejects_hold_reset(self) -> None:
        """Rejects --hold_reset for USB DFU targets that lack a servo."""
        self.args.hold_reset = True
        self.args.try_apshutdown = False
        self.args.usbc_charging = False
        self.args.chip = "stm32_dfu"

        with self.assertRaisesRegex(ValueError, "requires a servo connection"):
            self.flasher.run()


if __name__ == "__main__":
    unittest.main()
