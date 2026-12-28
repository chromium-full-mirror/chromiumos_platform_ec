# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Tests for EC hardware reset from active, deep sleep, and hibernate modes."""

# pylint: disable=import-error, broad-exception-caught
from __future__ import annotations

import logging
import re
import time
from typing import Generator

import dagwood_utils
import pytest
from twister_harness import DeviceAdapter
from twister_harness import Shell
from twister_harness.exceptions import TwisterHarnessTimeoutException
import usb.core


logger = logging.getLogger(__name__)

BOOT_BANNER = "Booting Zephyr"
INITS_DONE_BANNER = "Inits done"
HIBERNATE_BANNER = "Hibernating until wake pin asserted."

SLEEP_MASK_FORCE_NO_DSLEEP = 1 << 15

BOOT_TIMEOUT_S = 10.0
HIBERNATE_BANNER_TIMEOUT_S = 5.0
HIBERNATE_SETTLE_S = 1.0
HIBERNATE_SILENCE_CHECK_S = 1.0
POWER_CYCLE_DELAY_S = 0.5

# prj.conf sets CONFIG_UART_CONSOLE_INPUT_EXPIRED_TIMEOUT=2000 and disables
# CONFIG_PLATFORM_EC_BOOT_NO_SLEEP, so waiting 5 s with no UART activity leaves
# ~3 s of margin to enter deep sleep.
DEEP_SLEEP_WAIT_S = 5.0
MIN_DEEP_SLEEP_DELTA_S = 0.5

CHIP_RE = re.compile(r"^Chip:\s+(\S+)\s+(\S+)\s+(\S+)", re.MULTILINE)
SLEEPMASK_RE = re.compile(r"sleep mask:\s*([0-9a-fA-F]+)", re.IGNORECASE)
DEEP_SLEEP_TIME_RE = re.compile(
    r"Time spent in deep-sleep:\s*(\d+\.\d+)s", re.IGNORECASE
)
TOTAL_TIME_RE = re.compile(r"Total time on:\s*(\d+\.\d+)s", re.IGNORECASE)
RESET_FLAGS_RE = re.compile(
    r"Reset flags:\s*0x([0-9a-fA-F]+)\s*\(([^)]*)\)", re.IGNORECASE
)


# TODO(b/515078423): Remove the VF251-VF255 workaround once
# cros_system_chip_revision() stops underflowing sub_version.
# cros_system_rtk_init() disables deep sleep for main_version == 0 and
# sub_version <= 5. cros_system_chip_revision() performs unsigned uint8_t
# subtraction (sub_version - 5), formatting sub_version 5 as "VF0" and wrapping
# 0..4 to "VF251"-"VF255".
REALTEK_AFFECTED_REVISIONS = frozenset(
    {"VF0", "VF251", "VF252", "VF253", "VF254", "VF255"}
)


def is_realtek_vf_silicon(vendor: str, revision: str) -> bool:
    """Return True for Realtek revisions affected by the deep-sleep reset bug."""
    return (
        vendor.lower() == "rtk"
        and revision.upper() in REALTEK_AFFECTED_REVISIONS
    )


def wait_for_line(
    dut: DeviceAdapter,
    substring: str,
    timeout: float,
) -> list[str]:
    """Read lines from the EC console until substring appears."""
    deadline = time.monotonic() + timeout
    lines: list[str] = []
    while time.monotonic() < deadline:
        remaining = max(0.05, min(0.5, deadline - time.monotonic()))
        try:
            line = dut.readline(timeout=remaining)
        except TwisterHarnessTimeoutException:
            continue
        lines.append(line)
        if substring in line:
            return lines

    joined = "\n".join(lines)
    raise AssertionError(
        f"Timed out after {timeout:.1f}s waiting for {substring!r}.\n"
        f"Captured output:\n{joined}"
    )


def get_chip_info(shell: Shell) -> tuple[str, str, str]:
    """Query 'version' on the EC and return (vendor, name, revision)."""
    output = "\n".join(shell.exec_command("version"))
    match = CHIP_RE.search(output)
    assert match, f"Failed to parse chip info from 'version':\n{output}"
    return match.group(1), match.group(2), match.group(3)


def get_sleepmask(shell: Shell) -> int:
    """Query 'sleepmask' on the EC and return its integer bitmask."""
    output = "\n".join(shell.exec_command("sleepmask"))
    match = SLEEPMASK_RE.search(output)
    assert match, f"Failed to parse 'sleepmask' output:\n{output}"
    return int(match.group(1), 16)


def get_idlestats(shell: Shell) -> tuple[float, float]:
    """Query 'idlestats' on the EC and return (deep_sleep_s, total_time_s)."""
    output = "\n".join(shell.exec_command("idlestats"))
    dsleep_match = DEEP_SLEEP_TIME_RE.search(output)
    total_match = TOTAL_TIME_RE.search(output)
    assert (
        dsleep_match and total_match
    ), f"Failed to parse 'idlestats' output:\n{output}"
    return float(dsleep_match.group(1)), float(total_match.group(1))


