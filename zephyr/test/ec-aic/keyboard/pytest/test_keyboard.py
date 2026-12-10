# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Tests for EC AIC keyboard matrix connectivity over the Dagwood flex cable."""

# pylint: disable=import-error, broad-exception-caught
from __future__ import annotations

import logging
import re
import time
from typing import Generator

import dagwood_utils
import pytest
from twister_harness import Shell
import usb.core


logger = logging.getLogger(__name__)

# Direct KSI lines on the 32-pin keyboard flex cable (excluding KSI0 and KSI3
# which route through GSC passthrough on the 200-pin MECC connector).
DIRECT_KSI_PINS = (1, 2, 4, 5, 6, 7)

# Direct KSO lines on the 32-pin keyboard flex cable (excluding KSO2 which
# routes through GSC passthrough on the 200-pin MECC connector).
DIRECT_KSO_PINS = (
    0,
    1,
    3,
    4,
    5,
    6,
    7,
    8,
    9,
    10,
    11,
    12,
    13,
    14,
    15,
    16,
    17,
)

ALL_KSO_COUNT = 18
ALL_KSI_COUNT = 8
SETTLE_DELAY_S = 0.01


def _bits_mask(pins: tuple[int, ...]) -> int:
    mask = 0
    for pin in pins:
        mask |= 1 << pin
    return mask


def _format_pin_list(prefix: str, mask: int, count: int) -> str:
    pins = [f"{prefix}{i}" for i in range(count) if mask & (1 << i)]
    return ", ".join(pins) if pins else "none"


def read_ec_row(shell: Shell) -> int:
    """Query 'kbd_test read' on the EC and return the active-low KSI bitmask."""
    lines = shell.exec_command("kbd_test read")
    output = "\n".join(lines)
    match = re.search(r"row:\s*0x([0-9a-fA-F]+)", output)
    assert match, f"Failed to parse 'kbd_test read' output:\n{output}"
    return int(match.group(1), 16)


@pytest.fixture(autouse=True)
def kbd_test_mode(
    shell: Shell,
    dagwood_dev: usb.core.Device,
) -> Generator[None, None, None]:
    """Release all KSI/KSO lines before and after each test."""
    dagwood_utils.dw_kbd_set_ksi(dagwood_dev, 0)
    shell.exec_command("kbd_test drive none")
    time.sleep(SETTLE_DELAY_S)
    try:
        yield
    finally:
        try:
            dagwood_utils.dw_kbd_set_ksi(dagwood_dev, 0)
        except Exception:
            pass
        try:
            shell.exec_command("kbd_test drive none")
        except Exception:
            pass


