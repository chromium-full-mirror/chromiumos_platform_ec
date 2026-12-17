#!/usr/bin/env vpython3
# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Unit tests for FlashromFlasher."""

from collections.abc import Mapping
import pathlib
import re
import subprocess
import tempfile
import unittest
from unittest.mock import call
from unittest.mock import MagicMock
from unittest.mock import mock_open
from unittest.mock import patch

from flash import flashrom_flasher
from flash.flashrom_flasher import FlashromFlasher
from flash.helpers import FmapArea
from flash.npcx_flasher import NpcxSpiFlasher
from flash.servo_utils import ServoDriver
from flash.servo_utils import ServoError


class TestFlashromFlasher(unittest.TestCase):
    """Tests for FlashromFlasher SPI preparation and execution."""

    def setUp(self) -> None:
        self.servo = MagicMock()
        self.servo.get.return_value = ""
        self.args = MagicMock()
        self.args.dry_run = False
        self.args.raiden = False
        self.args.no_preserve = False
        self.args.ro = False
        self.args.rw = False
        self.flasher = FlashromFlasher(self.servo, self.args)

    def test_on_servov3(self) -> None:
        """Verify servo_v3 detection."""
        self.servo.get.return_value = "servo_v3"
        self.assertTrue(self.flasher.on_servov3())
        self.servo.get.return_value = "servo_v4"
        self.assertFalse(self.flasher.on_servov3())
        self.flasher.servo = None
        self.assertFalse(self.flasher.on_servov3())

    def test_on_raiden(self) -> None:
        """Verify Raiden SPI programmer detection."""
        self.flasher.servo = self.servo
        self.servo.get.return_value = "servo_v4"
        self.assertTrue(self.flasher.on_raiden())
        self.servo.get.return_value = "ccd"
        self.assertTrue(self.flasher.on_raiden())
        self.servo.get.return_value = "servo_micro"
        self.assertTrue(self.flasher.on_raiden())
        self.servo.get.return_value = "c2d2"
        self.assertTrue(self.flasher.on_raiden())
        self.servo.get.return_value = "other"
        self.args.raiden = True
        self.assertTrue(self.flasher.on_raiden())
        self.args.raiden = False
        self.assertFalse(self.flasher.on_raiden())
        self.flasher.servo = None
        self.args.raiden = False
        self.assertFalse(self.flasher.on_raiden())

    def test_prepare_dut_coral_and_reef(self) -> None:
        """Verify pp1800 vref selection for coral and reef."""
        for board in ("coral", "reef"):
            self.servo.reset_mock()
            self.args.board = board
            self.flasher.prepare_dut()
            self.servo.set.assert_any_call("spi1_vref", "pp1800")

    @patch("time.sleep")
    def test_prepare_dut_ite_spi(self, _mock_sleep: MagicMock) -> None:
        """Verify fw_up strap sequence and pp1800 setup for ite_spi."""
        self.args.chip = "ite_spi"
        self.flasher.prepare_dut()
        self.servo.set.assert_any_call("spi1_vref", "pp1800")
        self.servo.set.assert_any_call("fw_up", "on")
        self.servo.set.assert_any_call("fw_up", "off")

    @patch("time.sleep")
    def test_prepare_dut_npcx_int_spi(self, _mock_sleep: MagicMock) -> None:
        """Verify fw_up setup for npcx_int_spi."""
        self.args.chip = "npcx_int_spi"
        self.flasher.prepare_dut()
        self.servo.set.assert_any_call("fw_up", "on")
        self.servo.set.assert_any_call("cold_reset", "on")
        self.servo.set.assert_any_call("cold_reset", "off")

    def test_prepare_dut_npcx_spi(self) -> None:
        """Verify dev_mode setup for npcx_spi."""
        self.args.chip = "npcx_spi"
        self.flasher.prepare_dut()
        self.servo.set.assert_any_call("dev_mode", "on")

    def test_prepare_dut_other(self) -> None:
        """Verify cold_reset assertion for generic SPI chips."""
        self.args.chip = "other"
        self.args.board = "other"
        self.flasher.prepare_dut()
        self.servo.set.assert_any_call("cold_reset", "on")

    @patch.object(FlashromFlasher, "execute_flash")
    @patch("flash.servo_utils.subprocess.run")
    def test_run_releases_cold_reset(
        self, mock_run: MagicMock, _mock_execute: MagicMock
    ) -> None:
        """Verify SPI controls are restored before the EC is reset."""
        mock_run.return_value = subprocess.CompletedProcess(
            [], 0, stdout="off\n", stderr=""
        )
        self.args.chip = "other"
        self.args.board = "other"
        self.args.read = None
        self.args.try_apshutdown = False
        FlashromFlasher(ServoDriver(), self.args).run()
        controls = [
            arg for c in mock_run.call_args_list for arg in c.args[0][2:]
        ]
        self.assertEqual(
            controls[-6:],
            [
                "cold_reset:on",
                "spi1_buf_en:off",
                "spi1_vref:off",
                "cold_reset:off",
                "cold_reset:on",
                "cold_reset:off",
            ],
        )

    def test_prepare_dut_exceptions(self) -> None:
        """Verify ServoError on optional SPI vref/buffer controls is ignored."""
        self.args.chip = "other"

        def mock_set(key: str, _val: str) -> None:
            if "vref" in key:
                raise ServoError("failed")

        self.servo.set.side_effect = mock_set
        self.flasher.prepare_dut()

    def test_cleanup_dut(self) -> None:
        """Verify cleanup_dut restores servo state, then resets the EC."""
        self.flasher.cleanup_dut()
        self.assertEqual(
            self.servo.method_calls,
            [
                call.restore_state(),
                call.set_many([("cold_reset", "on"), ("cold_reset", "off")]),
            ],
        )
        self.flasher.servo = None
        self.flasher.cleanup_dut()

    @patch("flash.flashrom_flasher.locate_tool")
    @patch("os.path.exists")
    def test_execute_flash_no_read_no_image(
        self, mock_exists: MagicMock, _mock_locate: MagicMock
    ) -> None:
        """Raise FileNotFoundError when image does not exist."""
        self.args.read = None
        self.args.image = "nonexistent.bin"
        mock_exists.return_value = False
        with self.assertRaises(FileNotFoundError):
            self.flasher.execute_flash()

    @patch("flash.flashrom_flasher.locate_tool")
    @patch("subprocess.run")
    def test_execute_flash_read(
        self, mock_run: MagicMock, mock_locate: MagicMock
    ) -> None:
        """Verify flashrom read invocation on servo_v3."""
        mock_locate.return_value = "flashrom"
        self.args.read = "read.bin"
        self.args.image = None
        self.servo.get.return_value = "servo_v3"
        self.flasher.execute_flash()
        mock_run.assert_called_once_with(
            [
                "sudo",
                "timeout",
                "-k",
                "10",
                "600",
                "flashrom",
                "--programmer=linux_spi",
                "-r",
                "read.bin",
            ],
            check=True,
        )

    @patch("flash.flashrom_flasher.locate_tool")
    @patch("subprocess.run")
    @patch("subprocess.check_output")
    @patch("os.path.getsize")
    @patch("os.path.exists")
    @patch("tempfile.TemporaryDirectory")
    @patch("builtins.open", new_callable=mock_open, read_data=b"testdata")
    @patch("flash.flashrom_flasher.preserve_sections_with_cur_image")
    def test_execute_flash_write_servov3(
        self,
        _mock_preserve: MagicMock,
        mock_file: MagicMock,
        mock_tmp: MagicMock,
        mock_exists: MagicMock,
        mock_getsize: MagicMock,
        mock_check_output: MagicMock,
        mock_run: MagicMock,
        mock_locate: MagicMock,
    ) -> None:
        """Verify size parsing around banner/warning lines and FF padding."""
        mock_locate.return_value = "flashrom"
        mock_exists.return_value = True
        self.args.read = None
        self.args.image = "image.bin"
        self.args.chip = "npcx_int_spi"
        self.args.no_preserve = False
        self.servo.get.return_value = "servo_v3"

        mock_getsize.return_value = 8
        mock_check_output.return_value = "banner\n1\n16\nWARNING: trailing\n"

        mock_tmp_instance = MagicMock()
        mock_tmp_instance.__enter__.return_value = "/tmp/dir"
        mock_tmp.return_value = mock_tmp_instance

        self.flasher.execute_flash()

        mock_check_output.assert_called_once_with(
            [
                "sudo",
                "timeout",
                "-k",
                "10",
                "60",
                "flashrom",
                "--programmer=linux_spi",
                "--flash-size",
            ],
            encoding="utf-8",
        )
        self.assertGreaterEqual(mock_run.call_count, 2)
        mock_file.return_value.write.assert_has_calls(
            [call(b"testdata"), call(b"\xff" * 8)], any_order=False
        )

    @patch("flash.flashrom_flasher.locate_tool")
    @patch("subprocess.run")
    @patch("subprocess.check_output")
    @patch("os.path.getsize")
    @patch("os.path.exists")
    @patch("tempfile.TemporaryDirectory")
    @patch("builtins.open", new_callable=mock_open, read_data=b"testdata")
    def test_execute_flash_write_raiden_micro(
        self,
        _mock_file: MagicMock,
        mock_tmp: MagicMock,
        mock_exists: MagicMock,
        mock_getsize: MagicMock,
        mock_check_output: MagicMock,
        mock_run: MagicMock,
        mock_locate: MagicMock,
    ) -> None:
        """Verify raiden_debug_spi programmer selection on servo_micro."""
        mock_locate.return_value = "flashrom"
        mock_exists.return_value = True
        self.args.read = None
        self.args.image = "image.bin"
        self.args.chip = "other"
        self.args.no_preserve = True
        self.servo.get.side_effect = lambda ctrl, default="": (
            "servo_micro" if ctrl == "servo_type" else "SM123"
        )
        self.args.raiden = True

        mock_getsize.return_value = 8
        mock_check_output.side_effect = subprocess.CalledProcessError(
            1, "flashrom"
        )

        mock_tmp_instance = MagicMock()
        mock_tmp_instance.__enter__.return_value = "/tmp/dir"
        mock_tmp.return_value = mock_tmp_instance

        self.flasher.execute_flash()

        mock_run.assert_called_with(
            [
                "sudo",
                "timeout",
                "-k",
                "10",
                "600",
                "flashrom",
                "--programmer=raiden_debug_spi:serial=SM123",
                "-w",
                "/tmp/dir/flash_temp.bin",
            ],
            check=True,
        )

    @patch(
        "flash.flashrom_flasher.parse_fmap_areas",
        return_value={"WP_RO": MagicMock(), "EC_RW": MagicMock()},
    )
    @patch("flash.flashrom_flasher.get_writable_ranges", return_value=[(0, 8)])
    @patch("flash.flashrom_flasher.locate_tool")
    @patch("subprocess.run")
    @patch("subprocess.check_output")
    @patch("os.path.getsize")
    @patch("os.path.exists")
    @patch("tempfile.TemporaryDirectory")
    @patch("builtins.open", new_callable=mock_open, read_data=b"testdata")
    def test_execute_flash_write_raiden_ccd(
        self,
        mock_file: MagicMock,
        mock_tmp: MagicMock,
        mock_exists: MagicMock,
        mock_getsize: MagicMock,
        mock_check_output: MagicMock,
        mock_run: MagicMock,
        mock_locate: MagicMock,
        _mock_writable: MagicMock,
        _mock_parse_areas: MagicMock,
    ) -> None:
        """Verify raiden_debug_spi:target=EC programmer selection on CCD."""
        mock_locate.return_value = "flashrom"
        mock_exists.return_value = True
        self.args.read = None
        self.args.image = "image.bin"
        self.args.chip = "other"
        self.args.no_preserve = True
        self.servo.get.side_effect = lambda ctrl, default="": (
            "ccd" if ctrl == "servo_type" else ""
        )
        self.args.raiden = True

        mock_getsize.return_value = 8
        mock_check_output.return_value = "something\n8\n"

        mock_tmp_instance = MagicMock()
        mock_tmp_instance.__enter__.return_value = "/tmp/dir"
        mock_tmp.return_value = mock_tmp_instance

        self.flasher.execute_flash()

        mock_run.assert_called_with(
            [
                "sudo",
                "timeout",
                "-k",
                "10",
                "600",
                "flashrom",
                "--programmer=raiden_debug_spi:target=EC",
                "-w",
                "/tmp/dir/flash_temp.bin",
            ],
            check=True,
        )
        mock_file.return_value.write.assert_has_calls(
            [call(b"testdata")], any_order=False
        )

    @patch("flash.flashrom_flasher.locate_tool")
    @patch("subprocess.run")
    @patch("subprocess.check_output")
    @patch("os.path.getsize")
    @patch("os.path.exists")
    @patch("tempfile.TemporaryDirectory")
    @patch("builtins.open", new_callable=mock_open, read_data=b"testdata")
    def test_execute_flash_size_missing(
        self,
        mock_file: MagicMock,
        mock_tmp: MagicMock,
        mock_exists: MagicMock,
        mock_getsize: MagicMock,
        mock_check_output: MagicMock,
        _mock_run: MagicMock,
        mock_locate: MagicMock,
    ) -> None:
        """Warn and skip padding when flashrom prints no size line."""
        mock_locate.return_value = "flashrom"
        mock_exists.return_value = True
        self.args.read = None
        self.args.image = "image.bin"
        self.args.no_preserve = True
        self.servo.get.return_value = "servo_v3"
        mock_getsize.return_value = 8
        mock_check_output.return_value = "banner only\n"
        mock_tmp.return_value.__enter__.return_value = "/tmp/dir"

        with self.assertLogs("flash.flashrom_flasher", level="WARNING") as logs:
            self.flasher.execute_flash()

        self.assertIn("No flash size", logs.output[0])
        mock_file.return_value.write.assert_called_once_with(b"testdata")

    @patch("flash.flashrom_flasher.locate_tool")
    @patch("subprocess.check_output")
    @patch("os.path.getsize")
    @patch("os.path.exists")
    def test_execute_flash_size_0(
        self,
        mock_exists: MagicMock,
        mock_getsize: MagicMock,
        mock_check_output: MagicMock,
        mock_locate: MagicMock,
    ) -> None:
        """Raise ValueError when flashrom reports chip size 0."""
        mock_locate.return_value = "flashrom"
        mock_exists.return_value = True
        self.args.read = None
        self.args.image = "image.bin"
        self.servo.get.return_value = "servo_v3"

        mock_getsize.return_value = 8
        mock_check_output.return_value = "something\n0\n"

        with self.assertRaises(ValueError) as ctx:
            self.flasher.execute_flash()
        self.assertIn("Chip size is 0!", str(ctx.exception))

    @patch("flash.flashrom_flasher.locate_tool")
    @patch("subprocess.check_output")
    @patch("os.path.getsize")
    @patch("os.path.exists")
    def test_execute_flash_img_too_large(
        self,
        mock_exists: MagicMock,
        mock_getsize: MagicMock,
        mock_check_output: MagicMock,
        mock_locate: MagicMock,
    ) -> None:
        """Raise ValueError when image size exceeds SPI flash size."""
        mock_locate.return_value = "flashrom"
        mock_exists.return_value = True
        self.args.read = None
        self.args.image = "image.bin"
        self.servo.get.return_value = "servo_v3"

        mock_getsize.return_value = 16
        mock_check_output.return_value = "something\n8\n"

        with self.assertRaises(ValueError) as ctx:
            self.flasher.execute_flash()
        self.assertIn("Image is larger than SPI size!", str(ctx.exception))

    @patch("flash.flashrom_flasher.parse_fmap_areas")
    @patch("flash.flashrom_flasher.get_writable_ranges")
    @patch("flash.flashrom_flasher.preserve_sections_with_cur_image")
    @patch("flash.flashrom_flasher.locate_tool", return_value="flashrom")
    @patch("subprocess.run")
    @patch("subprocess.check_output", return_value="1048576\n")
    @patch("os.path.getsize", return_value=0x100000)
    @patch("os.path.exists", return_value=True)
    @patch("tempfile.TemporaryDirectory")
    @patch("builtins.open", new_callable=mock_open, read_data=b"testdata")
    def test_execute_flash_write_skips_cbi_via_layout(
        self,
        mock_file: MagicMock,
        mock_tmp: MagicMock,
        _mock_exists: MagicMock,
        _mock_getsize: MagicMock,
        _mock_check_output: MagicMock,
        mock_run: MagicMock,
        _mock_locate: MagicMock,
        mock_preserve: MagicMock,
        mock_writable: MagicMock,
        mock_parse_areas: MagicMock,
    ) -> None:
        """Skip reading/writing CBI by generating a flashrom layout file."""
        self.args.read = None
        self.args.image = "image.bin"
        self.args.chip = "npcx_int_spi"
        self.args.no_preserve = False
        self.args.ro = False
        self.args.rw = False
        self.servo.get.side_effect = lambda ctrl, default="": (
            "ccd" if ctrl == "servo_type" else ""
        )
        mock_parse_areas.return_value = {
            "WP_RO": MagicMock(),
            "CBI": MagicMock(),
            "EC_RW": MagicMock(),
        }
        mock_writable.return_value = [
            (0x0, 0x5E000),
            (0x5F000, 0x60000),
            (0x80000, 0x100000),
        ]
        mock_tmp.return_value.__enter__.return_value = "/tmp/dir"

        self.flasher.execute_flash()

        mock_preserve.assert_not_called()
        mock_writable.assert_called_once_with(
            "image.bin",
            0x100000,
            target_regions=["WP_RO", "EC_RW"],
            no_preserve=False,
            areas=mock_parse_areas.return_value,
        )
        mock_file.return_value.write.assert_any_call(
            "00000000:0005dfff WRITE_0\n"
        )
        mock_file.return_value.write.assert_any_call(
            "0005f000:0005ffff WRITE_1\n"
        )
        mock_file.return_value.write.assert_any_call(
            "00080000:000fffff WRITE_2\n"
        )
        mock_run.assert_called_once_with(
            [
                "sudo",
                "timeout",
                "-k",
                "10",
                "600",
                "flashrom",
                "--programmer=raiden_debug_spi:target=EC",
                "-i",
                "WRITE_0",
                "-i",
                "WRITE_1",
                "-i",
                "WRITE_2",
                "-l",
                "/tmp/dir/flashrom.layout",
                "--noverify-all",
                "-w",
                "/tmp/dir/flash_temp.bin",
            ],
            check=True,
        )

        # Also verify --ro passes target_regions=['EC_RO'].
        mock_writable.reset_mock()
        mock_run.reset_mock()
        self.args.ro = True
        self.servo.get.side_effect = None
        self.servo.get.return_value = "servo_v3"
        mock_parse_areas.return_value = {}
        mock_writable.return_value = [(0x0, 0x5E000)]

        self.flasher.execute_flash()

        mock_writable.assert_called_once_with(
            "image.bin",
            0x100000,
            target_regions=["EC_RO"],
            no_preserve=False,
            areas={},
        )
        mock_run.assert_called_once_with(
            [
                "sudo",
                "timeout",
                "-k",
                "10",
                "600",
                "flashrom",
                "--programmer=linux_spi",
                "-i",
                "WRITE_0",
                "-l",
                "/tmp/dir/flashrom.layout",
                "--noverify-all",
                "-w",
                "/tmp/dir/flash_temp.bin",
            ],
            check=True,
        )


