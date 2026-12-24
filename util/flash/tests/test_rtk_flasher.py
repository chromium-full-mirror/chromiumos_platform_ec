#!/usr/bin/env vpython3
# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Unit tests for RtkFlasher."""

import time
import unittest
from unittest.mock import call
from unittest.mock import MagicMock
from unittest.mock import mock_open
from unittest.mock import patch

from flash.rtk_flasher import RtkFlasher
from flash.servo_utils import ServoDriver
from flash.servo_utils import ServoError


def _open_same_bytes(*_args, **_kwargs) -> MagicMock:
    """Return a fresh file handle so the image and read-back match."""
    return mock_open(read_data=b"\xaa" * 16)()


class TestRtkFlasher(unittest.TestCase):
    """Tests for RtkFlasher UART preparation and rtkupdate execution."""

    def setUp(self) -> None:
        self.servo = MagicMock(spec=ServoDriver)
        self.args = MagicMock()
        self.args.board = "testboard"
        self.args.image = "/tmp/ec.bin"
        self.args.read = None
        self.args.verify = False
        self.args.no_preserve = True
        self.args.ro = False
        self.args.rw = False
        self.args.dry_run = False
        self.flasher = RtkFlasher(self.servo, self.args)

    @patch("time.sleep")
    def test_prepare_and_cleanup(self, _mock_sleep: MagicMock) -> None:
        """Verify ec_boot_mode and cold_reset sequence on prepare/cleanup."""
        self.flasher.prepare_dut()
        self.servo.set.assert_any_call("ec_boot_mode", "on")
        self.servo.set.assert_any_call("ec_boot_mode", "off")
        self.servo.save_state.assert_any_call("ec_uart_baudrate")
        self.servo.save_state.assert_any_call("ec_uart_parity")
        self.servo.set.assert_any_call("ec_uart_baudrate", "115200")
        self.servo.set.assert_any_call("ec_uart_parity", "none")
        self.flasher.cleanup_dut()
        self.servo.restore_state.assert_called_once()
        self.servo.set_many.assert_called_with(
            [("cold_reset", "on"), ("cold_reset", "off")]
        )

    @patch("os.path.isfile", return_value=True)
    @patch("flash.rtk_flasher.locate_tool", return_value="/mock/rtkupdate")
    @patch("subprocess.run")
    def test_execute_flash_read(
        self,
        mock_run: MagicMock,
        _mock_locate: MagicMock,
        _mock_isfile: MagicMock,
    ) -> None:
        """Read the whole RTK flash with --read."""
        self.args.read = "/tmp/read.bin"
        self.servo.get.return_value = "/dev/pts/6"
        self.flasher.execute_flash()
        mock_run.assert_called_with(
            [
                "/mock/rtkupdate",
                "--method=read_bin",
                "--spi_start=0x00000000",
                "--file=/tmp/read.bin",
                "--uart_device=/dev/pts/6",
                "--bin_length=0x100000",
            ],
            check=True,
        )

    @patch(
        "flash.rtk_flasher.resolve_image_writable_ranges",
        return_value=({}, 0, []),
    )
    @patch(
        "flash.rtk_flasher.preserve_sections_with_cur_image",
        return_value=False,
    )
    @patch("flash.rtk_flasher.shutil.copyfile")
    @patch(
        "flash.rtk_flasher.open",
        side_effect=_open_same_bytes,
        create=True,
    )
    @patch("os.path.getsize", return_value=0x80000)
    @patch("os.path.isfile", return_value=True)
    @patch("os.path.exists", return_value=True)
    @patch("flash.rtk_flasher.locate_tool", return_value="/mock/rtkupdate")
    @patch("subprocess.run")
    def test_execute_flash_reads_back_image_size(
        self,
        mock_run: MagicMock,
        _mock_locate: MagicMock,
        _mock_exists: MagicMock,
        _mock_isfile: MagicMock,
        _mock_getsize: MagicMock,
        _mock_file: MagicMock,
        _mock_copy: MagicMock,
        _mock_preserve: MagicMock,
        _mock_resolve: MagicMock,
    ) -> None:
        """Read back only the image size when preserving and verifying."""
        self.args.no_preserve = False
        self.args.verify = True
        self.servo.get.return_value = "/dev/pts/6"
        self.flasher.execute_flash()
        read_cmds = [
            c.args[0]
            for c in mock_run.call_args_list
            if "--method=read_bin" in c.args[0]
        ]
        self.assertEqual(len(read_cmds), 2)
        for cmd in read_cmds:
            self.assertIn("--bin_length=0x80000", cmd)

    @patch("os.path.getsize", return_value=0x80000)
    @patch("os.path.isfile", return_value=True)
    @patch("os.path.exists", return_value=True)
    @patch("flash.rtk_flasher.locate_tool", return_value="/mock/rtkupdate")
    @patch("subprocess.run")
    def test_execute_flash_write(
        self,
        mock_run: MagicMock,
        _mock_locate: MagicMock,
        _mock_exists: MagicMock,
        _mock_isfile: MagicMock,
        _mock_getsize: MagicMock,
    ) -> None:
        """Verify rtkupdate wp, frame, and flash command invocations."""
        self.servo.get.return_value = "/dev/pts/6"
        self.flasher.execute_flash()
        mock_run.assert_has_calls(
            [
                call(
                    [
                        "/mock/rtkupdate",
                        "--method=wp",
                        "--protect=0",
                        "--uart_device=/dev/pts/6",
                    ],
                    check=True,
                ),
                call(
                    [
                        "/mock/rtkupdate",
                        "--method=frame",
                        "--file=/tmp/rts5915_flash_upload.bin",
                        "--uart_device=/dev/pts/6",
                    ],
                    check=True,
                ),
                call(
                    [
                        "/mock/rtkupdate",
                        "--method=flash",
                        "--spi_start=0x00000000",
                        "--file=/tmp/ec.bin",
                        "--uart_device=/dev/pts/6",
                    ],
                    check=True,
                ),
            ]
        )

    @patch(
        "flash.rtk_flasher.resolve_image_writable_ranges",
        return_value=(
            {"CBI": MagicMock(offset=0x50000, size=0x1000)},
            0x100000,
            [(0, 0x50000), (0x51000, 0x100000)],
        ),
    )
    @patch("flash.rtk_flasher.preserve_sections_with_cur_image")
    @patch("os.path.getsize", return_value=0x100000)
    @patch("os.path.isfile", return_value=True)
    @patch("os.path.exists", return_value=True)
    @patch("flash.rtk_flasher.locate_tool", return_value="/mock/rtkupdate")
    @patch("subprocess.run")
    def test_execute_flash_write_skips_cbi_via_slices(
        self,
        mock_run: MagicMock,
        _mock_locate: MagicMock,
        _mock_exists: MagicMock,
        _mock_isfile: MagicMock,
        _mock_getsize: MagicMock,
        mock_preserve: MagicMock,
        _mock_resolve: MagicMock,
    ) -> None:
        """Verify RtkFlasher writes slices around CBI without reading it."""
        self.args.no_preserve = False
        self.servo.get.return_value = "/dev/pts/6"
        with patch("builtins.open", mock_open(read_data=b"\xff")):
            self.flasher.execute_flash()

        mock_preserve.assert_not_called()
        flash_calls = [
            c.args[0]
            for c in mock_run.call_args_list
            if "--method=flash" in c.args[0]
        ]
        self.assertEqual(len(flash_calls), 2)
        self.assertIn("--spi_start=0x00000000", flash_calls[0])
        self.assertIn("--spi_start=0x00051000", flash_calls[1])

    @patch(
        "flash.rtk_flasher.resolve_image_writable_ranges",
        return_value=(
            {"EC_RO": MagicMock(offset=0, size=0x80000)},
            0x100000,
            [(0, 0x100000)],
        ),
    )
    @patch("os.path.getsize", return_value=0x100000)
    @patch("os.path.isfile", return_value=True)
    @patch("os.path.exists", return_value=True)
    @patch("flash.rtk_flasher.locate_tool", return_value="/mock/rtkupdate")
    @patch("subprocess.run")
    def test_execute_flash_writes_whole_image_when_nothing_to_skip(
        self,
        mock_run: MagicMock,
        _mock_locate: MagicMock,
        _mock_exists: MagicMock,
        _mock_isfile: MagicMock,
        _mock_getsize: MagicMock,
        _mock_resolve: MagicMock,
    ) -> None:
        """Write the whole image if it has an FMAP but nothing to skip."""
        self.args.no_preserve = False
        self.servo.get.return_value = "/dev/pts/6"
        self.flasher.execute_flash()

        flash_calls = [
            c.args[0]
            for c in mock_run.call_args_list
            if "--method=flash" in c.args[0]
        ]
        self.assertEqual(
            flash_calls,
            [
                [
                    "/mock/rtkupdate",
                    "--method=flash",
                    "--spi_start=0x00000000",
                    "--file=/tmp/ec.bin",
                    "--uart_device=/dev/pts/6",
                ]
            ],
        )

    @patch.object(time, "sleep", autospec=True)
    def test_run_hold_reset_ccd(self, _mock_sleep: MagicMock) -> None:
        """Holds gsc_ec_reset on CCD and skips the post-flash reset pulse."""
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
        self.servo.set.assert_any_call("gsc_ec_reset", "on")
        # Only prepare_dut's bootloader entry pulses cold_reset; cleanup does not.
        self.assertEqual(self.servo.set_many.call_count, 1)
        expected_restore = call(
            skip_controls=frozenset({"cold_reset", "gsc_ec_reset"})
        )
        self.assertEqual(
            self.servo.restore_state.call_args_list,
            [expected_restore, expected_restore],
        )

    @patch("time.sleep")
    def test_prepare_disables_ec_watchdog_before_boot_mode(
        self, _mock_sleep: MagicMock
    ) -> None:
        """Disables ec_watchdog before ec_boot_mode and ec3po disconnect."""
        self.servo.has_control.side_effect = lambda ctrl: ctrl == "ec_watchdog"
        self.flasher.prepare_dut()
        set_calls = self.servo.set.call_args_list
        wdt_idx = set_calls.index(call("ec_watchdog", "off"))
        boot_idx = set_calls.index(call("ec_boot_mode", "on"))
        interp_idx = set_calls.index(call("ec_ec3po_interp_connect", "off"))
        self.assertLess(wdt_idx, boot_idx)
        self.assertLess(wdt_idx, interp_idx)

    @patch("time.sleep")
    def test_prepare_skips_or_tolerates_ec_watchdog_errors(
        self, _mock_sleep: MagicMock
    ) -> None:
        """Skips ec_watchdog when unsupported and tolerates ServoError."""
        self.servo.has_control.return_value = False
        self.flasher.prepare_dut()
        self.assertNotIn(
            call("ec_watchdog", "off"), self.servo.set.call_args_list
        )

        self.servo.reset_mock()
        self.servo.has_control.return_value = True

        def _fail_watchdog(ctrl: str, _val: str) -> None:
            if ctrl == "ec_watchdog":
                raise ServoError("watchdog busy")

        self.servo.set.side_effect = _fail_watchdog
        with self.assertLogs("flash.rtk_flasher", level="WARNING") as logs:
            self.flasher.prepare_dut()
        self.assertTrue(
            any("watchdog busy" in msg for msg in logs.output), logs.output
        )
        self.servo.set.assert_any_call("ec_boot_mode", "on")


if __name__ == "__main__":
    unittest.main()