def test_flex_cable_kso_connectivity(
    shell: Shell,
    dagwood_dev: usb.core.Device,
) -> None:
    """Verify EC KSO -> Dagwood connectivity and flex cable orientation.

    Drives each KSO column LOW one at a time on the EC and verifies that
    Dagwood observes ONLY the corresponding KSO line going LOW. If the flex
    cable is disconnected or inserted upside-down, no KSO line will toggle;
    if the flex cable is reversed end-to-end, a different KSO/KSI line will
    toggle instead of the expected column.
    """
    direct_kso_mask = _bits_mask(DIRECT_KSO_PINS)

    # First verify all direct KSO lines idle HIGH when no column is driven.
    shell.exec_command("kbd_test drive none")
    time.sleep(SETTLE_DELAY_S)
    idle_kso, idle_ksi = dagwood_utils.dw_kbd_get_state(dagwood_dev)
    logger.info(
        "Idle Dagwood state (drive none): KSO=0x%05x KSI=0x%02x",
        idle_kso,
        idle_ksi,
    )
    stuck_low = direct_kso_mask & ~idle_kso
    assert stuck_low == 0, (
        "Direct KSO line(s) stuck LOW while EC is driving no columns: "
        f"{_format_pin_list('KSO', stuck_low, ALL_KSO_COUNT)} "
        f"(raw KSO=0x{idle_kso:05x}). Check keyboard flex cable."
    )

    # Sweep all 18 columns for diagnostic logging, asserting on DIRECT_KSO_PINS.
    failures: list[str] = []
    any_toggled = False
    for col in range(ALL_KSO_COUNT):
        shell.exec_command(f"kbd_test drive {col}")
        time.sleep(SETTLE_DELAY_S)
        kso, ksi = dagwood_utils.dw_kbd_get_state(dagwood_dev)
        low_kso = (~kso) & ((1 << ALL_KSO_COUNT) - 1)
        low_ksi = (~ksi) & ((1 << ALL_KSI_COUNT) - 1)
        logger.info(
            "EC drive KSO%d -> Dagwood low KSO=[%s] (0x%05x), low KSI=[%s] (0x%02x)",
            col,
            _format_pin_list("KSO", low_kso, ALL_KSO_COUNT),
            kso,
            _format_pin_list("KSI", low_ksi, ALL_KSI_COUNT),
            ksi,
        )

        if col not in DIRECT_KSO_PINS:
            continue

        low_direct = low_kso & direct_kso_mask
        expected = 1 << col
        if kso != idle_kso or ksi != idle_ksi:
            any_toggled = True
        if low_direct != expected:
            failures.append(
                f"KSO{col}: expected only KSO{col} LOW, observed low KSO=["
                f"{_format_pin_list('KSO', low_kso, ALL_KSO_COUNT)}], "
                f"low KSI=[{_format_pin_list('KSI', low_ksi, ALL_KSI_COUNT)}]"
            )

    shell.exec_command("kbd_test drive none")

    if failures:
        hint = (
            "No KSO signals toggled on Dagwood; keyboard flex cable may be "
            "disconnected or inserted with contacts facing away."
            if not any_toggled
            else "Observed mismatched KSO/KSI pin mapping; keyboard flex cable "
            "may be reversed or damaged."
        )
        pytest.fail(
            f"KSO flex cable connectivity check failed ({hint}):\n"
            + "\n".join(failures)
        )


def test_flex_cable_ksi_connectivity(
    shell: Shell,
    dagwood_dev: usb.core.Device,
) -> None:
    """Verify Dagwood KSI -> EC connectivity and flex cable orientation.

    Pulls each KSI row LOW one at a time on Dagwood and verifies that the EC
    observes ONLY the corresponding KSI bit active.
    """
    direct_ksi_mask = _bits_mask(DIRECT_KSI_PINS)

    # First verify no direct KSI rows are active when Dagwood releases all KSI.
    dagwood_utils.dw_kbd_set_ksi(dagwood_dev, 0)
    time.sleep(SETTLE_DELAY_S)
    idle_row = read_ec_row(shell)
    logger.info("Idle EC KSI row (Dagwood KSI=0x00): 0x%02x", idle_row)
    stuck_active = idle_row & direct_ksi_mask
    assert stuck_active == 0, (
        "Direct KSI line(s) stuck LOW while Dagwood is not driving KSI: "
        f"{_format_pin_list('KSI', stuck_active, ALL_KSI_COUNT)} "
        f"(raw row=0x{idle_row:02x}). Check keyboard flex cable."
    )

    failures: list[str] = []
    any_toggled = False
    for row in range(ALL_KSI_COUNT):
        dagwood_utils.dw_kbd_set_ksi(dagwood_dev, 1 << row)
        time.sleep(SETTLE_DELAY_S)
        ec_row = read_ec_row(shell)
        logger.info(
            "Dagwood drive KSI%d -> EC row=0x%02x ([%s])",
            row,
            ec_row,
            _format_pin_list("KSI", ec_row, ALL_KSI_COUNT),
        )

        if row not in DIRECT_KSI_PINS:
            continue

        active_direct = ec_row & direct_ksi_mask
        expected = 1 << row
        if ec_row != idle_row:
            any_toggled = True
        if active_direct != expected:
            failures.append(
                f"KSI{row}: expected only KSI{row} active, observed EC row=0x{ec_row:02x} "
                f"([{_format_pin_list('KSI', ec_row, ALL_KSI_COUNT)}])"
            )

    dagwood_utils.dw_kbd_set_ksi(dagwood_dev, 0)

    if failures:
        hint = (
            "No KSI signals toggled on EC; keyboard flex cable may be "
            "disconnected or inserted with contacts facing away."
            if not any_toggled
            else "Observed mismatched KSI pin mapping; keyboard flex cable "
            "may be reversed or damaged."
        )
        pytest.fail(
            f"KSI flex cable connectivity check failed ({hint}):\n"
            + "\n".join(failures)
        )