class TestFlashromSerial(unittest.TestCase):
    """Tests for selecting the SPI programmer serial number."""

    @patch("flash.flashrom_flasher.locate_tool", return_value="flashrom")
    @patch("subprocess.run")
    def test_read_uses_programmer_serial(
        self, mock_run: MagicMock, _mock_locate: MagicMock
    ) -> None:
        """Verify the serial matches flash_ec's get_serial() per servo type."""
        serials = {
            "serialname": "V4",
            "servo_micro_serialname": "SM",
            "c2d2_serialname": "C2D2",
            "ccd_serialname": "CCD",
        }
        cases = (
            (
                "servo_v4_with_servo_micro_and_ccd_cr50",
                "--programmer=raiden_debug_spi:serial=SM",
            ),
            (
                "servo_v4p1_with_servo_micro",
                "--programmer=raiden_debug_spi:serial=SM",
            ),
            (
                "servo_v4_with_c2d2",
                "--programmer=raiden_debug_spi:target=EC,serial=C2D2",
            ),
            (
                "servo_v4_with_ccd_cr50",
                "--programmer=raiden_debug_spi:target=EC,serial=CCD",
            ),
            ("servo_micro", "--programmer=raiden_debug_spi:serial=V4"),
        )
        for servo_type, programmer in cases:
            with self.subTest(servo_type=servo_type):
                servo = MagicMock()
                servo.get.side_effect = (
                    lambda ctrl, default="", st=servo_type: (
                        st
                        if ctrl == "servo_type"
                        else serials.get(ctrl, default)
                    )
                )
                args = MagicMock(read="out.bin", dry_run=False, raiden=False)
                FlashromFlasher(servo, args).execute_flash()
                mock_run.assert_called_with(
                    [
                        "sudo",
                        "timeout",
                        "-k",
                        "10",
                        "600",
                        "flashrom",
                        programmer,
                        "-r",
                        "out.bin",
                    ],
                    check=True,
                )