def get_reset_flags(shell: Shell) -> tuple[int, set[str]]:
    """Query 'sysinfo' on the EC and return (flags_value, flag_names)."""
    output = "\n".join(shell.exec_command("sysinfo"))
    match = RESET_FLAGS_RE.search(output)
    assert match, f"Failed to parse reset flags from 'sysinfo':\n{output}"
    value = int(match.group(1), 16)
    names = {tok.strip() for tok in match.group(2).split() if tok.strip()}
    return value, names


def _remaining_timeout(deadline: float, stage: str, total: float) -> float:
    """Return remaining seconds before deadline, raising AssertionError if past."""
    remaining = deadline - time.monotonic()
    assert remaining > 0, f"Timed out after {total:.1f}s waiting for {stage}"
    return remaining


def wait_for_boot(
    dut: DeviceAdapter,
    shell: Shell,
    timeout: float = BOOT_TIMEOUT_S,
) -> None:
    """Wait for Zephyr boot, EC init completion, and an interactive prompt."""
    deadline = time.monotonic() + timeout
    wait_for_line(
        dut, BOOT_BANNER, timeout=_remaining_timeout(deadline, "boot", timeout)
    )
    wait_for_line(
        dut,
        INITS_DONE_BANNER,
        timeout=_remaining_timeout(deadline, "inits done", timeout),
    )
    assert shell.wait_for_prompt(
        timeout=_remaining_timeout(deadline, "shell prompt", timeout)
    ), "EC shell prompt did not return after boot"
    dut.clear_buffer()


def power_cycle_ec_and_wait_for_boot(
    dut: DeviceAdapter,
    shell: Shell,
    dagwood_dev: usb.core.Device,
    timeout: float = BOOT_TIMEOUT_S,
) -> None:
    """Power-cycle the EC slot via Dagwood and wait for the shell prompt."""
    dut.clear_buffer()
    dagwood_utils.dw_req_power(dagwood_dev, False)
    time.sleep(POWER_CYCLE_DELAY_S)
    dagwood_utils.dw_req_power(dagwood_dev, True)
    wait_for_boot(dut, shell, timeout=timeout)


def reset_ec_and_wait_for_boot(
    dut: DeviceAdapter,
    shell: Shell,
    dagwood_dev: usb.core.Device,
    timeout: float = BOOT_TIMEOUT_S,
) -> None:
    """Pulse EC reset via Dagwood and wait for the Zephyr boot banner and shell."""
    dut.clear_buffer()
    logger.info("Pulsing EC reset pin via Dagwood")
    dagwood_utils.dw_ec_reset(dagwood_dev)
    wait_for_boot(dut, shell, timeout=timeout)


@pytest.fixture(autouse=True, name="recovery_state")
def recover_ec_on_exit(
    dut: DeviceAdapter,
    shell: Shell,
    dagwood_dev: usb.core.Device,
) -> Generator[dict[str, bool], None, None]:
    """Wake the EC before each test and power-cycle on exit if recovery needed."""
    state = {"power_cycle": False}
    try:
        # Ensure the EC is awake with a fresh UART idle holdoff window so the
        # first byte of a test command is not consumed as a wake interrupt.
        assert shell.wait_for_prompt(
            timeout=BOOT_TIMEOUT_S
        ), "EC shell prompt unavailable before test"
        yield state
    finally:
        try:
            if state["power_cycle"]:
                # Do not send `sleepmask off`, because cros_system_rtk_init()
                # sets SLEEP_MASK_FORCE_NO_DSLEEP on affected Realtek silicon.
                logger.warning(
                    "Test requested recovery; power-cycling slot to restore "
                    "default EC state"
                )
                power_cycle_ec_and_wait_for_boot(dut, shell, dagwood_dev)
            elif not shell.wait_for_prompt(timeout=3.0):
                logger.warning(
                    "EC console unresponsive after test; power-cycling slot"
                )
                power_cycle_ec_and_wait_for_boot(dut, shell, dagwood_dev)
        except Exception as err:
            logger.error("Failed to recover EC via power cycle: %s", err)


