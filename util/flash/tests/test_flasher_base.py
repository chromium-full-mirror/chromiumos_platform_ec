#!/usr/bin/env vpython3
# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Unit tests for BaseEcFlasher."""

import argparse
import subprocess
import unittest
from unittest.mock import call
from unittest.mock import create_autospec
from unittest.mock import MagicMock
from unittest.mock import patch

from flash.flasher_base import BaseEcFlasher
from flash.servo_utils import ServoDriver
from flash.servo_utils import ServoError


class StubFlasher(BaseEcFlasher):
    """Concrete stub implementation of BaseEcFlasher for testing."""

    def prepare_dut(self) -> None:
        """No-op prepare_dut for testing."""

    def execute_flash(self) -> None:
        """No-op execute_flash for testing."""

    def cleanup_dut(self) -> None:
        """No-op cleanup_dut for testing."""


class TestBaseEcFlasher(unittest.TestCase):
    """Tests for BaseEcFlasher lifecycle and apshutdown handling."""

    def setUp(self) -> None:
        self.servo = MagicMock(spec=ServoDriver)
        self.args = MagicMock()
        self.args.board = "testboard"
        self.args.verify = False
        self.args.read = None
        self.args.try_apshutdown = False
        self.args.try_apshutdown_count = 16

        self.flasher = StubFlasher(self.servo, self.args)

    @patch("time.sleep")
    def test_run_with_apshutdown(self, mock_sleep: MagicMock) -> None:
        """Verify apshutdown is sent before and after flashing when enabled."""
        self.args.try_apshutdown = True
        self.args.try_apshutdown_count = 3

        self.flasher.run()

        self.servo.set.assert_any_call("ec_uart_regexp", "None")
        self.assertEqual(
            self.servo.set.call_args_list.count(
                call("ec_uart_cmd", "apshutdown")
            ),
            6,
        )
        self.assertEqual(mock_sleep.call_count, 6)

    @patch("time.sleep")
    def test_run_without_apshutdown(self, mock_sleep: MagicMock) -> None:
        """Verify apshutdown is not sent when disabled."""
        self.flasher.run()

        calls = [
            c
            for c in self.servo.set.call_args_list
            if c[0][0] == "ec_uart_cmd" and c[0][1] == "apshutdown"
        ]
        self.assertEqual(len(calls), 0)
        self.assertEqual(mock_sleep.call_count, 0)

    @patch("time.sleep")
    def test_run_with_apshutdown_on_failure(
        self, mock_sleep: MagicMock
    ) -> None:
        """Verify cleanup and apshutdown still run when execute_flash fails."""
        self.args.try_apshutdown = True
        self.args.try_apshutdown_count = 3

        self.flasher.execute_flash = MagicMock(
            side_effect=RuntimeError("Flash error")
        )

        with self.assertRaises(RuntimeError):
            self.flasher.run()

        self.servo.set.assert_any_call("ec_uart_regexp", "None")
        self.assertEqual(
            self.servo.set.call_args_list.count(
                call("ec_uart_cmd", "apshutdown")
            ),
            6,
        )
        self.assertEqual(mock_sleep.call_count, 6)
        self.servo.restore_state.assert_called_once()

    def test_run_always_releases_cold_reset(self) -> None:
        """Verify cold_reset is restored to off, not to its initial value."""
        self.flasher.run()

        self.servo.save_state.assert_called_once_with(
            "cold_reset", override_restore_val="off"
        )
        self.servo.restore_state.assert_called_once()

    @patch("time.sleep")
    def test_run_restores_state_if_apshutdown_fails(
        self, _mock_sleep: MagicMock
    ) -> None:
        """Verify restore_state runs even if _try_apshutdown raises in finally."""
        self.args.try_apshutdown = True
        self.args.try_apshutdown_count = 1

        # First _try_apshutdown() sets ec_uart_regexp and sends 1 apshutdown;
        # second _try_apshutdown() in finally raises a non-ServoError.
        self.servo.set.side_effect = [
            None,
            None,
            RuntimeError("Unexpected error"),
        ]

        with self.assertRaises(RuntimeError):
            self.flasher.run()

        self.servo.restore_state.assert_called_once()

    def _make_hold_reset_args(self, **overrides: object) -> argparse.Namespace:
        """Builds a Namespace configured for --hold_reset tests."""
        defaults = {
            "board": "testboard",
            "chip": "ite_i2c",
            "verify": False,
            "read": None,
            "hold_reset": True,
            "try_apshutdown": False,
            "try_apshutdown_count": 16,
            "usbc_charging": False,
        }
        defaults.update(overrides)
        return argparse.Namespace(**defaults)

    def test_run_hold_reset_ccd_uses_gsc_ec_reset(self) -> None:
        """Holds gsc_ec_reset on CCD and skips both reset controls on restore."""
        servo = create_autospec(ServoDriver, instance=True)
        servo.get.return_value = "servo_v4p1_with_ccd_ti50"
        servo.has_control.side_effect = lambda ctrl: ctrl in (
            "gsc_ec_reset",
            "cold_reset",
        )
        flasher = StubFlasher(servo, self._make_hold_reset_args())

        flasher.run()

        servo.set.assert_called_once_with("gsc_ec_reset", "on")
        servo.restore_state.assert_called_once_with(
            skip_controls=frozenset({"cold_reset", "gsc_ec_reset"})
        )

    def test_run_hold_reset_ccd_falls_back_to_cold_reset(self) -> None:
        """Falls back to cold_reset on CCD when gsc_ec_reset is unavailable."""
        servo = create_autospec(ServoDriver, instance=True)
        servo.get.return_value = "servo_v4p1_with_ccd_cr50"
        servo.has_control.side_effect = lambda ctrl: ctrl == "cold_reset"
        flasher = StubFlasher(servo, self._make_hold_reset_args())

        flasher.run()

        servo.set.assert_called_once_with("cold_reset", "on")
        servo.restore_state.assert_called_once_with(
            skip_controls=frozenset({"cold_reset", "gsc_ec_reset"})
        )

    def test_run_hold_reset_c2d2_uses_gsc_ec_reset_only(self) -> None:
        """Holds only gsc_ec_reset on C2D2 so cold_reset (H1) still restores."""
        servo = create_autospec(ServoDriver, instance=True)
        servo.get.return_value = "servo_v4p1_with_c2d2"
        servo.has_control.return_value = True
        flasher = StubFlasher(servo, self._make_hold_reset_args())

        flasher.run()

        servo.set.assert_called_once_with("gsc_ec_reset", "on")
        servo.restore_state.assert_called_once_with(
            skip_controls=frozenset({"gsc_ec_reset"})
        )

    def test_run_hold_reset_servo_micro_uses_cold_reset(self) -> None:
        """Holds cold_reset on non-CCD/non-C2D2 servos such as servo_micro."""
        servo = create_autospec(ServoDriver, instance=True)
        servo.get.return_value = "servo_v4_with_servo_micro"
        servo.has_control.side_effect = lambda ctrl: ctrl == "cold_reset"
        flasher = StubFlasher(servo, self._make_hold_reset_args())

        flasher.run()

        servo.set.assert_called_once_with("cold_reset", "on")
        servo.restore_state.assert_called_once_with(
            skip_controls=frozenset({"cold_reset"})
        )

    def test_run_hold_reset_raises_when_no_reset_control(self) -> None:
        """Raises ServoError and runs normal cleanup if no reset control exists."""
        servo = create_autospec(ServoDriver, instance=True)
        servo.get.return_value = "servo_v4_with_servo_micro"
        servo.has_control.return_value = False
        flasher = StubFlasher(servo, self._make_hold_reset_args())

        with self.assertRaisesRegex(
            ServoError, "No reset control available to hold EC in reset"
        ):
            flasher.run()

        servo.restore_state.assert_called_once_with()

    def test_run_hold_reset_restores_normally_on_flash_error(self) -> None:
        """Does not hold reset when execute_flash fails."""
        servo = create_autospec(ServoDriver, instance=True)
        servo.get.return_value = "servo_v4p1_with_ccd_ti50"
        servo.has_control.return_value = True
        flasher = StubFlasher(servo, self._make_hold_reset_args())

        with patch.object(
            flasher,
            "execute_flash",
            autospec=True,
            side_effect=RuntimeError("flash boom"),
        ):
            with self.assertRaisesRegex(RuntimeError, "flash boom"):
                flasher.run()

        servo.set.assert_not_called()
        servo.restore_state.assert_called_once_with()

    def test_run_hold_reset_rejects_incompatible_options(self) -> None:
        """Rejects --hold_reset with incompatible flags before touching servo."""
        cases = (
            (
                "try_apshutdown",
                {"try_apshutdown": True},
                "cannot be used with --try_apshutdown",
                True,
            ),
            (
                "usbc_charging",
                {"usbc_charging": True},
                "cannot be used with --usbc_charging",
                True,
            ),
            (
                "ite_i2c_usbc_charging",
                {"chip": "ite_i2c_usbc_charging"},
                "ite_i2c_usbc_charging",
                True,
            ),
            (
                "no_servo",
                {},
                "requires a servo connection",
                False,
            ),
        )
        for case_name, overrides, pattern, with_servo in cases:
            with self.subTest(case=case_name):
                servo = (
                    create_autospec(ServoDriver, instance=True)
                    if with_servo
                    else None
                )
                flasher = StubFlasher(
                    servo, self._make_hold_reset_args(**overrides)
                )
                with self.assertRaisesRegex(ValueError, pattern):
                    flasher.run()
                if servo is not None:
                    servo.save_state.assert_not_called()
                    servo.set.assert_not_called()
                    servo.restore_state.assert_not_called()

    @patch.object(subprocess, "run", autospec=True)
    def test_run_hold_reset_dual_servo_ccd_uses_prefixed_controls(
        self, mock_subprocess_run: MagicMock
    ) -> None:
        """Holds ccd_gsc.gsc_ec_reset on dual-servo CCD without releasing it."""

        def fake_run(cmd, **_kwargs):
            if "-o" in cmd and "servo_type" in cmd:
                return subprocess.CompletedProcess(
                    cmd,
                    0,
                    stdout="servo_v4p1_with_servo_micro_and_ccd_gsc\n",
                    stderr="",
                )
            if "-o" in cmd and "active_dut_controller" in cmd:
                return subprocess.CompletedProcess(
                    cmd, 0, stdout="ccd_gsc\n", stderr=""
                )
            return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")

        mock_subprocess_run.side_effect = fake_run
        servo = ServoDriver(host="localhost", port=9999)
        servo.save_state("ec_uart_en", override_restore_val="on")
        flasher = StubFlasher(servo, self._make_hold_reset_args())

        flasher.run()

        writes = [
            arg
            for call_args in mock_subprocess_run.call_args_list
            for arg in call_args.args[0][2:]
            if ":" in arg
        ]
        self.assertEqual(
            writes,
            ["ccd_gsc.gsc_ec_reset:on", "ccd_gsc.ec_uart_en:on"],
        )


if __name__ == "__main__":
    unittest.main()
