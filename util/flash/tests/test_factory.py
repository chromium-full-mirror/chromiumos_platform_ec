#!/usr/bin/env vpython3
# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Unit tests for FlasherFactory and EC source tree chip deduction."""

import pathlib
import re
import unittest
from unittest.mock import MagicMock
from unittest.mock import mock_open
from unittest.mock import patch

from flash import board_map
from flash.board_map import get_chip_from_board
from flash.factory import FlasherFactory
from flash.factory import query_ec_source_tree
from flash.flashrom_flasher import FlashromFlasher
from flash.ite_flasher import IteI2cFlasher
from flash.ite_flasher import IteUartFlasher
from flash.mchp_flasher import MchpFlasher
from flash.npcx_flasher import NpcxJtagFlasher
from flash.npcx_flasher import NpcxSpiFlasher
from flash.npcx_flasher import NpcxUutFlasher
from flash.openocd_flasher import OpenOcdFlasher
from flash.rtk_flasher import RtkFlasher
from flash.servo_utils import ServoDriver
from flash.servo_utils import ServoError
from flash.stm32_flasher import Stm32DfuFlasher
from flash.stm32_flasher import Stm32UartFlasher


class TestQueryEcSourceTree(unittest.TestCase):
    """Tests for query_ec_source_tree."""

    @patch("flash.factory.os.path.isdir")
    def test_query_no_prog_dir(self, mock_isdir: MagicMock) -> None:
        """Return None when zephyr/program directory does not exist."""
        mock_isdir.return_value = False
        self.assertIsNone(query_ec_source_tree("myboard", "/path/to/ec"))

    @patch("flash.factory.os.path.isdir")
    @patch("flash.factory.os.listdir")
    @patch("flash.factory.os.path.exists")
    def test_query_no_build_py(
        self,
        mock_exists: MagicMock,
        mock_listdir: MagicMock,
        mock_isdir: MagicMock,
    ) -> None:
        """Return None when BUILD.py does not exist in program directory."""
        mock_isdir.return_value = True
        mock_listdir.return_value = ["myprog"]
        mock_exists.return_value = False
        self.assertIsNone(query_ec_source_tree("myboard", "/path/to/ec"))

    @patch("flash.factory.os.path.isdir")
    @patch("flash.factory.os.listdir")
    @patch("flash.factory.os.path.exists")
    def test_query_zephyr_board(
        self,
        mock_exists: MagicMock,
        mock_listdir: MagicMock,
        mock_isdir: MagicMock,
    ) -> None:
        """Extract chip prefix from zephyr_board registration."""
        mock_isdir.return_value = True
        mock_listdir.return_value = ["myprog"]
        mock_exists.return_value = True
        content = """
        register_ish_project(
            project_name="myboard",
            zephyr_board="mychip/foo",
        )
        """
        with patch("builtins.open", mock_open(read_data=content)):
            chip = query_ec_source_tree("myboard", "/path/to/ec")
            self.assertEqual(chip, "mychip")

    @patch("flash.factory.os.path.isdir")
    @patch("flash.factory.os.listdir")
    @patch("flash.factory.os.path.exists")
    def test_query_chip(
        self,
        mock_exists: MagicMock,
        mock_listdir: MagicMock,
        mock_isdir: MagicMock,
    ) -> None:
        """Extract chip prefix from chip registration."""
        mock_isdir.return_value = True
        mock_listdir.return_value = ["myprog"]
        mock_exists.return_value = True
        content = """
        register_npcx_project(
            project_name="myboard",
            chip="otherchip/bar",
        )
        """
        with patch("builtins.open", mock_open(read_data=content)):
            chip = query_ec_source_tree("myboard", "/path/to/ec")
            self.assertEqual(chip, "otherchip")

    @patch("flash.factory.os.path.isdir")
    @patch("flash.factory.os.listdir")
    @patch("flash.factory.os.path.exists")
    def test_query_no_match(
        self,
        mock_exists: MagicMock,
        mock_listdir: MagicMock,
        mock_isdir: MagicMock,
    ) -> None:
        """Return None when project_name does not match."""
        mock_isdir.return_value = True
        mock_listdir.return_value = ["myprog"]
        mock_exists.return_value = True
        content = """
        register_npcx_project(
            project_name="otherboard",
            chip="otherchip/bar",
        )
        """
        with patch("builtins.open", mock_open(read_data=content)):
            chip = query_ec_source_tree("myboard", "/path/to/ec")
            self.assertIsNone(chip)