def test_reset_from_active(
    dut: DeviceAdapter,
    shell: Shell,
    dagwood_dev: usb.core.Device,
    recovery_state: dict[str, bool],
) -> None:
    """Verify EC hardware reset succeeds while deep sleep is disabled."""
    recovery_state["power_cycle"] = True
    shell.exec_command("sleepmask on")
    mask = get_sleepmask(shell)
    assert (
        mask & SLEEP_MASK_FORCE_NO_DSLEEP
    ), f"Expected SLEEP_MASK_FORCE_NO_DSLEEP set, got 0x{mask:08x}"

    reset_ec_and_wait_for_boot(dut, shell, dagwood_dev)
    recovery_state["power_cycle"] = False

    raw_flags, flags = get_reset_flags(shell)
    logger.info(
        "Post-active-reset flags: 0x%08x (%s)", raw_flags, sorted(flags)
    )
    assert (
        "reset-pin" in flags
    ), f"Expected 'reset-pin' reset flag after active reset, got 0x{raw_flags:08x} ({flags})"


def test_reset_from_deep_sleep(
    dut: DeviceAdapter,
    shell: Shell,
    dagwood_dev: usb.core.Device,
) -> None:
    """Verify EC hardware reset succeeds while the EC is in deep sleep."""
    vendor, name, revision = get_chip_info(shell)
    logger.info("Detected EC chip: %s %s %s", vendor, name, revision)

    mask = get_sleepmask(shell)
    if is_realtek_vf_silicon(vendor, revision):
        assert mask & SLEEP_MASK_FORCE_NO_DSLEEP, (
            f"Expected SLEEP_MASK_FORCE_NO_DSLEEP set at boot on "
            f"{vendor} {name} {revision}, got 0x{mask:08x}"
        )
        pytest.skip(
            f"Skipping deep-sleep reset test on {vendor} {name} {revision} "
            "due to known Realtek -VF silicon bug (b/476201042, b/515078423)"
        )

    assert (
        mask == 0
    ), f"Expected sleepmask 0x00000000 before deep sleep, got 0x{mask:08x}"

    dsleep_before, total_before = get_idlestats(shell)
    logger.info(
        "Before idle wait: deep_sleep=%.3fs total=%.3fs",
        dsleep_before,
        total_before,
    )
    time.sleep(DEEP_SLEEP_WAIT_S)

    assert shell.wait_for_prompt(
        timeout=BOOT_TIMEOUT_S
    ), "EC failed to wake on UART after deep-sleep check"
    dsleep_after, total_after = get_idlestats(shell)
    delta = dsleep_after - dsleep_before
    logger.info(
        "After idle wait: deep_sleep=%.3fs total=%.3fs (delta=%.3fs)",
        dsleep_after,
        total_after,
        delta,
    )
    assert delta >= MIN_DEEP_SLEEP_DELTA_S, (
        f"EC did not accumulate expected deep sleep "
        f"(delta={delta:.3f}s < {MIN_DEEP_SLEEP_DELTA_S:.3f}s)"
    )

    # Allow the UART console idle holdoff timer to expire so the EC is back in
    # deep sleep when the hardware reset pin is asserted.
    time.sleep(DEEP_SLEEP_WAIT_S)

    reset_ec_and_wait_for_boot(dut, shell, dagwood_dev)

    raw_flags, flags = get_reset_flags(shell)
    logger.info(
        "Post-deep-sleep-reset flags: 0x%08x (%s)", raw_flags, sorted(flags)
    )
    assert "reset-pin" in flags, (
        f"Expected 'reset-pin' reset flag after deep-sleep reset, "
        f"got 0x{raw_flags:08x} ({flags})"
    )


def test_reset_from_hibernate(
    dut: DeviceAdapter,
    shell: Shell,
    dagwood_dev: usb.core.Device,
) -> None:
    """Verify EC hardware reset succeeds while the EC is hibernating."""
    dut.clear_buffer()
    dut.write(b"hibernate\n")
    wait_for_line(dut, HIBERNATE_BANNER, timeout=HIBERNATE_BANNER_TIMEOUT_S)
    time.sleep(HIBERNATE_SETTLE_S)

    # Confirm the EC is halted in hibernate and does not reply to console input.
    dut.clear_buffer()
    dut.write(b"\nversion\n")
    deadline = time.monotonic() + HIBERNATE_SILENCE_CHECK_S
    while time.monotonic() < deadline:
        try:
            line = dut.readline(timeout=0.2)
        except TwisterHarnessTimeoutException:
            continue
        if line.strip():
            raise AssertionError(
                f"EC emitted unexpected output during hibernate: {line!r}"
            )

    reset_ec_and_wait_for_boot(dut, shell, dagwood_dev)

    raw_flags, flags = get_reset_flags(shell)
    logger.info(
        "Post-hibernate-reset flags: 0x%08x (%s)", raw_flags, sorted(flags)
    )
    assert "reset-pin" in flags, (
        f"Expected 'reset-pin' reset flag after hibernate reset, "
        f"got 0x{raw_flags:08x} ({flags})"
    )
    assert "hibernate" in flags, (
        f"Expected 'hibernate' reset flag after hibernate reset, "
        f"got 0x{raw_flags:08x} ({flags})"
    )
