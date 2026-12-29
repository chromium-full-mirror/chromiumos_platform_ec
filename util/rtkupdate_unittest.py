#!/usr/bin/env python3
# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Fake-PTY unit tests for util/rtkupdate CRC-32 and retry handling."""

from collections.abc import Callable
from dataclasses import dataclass
from dataclasses import field
import os
import pathlib
import pty
import select
import struct
import subprocess
import tempfile
import threading
import tty
from typing import Optional
import unittest
import zlib


DEFAULT_RTKUPDATE = (
    pathlib.Path(__file__).resolve().parents[1]
    / "build"
    / "host"
    / "util"
    / "rtkupdate"
)
PROCESS_TIMEOUT_SECS = 15

UART_SYNC = 0x5A
UART_SYNC_ACK = 0xA5
PKT_B_EXEC = 0x06
PKT_A_WRITE = 0x09

MONITOR_TAG = 0x4352544B
HEADER_ADDR = 0x20010000
DATA_ADDR = 0x20020000
MAX_ROUND_SIZE = 0x1000
CMD_SEL_ADDR = 0x2005F000
CMD_CRC_ADDR = 0x2005F004

CMD_FLASH_READ = 0xA5A5A5A5
CMD_ERASE_ONLY = 0x5A5A5A5A
CMD_WRITE_CRC32 = 0x3C3C3C3C
CMD_ERASE_ONLY_CRC32 = 0xC3C3C3C3
CMD_PROBE_OFFSET = 0x50524F42

FEATURE_ERASE_ONLY = 1 << 0
FEATURE_CRC32 = 1 << 1
METADATA_MAGIC = 0x464C414D

STATUS_LEGACY_OK = 0x03
STATUS_READ_OK = 0x05
STATUS_CRC_OK = 0x0B
STATUS_CRC_ERR = 0x51

WriteHook = Callable[["FakeBootrom", int, bytes], bool]
ExecHook = Callable[["FakeBootrom", int, int, int], Optional[bytes]]


def _checksum16(data: bytes) -> int:
    """Returns the 16-bit additive checksum used by the RTS5915 bootrom."""
    return sum(data) & 0xFFFF


def _round_crc32(cmd: int, spi_offset: int, size: int, data: bytes) -> int:
    """Matches compute_round_crc32() in rtk_flame_protocol.h."""
    hdr = struct.pack("<III", cmd, spi_offset, size)
    return zlib.crc32(hdr + data) & 0xFFFFFFFF


def _write_all(fd: int, data: bytes) -> None:
    """Writes all bytes to a PTY file descriptor, retrying short writes."""
    view = memoryview(data)
    while view:
        written = os.write(fd, view)
        if written <= 0:
            raise OSError("short PTY write")
        view = view[written:]


