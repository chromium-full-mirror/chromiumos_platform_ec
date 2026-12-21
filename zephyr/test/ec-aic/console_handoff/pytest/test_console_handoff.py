# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Tests for EC UART shell stop/flush/start handoff on real silicon."""

# pylint: disable=import-error
from __future__ import annotations

from contextlib import contextmanager
import logging
import re
import time
from typing import Iterator

import serial
from twister_harness import DeviceAdapter
from twister_harness import Shell


logger = logging.getLogger(__name__)

READY_TAG = bytes([0xEC, 0xA5, 0x5A, 0xC3])
TX_SAT_LINES = 24
RX_RACE_LINES = 12


@contextmanager
def raw_uart_session(
    dut: DeviceAdapter,
    shell: Shell,
) -> Iterator[serial.Serial]:
    """Detach Twister's line-buffered reader for binary UART access."""
    assert shell.wait_for_prompt(
        timeout=10.0
    ), "EC shell prompt not ready before handoff"
    serial_cfg = dut.device_config.serial_configs[0]

    dut.disconnect()
    dut.stop_reader()

    ser = serial.Serial(
        serial_cfg.port,
        baudrate=serial_cfg.baud,
        bytesize=serial.EIGHTBITS,
        parity=serial.PARITY_NONE,
        stopbits=serial.STOPBITS_ONE,
        timeout=0.05,
    )
    try:
        time.sleep(0.02)
        ser.reset_input_buffer()
        yield ser
    finally:
        ser.close()
        dut.connect()
        dut.start_reader()
        dut.clear_buffer()
        assert shell.wait_for_prompt(
            timeout=10.0
        ), "EC shell prompt did not resume after handoff"


def read_until(
    ser: serial.Serial,
    token: bytes,
    timeout: float = 3.0,
    initial: bytes = b"",
    expect_empty_tail: bool = False,
) -> tuple[bytes, bytes]:
    """Read raw bytes until token arrives, returning (prefix, tail)."""
    buf = bytearray(initial)
    deadline = time.monotonic() + timeout

    while time.monotonic() < deadline:
        idx = buf.find(token)
        if idx >= 0:
            tail = bytes(buf[idx + len(token) :])
            if expect_empty_tail:
                assert not tail, f"Unexpected trailing bytes: {tail!r}"
            logger.info("Matched %r (%d prefix bytes)", token, idx)
            return bytes(buf[:idx]), tail

        chunk = ser.read(max(1, ser.in_waiting))
        if chunk:
            buf.extend(chunk)

    raise AssertionError(
        f"Timed out waiting for {token!r}; received {bytes(buf)!r}"
    )


def exchange_raw(
    ser: serial.Serial,
    payload: bytes,
    timeout: float = 2.0,
) -> None:
    """Send raw length-prefixed payload and verify exact bitwise-inverted echo."""
    stale = ser.read(ser.in_waiting)
    assert not stale, f"Unexpected stale bytes before raw TX: {stale!r}"

    ser.write(bytes([len(payload)]) + payload)
    ser.flush()

    buf = bytearray()
    deadline = time.monotonic() + timeout
    while len(buf) < len(payload) and time.monotonic() < deadline:
        chunk = ser.read(len(payload) - len(buf))
        if chunk:
            buf.extend(chunk)

    assert len(buf) == len(
        payload
    ), f"Expected {len(payload)} raw bytes, got {len(buf)}: {bytes(buf)!r}"
    expected = bytes((b ^ 0xFF) for b in payload)
    assert (
        bytes(buf) == expected
    ), f"Raw echo mismatch: got {bytes(buf)!r}, expected {expected!r}"
    logger.info("Raw UART echo ok (%d bytes)", len(payload))


def get_poison_count(shell: Shell) -> int:
    """Query 'handoff poison_count' from the EC shell."""
    output = "\n".join(shell.exec_command("handoff poison_count"))
    match = re.search(r"poison=(\d+)", output)
    assert match, f"Failed to parse 'handoff poison_count':\n{output}"
    return int(match.group(1))


def test_raw_binary_roundtrip_and_shell_resume(
    dut: DeviceAdapter,
    shell: Shell,
) -> None:
    """Verify binary framing (control chars + high-bit bytes) and shell resume."""
    payload = bytes(
        [0x00, ord("\r"), ord("\n"), 0x03, 0x1B, 0x7F, ord("\t"), 0xEC, 0xFF]
    ) + bytes(((i * 7 + 3) & 0xFF) for i in range(55))

    with raw_uart_session(dut, shell) as ser:
        ser.write(b"handoff run basic\n")
        ser.flush()
        read_until(ser, READY_TAG, expect_empty_tail=True)
        exchange_raw(ser, payload)