class TestFlashromSpiBuffers(unittest.TestCase):
    """Tests for SPI buffer controls across debug-header and CCD servo types."""

    def test_prepare_dut_ccd_only_skips_spi_buffers(self) -> None:
        """Verify CCD-only setups (DUT_POOL_QUOTA) do not touch SPI buffers."""
        servo = MagicMock()
        servo.get.side_effect = lambda ctrl, default="": (
            "servo_v4p1_with_ccd_cr50" if ctrl == "servo_type" else default
        )
        servo.has_control.return_value = False
        args = MagicMock(
            board="other", chip="other", dry_run=False, raiden=False
        )
        flasher = FlashromFlasher(servo, args)
        flasher.prepare_dut()
        for ctrl in ("spi1_vref", "spi1_buf_en"):
            self.assertNotIn(
                call(ctrl),
                servo.save_state.call_args_list,
            )
            self.assertNotIn(
                call(ctrl, "on"),
                servo.set.call_args_list,
            )

    def test_prepare_dut_servo_micro_enables_spi_buffers(self) -> None:
        """Verify composite servo_v4+servo_micro setups drive SPI buffers."""
        servo = MagicMock()
        servo.get.side_effect = lambda ctrl, default="": (
            "servo_v4_with_servo_micro_and_ccd_cr50"
            if ctrl == "servo_type"
            else default
        )
        servo.has_control.return_value = False
        args = MagicMock(
            board="coral", chip="npcx_spi", dry_run=False, raiden=False
        )
        flasher = FlashromFlasher(servo, args)
        flasher.prepare_dut()
        servo.save_state.assert_any_call("spi1_vref")
        servo.save_state.assert_any_call("spi1_buf_en")
        servo.set.assert_any_call("spi1_vref", "pp1800")
        servo.set.assert_any_call("spi1_buf_en", "on")


