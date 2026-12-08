#!/usr/bin/env vpython3
# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Unit tests for IteI2cFlasher and IteUartFlasher."""

from collections.abc import Callable, Mapping
import io
import subprocess
import time
from typing import Optional
import unittest
from unittest.mock import call
from unittest.mock import MagicMock
from unittest.mock import patch

from flash.ite_flasher import IteI2cFlasher
from flash.ite_flasher import IteUartFlasher
from flash.servo_utils import ServoDriver
from flash.servo_utils import ServoError


def _make_popen_proc(returncode: int = 0, stderr: bytes = b"") -> MagicMock:
    """Creates a mock Popen context manager with a byte-stream stderr."""
    proc = MagicMock()
    proc.__enter__.return_value = proc
    proc.__exit__.return_value = False
    proc.stderr = io.BytesIO(stderr)
    proc.wait.return_value = returncode
    return proc


def _make_servo_getter(
    values_by_control: Mapping[str, str],
) -> Callable[..., str]:
    """Creates a side-effect callback returning stubbed servod control values.

    Args:
        values_by_control: Mapping from servod control name to string value.

    Returns:
        A callable compatible with ``ServoDriver.get(control, default)``.
    """

    def _get(control: str, default: str = "") -> str:
        return values_by_control.get(control, default)

    return _get