class TestFactory(unittest.TestCase):
    """Tests for FlasherFactory chip detection and stubbed dispatch."""

    def setUp(self) -> None:
        self.servo = MagicMock(spec=ServoDriver)
        self.args = MagicMock()
        self.args.chip = None
        self.args.interface = None
        self.args.board = "fake_board"
        self.args.ec_source = None

    def test_no_chip_detected(self) -> None:
        """Raise ValueError when chip cannot be determined."""
        self.servo.get.side_effect = ServoError("failed")
        with self.assertRaises(ValueError):
            FlasherFactory.create(self.servo, self.args)

    def test_stubbed_chip_raises_not_implemented(self) -> None:
        """Raise NotImplementedError for detected chip in base skeleton."""
        self.servo.get.return_value = "unsupported_chip"
        with self.assertRaises(NotImplementedError):
            FlasherFactory.create(self.servo, self.args)
        self.assertEqual(self.args.chip, "unsupported_chip")

    def test_openocd_dispatch(self) -> None:
        """Route openocd chips to OpenOcdFlasher."""
        for chip in ("openocd", "openocd_stm32"):
            with self.subTest(chip=chip):
                self.args.chip = chip
                self.assertIsInstance(
                    FlasherFactory.create(self.servo, self.args),
                    OpenOcdFlasher,
                )

    def test_chip_from_servo_ite_uart(self) -> None:
        """Route it8320 from servo ec_chip to IteUartFlasher."""
        self.servo.get.return_value = "it8320"
        flasher = FlasherFactory.create(self.servo, self.args)
        self.assertIsInstance(flasher, IteUartFlasher)

    def test_ite_i2c(self) -> None:
        """Route ite_i2c and it8xxx2 over CCD to IteI2cFlasher."""
        self.args.chip = "ite_i2c"
        self.servo.get.return_value = "ccd_cr50"
        flasher = FlasherFactory.create(self.servo, self.args)
        self.assertIsInstance(flasher, IteI2cFlasher)

    def test_ite_ccd_chips_use_flashrom_only_on_debug_header(self) -> None:
        """Use flashrom only on servo_micro/servo_v2, like flash_ec."""
        for chip, servo_type, expected in (
            ("it8xxx2", "servo_v2", FlashromFlasher),
            ("it8xxx2", "servo_v4p1_with_ccd_ti50", IteI2cFlasher),
            ("it8xxx2", "c2d2", IteI2cFlasher),
            ("ite_spi_ccd_uart", "c2d2", IteUartFlasher),
        ):
            with self.subTest(chip=chip, servo_type=servo_type):
                self.args.chip = chip
                self.servo.get.return_value = servo_type
                flasher = FlasherFactory.create(self.servo, self.args)
                self.assertIsInstance(flasher, expected)

    def test_npcx_dispatch(self) -> None:
        """Route npcx_uut, npcx_jtag, and npcx to their respective flashers."""
        self.args.chip = "npcx_uut"
        self.assertIsInstance(
            FlasherFactory.create(self.servo, self.args), NpcxUutFlasher
        )
        self.args.chip = "npcx_jtag"
        self.assertIsInstance(
            FlasherFactory.create(self.servo, self.args), NpcxJtagFlasher
        )
        self.args.chip = "npcx_spi"
        self.assertIsInstance(
            FlasherFactory.create(self.servo, self.args), NpcxSpiFlasher
        )
        self.args.chip = "npcx9"
        self.assertIsInstance(
            FlasherFactory.create(self.servo, self.args), NpcxSpiFlasher
        )

    def test_stm32_dispatch(self) -> None:
        """Route stm32_dfu, stm32, and google_fp to STM32 flashers."""
        self.args.chip = "stm32_dfu"
        dfu_flasher = FlasherFactory.create(self.servo, self.args)
        self.assertIsInstance(dfu_flasher, Stm32DfuFlasher)
        self.assertIsNone(dfu_flasher.servo)
        self.args.chip = "stm32"
        self.assertIsInstance(
            FlasherFactory.create(self.servo, self.args), Stm32UartFlasher
        )
        self.args.chip = "google_dragonclaw"
        self.assertIsInstance(
            FlasherFactory.create(self.servo, self.args), Stm32UartFlasher
        )

    def test_mchp_dispatch(self) -> None:
        """Route mchp and mec chips to MchpFlasher."""
        self.args.chip = "mchp"
        self.assertIsInstance(
            FlasherFactory.create(self.servo, self.args), MchpFlasher
        )
        self.args.chip = "mec1727"
        self.assertIsInstance(
            FlasherFactory.create(self.servo, self.args), MchpFlasher
        )

    def test_rtk_dispatch(self) -> None:
        """Route rtk and realtek chips to RtkFlasher."""
        self.args.chip = "rtk"
        self.assertIsInstance(
            FlasherFactory.create(self.servo, self.args), RtkFlasher
        )
        self.args.chip = "realtek"
        self.assertIsInstance(
            FlasherFactory.create(self.servo, self.args), RtkFlasher
        )

    def test_board_map_lookup(self) -> None:
        """Verify fallback board_map lookup returns expected chip types."""
        self.assertEqual(get_chip_from_board("adlrvpm_ite"), "it83xx")
        self.assertEqual(get_chip_from_board("it8xxx2_evb"), "ite_spi")
        self.assertEqual(get_chip_from_board("bloonchipper"), "stm32")
        self.assertEqual(get_chip_from_board("buccaneer"), "npcx_spi")
        self.assertEqual(get_chip_from_board("mtlrvpp_npcx"), "npcx_int_spi")
        self.assertEqual(get_chip_from_board("ptlrvp_npcx"), "npcx_uut")
        self.assertEqual(get_chip_from_board("mtlrvpp_mchp"), "mchp_int_uart")
        self.assertEqual(get_chip_from_board("servo_v4p1"), "stm32_dfu")
        self.assertIsNone(get_chip_from_board(""))
        self.assertIsNone(get_chip_from_board("   "))
        self.assertIsNone(get_chip_from_board("nonexistent_board"))

    def test_board_map_matches_bash_flash_ec(self) -> None:
        """Verify board_map.py tables and flasher routing match util/flash_ec."""
        flash_ec_path = pathlib.Path(__file__).resolve().parents[2] / "flash_ec"
        bash_src = flash_ec_path.read_text(encoding="utf-8")
        bash_arrays = {}
        for match in re.finditer(
            r"^(BOARDS_[A-Z0-9_]+)=\((.*?)\)", bash_src, re.M | re.S
        ):
            entries = set()
            for line in match.group(2).splitlines():
                entries.update(line.split("#", 1)[0].split())
            bash_arrays[match.group(1)] = entries

        expected_mappings = (
            ("BOARDS_STM32_DFU", "stm32_dfu", Stm32DfuFlasher),
            ("BOARDS_STM32", "stm32", Stm32UartFlasher),
            ("BOARDS_NPCX_5M5G_JTAG", "npcx_5m5g_jtag", NpcxJtagFlasher),
            ("BOARDS_NPCX_SPI", "npcx_spi", NpcxSpiFlasher),
            ("BOARDS_NPCX_INT_SPI", "npcx_int_spi", NpcxSpiFlasher),
            ("BOARDS_NPCX_INT_SPI_UUT", "npcx_uut", NpcxUutFlasher),
            ("BOARDS_IT83XX", "it83xx", IteI2cFlasher),
            ("BOARDS_IT83XX_SPI_PROGRAMMING", "ite_spi", FlashromFlasher),
            ("BOARDS_MCHP_INT_UART", "mchp_int_uart", MchpFlasher),
        )
        non_chip_bash_arrays = {
            "BOARDS_SPI_1800MV",
            "BOARDS_HOLD_COLD_RESET_DBG_HDR",
            "BOARDS_RAIDEN",
        }
        expected_array_names = {name for name, _, _ in expected_mappings}
        self.assertEqual(
            set(bash_arrays) - non_chip_bash_arrays, expected_array_names
        )
        py_array_names = {
            name for name in vars(board_map) if name.startswith("BOARDS_")
        }
        self.assertEqual(py_array_names, expected_array_names)
        self.assertEqual(
            board_map.CHIP_BOARD_SETS,
            tuple(
                (expected_chip, getattr(board_map, array_name))
                for array_name, expected_chip, _ in expected_mappings
            ),
        )

        self.servo.get.side_effect = ServoError("ec_chip unavailable")
        for array_name, expected_chip, expected_cls in expected_mappings:
            with self.subTest(array=array_name):
                py_boards = getattr(board_map, array_name)
                self.assertIsInstance(py_boards, frozenset)
                self.assertEqual(py_boards, bash_arrays[array_name])
                for board in sorted(bash_arrays[array_name]):
                    self.assertEqual(get_chip_from_board(board), expected_chip)
                    self.args.chip = None
                    self.args.board = board
                    flasher = FlasherFactory.create(self.servo, self.args)
                    self.assertIsInstance(flasher, expected_cls)

        # Boards whose ec_chip comes from servod or mixed-EC baseboards must
        # not be hardcoded in board_map.py (matching util/flash_ec).
        servod_or_mixed_boards = (
            "corsola",
            "cozmo",
            "dedede",
            "elm",
            "fizz",
            "jacuzzi",
            "kalista",
            "kench",
            "kukui",
            "nissa",
            "oak",
            "poppy",
            "rambi",
            "scarlet",
            "trogdor",
            "veluza",
        )
        for board in servod_or_mixed_boards:
            with self.subTest(board=board):
                self.assertIsNone(get_chip_from_board(board))

    def test_ite_spi_flashrom_with_servo_micro(self) -> None:
        """Route it8xxx2 to FlashromFlasher when connected via servo_micro."""
        self.args.chip = "it8xxx2"
        self.servo.get.return_value = "servo_micro"
        flasher = FlasherFactory.create(self.servo, self.args)
        self.assertIsInstance(flasher, FlashromFlasher)

    def test_spi_interface_override(self) -> None:
        """Route non-NPCX chip with interface=spi to FlashromFlasher."""
        self.args.chip = "somerandomspi"
        self.args.interface = "spi"
        flasher = FlasherFactory.create(self.servo, self.args)
        self.assertIsInstance(flasher, FlashromFlasher)


if __name__ == "__main__":
    unittest.main()