class TestFlashromColdResetHold(unittest.TestCase):
    """Tests for holding cold_reset during debug-header SPI flashing."""

    def setUp(self) -> None:
        self.servo = MagicMock()
        self.args = MagicMock()
        self.args.raiden = False
        self.flasher = FlashromFlasher(self.servo, self.args)

    @patch("time.sleep")
    def test_prepare_dut_holds_cold_reset_dbg_hdr(
        self, _mock_sleep: MagicMock
    ) -> None:
        """Verify coral/reef keep cold_reset on over a debug header."""
        for servo_type in ("", "servo_micro"):
            for board in ("coral", "reef"):
                for chip in ("npcx_int_spi", "npcx_spi"):
                    with self.subTest(servo=servo_type, board=board, chip=chip):
                        self.servo.reset_mock()
                        self.servo.get.return_value = servo_type
                        self.args.board = board
                        self.args.chip = chip
                        self.flasher.prepare_dut()
                        self.servo.set.assert_any_call("cold_reset", "on")
                        self.assertNotIn(
                            call("cold_reset", "off"),
                            self.servo.set.call_args_list,
                        )

    @patch("time.sleep")
    def test_prepare_dut_releases_cold_reset(
        self, _mock_sleep: MagicMock
    ) -> None:
        """Verify cold_reset is released for other boards and over CCD."""
        for servo_type, board in (("", "other"), ("ccd_cr50", "coral")):
            for chip in ("npcx_int_spi", "npcx_spi"):
                with self.subTest(servo=servo_type, board=board, chip=chip):
                    self.servo.reset_mock()
                    self.servo.get.return_value = servo_type
                    self.args.board = board
                    self.args.chip = chip
                    self.flasher.prepare_dut()
                    self.servo.set.assert_any_call("cold_reset", "off")

    @patch.object(FlashromFlasher, "execute_flash", autospec=True)
    @patch.object(subprocess, "run", autospec=True)
    def test_run_hold_reset_skips_reset_release(
        self, mock_subprocess_run: MagicMock, _mock_execute: MagicMock
    ) -> None:
        """Restores SPI controls while keeping cold_reset asserted."""
        mock_subprocess_run.return_value = subprocess.CompletedProcess(
            [], 0, stdout="off\n", stderr=""
        )
        self.args.chip = "other"
        self.args.board = "other"
        self.args.read = None
        self.args.hold_reset = True
        self.args.try_apshutdown = False
        self.args.usbc_charging = False
        FlashromFlasher(ServoDriver(), self.args).run()
        controls = [
            arg
            for call_args in mock_subprocess_run.call_args_list
            for arg in call_args.args[0][2:]
        ]
        self.assertEqual(
            controls[-3:],
            [
                "cold_reset:on",
                "spi1_buf_en:off",
                "spi1_vref:off",
            ],
        )
        self.assertNotIn("cold_reset:off", controls)