class TestIteI2cFlasher(unittest.TestCase):
    """Tests for IteI2cFlasher over CCD and servo_micro."""

    def setUp(self) -> None:
        self.servo = MagicMock(spec=ServoDriver)
        self.args = MagicMock()
        self.args.board = "veluza"
        self.args.chip = "ite_i2c"
        self.args.image = "/tmp/image.bin"
        self.args.read = None
        self.args.verify = True
        self.args.no_preserve = True
        self.args.verbose = False
        self.args.dry_run = False
        self.args.usbc_charging = False
        self.flasher = IteI2cFlasher(self.servo, self.args)

    @patch("time.sleep")
    def test_prepare_and_cleanup_ccd(self, _mock_sleep: MagicMock) -> None:
        """Verify sysrst assert/deassert and ite_debugger_mode on CCD."""

        def mock_get(key: str, default: str = "") -> str:
            if key == "servo_type":
                return "servo_v4_with_ccd_cr50"
            if key == "ccd_i2c_en":
                return "Always"
            return default

        self.servo.get.side_effect = mock_get
        self.servo.has_control.return_value = True

        self.flasher.prepare_dut()

        self.servo.set.assert_has_calls(
            [
                call("gsc_uart_cmd", "sysrst assert"),
                call("gsc_i2c_ctrl", "ite_debugger_mode"),
                call("gsc_uart_cmd", "sysrst assert"),
            ]
        )

        self.flasher.cleanup_dut()
        self.servo.set.assert_any_call("gsc_uart_cmd", "sysrst deassert")

    @patch("time.sleep")
    def test_prepare_and_cleanup_usbc_charging(
        self, mock_sleep: MagicMock
    ) -> None:
        """Verifies non-PD charging setup and PD settle cleanup on servo_v4."""
        self.args.chip = "ite_i2c_usbc_charging"
        values_by_control: Mapping[str, str] = {
            "servo_type": "servo_v4p1_with_ccd_cr50",
            "ccd_i2c_en": "Always",
        }
        self.servo.get.side_effect = _make_servo_getter(values_by_control)
        self.servo.has_control.side_effect = (
            lambda control: control == "cold_reset"
        )

        self.flasher.prepare_dut()

        queried_controls = [
            call_args.args[0] for call_args in self.servo.get.call_args_list
        ]
        self.assertNotIn("active_dut_controller", queried_controls)
        self.servo.set_many.assert_called_once_with(
            [("cold_reset", "on"), ("cold_reset", "off")]
        )
        self.servo.disable_watchdogs.assert_called_once_with()
        self.servo.assert_has_calls(
            [
                call.set("cold_reset", "on"),
                call.disable_watchdogs(),
                call.set("usbc_charging", "1A5"),
                call.set("servo_v4p1_uart_cmd", "cc off"),
                call.set("servo_v4p1_uart_cmd", "cc on"),
            ]
        )
        self.servo.set.assert_has_calls(
            [
                call("cold_reset", "on"),
                call("usbc_charging", "1A5"),
                call("servo_v4p1_uart_cmd", "cc off"),
                call("servo_v4p1_uart_cmd", "cc on"),
                call("cold_reset", "off"),
                call("gsc_uart_cmd", "sysrst assert"),
                call("gsc_i2c_ctrl", "ite_debugger_mode"),
                call("gsc_uart_cmd", "sysrst assert"),
            ]
        )

        self.servo.set.reset_mock()
        self.servo.set_many.reset_mock()
        mock_sleep.reset_mock()

        self.flasher.cleanup_dut()

        # Must bounce CC while EC is held in reset, release cold_reset once,
        # and wait 3s for PD negotiation without pulsing cold_reset again.
        self.servo.set_many.assert_not_called()
        self.servo.set.assert_has_calls(
            [
                call("cold_reset", "on"),
                call("servo_pd_role", "src"),
                call("servo_v4p1_uart_cmd", "cc off"),
                call("servo_v4p1_uart_cmd", "cc on"),
                call("cold_reset", "off"),
                call("ccd_ec_boot_mode_uut", "off"),
                call("ccd_ec_boot_mode_bitbang", "off"),
                call("gsc_uart_cmd", "sysrst deassert"),
            ]
        )
        mock_sleep.assert_has_calls([call(2), call(3)])

    @patch("time.sleep")
    def test_given_single_ti50_when_prepare_then_skips_active_dut_controller(
        self, _mock_sleep: MagicMock
    ) -> None:
        """Skips active_dut_controller on single-controller Ti50 setups."""
        self.args.chip = "ite_i2c_usbc_charging"
        values_by_control: Mapping[str, str] = {
            "servo_type": "servo_v4p1_with_ccd_gsc",
            "active_dut_controller": "neither",
            "ccd_i2c_en": "Always",
        }
        self.servo.get.side_effect = _make_servo_getter(values_by_control)
        self.servo.has_control.return_value = False

        self.flasher.prepare_dut()

        queried_controls = [
            call_args.args[0] for call_args in self.servo.get.call_args_list
        ]
        self.assertNotIn("active_dut_controller", queried_controls)
        self.servo.disable_watchdogs.assert_called_once_with()

    def test_given_dual_servo_neither_when_prepare_then_raises_servo_error(
        self,
    ) -> None:
        """Raises ServoError on dual-servo setups when controller is neither."""
        values_by_control: Mapping[str, str] = {
            "servo_type": "servo_v4p1_with_servo_micro_and_ccd_gsc",
            "active_dut_controller": "neither",
        }
        self.servo.get.side_effect = _make_servo_getter(values_by_control)

        with self.assertRaisesRegex(
            ServoError, "Could not determine servo V4 active device"
        ):
            self.flasher.prepare_dut()

    @patch("time.sleep")
    def test_prepare_and_cleanup_ccd_ignores_sysrst_servo_error(
        self, _mock_sleep: MagicMock
    ) -> None:
        """Verify ServoError on gsc_uart_cmd sysrst does not abort CCD DFU."""

        def mock_get(key: str, default: str = "") -> str:
            if key == "servo_type":
                return "servo_v4_with_ccd_cr50"
            if key == "ccd_i2c_en":
                return "Always"
            return default

        def mock_set(key: str, _val: str) -> None:
            if key in ("gsc_uart_cmd", "dut_i2c_mux"):
                raise ServoError(f"{key} failed")

        self.servo.get.side_effect = mock_get
        self.servo.set.side_effect = mock_set
        self.servo.has_control.return_value = True

        self.flasher.prepare_dut()
        self.servo.set.assert_any_call("gsc_i2c_ctrl", "ite_debugger_mode")
        self.flasher.cleanup_dut()

    @patch("time.sleep")
    def test_prepare_dut_reads_enable_ite_dfu(
        self, _mock_sleep: MagicMock
    ) -> None:
        """Trigger the DFU waveform by reading enable_ite_dfu, like flash_ec."""
        self.servo.has_control.return_value = True
        for servo_type in ("servo_micro", "c2d2"):
            with self.subTest(servo_type=servo_type):
                self.servo.reset_mock()
                self.servo.get.return_value = servo_type
                self.flasher.prepare_dut()
                if servo_type == "c2d2":
                    self.servo.save_state.assert_any_call("gsc_ec_reset", "off")
                self.servo.get.assert_any_call("enable_ite_dfu")
                self.assertNotIn(
                    "enable_ite_dfu",
                    [c.args[0] for c in self.servo.set.call_args_list],
                )

    @patch("time.sleep")
    def test_prepare_dut_dry_run_skips_enable_ite_dfu(
        self, mock_sleep: MagicMock
    ) -> None:
        """Do not send the DFU waveform or wait for it in dry-run mode."""
        self.args.dry_run = True
        self.servo.get.return_value = "servo_micro"
        self.flasher.prepare_dut()
        self.assertNotIn(
            "enable_ite_dfu",
            [c.args[0] for c in self.servo.get.call_args_list],
        )
        mock_sleep.assert_not_called()

    @patch("os.path.exists", return_value=True)
    @patch("flash.ite_flasher.locate_tool", return_value="/mock/iteflash")
    @patch(
        "subprocess.Popen",
        side_effect=lambda *_a, **_kw: _make_popen_proc(),
    )
    @patch("time.sleep")
    def test_dual_servo_prefers_servo_micro(
        self,
        _mock_sleep: MagicMock,
        mock_popen: MagicMock,
        _mock_locate: MagicMock,
        _mock_exists: MagicMock,
    ) -> None:
        """Use active_dut_controller to pick servo_micro on a dual servo."""

        def mock_get(key: str, default: str = "") -> str:
            if key == "active_dut_controller":
                return "servo_micro"
            if key == "servo_type":
                return "servo_v4p1_with_servo_micro_and_ccd_cr50"
            if key == "servo_micro_serialname":
                return "SM123"
            return default

        self.servo.get.side_effect = mock_get
        self.servo.has_control.return_value = False

        self.flasher.prepare_dut()
        self.servo.get.assert_any_call("enable_ite_dfu")

        self.flasher.execute_flash()
        mock_popen.assert_called_once_with(
            [
                "/mock/iteflash",
                "--send-waveform=0",
                "--i2c-interface=usb",
                "-s",
                "SM123",
                "--erase",
                "--write=/tmp/image.bin",
            ],
            stderr=subprocess.PIPE,
            bufsize=0,
        )

    @patch("os.path.exists", return_value=True)
    @patch("flash.ite_flasher.locate_tool", return_value="/mock/iteflash")
    @patch(
        "subprocess.Popen",
        side_effect=lambda *_a, **_kw: _make_popen_proc(),
    )
    @patch("time.sleep")
    def test_dual_servo_uses_active_ccd(
        self,
        _mock_sleep: MagicMock,
        mock_popen: MagicMock,
        _mock_locate: MagicMock,
        _mock_exists: MagicMock,
    ) -> None:
        """Use CCD when it is the active controller of a dual servo."""

        def mock_get(key: str, default: str = "") -> str:
            values = {
                "active_dut_controller": "ccd_cr50",
                "servo_type": "servo_v4p1_with_servo_micro_and_ccd_cr50",
                "ccd_serialname": "CCD123",
                "ccd_i2c_en": "Always",
            }
            return values.get(key, default)

        self.servo.get.side_effect = mock_get
        self.servo.has_control.return_value = False

        self.flasher.prepare_dut()
        self.servo.set.assert_any_call("gsc_i2c_ctrl", "ite_debugger_mode")

        self.flasher.execute_flash()
        cmd = mock_popen.call_args.args[0]
        self.assertIn("CCD123", cmd)
        self.assertIn("--block-write-size=256", cmd)

    @patch("os.path.exists", return_value=True)
    @patch("flash.ite_flasher.locate_tool", return_value="/mock/iteflash")
    @patch(
        "subprocess.Popen",
        side_effect=lambda *_a, **_kw: _make_popen_proc(),
    )
    def test_execute_flash_ccd_preserve_pin_from_servod(
        self,
        mock_popen: MagicMock,
        _mock_locate: MagicMock,
        _mock_exists: MagicMock,
    ) -> None:
        """Verify --dbgr-preserve-pin is read from servod ite_dbgr_preserve_pin."""

        def make_mock_get(
            preserve_pin: str = "",
            error: Optional[Exception] = None,
        ) -> Callable[[str, str], str]:
            def mock_get(key: str, default: str = "") -> str:
                if key == "servo_type":
                    return "servo_v4_with_ccd_cr50"
                if key == "ccd_serialname":
                    return "CCD123"
                if key == "ite_dbgr_preserve_pin":
                    if error is not None:
                        raise error
                    return preserve_pin
                return default

            return mock_get

        # 1. ite_dbgr_preserve_pin returns G1 and G4
        for pin in ("G1", "G4"):
            with self.subTest(pin=pin):
                mock_popen.reset_mock()
                self.servo.get.side_effect = make_mock_get(preserve_pin=pin)
                self.servo.has_control.return_value = True

                self.flasher.execute_flash()
                cmd = mock_popen.call_args.args[0]
                self.assertIn(f"--dbgr-preserve-pin={pin}", cmd)

        # 2. Control missing, empty, error, or Problem with -> no --dbgr-preserve-pin
        for case, has_ctrl, val, err in (
            ("no_control", False, "", None),
            ("empty_val", True, "", None),
            ("problem_val", True, "Problem with ite_dbgr_preserve_pin", None),
            ("servo_error", True, "", ServoError("timeout")),
        ):
            with self.subTest(case=case):
                mock_popen.reset_mock()
                self.servo.get.side_effect = make_mock_get(
                    preserve_pin=val,
                    error=err,
                )
                self.servo.has_control.return_value = has_ctrl

                self.flasher.execute_flash()
                cmd = mock_popen.call_args.args[0]
                self.assertFalse(
                    any(arg.startswith("--dbgr-preserve-pin") for arg in cmd),
                    f"Unexpected --dbgr-preserve-pin in cmd for {case}: {cmd}",
                )

    @patch("flash.ite_flasher.parse_fmap_areas", return_value={})
    @patch("time.sleep")
    @patch("shutil.copyfile")
    @patch(
        "flash.ite_flasher.preserve_sections_with_cur_image",
        return_value=False,
    )
    @patch("os.path.exists", return_value=True)
    @patch("flash.ite_flasher.locate_tool", return_value="/mock/iteflash")
    @patch(
        "subprocess.Popen",
        side_effect=lambda *_a, **_kw: _make_popen_proc(),
    )
    def test_execute_flash_re_enters_dfu_after_preserve_read(
        self,
        mock_popen: MagicMock,
        _mock_locate: MagicMock,
        _mock_exists: MagicMock,
        _mock_preserve: MagicMock,
        _mock_copy: MagicMock,
        _mock_sleep: MagicMock,
        _mock_areas: MagicMock,
    ) -> None:
        """Verify DFU waveform is re-sent between iteflash read and write."""
        self.args.no_preserve = False

        def mock_get(key: str, default: str = "") -> str:
            if key == "servo_type":
                return "servo_v4_with_ccd_cr50"
            if key == "ccd_serialname":
                return "CCD123"
            return default

        self.servo.get.side_effect = mock_get
        self.servo.has_control.return_value = True

        self.flasher.execute_flash()
        self.assertEqual(mock_popen.call_count, 2)
        self.servo.set.assert_any_call("gsc_i2c_ctrl", "ite_debugger_mode")

    @patch(
        "flash.ite_flasher.parse_fmap_areas",
        return_value={"CBI": MagicMock()},
    )
    @patch(
        "flash.ite_flasher.get_preserve_ranges",
        return_value=[(0x5E000, 0x5F000)],
    )
    @patch("flash.ite_flasher.preserve_sections_with_cur_image")
    @patch("os.path.exists", return_value=True)
    @patch("flash.ite_flasher.locate_tool", return_value="/mock/iteflash")
    @patch(
        "subprocess.Popen",
        side_effect=lambda *_a, **_kw: _make_popen_proc(),
    )
    def test_execute_flash_skips_cbi_range_without_read(
        self,
        mock_popen: MagicMock,
        _mock_locate: MagicMock,
        _mock_exists: MagicMock,
        mock_preserve: MagicMock,
        _mock_ranges: MagicMock,
        _mock_areas: MagicMock,
    ) -> None:
        """Verify IteI2cFlasher passes --skip-range and skips reading CBI."""
        self.args.no_preserve = False

        def mock_get(key: str, default: str = "") -> str:
            if key == "servo_type":
                return "servo_v4_with_ccd_cr50"
            if key == "ccd_serialname":
                return "CCD123"
            return default

        self.servo.get.side_effect = mock_get
        self.servo.has_control.return_value = False

        self.flasher.execute_flash()

        mock_preserve.assert_not_called()
        mock_popen.assert_called_once_with(
            [
                "/mock/iteflash",
                "--send-waveform=0",
                "--i2c-interface=usb",
                "-s",
                "CCD123",
                "--block-write-size=256",
                "--skip-range=0x5e000:0x1000",
                "--erase",
                "--write=/tmp/image.bin",
            ],
            stderr=subprocess.PIPE,
            bufsize=0,
        )

    @patch("flash.ite_flasher.logger")
    @patch("sys.stderr", new_callable=io.StringIO)
    @patch("time.sleep")
    @patch("os.path.exists", return_value=True)
    @patch("flash.ite_flasher.locate_tool", return_value="/mock/iteflash")
    @patch("subprocess.Popen")
    def test_execute_flash_retries_on_chip_id_failure(
        self,
        mock_popen: MagicMock,
        _mock_locate: MagicMock,
        _mock_exists: MagicMock,
        _mock_sleep: MagicMock,
        mock_stderr: io.StringIO,
        _mock_logger: MagicMock,
    ) -> None:
        """Verifies DFU re-entry and live stderr streaming on chip ID miss."""
        err_bytes = b"Failed to get ITE chip ID.  DFU mode not enabled.\n"

        with self.subTest(controller="ccd"):
            self.servo.reset_mock()
            self.servo.get.side_effect = lambda k, default="": {
                "servo_type": "servo_v4p1_with_ccd_ti50",
                "ccd_serialname": "CCD123",
            }.get(k, default)
            self.servo.has_control.return_value = True
            mock_stderr.truncate(0)
            mock_stderr.seek(0)
            ok_proc = _make_popen_proc(0)
            ok_proc.stderr = MagicMock()
            ok_proc.stderr.read.side_effect = [b"\r| 50%", b"\r-100%\n", b""]
            mock_popen.reset_mock()
            mock_popen.side_effect = [
                _make_popen_proc(1, err_bytes),
                ok_proc,
            ]

            self.flasher.execute_flash()

            self.assertEqual(mock_popen.call_count, 2)
            self.assertEqual(
                mock_stderr.getvalue(),
                err_bytes.decode("utf-8") + "\r| 50%\r-100%\n",
            )
            self.servo.set_many.assert_called_once_with(
                [("cold_reset", "on"), ("cold_reset", "off")]
            )
            self.servo.set.assert_has_calls(
                [
                    call("gsc_i2c_ctrl", "ite_debugger_mode"),
                    call("gsc_uart_cmd", "sysrst assert"),
                ]
            )

        with self.subTest(controller="c2d2"):
            self.servo.reset_mock()
            self.servo.get.side_effect = lambda k, default="": {
                "servo_type": "c2d2",
                "c2d2_serialname": "C2D2123",
            }.get(k, default)
            self.servo.has_control.return_value = True
            mock_stderr.truncate(0)
            mock_stderr.seek(0)
            mock_popen.reset_mock()
            mock_popen.side_effect = [
                _make_popen_proc(1, err_bytes),
                _make_popen_proc(0, b"warning\n"),
            ]

            self.flasher.execute_flash()

            self.assertEqual(mock_popen.call_count, 2)
            self.assertEqual(
                mock_stderr.getvalue(),
                err_bytes.decode("utf-8") + "warning\n",
            )
            self.servo.set.assert_has_calls(
                [
                    call("gsc_ec_reset", "on"),
                    call("gsc_ec_reset", "off"),
                    call("gsc_idle_level", "active"),
                ]
            )
            self.servo.get.assert_any_call("enable_ite_dfu")

    @patch("sys.stderr", new_callable=io.StringIO)
    @patch("time.sleep")
    @patch("os.path.exists", return_value=True)
    @patch("flash.ite_flasher.locate_tool", return_value="/mock/iteflash")
    @patch("subprocess.Popen")
    def test_execute_flash_does_not_retry_non_chip_id_error(
        self,
        mock_popen: MagicMock,
        _mock_locate: MagicMock,
        _mock_exists: MagicMock,
        _mock_sleep: MagicMock,
        mock_stderr: io.StringIO,
    ) -> None:
        """Verifies mid-flash errors raise immediately without DFU retry."""
        self.servo.get.return_value = "servo_v4p1_with_ccd_ti50"
        mock_popen.return_value = _make_popen_proc(
            1, b"Flash page write failed\n"
        )

        with self.assertRaises(subprocess.CalledProcessError) as ctx:
            self.flasher.execute_flash()

        self.assertEqual(ctx.exception.stderr, "Flash page write failed\n")
        self.assertEqual(mock_stderr.getvalue(), "Flash page write failed\n")
        self.assertEqual(mock_popen.call_count, 1)
        self.assertNotIn(
            call("gsc_i2c_ctrl", "ite_debugger_mode"),
            self.servo.set.call_args_list,
        )

    @patch("flash.ite_flasher.logger")
    @patch("sys.stderr", new_callable=io.StringIO)
    @patch("time.sleep")
    @patch("os.path.exists", return_value=True)
    @patch("flash.ite_flasher.locate_tool", return_value="/mock/iteflash")
    @patch("subprocess.Popen")
    def test_execute_flash_raises_after_max_dfu_attempts(
        self,
        mock_popen: MagicMock,
        _mock_locate: MagicMock,
        _mock_exists: MagicMock,
        _mock_sleep: MagicMock,
        _mock_stderr: io.StringIO,
        _mock_logger: MagicMock,
    ) -> None:
        """Verifies persistent chip ID errors stop after MAX_DFU_ATTEMPTS."""
        self.servo.get.return_value = "servo_v4p1_with_ccd_ti50"
        self.servo.has_control.return_value = True
        mock_popen.side_effect = lambda *_a, **_kw: _make_popen_proc(
            1, b"Failed to get ITE chip ID.\n"
        )

        with self.assertRaises(subprocess.CalledProcessError):
            self.flasher.execute_flash()

        self.assertEqual(mock_popen.call_count, IteI2cFlasher.MAX_DFU_ATTEMPTS)
        self.assertEqual(
            self.servo.set_many.call_count, IteI2cFlasher.MAX_DFU_ATTEMPTS - 1
        )

    @patch("flash.ite_flasher.logger")
    @patch("sys.stderr", new_callable=io.StringIO)
    @patch("time.sleep")
    @patch("flash.ite_flasher.locate_tool", return_value="/mock/iteflash")
    @patch("subprocess.Popen")
    def test_execute_flash_read(
        self,
        mock_popen: MagicMock,
        _mock_locate: MagicMock,
        _mock_sleep: MagicMock,
        _mock_stderr: io.StringIO,
        _mock_logger: MagicMock,
    ) -> None:
        """Verifies --read invokes _run_iteflash and retries chip ID misses."""
        self.args.read = "/tmp/read.bin"
        self.servo.get.return_value = "servo_v4p1_with_ccd_ti50"
        self.servo.has_control.return_value = True
        mock_popen.side_effect = [
            _make_popen_proc(1, b"Failed to get ITE chip ID.\n"),
            _make_popen_proc(0),
        ]

        self.flasher.execute_flash()

        self.assertEqual(mock_popen.call_count, 2)
        self.assertIn("--read=/tmp/read.bin", mock_popen.call_args.args[0])
        self.assertEqual(
            mock_popen.call_args.kwargs,
            {"stderr": subprocess.PIPE, "bufsize": 0},
        )

    @patch.object(time, "sleep", autospec=True)
    def test_run_hold_reset_ccd(self, _mock_sleep: MagicMock) -> None:
        """Holds gsc_ec_reset on CCD and skips reset release during restore."""
        self.args.hold_reset = True
        self.args.try_apshutdown = False
        self.servo.get.side_effect = _make_servo_getter(
            {
                "servo_type": "servo_v4p1_with_ccd_ti50",
                "ccd_i2c_en": "Always",
            }
        )
        self.servo.has_control.side_effect = lambda ctrl: ctrl in (
            "gsc_ec_reset",
            "cold_reset",
        )

        with patch.object(
            self.flasher, "execute_flash", autospec=True
        ) as mock_execute:
            self.flasher.run()

        mock_execute.assert_called_once_with()
        gsc_reset_idx = self.servo.set.call_args_list.index(
            call("gsc_ec_reset", "on")
        )
        sysrst_deassert_idx = self.servo.set.call_args_list.index(
            call("gsc_uart_cmd", "sysrst deassert")
        )
        self.assertLess(gsc_reset_idx, sysrst_deassert_idx)
        self.assertNotIn(
            call("gsc_ec_reset", "off"), self.servo.set.call_args_list
        )
        self.servo.restore_state.assert_called_once_with(
            skip_controls=frozenset({"cold_reset", "gsc_ec_reset"})
        )

    @patch.object(time, "sleep", autospec=True)
    def test_run_hold_reset_c2d2(self, _mock_sleep: MagicMock) -> None:
        """Holds gsc_ec_reset on C2D2 while allowing other controls to restore."""
        self.args.hold_reset = True
        self.args.try_apshutdown = False
        self.servo.get.side_effect = _make_servo_getter(
            {"servo_type": "servo_v4p1_with_c2d2"}
        )
        self.servo.has_control.return_value = True

        with patch.object(
            self.flasher, "execute_flash", autospec=True
        ) as mock_execute:
            self.flasher.run()

        mock_execute.assert_called_once_with()
        self.assertEqual(
            self.servo.set.call_args_list[-1],
            call("gsc_ec_reset", "on"),
        )
        self.servo.restore_state.assert_called_once_with(
            skip_controls=frozenset({"gsc_ec_reset"})
        )