@dataclass
class FakeBootrom:
    """Minimal RTS5915 bootrom + rtk_flame simulator over a PTY."""

    features: Optional[int] = FEATURE_ERASE_ONLY | FEATURE_CRC32
    flash_size: int = 0x4000
    on_write: Optional[WriteHook] = None
    on_exec: Optional[ExecHook] = None
    sram: dict[int, int] = field(default_factory=dict)
    flash: bytearray = field(init=False)
    max_pkt_a_len: int = 0
    sync_count: int = 0
    exec_count: int = 0
    _stop: threading.Event = field(default_factory=threading.Event, init=False)

    def __post_init__(self) -> None:
        self.flash = bytearray([0xFF] * self.flash_size)

    def sram_write(self, addr: int, data: bytes) -> None:
        """Writes bytes into sparse simulated SRAM."""
        for offset, byte in enumerate(data):
            self.sram[addr + offset] = byte

    def sram_read(self, addr: int, length: int) -> bytes:
        """Reads bytes from sparse simulated SRAM (zero-filled if unset)."""
        return bytes(
            self.sram.get(addr + offset, 0) for offset in range(length)
        )

    def sram_u32(self, addr: int) -> int:
        """Reads a little-endian 32-bit word from simulated SRAM."""
        return struct.unpack("<I", self.sram_read(addr, 4))[0]

    def _read_exact(self, fd: int, count: int) -> Optional[bytes]:
        buf = bytearray()
        while len(buf) < count and not self._stop.is_set():
            ready, _, _ = select.select([fd], [], [], 0.05)
            if not ready:
                continue
            chunk = os.read(fd, count - len(buf))
            if not chunk:
                return None
            buf.extend(chunk)
        return bytes(buf) if len(buf) == count else None

    def _handle_packet_a(self, fd: int) -> bool:
        hdr = self._read_exact(fd, 5)
        if hdr is None:
            return False
        dlen = hdr[0] + 1
        addr = struct.unpack(">I", hdr[1:5])[0]
        rest = self._read_exact(fd, dlen + 2)
        if rest is None:
            return False
        payload, csum_bytes = rest[:dlen], rest[dlen:]
        body = bytes([PKT_A_WRITE]) + hdr + payload
        self.max_pkt_a_len = max(self.max_pkt_a_len, len(body) + 2)
        if _checksum16(body) != struct.unpack(">H", csum_bytes)[0]:
            _write_all(fd, b"\xff")
            return True
        if self.on_write is None or not self.on_write(self, addr, payload):
            self.sram_write(addr, payload)
        _write_all(fd, bytes([PKT_A_WRITE]))
        return True

    def _exec_crc32(self, cmd: int, src: int, dest: int, size: int) -> bytes:
        expected_crc = self.sram_u32(CMD_CRC_ADDR)
        data = (
            self.sram_read(DATA_ADDR, size) if cmd == CMD_WRITE_CRC32 else b""
        )
        if (
            size == 0
            or size > MAX_ROUND_SIZE
            or src != DATA_ADDR
            or _round_crc32(cmd, dest, size, data) != expected_crc
        ):
            return bytes([PKT_B_EXEC, STATUS_CRC_ERR])
        self.flash[dest : dest + size] = (
            data if cmd == CMD_WRITE_CRC32 else b"\xff" * size
        )
        self.sram_write(HEADER_ADDR + 4, struct.pack("<I", MAX_ROUND_SIZE + 1))
        return bytes([PKT_B_EXEC, STATUS_CRC_OK])

    def _exec_probe(self) -> bytes:
        if self.features is None:
            return bytes([PKT_B_EXEC, STATUS_LEGACY_OK])
        meta = struct.pack(
            "<I32sI", METADATA_MAGIC, b"rtk_flame-test", self.features
        )
        return meta + bytes([PKT_B_EXEC, STATUS_LEGACY_OK])

    def _exec_monitor(self) -> bytes:
        tag, size, src, dest = struct.unpack(
            "<IIII", self.sram_read(HEADER_ADDR, 16)
        )
        if tag != MONITOR_TAG:
            # spi_upload.c sets *flag_upload = 0x08 and returns -1 (0xFF).
            return bytes([PKT_B_EXEC, 0xFF])
        if dest == CMD_PROBE_OFFSET and size == 0:
            return self._exec_probe()

        cmd = self.sram_u32(CMD_SEL_ADDR)
        self.exec_count += 1
        if self.on_exec is not None:
            override = self.on_exec(self, cmd, dest, size)
            if override is not None:
                return override

        if cmd == CMD_FLASH_READ:
            reply = bytes(self.flash[dest : dest + size]) + bytes(
                [PKT_B_EXEC, STATUS_READ_OK]
            )
        elif cmd == CMD_ERASE_ONLY:
            self.flash[dest : dest + size] = b"\xff" * size
            reply = bytes([PKT_B_EXEC, STATUS_LEGACY_OK])
        elif cmd in (CMD_WRITE_CRC32, CMD_ERASE_ONLY_CRC32):
            reply = self._exec_crc32(cmd, src, dest, size)
        else:
            if size > 0:
                self.flash[dest : dest + size] = self.sram_read(src, size)
            reply = bytes([PKT_B_EXEC, STATUS_LEGACY_OK])
        return reply

    def _handle_packet_b(self, fd: int) -> bool:
        rest = self._read_exact(fd, 7)
        if rest is None:
            return False
        body = bytes([PKT_B_EXEC]) + rest[:5]
        if _checksum16(body) != struct.unpack(">H", rest[5:7])[0]:
            _write_all(fd, b"\xff")
            return True
        _write_all(fd, bytes([PKT_B_EXEC]))
        _write_all(fd, self._exec_monitor())
        return True

    def _serve(self, fd: int) -> None:
        try:
            while not self._stop.is_set():
                first = self._read_exact(fd, 1)
                if first is None:
                    break
                opcode = first[0]
                if opcode == UART_SYNC:
                    self.sync_count += 1
                    _write_all(fd, bytes([UART_SYNC_ACK]))
                elif opcode == PKT_A_WRITE:
                    if not self._handle_packet_a(fd):
                        break
                elif opcode == PKT_B_EXEC:
                    if not self._handle_packet_b(fd):
                        break
        except OSError:
            pass

    def run_rtkupdate(
        self, args: list[str]
    ) -> subprocess.CompletedProcess[str]:
        """Runs rtkupdate against this simulated bootrom over a PTY."""
        binary = os.environ.get("RTKUPDATE", str(DEFAULT_RTKUPDATE))
        if not os.path.isfile(binary):
            raise FileNotFoundError(f"rtkupdate binary not found: {binary}")
        controller_fd, follower_fd = pty.openpty()
        thread: Optional[threading.Thread] = None
        try:
            tty.setraw(follower_fd)
            dev_path = os.ttyname(follower_fd)
            self._stop.clear()
            thread = threading.Thread(
                target=self._serve, args=(controller_fd,), daemon=True
            )
            thread.start()
            return subprocess.run(
                [binary, f"--uart_device={dev_path}", *args],
                capture_output=True,
                text=True,
                timeout=PROCESS_TIMEOUT_SECS,
                check=False,
            )
        finally:
            self._stop.set()
            # Close follower first so any blocked write on controller gets EIO.
            os.close(follower_fd)
            if thread is not None:
                thread.join(timeout=2)
            os.close(controller_fd)