class TestFlashromRegionSelection(unittest.TestCase):
    """Tests for FlashromFlasher --ro/--rw and CCD region selection."""

    def setUp(self) -> None:
        self.servo = MagicMock()
        self.servo.get.return_value = "servo_v3"
        self.args = MagicMock()
        self.args.dry_run = False
        self.args.raiden = False
        self.args.no_preserve = False
        self.args.ro = False
        self.args.rw = False
        self.args.read = None
        self.args.image = "image.bin"
        self.flasher = FlashromFlasher(self.servo, self.args)

    @patch("flash.flashrom_flasher.locate_tool", return_value="flashrom")
    @patch("subprocess.check_output", return_value="1048576\n")
    @patch("os.path.getsize", return_value=0x100000)
    @patch("os.path.exists", return_value=True)
    @patch("tempfile.TemporaryDirectory")
    @patch("builtins.open", new_callable=mock_open, read_data=b"testdata")
    def test_rejects_both_ro_and_rw(
        self,
        _mock_file: MagicMock,
        mock_tmp: MagicMock,
        _mock_exists: MagicMock,
        _mock_getsize: MagicMock,
        _mock_check_output: MagicMock,
        _mock_locate: MagicMock,
    ) -> None:
        """Raise when both --ro and --rw are set."""
        mock_tmp.return_value.__enter__.return_value = "/tmp/dir"
        self.args.ro = True
        self.args.rw = True
        with self.assertRaisesRegex(
            ValueError, "Cannot specify both --ro and --rw"
        ):
            self.flasher.execute_flash()

    @patch(
        "flash.flashrom_flasher.parse_fmap_areas",
        return_value={"EC_RO": FmapArea("EC_RO", 0, 0x80000)},
    )
    @patch("flash.flashrom_flasher.locate_tool", return_value="flashrom")
    @patch("subprocess.run")
    @patch("subprocess.check_output", return_value="1048576\n")
    @patch("os.path.getsize", return_value=0x100000)
    @patch("os.path.exists", return_value=True)
    @patch("tempfile.TemporaryDirectory")
    @patch("builtins.open", new_callable=mock_open, read_data=b"testdata")
    def test_rejects_missing_regions(
        self,
        _mock_file: MagicMock,
        mock_tmp: MagicMock,
        _mock_exists: MagicMock,
        _mock_getsize: MagicMock,
        _mock_check_output: MagicMock,
        mock_run: MagicMock,
        _mock_locate: MagicMock,
        _mock_parse_areas: MagicMock,
    ) -> None:
        """Raise instead of writing the whole chip when a region is missing."""
        mock_tmp.return_value.__enter__.return_value = "/tmp/dir"

        self.args.rw = True
        with self.assertRaisesRegex(ValueError, "no EC_RW area"):
            self.flasher.execute_flash()

        self.args.rw = False
        self.servo.get.return_value = "ccd_cr50"
        with self.assertRaisesRegex(ValueError, "no WP_RO area"):
            self.flasher.execute_flash()

        mock_run.assert_not_called()

    @patch(
        "flash.flashrom_flasher.parse_fmap_areas",
        return_value={"EC_RW": FmapArea("EC_RW", 0x80000, 0x80000)},
    )
    @patch("flash.flashrom_flasher.locate_tool", return_value="flashrom")
    @patch("subprocess.run")
    @patch("subprocess.check_output", return_value="1048576\n")
    @patch("os.path.getsize", return_value=0x100000)
    @patch("os.path.exists", return_value=True)
    @patch("tempfile.TemporaryDirectory")
    @patch("builtins.open", new_callable=mock_open, read_data=b"testdata")
    def test_rw_region(
        self,
        mock_file: MagicMock,
        mock_tmp: MagicMock,
        _mock_exists: MagicMock,
        _mock_getsize: MagicMock,
        _mock_check_output: MagicMock,
        mock_run: MagicMock,
        _mock_locate: MagicMock,
        _mock_parse_areas: MagicMock,
    ) -> None:
        """Write only EC_RW for --rw."""
        self.args.rw = True
        mock_tmp.return_value.__enter__.return_value = "/tmp/dir"

        self.flasher.execute_flash()

        mock_file.return_value.write.assert_any_call(
            "00080000:000fffff WRITE_0\n"
        )
        cmd = mock_run.call_args.args[0]
        self.assertEqual(
            cmd[-7:],
            [
                "-i",
                "WRITE_0",
                "-l",
                "/tmp/dir/flashrom.layout",
                "--noverify-all",
                "-w",
                "/tmp/dir/flash_temp.bin",
            ],
        )