def test_stop_drains_saturated_tx(
    dut: DeviceAdapter,
    shell: Shell,
) -> None:
    """Verify uart_shell_stop drains a blocked shell TX writer cleanly."""
    with raw_uart_session(dut, shell) as ser:
        ser.write(b"handoff run tx_sat\n")
        ser.flush()
        prefix, _ = read_until(
            ser, READY_TAG, timeout=4.0, expect_empty_tail=True
        )
        text = prefix.decode("ascii")
        for i in range(TX_SAT_LINES):
            expected = (
                f"LINE:{i:02d}:"
                "0123456789abcdef0123456789abcdef0123456789abcdef0123456"
            )
            assert expected in text, f"Missing TX line {expected!r} in:\n{text}"
        exchange_raw(ser, b"\x00\x55\xaa\xff\xec")


def test_buffered_rx_command_dropped_during_stop_flush(
    dut: DeviceAdapter,
    shell: Shell,
) -> None:
    """Verify queued RX shell commands do not execute while TX flushes."""
    before_poison = get_poison_count(shell)
    with raw_uart_session(dut, shell) as ser:
        ser.write(b"handoff run rx_race\n")
        ser.flush()
        pre, rem = read_until(ser, b"LINE:00:")
        ser.write(b"handoff poison\r\n\x01\x02\x03")
        ser.flush()
        post, _ = read_until(
            ser, READY_TAG, timeout=4.0, initial=rem, expect_empty_tail=True
        )

        text = (pre + b"LINE:00:" + post).decode("ascii", errors="strict")
        assert "poison=" not in text, f"Poison command executed:\n{text}"
        for i in range(RX_RACE_LINES):
            expected = (
                f"LINE:{i:02d}:"
                "0123456789abcdef0123456789abcdef0123456789abcdef0123456"
            )
            assert expected in text, f"Missing RX race line {expected!r}"
        exchange_raw(ser, b"\x10\x20\x30\x40")

    assert get_poison_count(shell) == before_poison


def test_stop_when_already_shell_stopped(
    dut: DeviceAdapter,
    shell: Shell,
) -> None:
    """Verify uart_shell_stop works when shell is already in INITIALIZED state."""
    before_poison = get_poison_count(shell)
    with raw_uart_session(dut, shell) as ser:
        ser.write(b"handoff run pre_stopped\n")
        ser.flush()
        pre, rem = read_until(ser, b"PRESTOP_READY\r\n")
        ser.write(b"handoff poison\r\n")
        ser.flush()
        post, _ = read_until(
            ser, READY_TAG, timeout=4.0, initial=rem, expect_empty_tail=True
        )

        combined = pre + post
        assert (
            b"poison=" not in combined
        ), f"Poison command executed while pre-stopped: {combined!r}"
        exchange_raw(ser, b"\xaa\xbb\xcc\xdd")

    assert get_poison_count(shell) == before_poison


def test_raw_rx_burst_and_overflow_recovery(
    dut: DeviceAdapter,
    shell: Shell,
) -> None:
    """Verify multi-FIFO 96B raw RX burst and >128B overflow recovery."""
    burst_payload = bytes(((i * 13 + 5) & 0xFF) for i in range(96))
    with raw_uart_session(dut, shell) as ser:
        ser.write(b"handoff run basic\n")
        ser.flush()
        read_until(ser, READY_TAG, expect_empty_tail=True)
        exchange_raw(ser, burst_payload)

    with raw_uart_session(dut, shell) as ser:
        ser.write(b"handoff run overflow\n")
        ser.flush()
        read_until(ser, READY_TAG, expect_empty_tail=True)
        ser.write(b"\x55\xaa" * 96)
        ser.flush()
        read_until(ser, READY_TAG, timeout=3.0, expect_empty_tail=True)
        exchange_raw(ser, b"\xde\xad\xbe\xef")


def test_idle_pm_handoff(
    dut: DeviceAdapter,
    shell: Shell,
) -> None:
    """Verify UART handoff across idle/PM sleep transitions."""
    with raw_uart_session(dut, shell) as ser:
        ser.write(b"handoff run idle\n")
        ser.flush()
        read_until(ser, READY_TAG, expect_empty_tail=True)
        time.sleep(0.06)
        exchange_raw(ser, bytes(range(32)))


def test_repeated_handoff_cycles(
    dut: DeviceAdapter,
    shell: Shell,
) -> None:
    """Verify 10 consecutive handoff cycles preserve clean shell state."""
    before_poison = get_poison_count(shell)
    for cycle in range(10):
        payload = bytes([0x00, ord("\r"), ord("\n"), 0xEC, 0xFF]) + bytes(
            ((i + cycle) & 0xFF) for i in range(cycle * 3)
        )
        with raw_uart_session(dut, shell) as ser:
            ser.write(b"handoff run basic\n")
            ser.flush()
            read_until(ser, READY_TAG, expect_empty_tail=True)
            exchange_raw(ser, payload)

    assert get_poison_count(shell) == before_poison