class RtkUpdateTest(unittest.TestCase):
    """Protocol and retry tests for util/rtkupdate."""

    def _run_flash(
        self, rom: FakeBootrom, image: bytes, spi_start: int = 0
    ) -> subprocess.CompletedProcess[str]:
        with tempfile.NamedTemporaryFile(delete=False) as tmp:
            tmp.write(image)
            path = tmp.name
        try:
            return rom.run_rtkupdate(
                [
                    "--method=flash",
                    f"--spi_start=0x{spi_start:x}",
                    f"--file={path}",
                ]
            )
        finally:
            os.unlink(path)

    def test_crc32_write_and_erase_only(self) -> None:
        """Uses 64-byte framed Packet A, CRC-32 write/erase, and resets CMD."""
        cmds: list[tuple[int, int, int]] = []

        def record_exec(
            _rom: FakeBootrom, cmd: int, dest: int, size: int
        ) -> Optional[bytes]:
            cmds.append((cmd, dest, size))

        rom = FakeBootrom(on_exec=record_exec)
        rom.flash[:0x2000] = b"\x55" * 0x2000
        round0 = bytes((i * 31) & 0xFF for i in range(MAX_ROUND_SIZE))
        image = round0 + (b"\xff" * MAX_ROUND_SIZE)

        res = self._run_flash(rom, image)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertLessEqual(rom.max_pkt_a_len, 64)
        self.assertEqual(
            cmds,
            [
                (CMD_WRITE_CRC32, 0, 0),
                (CMD_WRITE_CRC32, 0, MAX_ROUND_SIZE),
                (CMD_ERASE_ONLY_CRC32, MAX_ROUND_SIZE, MAX_ROUND_SIZE),
            ],
        )
        self.assertEqual(bytes(rom.flash[:0x2000]), image)
        self.assertEqual(rom.sram_u32(CMD_SEL_ADDR), 0)
        self.assertIn("crc=0", res.stdout)

    def test_arm_crc32_retries_after_stale_ack(self) -> None:
        """Retries arm_crc32_mode() when the first CMD_SEL write is dropped."""
        dropped = False

        def drop_first_arm_cmd(
            _rom: FakeBootrom, addr: int, _payload: bytes
        ) -> bool:
            nonlocal dropped
            if not dropped and addr == CMD_SEL_ADDR:
                dropped = True
                return True
            return False

        rom = FakeBootrom(on_write=drop_first_arm_cmd)
        image = bytes([0xA5] * 256)
        res = self._run_flash(rom, image)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("CRC-32 arm retry", res.stderr)
        self.assertEqual(bytes(rom.flash[: len(image)]), image)

    def test_crc32_mismatch_retries_and_recovers(self) -> None:
        """Re-syncs and re-uploads a round when SRAM CRC-32 mismatches."""
        corrupted = False

        def corrupt_once(
            sim: FakeBootrom, cmd: int, _dest: int, size: int
        ) -> Optional[bytes]:
            nonlocal corrupted
            if not corrupted and cmd == CMD_WRITE_CRC32 and size > 0:
                corrupted = True
                sim.sram[DATA_ADDR] ^= 0x01

        rom = FakeBootrom(on_exec=corrupt_once)
        image = bytes((i * 17) & 0xFF for i in range(MAX_ROUND_SIZE))
        res = self._run_flash(rom, image)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertEqual(bytes(rom.flash[: len(image)]), image)
        self.assertGreaterEqual(rom.sync_count, 2)
        self.assertIn("crc=1", res.stdout)

    def test_crc32_mismatch_exhausts_retries(self) -> None:
        """Fails without erasing flash after 5 consecutive CRC mismatches."""

        def always_corrupt(
            sim: FakeBootrom, cmd: int, _dest: int, size: int
        ) -> Optional[bytes]:
            if cmd == CMD_WRITE_CRC32 and size > 0:
                sim.sram[DATA_ADDR] ^= 0xFF

        rom = FakeBootrom(on_exec=always_corrupt)
        original = bytes([0x33] * 256)
        rom.flash[: len(original)] = original
        res = self._run_flash(rom, bytes([0x77] * 256))
        self.assertNotEqual(res.returncode, 0)
        self.assertEqual(bytes(rom.flash[: len(original)]), original)
        self.assertIn("after 5 retries", res.stderr)

    def test_unexpected_legacy_ok_rearms_and_recovers(self) -> None:
        """Re-arms CRC-32 mode on an unexpected legacy 0x06 0x03 reply."""
        injected = False

        def spoof_legacy(
            _sim: FakeBootrom, cmd: int, _dest: int, size: int
        ) -> Optional[bytes]:
            nonlocal injected
            if not injected and cmd == CMD_WRITE_CRC32 and size > 0:
                injected = True
                return bytes([PKT_B_EXEC, STATUS_LEGACY_OK])
            return None

        rom = FakeBootrom(on_exec=spoof_legacy)
        image = bytes([0x5A] * 256)
        res = self._run_flash(rom, image)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("unexpected legacy 0x03", res.stderr)
        self.assertEqual(bytes(rom.flash[: len(image)]), image)

    def test_exec_monitor_flushes_stale_byte_before_retry(self) -> None:
        """Flushes trailing stale RX bytes before retrying Packet B."""
        injected = False

        def inject_trailing_byte(
            _sim: FakeBootrom, cmd: int, _dest: int, size: int
        ) -> Optional[bytes]:
            nonlocal injected
            if not injected and cmd == CMD_WRITE_CRC32 and size > 0:
                injected = True
                # Extra trailing 0x06 would shift retry framing without flush.
                return bytes([0x99, 0x99, PKT_B_EXEC])
            return None

        rom = FakeBootrom(on_exec=inject_trailing_byte)
        image = bytes([0xC3] * 256)
        res = self._run_flash(rom, image)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertEqual(bytes(rom.flash[: len(image)]), image)

    def test_legacy_monitor_fallback(self) -> None:
        """Falls back to legacy writes when the monitor returns no metadata."""
        rom = FakeBootrom(features=None)
        image = bytes([0x42] * 256)
        res = self._run_flash(rom, image)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertEqual(bytes(rom.flash[: len(image)]), image)
        self.assertIn("CRC-32 verification disabled", res.stdout)

    def test_read_bin_retries_after_bad_status(self) -> None:
        """Retries a chunk in read_chunk() when completion status is wrong."""
        failed_once = False

        def bad_read_status(
            sim: FakeBootrom, cmd: int, dest: int, size: int
        ) -> Optional[bytes]:
            nonlocal failed_once
            if not failed_once and cmd == CMD_FLASH_READ:
                failed_once = True
                return bytes(sim.flash[dest : dest + size]) + bytes(
                    [PKT_B_EXEC, 0xFF]
                )
            return None

        rom = FakeBootrom(on_exec=bad_read_status)
        expected = bytes((i * 13) & 0xFF for i in range(64))
        rom.flash[: len(expected)] = expected
        with tempfile.NamedTemporaryFile(delete=False) as tmp:
            out_path = tmp.name
        try:
            res = rom.run_rtkupdate(
                [
                    "--method=read_bin",
                    "--spi_start=0x0",
                    f"--file={out_path}",
                    f"--bin_length={len(expected)}",
                ]
            )
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            self.assertEqual(pathlib.Path(out_path).read_bytes(), expected)
            self.assertIn("read=1", res.stdout)
        finally:
            os.unlink(out_path)


if __name__ == "__main__":
    unittest.main()