class TestFlashromSpiVoltageAndParity(unittest.TestCase):
    """Regression tests for 1.8V/3.3V SPI vref, cold_reset, and bash parity."""

    def _make_servo(
        self,
        servo_type: str = "servo_micro",
        controls: Mapping[str, str] | None = None,
    ) -> MagicMock:
        ctrl_values = dict(controls or {})
        servo = MagicMock()
        servo.has_control.side_effect = lambda ctrl: ctrl in ctrl_values
        servo.get.side_effect = lambda ctrl, default="": (
            servo_type
            if ctrl == "servo_type"
            else ctrl_values.get(ctrl, default)
        )
        return servo

    def test_reef_family_1800mv_and_hold_cold_reset(self) -> None:
        """Reef/coral boards use pp1800 and hold cold_reset (b/583739343)."""
        reef_boards = (
            "pyro",
            "PYRO",
            "  Snappy ",
            "sand",
            "electro",
            "nasher",
            "basking",
            "alan",
            "bigdaddy",
            "astronaut",
            "lava",
            "nasher360",
            "coral",
            "reef",
        )
        for servo_type in ("servo_micro", "servo_v2"):
            for board in reef_boards:
                with self.subTest(servo=servo_type, board=board):
                    servo = self._make_servo(servo_type=servo_type)
                    args = MagicMock(
                        board=board,
                        chip="npcx_spi",
                        dry_run=False,
                        raiden=False,
                    )
                    NpcxSpiFlasher(servo, args).prepare_dut()
                    servo.set.assert_any_call("spi1_vref", "pp1800")
                    servo.set.assert_any_call("cold_reset", "on")
                    self.assertNotIn(
                        call("cold_reset", "off"),
                        servo.set.call_args_list,
                    )

    def test_legacy_gru_kevin_1800mv_without_holding_cold_reset(self) -> None:
        """gru/kevin use pp1800 without holding cold_reset."""
        for board in ("gru", "kevin"):
            with self.subTest(board=board):
                servo = self._make_servo(servo_type="servo_micro")
                args = MagicMock(
                    board=board, chip="npcx_spi", dry_run=False, raiden=False
                )
                FlashromFlasher(servo, args).prepare_dut()
                servo.set.assert_any_call("spi1_vref", "pp1800")
                servo.set.assert_any_call("cold_reset", "off")

    def test_given_fizz_family_when_preparing_dut_then_holds_cold_reset_3300mv(
        self,
    ) -> None:
        """Verifies fizz-family boards use pp3300 and hold cold_reset."""
        fizz_boards = (
            "endeavour",
            "excelsior",
            "fizz",
            "jax",
            "kalista",
            "karma",
            "KARMA",
            "  kench ",
            "sion",
            "teemo",
            "wukong",
        )
        for servo_type in ("servo_micro", "servo_v2"):
            for board in fizz_boards:
                with self.subTest(servo=servo_type, board=board):
                    servo = self._make_servo(servo_type=servo_type)
                    flash_options = MagicMock(
                        board=board,
                        chip="npcx_spi",
                        dry_run=False,
                        raiden=False,
                    )
                    NpcxSpiFlasher(servo, flash_options).prepare_dut()
                    servo.set.assert_any_call("spi1_vref", "pp3300")
                    self.assertNotIn(
                        call("spi1_vref", "pp1800"),
                        servo.set.call_args_list,
                    )
                    servo.set.assert_any_call("cold_reset", "on")
                    self.assertNotIn(
                        call("cold_reset", "off"),
                        servo.set.call_args_list,
                    )

    @patch("time.sleep")
    def test_npcx_3300mv_boards_not_undervolted(
        self, mock_sleep: MagicMock
    ) -> None:
        """Non-reef npcx_spi (W25X40) and npcx_int_spi boards stay at pp3300."""
        del mock_sleep
        cases = (
            ("npcx_spi", "eve"),
            ("npcx_spi", "nami"),
            ("npcx_spi", "nautilus"),
            ("npcx_spi", "poppy"),
            ("npcx_spi", "rammus"),
            ("npcx_spi", "soraka"),
            ("npcx_spi", "zoombini"),
            ("npcx_spi", "buccaneer"),
            ("npcx_spi", "helipilot"),
            ("npcx_spi", "rosalia"),
            ("npcx_spi", None),
            ("npcx_int_spi", "atlas"),
            ("npcx_int_spi", "nocturne"),
            ("npcx_int_spi", "puff"),
            ("npcx_int_spi", "volteer"),
            ("npcx_int_spi", "grunt"),
            ("npcx_int_spi", "octopus"),
            ("npcx_int_spi", "zork"),
        )
        for chip, board in cases:
            with self.subTest(chip=chip, board=board):
                servo = self._make_servo(servo_type="servo_micro")
                args = MagicMock(
                    board=board, chip=chip, dry_run=False, raiden=False
                )
                NpcxSpiFlasher(servo, args).prepare_dut()
                servo.set.assert_any_call("spi1_vref", "pp3300")
                self.assertNotIn(
                    call("spi1_vref", "pp1800"),
                    servo.set.call_args_list,
                )
                servo.set.assert_any_call("cold_reset", "off")

    def test_spi_board_lists_match_bash_flash_ec(self) -> None:
        """Keep BOARDS_SPI_1800MV and BOARDS_HOLD_COLD_RESET_DBG_HDR synced."""
        flash_ec_path = pathlib.Path(__file__).resolve().parents[2] / "flash_ec"
        bash_src = flash_ec_path.read_text(encoding="utf-8")
        bash_arrays = {}
        for match in re.finditer(
            r"^(BOARDS_(?:SPI_1800MV|HOLD_COLD_RESET_DBG_HDR))=\((.*?)\)",
            bash_src,
            re.M | re.S,
        ):
            entries = set()
            for line in match.group(2).splitlines():
                entries.update(line.split("#", 1)[0].split())
            bash_arrays[match.group(1)] = entries

        self.assertEqual(
            flashrom_flasher.BOARDS_SPI_1800MV,
            bash_arrays["BOARDS_SPI_1800MV"],
        )
        self.assertEqual(
            flashrom_flasher.BOARDS_HOLD_COLD_RESET_DBG_HDR,
            bash_arrays["BOARDS_HOLD_COLD_RESET_DBG_HDR"],
        )
        self.assertTrue(
            {"pyro", "sand", "snappy", "electro", "nasher", "astronaut", "lava"}
            <= bash_arrays["BOARDS_SPI_1800MV"]
        )
        self.assertTrue(
            {"pyro", "sand", "snappy", "electro", "nasher", "astronaut", "lava"}
            <= bash_arrays["BOARDS_HOLD_COLD_RESET_DBG_HDR"]
        )
        expected_fizz_boards = {
            "endeavour",
            "excelsior",
            "fizz",
            "jax",
            "kalista",
            "karma",
            "kench",
            "sion",
            "teemo",
            "wukong",
        }
        self.assertLessEqual(
            expected_fizz_boards,
            bash_arrays["BOARDS_HOLD_COLD_RESET_DBG_HDR"],
        )
        self.assertTrue(
            expected_fizz_boards.isdisjoint(bash_arrays["BOARDS_SPI_1800MV"])
        )

    @patch("time.sleep")
    def test_servod_ec_spi_vref_and_hold_cold_reset_controls(
        self, mock_sleep: MagicMock
    ) -> None:
        """Honor servod ec_spi_vref/ec_spi_hold_cold_reset and warn on bad values."""
        del mock_sleep
        # Servod overrides unlisted board to pp1800 + hold cold_reset.
        servo = self._make_servo(
            servo_type="servo_micro",
            controls={
                "ec_spi_vref": "pp1800",
                "ec_spi_hold_cold_reset": "yes",
            },
        )
        args = MagicMock(
            board="future_reef_model",
            chip="npcx_spi",
            dry_run=False,
            raiden=False,
        )
        NpcxSpiFlasher(servo, args).prepare_dut()
        servo.set.assert_any_call("spi1_vref", "pp1800")
        servo.set.assert_any_call("cold_reset", "on")
        self.assertNotIn(call("cold_reset", "off"), servo.set.call_args_list)

        # Empty ec_spi_vref falls back to chip default (pp1800 for it8xxx2).
        servo = self._make_servo(
            servo_type="servo_micro",
            controls={"ec_spi_vref": "", "ec_spi_hold_cold_reset": "no"},
        )
        args = MagicMock(
            board="krabby", chip="it8xxx2", dry_run=False, raiden=False
        )
        FlashromFlasher(servo, args).prepare_dut()
        servo.set.assert_any_call("spi1_vref", "pp1800")

        # Explicit pp3300 override from servod wins over fallback list.
        servo = self._make_servo(
            servo_type="servo_micro",
            controls={"ec_spi_vref": "pp3300", "ec_spi_hold_cold_reset": "no"},
        )
        args = MagicMock(
            board="future_3300_board",
            chip="it8xxx2",
            dry_run=False,
            raiden=False,
        )
        FlashromFlasher(servo, args).prepare_dut()
        servo.set.assert_any_call("spi1_vref", "pp3300")

        # Listed reef board still holds cold_reset if servod reports "no".
        servo = self._make_servo(
            servo_type="servo_micro",
            controls={"ec_spi_vref": "", "ec_spi_hold_cold_reset": "no"},
        )
        args = MagicMock(
            board="pyro", chip="npcx_spi", dry_run=False, raiden=False
        )
        NpcxSpiFlasher(servo, args).prepare_dut()
        servo.set.assert_any_call("spi1_vref", "pp1800")
        self.assertNotIn(call("cold_reset", "off"), servo.set.call_args_list)

        # Servod hold_cold_reset="yes" without ec_spi_vref keeps pp3300.
        servo = self._make_servo(
            servo_type="servo_micro",
            controls={"ec_spi_hold_cold_reset": "yes"},
        )
        flash_options = MagicMock(
            board="", chip="npcx_spi", dry_run=False, raiden=False
        )
        NpcxSpiFlasher(servo, flash_options).prepare_dut()
        servo.set.assert_any_call("spi1_vref", "pp3300")
        servo.set.assert_any_call("cold_reset", "on")
        self.assertNotIn(call("cold_reset", "off"), servo.set.call_args_list)

        # Unrecognized non-empty ec_spi_vref logs a warning and falls back.
        servo = self._make_servo(
            servo_type="servo_micro",
            controls={"ec_spi_vref": "1800mv"},
        )
        args = MagicMock(
            board="pyro", chip="npcx_spi", dry_run=False, raiden=False
        )
        with self.assertLogs("flash.flashrom_flasher", level="WARNING") as logs:
            NpcxSpiFlasher(servo, args).prepare_dut()
        self.assertTrue(
            any("unrecognized ec_spi_vref" in msg for msg in logs.output)
        )
        servo.set.assert_any_call("spi1_vref", "pp1800")


