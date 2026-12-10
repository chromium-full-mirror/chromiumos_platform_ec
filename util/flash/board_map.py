# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Static legacy board-to-chip lookup tables for EC flashing.

Mirrors the BOARDS_* fallback arrays in util/flash_ec. Include a board here
ONLY IF servod is not aware of its 'ec_chip'.
"""

from typing import Optional


BOARDS_IT83XX = frozenset(
    {
        "adlrvpm_ite",
        "adlrvpp_ite",
    }
)

BOARDS_IT83XX_SPI_PROGRAMMING = frozenset(
    {
        "it8xxx2_evb",
    }
)

BOARDS_STM32 = frozenset(
    {
        "bloonchipper",
        "chell_pd",
        "chocodile_bec",
        "dartmonkey",
        "glados_pd",
        "hatch_fp",
        "jerry",
        "nami_fp",
        "nocturne_fp",
        "oak_pd",
        "pit",
        "strago_pd",
    }
)

BOARDS_STM32_DFU = frozenset(
    {
        "c2d2",
        "fluffy",
        "servo_micro",
        "servo_v4",
        "servo_v4p1",
        "sweetberry",
    }
)

BOARDS_NPCX_5M5G_JTAG = frozenset(
    {
        "npcx_evb",
    }
)

BOARDS_NPCX_SPI = frozenset(
    {
        "buccaneer",
        "helipilot",
        "rosalia",
    }
)

BOARDS_NPCX_INT_SPI = frozenset(
    {
        "mtlrvpp_npcx",
    }
)

BOARDS_NPCX_INT_SPI_UUT = frozenset(
    {
        "ptlrvp_npcx",
    }
)

BOARDS_MCHP_INT_UART = frozenset(
    {
        "mtlrvpp_mchp",
        "ptlrvp_mchp",
    }
)

CHIP_BOARD_SETS = (
    ("stm32_dfu", BOARDS_STM32_DFU),
    ("stm32", BOARDS_STM32),
    ("npcx_5m5g_jtag", BOARDS_NPCX_5M5G_JTAG),
    ("npcx_spi", BOARDS_NPCX_SPI),
    ("npcx_int_spi", BOARDS_NPCX_INT_SPI),
    ("npcx_uut", BOARDS_NPCX_INT_SPI_UUT),
    ("it83xx", BOARDS_IT83XX),
    ("ite_spi", BOARDS_IT83XX_SPI_PROGRAMMING),
    ("mchp_int_uart", BOARDS_MCHP_INT_UART),
)


def get_chip_from_board(board: str) -> Optional[str]:
    """Return the fallback EC chip type for a given board name, or None."""
    if not board:
        return None
    b_lower = board.lower().strip()
    for chip_type, board_set in CHIP_BOARD_SETS:
        if b_lower in board_set:
            return chip_type
    return None