class TestIteUartFlasher(unittest.TestCase):
    """Tests for IteUartFlasher."""

    def setUp(self) -> None:
        self.servo = MagicMock(spec=ServoDriver)
        self.args = MagicMock()
        self.args.board = "testboard"
        self.args.chip = "ite_uart"
        self.args.image = "/tmp/image.bin"
        self.args.dry_run = False
        self.args.baud = None
        self.args.read = None
        self.args.verify = True
        self.args.no_preserve = True
        self.args.bitbang = False
        self.flasher = IteUartFlasher(self.servo, self.args)

    @patch("time.sleep")
    def test_prepare_dut_with_ccd(self, _mock_sleep: MagicMock) -> None:
        """Verify sysrst assert and CCD UART UUT boot0 sequence on CCD."""

        def mock_get(key: str, default: str = "") -> str:
            if key == "servo_type":
                return "ccd_cr50"
            return default

        self.servo.get.side_effect = mock_get

        self.flasher.prepare_dut()

        self.servo.set.assert_has_calls(
            [
                call("gsc_uart_cmd", "sysrst assert"),
                call("cold_reset", "on"),
                call("ccd_ec_boot_mode_uut", "on"),
                call("cold_reset", "on"),
                call("cold_reset", "off"),
                call("ccd_ec_boot_mode_uut", "off"),
            ]
        )
        self.assertNotIn(
            call("gsc_i2c_ctrl", "ite_debugger_mode"),
            self.servo.set.call_args_list,
        )
        self.servo.set.assert_any_call("ec_uart_parity", "even")

    @patch("time.sleep")
    def test_prepare_dut(self, _mock_sleep: MagicMock) -> None:
        """Verify boot0 pulse, cold_reset pulse, and parity on non-CCD servo."""

        def mock_get(key: str, default: str = "") -> str:
            if key == "servo_type":
                return "servo_v4"
            return default

        self.servo.get.side_effect = mock_get

        self.flasher.prepare_dut()
        self.servo.set.assert_any_call("ec_boot_mode", "on")
        self.servo.set.assert_any_call("ec_boot_mode", "off")
        self.servo.set.assert_any_call("ec_uart_en", "on")
        self.servo.save_state.assert_any_call("ec_ec3po_interp_connect")
        self.servo.set.assert_any_call("ec_ec3po_interp_connect", "off")
        self.servo.set.assert_any_call("ec_uart_parity", "even")

    @patch("time.sleep")
    def test_prepare_dut_with_baud_override(
        self, _mock_sleep: MagicMock
    ) -> None:
        """Verify custom ec_uart_baudrate configuration."""
        self.args.baud = 57600
        self.servo.get.return_value = "servo_v4"
        self.flasher.prepare_dut()
        self.servo.set.assert_any_call("ec_uart_baudrate", "57600")

    @patch("os.path.exists", return_value=True)
    @patch("flash.ite_flasher.locate_tool")
    @patch("subprocess.run")
    def test_execute_flash(
        self,
        mock_run: MagicMock,
        mock_locate: MagicMock,
        _mock_exists: MagicMock,
    ) -> None:
        """Verify itecomdbgr invocation."""
        self.servo.get.return_value = "/dev/pts/1"
        mock_locate.return_value = "/mock/itecomdbgr"
        self.flasher.execute_flash()
        mock_run.assert_called_once_with(
            [
                "/mock/itecomdbgr",
                "-d",
                "/dev/pts/1",
                "-b",
                "115200",
                "-f",
                "/tmp/image.bin",
            ],
            check=True,
        )

    @patch(
        "flash.ite_flasher.parse_fmap_areas",
        return_value={"CBI": MagicMock()},
    )
    @patch(
        "flash.ite_flasher.get_preserve_ranges",
        return_value=[(0x5E000, 0x5F000)],
    )
    @patch("flash.ite_flasher.preserve_sections_with_cur_image")
    @patch("os.path.exists", return_value=True)
    @patch("flash.ite_flasher.locate_tool", return_value="/mock/itecomdbgr")
    @patch("subprocess.run")
    def test_execute_flash_skips_cbi_range_without_read(
        self,
        mock_run: MagicMock,
        _mock_locate: MagicMock,
        _mock_exists: MagicMock,
        mock_preserve: MagicMock,
        _mock_ranges: MagicMock,
        _mock_areas: MagicMock,
    ) -> None:
        """Verify IteUartFlasher passes -S start size and skips reading CBI."""
        self.args.no_preserve = False
        self.servo.get.return_value = "/dev/pts/1"
        self.flasher.execute_flash()

        mock_preserve.assert_not_called()
        mock_run.assert_called_once_with(
            [
                "/mock/itecomdbgr",
                "-d",
                "/dev/pts/1",
                "-b",
                "115200",
                "-S",
                "0x5e000",
                "0x1000",
                "-f",
                "/tmp/image.bin",
            ],
            check=True,
        )

    @patch("flash.ite_flasher.parse_fmap_areas", return_value={})
    @patch("time.sleep")
    @patch("shutil.copyfile")
    @patch(
        "flash.ite_flasher.preserve_sections_with_cur_image",
        return_value=False,
    )
    @patch("os.path.exists", return_value=True)
    @patch("flash.ite_flasher.locate_tool", return_value="/mock/itecomdbgr")
    @patch("subprocess.run")
    def test_execute_flash_re_enters_boot0_after_preserve_read(
        self,
        mock_run: MagicMock,
        _mock_locate: MagicMock,
        _mock_exists: MagicMock,
        _mock_preserve: MagicMock,
        _mock_copy: MagicMock,
        _mock_sleep: MagicMock,
        _mock_areas: MagicMock,
    ) -> None:
        """Verify UART boot0 mode is re-entered after fallback itecomdbgr -r."""
        self.args.no_preserve = False

        def mock_get(key: str, default: str = "") -> str:
            if key == "servo_type":
                return "ccd_cr50"
            if key == "raw_ec_uart_pty":
                return "/dev/pts/1"
            return default

        self.servo.get.side_effect = mock_get

        self.flasher.execute_flash()

        self.assertEqual(mock_run.call_count, 2)
        self.servo.set.assert_has_calls(
            [
                call("cold_reset", "on"),
                call("ccd_ec_boot_mode_uut", "on"),
                call("cold_reset", "on"),
                call("cold_reset", "off"),
                call("ccd_ec_boot_mode_uut", "off"),
            ]
        )

    def test_cleanup_dut_with_ccd(self) -> None:
        """Verify boot0/bitbang off, gsc_ec_reset pulse, and sysrst deassert on CCD."""

        def mock_get(key: str, default: str = "") -> str:
            if key == "servo_type":
                return "ccd_cr50"
            return default

        self.servo.get.side_effect = mock_get

        self.flasher.cleanup_dut()
        self.servo.set.assert_has_calls(
            [
                call("gsc_ec_reset", "off"),
                call("ccd_ec_boot_mode_uut", "off"),
                call("ccd_ec_boot_mode_bitbang", "off"),
                call("gsc_ec_reset", "on"),
                call("gsc_ec_reset", "off"),
                call("gsc_uart_cmd", "sysrst deassert"),
            ]
        )
        self.assertNotIn(
            "cold_reset", [c.args[0] for c in self.servo.set.call_args_list]
        )

    def test_cleanup_dut(self) -> None:
        """Verify cold_reset pulse on non-CCD cleanup."""

        def mock_get(key: str, default: str = "") -> str:
            if key == "servo_type":
                return "servo_v4"
            return default

        self.servo.get.side_effect = mock_get

        self.flasher.cleanup_dut()
        self.servo.set_many.assert_called_once_with(
            [("cold_reset", "on"), ("cold_reset", "off")]
        )

    def test_cleanup_dut_with_c2d2(self) -> None:
        """Verify gsc_ec_reset pulse on C2D2 cleanup."""

        def mock_get(key: str, default: str = "") -> str:
            if key == "active_dut_controller":
                return "c2d2"
            return default

        self.servo.get.side_effect = mock_get

        self.flasher.cleanup_dut()
        self.servo.set_many.assert_called_once_with(
            [("gsc_ec_reset", "on"), ("gsc_ec_reset", "off")]
        )

    @patch.object(time, "sleep", autospec=True)
    def test_run_hold_reset_ccd(self, _mock_sleep: MagicMock) -> None:
        """Holds gsc_ec_reset on CCD and skips post-flash reset release."""
        self.args.hold_reset = True
        self.args.try_apshutdown = False
        self.args.usbc_charging = False
        self.servo.get.side_effect = _make_servo_getter(
            {"servo_type": "servo_v4p1_with_ccd_ti50"}
        )
        self.servo.has_control.return_value = True

        with patch.object(
            self.flasher, "execute_flash", autospec=True
        ) as mock_execute:
            self.flasher.run()

        mock_execute.assert_called_once_with()
        gsc_reset_idx = self.servo.set.call_args_list.index(
            call("gsc_ec_reset", "on")
        )
        post_hold_sets = self.servo.set.call_args_list[gsc_reset_idx:]
        self.assertEqual(
            post_hold_sets,
            [
                call("gsc_ec_reset", "on"),
                call("ccd_ec_boot_mode_uut", "off"),
                call("ccd_ec_boot_mode_bitbang", "off"),
                call("gsc_uart_cmd", "sysrst deassert"),
            ],
        )
        self.servo.restore_state.assert_called_once_with(
            skip_controls=frozenset({"cold_reset", "gsc_ec_reset"})
        )

    @patch.object(time, "sleep", autospec=True)
    def test_run_hold_reset_c2d2_and_servo_micro(
        self, _mock_sleep: MagicMock
    ) -> None:
        """Skips post-flash reset pulse on C2D2 and servo_micro."""
        cases = (
            ("servo_v4p1_with_c2d2", "gsc_ec_reset"),
            ("servo_v4_with_servo_micro", "cold_reset"),
        )
        for servo_type, expected_ctrl in cases:
            with self.subTest(servo_type=servo_type):
                self.servo.reset_mock()
                self.args.hold_reset = True
                self.args.try_apshutdown = False
                self.args.usbc_charging = False
                self.servo.get.side_effect = _make_servo_getter(
                    {"servo_type": servo_type}
                )
                self.servo.has_control.return_value = True

                with patch.object(
                    self.flasher, "execute_flash", autospec=True
                ) as mock_execute:
                    self.flasher.run()

                mock_execute.assert_called_once_with()
                # Only prepare_dut's _enter_uart_boot0() calls set_many.
                self.assertEqual(self.servo.set_many.call_count, 1)
                self.assertEqual(
                    self.servo.set.call_args_list[-1],
                    call(expected_ctrl, "on"),
                )
                self.servo.restore_state.assert_called_once_with(
                    skip_controls=frozenset({expected_ctrl})
                )


if __name__ == "__main__":
    unittest.main()