class TestFlashromTimeout(unittest.TestCase):
    """Tests for graceful flashrom timeout (-k 10, no -s 9) and probe cap."""

    def _make_args(self, image: str | None, **overrides: object) -> MagicMock:
        defaults = {
            "board": "pyro",
            "chip": "npcx_spi",
            "read": None,
            "image": image,
            "dry_run": False,
            "raiden": False,
            "no_preserve": True,
            "ro": False,
            "rw": False,
            "verify": True,
            "timeout": 120,
        }
        defaults.update(overrides)
        return MagicMock(**defaults)

    @patch("flash.flashrom_flasher.parse_fmap_areas", return_value={})
    @patch("flash.flashrom_flasher.locate_tool", return_value="flashrom")
    @patch("subprocess.run")
    @patch("subprocess.check_output", return_value="8\n")
    def test_timeout_bva_and_probe_cap(
        self,
        mock_check_output: MagicMock,
        mock_run: MagicMock,
        mock_locate: MagicMock,
        mock_parse_areas: MagicMock,
    ) -> None:
        """Honor --timeout without -s 9 and cap --flash-size at min(60, timeout)."""
        del mock_locate, mock_parse_areas
        servo = MagicMock()
        servo.get.return_value = "servo_v3"
        with tempfile.TemporaryDirectory() as tmp:
            image = pathlib.Path(tmp, "ec.bin")
            image.write_bytes(b"testdata")
            for timeout_arg, exp_probe, exp_write in (
                (30, "30", "30"),
                (59, "59", "59"),
                (60, "60", "60"),
                (61, "60", "61"),
                (120, "60", "120"),
            ):
                with self.subTest(timeout=timeout_arg):
                    mock_check_output.reset_mock()
                    mock_run.reset_mock()
                    args = self._make_args(str(image), timeout=timeout_arg)
                    FlashromFlasher(servo, args).execute_flash()
                    probe_cmd = mock_check_output.call_args.args[0]
                    write_cmd = mock_run.call_args.args[0]
                    self.assertEqual(
                        probe_cmd[:5],
                        ["sudo", "timeout", "-k", "10", exp_probe],
                    )
                    self.assertEqual(
                        write_cmd[:5],
                        ["sudo", "timeout", "-k", "10", exp_write],
                    )
                    self.assertNotIn("-s", probe_cmd)
                    self.assertNotIn("-s", write_cmd)

    @patch("flash.flashrom_flasher.preserve_sections_with_cur_image")
    @patch("flash.flashrom_flasher.parse_fmap_areas", return_value={})
    @patch("flash.flashrom_flasher.locate_tool", return_value="flashrom")
    @patch("subprocess.run")
    @patch("subprocess.check_output", return_value="8\n")
    def test_read_and_preserve_preread_honor_timeout(
        self,
        mock_check_output: MagicMock,
        mock_run: MagicMock,
        mock_locate: MagicMock,
        mock_parse_areas: MagicMock,
        mock_preserve: MagicMock,
    ) -> None:
        """Both --read and preserve-sections pre-read honor --timeout."""
        del mock_check_output, mock_locate, mock_parse_areas, mock_preserve
        servo = MagicMock()
        servo.get.return_value = "servo_v3"
        FlashromFlasher(
            servo, self._make_args(None, read="out.bin", timeout=120)
        ).execute_flash()
        self.assertEqual(
            mock_run.call_args.args[0][:5],
            ["sudo", "timeout", "-k", "10", "120"],
        )

        mock_run.reset_mock()
        with tempfile.TemporaryDirectory() as tmp:
            image = pathlib.Path(tmp, "ec.bin")
            image.write_bytes(b"testdata")
            args = self._make_args(str(image), no_preserve=False, timeout=120)
            FlashromFlasher(servo, args).execute_flash()
            self.assertEqual(mock_run.call_count, 2)
            for run_call in mock_run.call_args_list:
                self.assertEqual(
                    run_call.args[0][:5],
                    ["sudo", "timeout", "-k", "10", "120"],
                )

    @patch("flash.flashrom_flasher.locate_tool", return_value="flashrom")
    @patch("subprocess.run")
    @patch("subprocess.check_output")
    def test_flash_size_timeout_fails_fast(
        self,
        mock_check_output: MagicMock,
        mock_run: MagicMock,
        mock_locate: MagicMock,
    ) -> None:
        """Timeout exit codes 124/137 from --flash-size abort before writing."""
        del mock_locate
        servo = MagicMock()
        servo.get.return_value = "servo_v3"
        with tempfile.TemporaryDirectory() as tmp:
            image = pathlib.Path(tmp, "ec.bin")
            image.write_bytes(b"testdata")
            for exit_code in (124, 137):
                with self.subTest(exit_code=exit_code):
                    mock_run.reset_mock()
                    mock_check_output.side_effect = (
                        subprocess.CalledProcessError(exit_code, "flashrom")
                    )
                    with self.assertRaisesRegex(
                        RuntimeError, "timed out after 60s"
                    ):
                        FlashromFlasher(
                            servo, self._make_args(str(image), timeout=120)
                        ).execute_flash()
                    mock_run.assert_not_called()

    @patch("flash.flashrom_flasher.locate_tool", return_value="flashrom")
    @patch("subprocess.run")
    def test_timeout_validation_and_defaults(
        self, mock_run: MagicMock, mock_locate: MagicMock
    ) -> None:
        """Reject explicit non-positive ints; default non-int/bool to 600."""
        del mock_locate
        servo = MagicMock()
        servo.get.return_value = "servo_v3"
        for bad in (0, -5):
            with self.subTest(bad=bad):
                with self.assertRaisesRegex(ValueError, "must be positive"):
                    FlashromFlasher(
                        servo,
                        self._make_args(None, read="out.bin", timeout=bad),
                    ).execute_flash()
        mock_run.assert_not_called()

        for unset in (True, None, MagicMock()):
            with self.subTest(unset=unset):
                mock_run.reset_mock()
                FlashromFlasher(
                    servo,
                    self._make_args(None, read="out.bin", timeout=unset),
                ).execute_flash()
                self.assertEqual(
                    mock_run.call_args.args[0][:5],
                    ["sudo", "timeout", "-k", "10", "600"],
                )


if __name__ == "__main__":
    unittest.main()
