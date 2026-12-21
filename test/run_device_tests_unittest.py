#!/usr/bin/env python3
# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Unit tests for test/run_device_tests.py."""

from __future__ import annotations

import argparse
import collections
from collections.abc import Mapping, Sequence
import dataclasses
import datetime
import errno
import io
import os
from pathlib import Path
import select
import shutil
import signal
import socket
import subprocess
import tempfile
import tty
import types
from typing import BinaryIO, Literal
import unittest
from unittest import mock

import run_device_tests


_REAL_SELECT = select.select


@dataclasses.dataclass
class _FakeClock:
    """Deterministic monotonic clock for unit tests."""

    now: float = 0.0
    sleeps: list[float] = dataclasses.field(default_factory=list)

    def monotonic(self) -> float:
        """Return the current fake monotonic timestamp."""
        return self.now

    def sleep(self, secs: float) -> None:
        """Record a sleep duration and advance the fake clock."""
        self.sleeps.append(secs)
        self.now += secs


@dataclasses.dataclass
class _FakeConsole:
    """In-memory console stream backed by _FakeClock."""

    clock: _FakeClock
    events: list[tuple[Literal["read", "write"], bytes]] = dataclasses.field(
        default_factory=list
    )
    _queue: collections.deque[tuple[float, bytes | None]] = dataclasses.field(
        default_factory=collections.deque, init=False
    )
    _buf: bytearray = dataclasses.field(default_factory=bytearray, init=False)

    @property
    def writes(self) -> list[bytes]:
        """Return all byte chunks written to the console, in order."""
        return [data for kind, data in self.events if kind == "write"]

    def prebuffer(self, *args: bytes) -> None:
        """Buffer bytes already unread in the console before reading."""
        for chunk in args:
            self._buf.extend(chunk)

    def feed(
        self,
        *args: bytes | None,
        delay: datetime.timedelta = datetime.timedelta(),
    ) -> None:
        """Queue console lines, each arriving after delay."""
        delay_secs = delay.total_seconds()
        self._queue.extend((delay_secs, line) for line in args)

    def select(
        self,
        rlist: Sequence[object],
        _wlist: Sequence[object],
        _xlist: Sequence[object],
        timeout: float,
    ) -> tuple[list[object], list[object], list[object]]:
        """Simulate select.select() backed by the fake clock."""
        if self._buf:
            return list(rlist), [], []

        if self._queue:
            delay, item = self._queue.popleft()
            if delay >= timeout:
                self._queue.appendleft((delay - timeout, item))
            elif item is not None:
                self.clock.now += delay
                if item:
                    self.events.append(("read", item))
                    self._buf.extend(item)
                else:
                    # EOF is sticky on a real stream.
                    self._queue.appendleft((0.0, b""))
                return list(rlist), [], []

        self.clock.now += timeout
        return [], [], []

    def read(self, size: int = 1) -> bytes:
        """Read up to size bytes from the buffered console output."""
        chunk = bytes(self._buf[:size])
        del self._buf[:size]
        return chunk

    def write(self, data: bytes) -> int:
        """Record console input bytes and return the byte count."""
        self.events.append(("write", data))
        return len(data)

    def flush(self) -> None:
        """No-op console flush."""


@dataclasses.dataclass
class _FakeProcess:
    """In-memory subprocess.Popen fake for unit tests."""

    pid: int = 12345
    stdin: None = None
    stdout: io.BytesIO = dataclasses.field(default_factory=io.BytesIO)
    waited: bool = False

    def poll(self) -> int | None:
        """Return None to indicate the process is still running."""
        return None

    def wait(self, timeout: float | None = None) -> int:
        """Mark the process as reaped and return a zero exit status."""
        del timeout
        self.waited = True
        return 0

    def __enter__(self) -> _FakeProcess:
        return self

    def __exit__(self, *args: object) -> None:
        del args


@dataclasses.dataclass
class _FakeReadStream:
    """In-memory stream fake for fault-injecting _drain_console() reads."""

    responses: collections.deque[bytes | None | Exception] = dataclasses.field(
        default_factory=collections.deque
    )

    def select(
        self,
        rlist: Sequence[object],
        _wlist: Sequence[object],
        _xlist: Sequence[object],
        _timeout: float,
    ) -> tuple[list[object], list[object], list[object]]:
        """Report readable while scripted responses remain."""
        if self.responses:
            return list(rlist), [], []
        return [], [], []

    def read(self, size: int = -1) -> bytes | None:
        """Return or raise the next scripted read outcome."""
        del size
        outcome = self.responses.popleft()
        if isinstance(outcome, Exception):
            raise outcome
        return outcome


# pylint: disable=unused-argument
@dataclasses.dataclass
class _FakePlatform(run_device_tests.Platform):
    """In-memory Platform fake for flash_and_run_test() unit tests."""

    console_pty: str | None = None
    get_console_calls: list[run_device_tests.BoardConfig] = dataclasses.field(
        default_factory=list
    )
    attached_consoles: list[BinaryIO | None] = dataclasses.field(
        default_factory=list
    )
    events: list[str] = dataclasses.field(default_factory=list)

    def get_console(
        self, board_config: run_device_tests.BoardConfig
    ) -> str | None:
        """Record the board_config query and return the configured PTY path."""
        self.get_console_calls.append(board_config)
        return self.console_pty

    def attach_console(self, console: BinaryIO | None) -> None:
        """Record the attached console stream."""
        self.attached_consoles.append(console)
        self.events.append(
            "detach_console" if console is None else "attach_console"
        )

    def discard_console_input(self) -> None:
        """Record a console-input discard request."""
        self.events.append("discard_console_input")

    def hw_write_protect(self, enable: bool) -> None:
        """Record a hardware write-protect toggle."""
        self.events.append(f"hw_write_protect({enable})")

    def power(
        self, board_config: run_device_tests.BoardConfig, power_on: bool
    ) -> None:
        """Record a board power toggle."""
        self.events.append(f"power({power_on})")

    def flash(
        self,
        board_config: run_device_tests.BoardConfig,
        image_path: str,
        flasher: str,
        remote_ip: str,
        remote_port: int,
        test_config: run_device_tests.TestConfig,
        zephyr: bool,
    ) -> bool:
        """Record flashing and succeed immediately."""
        self.events.append("flash")
        return True

    def cleanup(self) -> None:
        """Record platform cleanup."""
        self.events.append("cleanup")

    def skip_test(
        self,
        test_config: run_device_tests.TestConfig,
        board_config: run_device_tests.BoardConfig,
        zephyr: bool,
    ) -> bool:
        """Never skip tests."""
        return False


@dataclasses.dataclass
class _FakeSocket:
    """In-memory TCP socket fake for remote console unit tests."""

    console: io.BytesIO = dataclasses.field(default_factory=io.BytesIO)
    connected_addr: tuple[str, int] | None = None

    def connect(self, address: tuple[str, int]) -> None:
        """Record the remote endpoint address."""
        self.connected_addr = address

    def setblocking(self, flag: bool) -> None:
        """No-op socket blocking mode toggle."""

    def makefile(self, mode: str = "r", buffering: int = -1) -> io.BytesIO:
        """Return the in-memory console stream."""
        return self.console

    def __enter__(self) -> _FakeSocket:
        return self

    def __exit__(self, *args: object) -> None:
        pass


# pylint: enable=unused-argument


# pylint: disable=missing-function-docstring,protected-access
# pylint: disable=too-many-public-methods
class RunDeviceTestsTest(unittest.TestCase):
    """Tests for run_device_tests."""

    def setUp(self) -> None:
        super().setUp()
        self.clock = _FakeClock()
        self.console = _FakeConsole(self.clock)
        self.enterContext(
            mock.patch(
                "run_device_tests.time.monotonic",
                side_effect=self.clock.monotonic,
            )
        )
        self.enterContext(
            mock.patch(
                "run_device_tests.time.sleep",
                side_effect=self.clock.sleep,
            )
        )
        self.enterContext(
            mock.patch(
                "run_device_tests.select.select",
                side_effect=self.console.select,
            )
        )
        self.mock_killpg = self.enterContext(
            mock.patch("run_device_tests.os.killpg", autospec=True)
        )

    def test_single_check_failed_regex_matches_failures(self) -> None:
        regex = run_device_tests.SINGLE_CHECK_FAILED_REGEX
        self.assertIsNotNone(
            regex.match("test/foo.c:42: ASSERTION failed: x == y")
        )
        self.assertIsNotNone(
            regex.match('assertion "x == y" failed: file "test/foo.c", line 42')
        )
        self.assertIsNotNone(
            regex.match("    FAIL - test_foo in 0.001 seconds")
        )

    def test_single_check_failed_regex_ignores_driver_errors(self) -> None:
        regex = run_device_tests.SINGLE_CHECK_FAILED_REGEX
        self.assertIsNone(
            regex.match(
                "[0.012345 egis630_pal: SPI PAL transaction failed: -116]"
            )
        )
        self.assertIsNone(regex.match("Pass: all checks succeeded"))

    def test_power_cycle_sleeps_for_reboot_timeout(self) -> None:
        platform = mock.create_autospec(
            run_device_tests.Platform, instance=True
        )
        board = run_device_tests.HELIPILOT_CONFIG

        run_device_tests.power_cycle(platform, board)

        self.assertEqual(
            platform.power.call_args_list,
            [
                mock.call(board, power_on=False),
                mock.call(board, power_on=True),
            ],
        )
        self.assertEqual(self.clock.sleeps, [3.0, 3.0])

    def _feed_boot(
        self,
        image: str = "RW",
        *,
        board: str = "helipilot",
    ) -> list[bytes]:
        lines = [
            f"[Image: {image}, {board}]\r\n".encode(),
            b"[0.001 Inits done]\r\n",
        ]
        self.console.feed(*lines)
        return lines

    def _run_test(
        self,
        test: run_device_tests.TestConfig,
        *,
        board: run_device_tests.BoardConfig = run_device_tests.HELIPILOT_CONFIG,
        zephyr: bool = False,
        output: bytes | None = b"Pass!\r\n",
    ) -> bool:
        if output is not None:
            self.console.feed(output)
        return run_device_tests.run_test(
            test,
            board,
            self.console,
            zephyr=zephyr,
        )

    def test_run_test_ro_image_waits_for_rw_then_ro_boot(self) -> None:
        rw_boot = [
            b"[Image: RO, bloonchipper-0.0.0]\r\n",
            b"[0.000592 Inits done]\r\n",
            b"[Image: RW, bloonchipper-0.0.0]\r\n",
            b"[0.000630 Inits done]\r\n",
        ]
        ro_boot = [
            b"Rebooting!\r\n",
            b"[Image: RO, bloonchipper-0.0.0]\r\n",
            b"[Reset cause: soft stay-in-ro]\r\n",
            b"[0.000610 Inits done]\r\n",
        ]
        result_line = b"TESTSUITE malloc succeeded\r\n"
        self.console.feed(*rw_boot, *ro_boot)
        test = run_device_tests.TestConfig(
            test_name="malloc",
            imagetype_to_use=run_device_tests.ImageType.RO,
        )

        passed = self._run_test(
            test,
            board=run_device_tests.BLOONCHIPPER_CONFIG,
            zephyr=True,
            output=result_line,
        )

        self.assertTrue(passed)
        self.assertEqual(
            self.console.events,
            [
                *[("read", line) for line in rw_boot],
                ("write", b"\nreboot ro\n"),
                *[("read", line) for line in ro_boot],
                ("write", b"\nztest run-all\n"),
                ("read", result_line),
            ],
        )

    def test_run_test_ro_ec_reboots_to_ro_and_runs_test(self) -> None:
        self._feed_boot("RW")
        self._feed_boot("RO")
        test = run_device_tests.TestConfig(
            test_name="abort",
            imagetype_to_use=run_device_tests.ImageType.RO,
        )

        self.assertTrue(self._run_test(test))
        self.assertEqual(
            self.console.writes,
            [b"\nreboot ro\n", b"\nruntest \n"],
        )

    def test_run_test_rw_ec_with_args_joins_test_args(self) -> None:
        self._feed_boot()
        test = run_device_tests.TestConfig(
            test_name="fp_transport",
            test_args=["spi", "dma"],
        )

        self.assertTrue(self._run_test(test))
        self.assertEqual(self.console.writes, [b"\nruntest spi dma\n"])

    def test_run_test_rw_zephyr_without_args_runs_all_suites(self) -> None:
        self._feed_boot()
        test = run_device_tests.TestConfig(test_name="flash_protection_rw")

        self.assertTrue(self._run_test(test, zephyr=True))
        self.assertEqual(self.console.writes, [b"\nztest run-all\n"])

    def test_run_test_rw_zephyr_with_args_runs_matching_testcase(self) -> None:
        self._feed_boot()
        test = run_device_tests.TestConfig(
            test_name="fp_transport",
            test_args=["spi", "dma"],
        )

        self.assertTrue(
            self._run_test(
                test,
                zephyr=True,
                output=b"TESTSUITE fp_transport_spi_dma succeeded\r\n",
            )
        )
        self.assertEqual(
            self.console.writes,
            [b"\nztest run-testcase fp_transport_spi_dma\n"],
        )

    def test_run_test_ec_production_app_writes_no_command(self) -> None:
        test = run_device_tests.TestConfig(
            test_name="production_app_test",
            finish_regexes=[run_device_tests.RW_IMAGE_BOOTED_REGEX],
            apptype_to_use=run_device_tests.ApplicationType.PRODUCTION,
        )

        self.assertTrue(
            self._run_test(test, output=b"[Image: RW, helipilot]\r\n")
        )
        self.assertEqual(self.console.writes, [])

    def test_run_test_zephyr_production_app_writes_no_command(self) -> None:
        test = run_device_tests.TestConfig(
            test_name="production_app_test",
            finish_regexes=[run_device_tests.RW_IMAGE_BOOTED_REGEX],
            apptype_to_use=run_device_tests.ApplicationType.PRODUCTION,
        )

        self.assertTrue(
            self._run_test(
                test, zephyr=True, output=b"[Image: RW, helipilot]\r\n"
            )
        )
        self.assertEqual(self.console.writes, [])

    def test_run_test_zephyr_upstream_writes_no_command(self) -> None:
        test = run_device_tests.TestConfig(
            zephyr_name="cpp.main.newlib",
            test_name="zephyr_cpp_newlib",
            finish_regexes=[run_device_tests.ALL_TESTS_PASSED_REGEX_ZEPHYR],
        )

        self.assertTrue(
            self._run_test(
                test, zephyr=True, output=b"PROJECT EXECUTION SUCCESSFUL\r\n"
            )
        )
        self.assertEqual(self.console.writes, [])

    def _make_console_path(self, ready_at: datetime.timedelta) -> Path:
        console_path = Path("/tmp/renode-uart")
        ready_at_secs = ready_at.total_seconds()

        def is_char_device(path: Path) -> bool:
            return path == console_path and self.clock.now >= ready_at_secs

        self.enterContext(
            mock.patch.object(
                Path,
                "is_char_device",
                autospec=True,
                side_effect=is_char_device,
            )
        )
        return console_path

    def test_renode_wait_for_console_succeeds_before_timeout(self) -> None:
        process = _FakeProcess()
        platform = run_device_tests.Renode()
        platform.process = process

        ready = platform._wait_for_console(
            self._make_console_path(datetime.timedelta(milliseconds=100)),
            Path("/tmp/renode.log"),
            timeout=datetime.timedelta(milliseconds=200),
        )

        self.assertTrue(ready)
        self.assertIs(platform.process, process)
        self.assertEqual(self.clock.sleeps, [0.1, 1])
        self.mock_killpg.assert_not_called()

    def test_renode_wait_for_console_times_out_at_deadline(self) -> None:
        process = _FakeProcess()
        platform = run_device_tests.Renode()
        platform.process = process

        with self.assertLogs(level="ERROR"):
            ready = platform._wait_for_console(
                self._make_console_path(datetime.timedelta(milliseconds=100)),
                Path("/tmp/renode.log"),
                timeout=datetime.timedelta(milliseconds=100),
            )

        self.assertFalse(ready)
        self.assertEqual(self.clock.sleeps, [0.1])
        self.assertIsNone(platform.process)
        self.assertTrue(process.waited)
        self.mock_killpg.assert_called_once_with(process.pid, signal.SIGKILL)

    def test_readlines_until_timeout_reads_until_deadline(self) -> None:
        self.console.feed(b"line 1\r\n", delay=datetime.timedelta(seconds=0.5))
        self.console.feed(b"line 2\r\n", delay=datetime.timedelta(seconds=1.0))
        self.console.feed(b"line 3\r\n", delay=datetime.timedelta(seconds=0.5))

        lines = run_device_tests.readlines_until_timeout(
            self.console, datetime.timedelta(seconds=2)
        )

        self.assertEqual(lines, [b"line 1\r\n", b"line 2\r\n"])
        self.assertEqual(self.clock.now, 2.0)
        self.assertEqual(
            run_device_tests.readline(self.console, 1.0), b"line 3\r\n"
        )
        self.assertEqual(self.clock.now, 2.0)

    def test_get_private_tests_converts_legacy_timeout_secs(self) -> None:
        fake_private_tests = types.SimpleNamespace(
            tests=[
                {"test_name": "rick_benchmark", "timeout_secs": 30},
                {"test_name": "rng"},
            ]
        )
        self.enterContext(
            mock.patch("run_device_tests.os.path.isdir", return_value=True)
        )
        self.enterContext(mock.patch("run_device_tests.sys.path", []))
        self.enterContext(
            mock.patch.dict(
                "sys.modules", {"private_tests": fake_private_tests}
            )
        )

        tests = run_device_tests.AllTests.get_private_tests()

        self.assertEqual(
            [(t.test_name, t.timeout) for t in tests],
            [
                ("rick_benchmark", datetime.timedelta(seconds=30)),
                ("rng", datetime.timedelta(seconds=60)),
            ],
        )

    def test_rwsig_info_registered_for_all_boards_and_variants(self) -> None:
        renode = run_device_tests.Renode()

        for board_name, board_config in run_device_tests.BOARD_CONFIGS.items():
            rwsig_tests = {
                test.config_name: test
                for test in run_device_tests.AllTests.get_public_tests(
                    renode, board_config
                )
                if test.test_name == "rwsig_info"
            }
            expected_configs = [
                ("rwsig_info", None, None),
                *[
                    (
                        f"rwsig_info_{variant_name}",
                        variant_info.get("ro_image_path"),
                        variant_info.get("build_board"),
                    )
                    for variant_name, variant_info in (
                        board_config.variants.items()
                    )
                ],
            ]

            with self.subTest(board=board_name):
                self.assertEqual(
                    set(rwsig_tests), {name for name, _, _ in expected_configs}
                )

            for config_name, ro_image, build_board in expected_configs:
                with self.subTest(board=board_name, config=config_name):
                    test = rwsig_tests[config_name]
                    self.assertEqual(
                        test.imagetype_to_use, run_device_tests.ImageType.RW
                    )
                    self.assertTrue(test.skip_for_ec_legacy)
                    self.assertFalse(test.skip_for_zephyr)
                    self.assertEqual(test.ro_image, ro_image)
                    self.assertEqual(test.build_board, build_board)
                    self.assertFalse(
                        renode.skip_test(test, board_config, zephyr=True)
                    )

    def test_renode_skip_test_dartmonkey_benchmark(self) -> None:
        renode = run_device_tests.Renode()
        hardware = run_device_tests.Hardware()
        benchmark_test = run_device_tests.TestConfig(test_name="benchmark")
        other_test = run_device_tests.TestConfig(test_name="aes")

        self.assertTrue(
            renode.skip_test(
                benchmark_test,
                run_device_tests.DARTMONKEY_CONFIG,
                zephyr=True,
            )
        )
        self.assertFalse(
            renode.skip_test(
                benchmark_test,
                run_device_tests.DARTMONKEY_CONFIG,
                zephyr=False,
            )
        )
        self.assertFalse(
            renode.skip_test(
                other_test,
                run_device_tests.DARTMONKEY_CONFIG,
                zephyr=True,
            )
        )
        self.assertFalse(
            hardware.skip_test(
                benchmark_test,
                run_device_tests.DARTMONKEY_CONFIG,
                zephyr=True,
            )
        )

    def test_run_test_preserves_subsecond_remaining_timeout(self) -> None:
        self.clock.now = 100.0
        self._feed_boot()
        self.console.feed(
            b"Pass!\r\n", delay=datetime.timedelta(milliseconds=400)
        )
        test = run_device_tests.TestConfig(
            test_name="aes", timeout=datetime.timedelta(milliseconds=500)
        )

        self.assertTrue(self._run_test(test, output=None))

    def test_run_test_times_out_at_subsecond_deadline(self) -> None:
        self.clock.now = 100.0
        timeout = datetime.timedelta(milliseconds=500)
        self._feed_boot()
        self.console.feed(b"Pass!\r\n", delay=timeout)
        test = run_device_tests.TestConfig(test_name="aes", timeout=timeout)

        self.assertFalse(self._run_test(test, output=None))
        # 100.0s initial clock + 0.5s test.timeout.
        self.assertEqual(self.clock.now, 100.5)

    def test_run_test_returns_false_on_main_loop_timeout(self) -> None:
        boot_lines = self._feed_boot()
        test = run_device_tests.TestConfig(
            test_name="abort", timeout=datetime.timedelta(seconds=60)
        )

        self.assertFalse(self._run_test(test, output=None))
        self.assertEqual(self.clock.now, 60.0)
        self.assertEqual(
            self.console.events,
            [
                *[("read", line) for line in boot_lines],
                ("write", b"\nruntest \n"),
            ],
        )

    def test_run_test_production_app_skips_pre_test_setup(self) -> None:
        self.console.feed(
            b"[Image: RO, sanok]\r\n",
            b"[Image: RW, sanok]\r\n",
        )
        test = run_device_tests.TestConfig(
            test_name="production_app_test",
            imagetype_to_use=run_device_tests.ImageType.RO,
            finish_regexes=[run_device_tests.RW_IMAGE_BOOTED_REGEX],
            apptype_to_use=run_device_tests.ApplicationType.PRODUCTION,
        )

        passed = run_device_tests.run_test(
            test,
            run_device_tests.SANOK_CONFIG,
            self.console,
            zephyr=True,
        )

        self.assertTrue(passed)
        self.assertEqual(self.clock.sleeps, [])
        self.assertEqual(self.console.writes, [])

    def test_run_test_zephyr_upstream_skips_pre_test_setup(self) -> None:
        self.console.feed(
            b"*** Booting Zephyr OS build 1234 ***\r\n",
            b"PROJECT EXECUTION SUCCESSFUL\r\n",
        )
        test = run_device_tests.TestConfig(
            zephyr_name="cpp.main.newlib",
            test_name="zephyr_cpp_newlib",
            imagetype_to_use=run_device_tests.ImageType.RO,
            finish_regexes=[run_device_tests.ALL_TESTS_PASSED_REGEX_ZEPHYR],
        )

        passed = run_device_tests.run_test(
            test,
            run_device_tests.HELIPILOT_CONFIG,
            self.console,
            zephyr=True,
        )

        self.assertTrue(passed)
        self.assertEqual(self.clock.sleeps, [])
        self.assertEqual(self.console.writes, [])

    def _stub_build_and_run_test(self) -> None:
        self.enterContext(
            mock.patch.object(run_device_tests, "build", autospec=True)
        )
        self.enterContext(
            mock.patch.object(
                run_device_tests,
                "get_image_path",
                autospec=True,
                return_value="/tmp/abort.bin",
            )
        )
        self.enterContext(
            mock.patch.object(
                os.path, "exists", autospec=True, return_value=True
            )
        )
        self.enterContext(
            mock.patch.object(
                run_device_tests, "run_test", autospec=True, return_value=True
            )
        )

    def _make_args(
        self,
        *,
        remote: str | None = None,
        jlink_port: int | None = None,
        console_port: int | None = None,
    ) -> argparse.Namespace:
        return argparse.Namespace(
            build_only=False,
            compiler=run_device_tests.GCC,
            console_port=console_port,
            flasher=run_device_tests.JTRACE,
            jlink_port=jlink_port,
            remote=remote,
            renode=False,
            zephyr=False,
        )

    def _open_pty_path(self) -> str:
        master_fd, slave_fd = os.openpty()
        self.addCleanup(os.close, master_fd)
        self.addCleanup(os.close, slave_fd)
        return os.ttyname(slave_fd)

    def test_flash_and_run_test_remote_console_skips_get_console(self) -> None:
        self._stub_build_and_run_test()
        fake_socket = _FakeSocket()
        self.enterContext(
            mock.patch.object(
                socket, "socket", autospec=True, return_value=fake_socket
            )
        )
        platform = _FakePlatform()
        args = self._make_args(remote="127.0.0.1", console_port=10000)

        passed = run_device_tests.flash_and_run_test(
            run_device_tests.TestConfig(test_name="abort"),
            platform,
            run_device_tests.HELIPILOT_CONFIG,
            args,
        )

        self.assertTrue(passed)
        self.assertEqual(platform.get_console_calls, [])
        self.assertEqual(fake_socket.connected_addr, ("127.0.0.1", 10000))

    def test_flash_and_run_test_remote_jlink_only_uses_local_console(
        self,
    ) -> None:
        self._stub_build_and_run_test()
        board = run_device_tests.HELIPILOT_CONFIG
        platform = _FakePlatform(console_pty=self._open_pty_path())
        args = self._make_args(remote="127.0.0.1", jlink_port=19020)

        passed = run_device_tests.flash_and_run_test(
            run_device_tests.TestConfig(test_name="abort"),
            platform,
            board,
            args,
        )

        self.assertTrue(passed)
        self.assertEqual(platform.get_console_calls, [board])

    def test_flash_and_run_test_without_remote_uses_local_console(
        self,
    ) -> None:
        self._stub_build_and_run_test()
        board = run_device_tests.HELIPILOT_CONFIG
        platform = _FakePlatform(console_pty=self._open_pty_path())
        args = self._make_args(console_port=10000)

        passed = run_device_tests.flash_and_run_test(
            run_device_tests.TestConfig(test_name="abort"),
            platform,
            board,
            args,
        )

        self.assertTrue(passed)
        self.assertEqual(platform.get_console_calls, [board])

    def _drain_stream(
        self, *responses: bytes | None | Exception
    ) -> _FakeReadStream:
        stream = _FakeReadStream(collections.deque(responses))
        self.enterContext(
            mock.patch(
                "run_device_tests.select.select", side_effect=stream.select
            )
        )
        run_device_tests._drain_console(stream)
        return stream

    def _open_raw_pty(self) -> tuple[int, int, str]:
        master_fd, slave_fd = os.openpty()
        self.addCleanup(os.close, master_fd)
        self.addCleanup(os.close, slave_fd)
        tty.setraw(slave_fd)
        os.set_blocking(slave_fd, False)
        self.enterContext(
            mock.patch(
                "run_device_tests.select.select", side_effect=_REAL_SELECT
            )
        )
        return master_fd, slave_fd, os.ttyname(slave_fd)

    def _stub_dut_control(self, *outputs: bytes) -> None:
        procs = [_FakeProcess(stdout=io.BytesIO(out)) for out in outputs]
        self.enterContext(
            mock.patch.object(
                subprocess, "Popen", autospec=True, side_effect=procs
            )
        )

    def _stub_subprocess_run(self) -> mock.MagicMock:
        return self.enterContext(
            mock.patch.object(
                subprocess,
                "run",
                autospec=True,
                return_value=subprocess.CompletedProcess([], 0),
            )
        )

    def _flash_hardware(
        self,
        platform: run_device_tests.Hardware,
        board: run_device_tests.BoardConfig = (
            run_device_tests.HELIPILOT_CONFIG
        ),
        *,
        remote_ip: str = "",
        remote_port: int = 0,
    ) -> bool:
        return platform.flash(
            board_config=board,
            image_path="/tmp/abort.bin",
            flasher=run_device_tests.JTRACE,
            remote_ip=remote_ip,
            remote_port=remote_port,
            test_config=run_device_tests.TestConfig(test_name="abort"),
            zephyr=False,
        )

    def test_drain_console_drains_multiple_chunks_until_unreadable(
        self,
    ) -> None:
        chunk_size = run_device_tests.CONSOLE_DRAIN_CHUNK_SIZE_BYTES
        self.console.prebuffer(b"a" * chunk_size, b"tail")

        with self.assertLogs(level="DEBUG") as logs:
            drained = run_device_tests._drain_console(self.console)

        self.assertEqual(drained, b"a" * chunk_size + b"tail")
        self.assertEqual(self.console.read(1), b"")
        self.assertEqual(self.clock.now, 0.0)
        self.assertTrue(
            any(
                f"Drained {chunk_size + 4} buffered console bytes" in msg
                for msg in logs.output
            )
        )

    def test_drain_console_stops_on_eof(self) -> None:
        stream = self._drain_stream(b"", b"unreachable")

        self.assertEqual(list(stream.responses), [b"unreachable"])

    def test_drain_console_stops_on_nonblocking_empty_read(self) -> None:
        stream = self._drain_stream(None, b"unreachable")

        self.assertEqual(list(stream.responses), [b"unreachable"])

    def test_drain_console_stops_on_oserror(self) -> None:
        stream = self._drain_stream(
            OSError(errno.EIO, "hangup"), b"unreachable"
        )

        self.assertEqual(list(stream.responses), [b"unreachable"])

    def test_hardware_flash_without_get_console_succeeds(self) -> None:
        mock_run = self._stub_subprocess_run()

        with run_device_tests.Hardware() as platform:
            flashed = self._flash_hardware(
                platform, remote_ip="127.0.0.1", remote_port=19020
            )

        self.assertTrue(flashed)
        mock_run.assert_called_once()

    def test_hardware_flash_discards_stale_console_pty_bytes(self) -> None:
        master_fd, slave_fd, slave_path = self._open_raw_pty()
        os.write(master_fd, b"[Image: RW, stale]\r\n> ")

        board = run_device_tests.HELIPILOT_CONFIG
        self._stub_dut_control(
            f"{board.servo_uart_name}:{slave_path}\n".encode()
        )

        def fake_flash(
            cmd: Sequence[str], **_kwargs: object
        ) -> subprocess.CompletedProcess[str]:
            os.write(master_fd, b"[Image: RW, fresh]\r\n")
            return subprocess.CompletedProcess(cmd, 0)

        self.enterContext(
            mock.patch.object(
                subprocess, "run", autospec=True, side_effect=fake_flash
            )
        )

        with run_device_tests.Hardware() as platform:
            pty_path = platform.get_console(board)
            flashed = self._flash_hardware(platform, board)

        self.assertEqual(pty_path, slave_path)
        self.assertTrue(flashed)
        self.assertEqual(
            os.read(slave_fd, run_device_tests.CONSOLE_DRAIN_CHUNK_SIZE_BYTES),
            b"[Image: RW, fresh]\r\n",
        )

    def test_hardware_flash_ignores_unopenable_console_pty(self) -> None:
        board = run_device_tests.HELIPILOT_CONFIG
        self._stub_dut_control(
            f"{board.servo_uart_name}:/dev/nonexistent-servo-pty\n".encode()
        )
        self._stub_subprocess_run()

        with self.assertLogs(level="DEBUG") as logs:
            with run_device_tests.Hardware() as platform:
                platform.get_console(board)
                flashed = self._flash_hardware(platform, board)

        self.assertTrue(flashed)
        self.assertTrue(
            any("Failed to drain console PTY" in msg for msg in logs.output)
        )

    def test_hardware_get_console_failure_clears_cached_console_pty(
        self,
    ) -> None:
        master_fd, slave_fd, slave_path = self._open_raw_pty()
        board = run_device_tests.HELIPILOT_CONFIG
        self._stub_dut_control(
            f"{board.servo_uart_name}:{slave_path}\n".encode(), b""
        )
        self._stub_subprocess_run()

        with run_device_tests.Hardware() as platform:
            self.assertEqual(platform.get_console(board), slave_path)
            self.assertIsNone(platform.get_console(board))
            os.write(master_fd, b"unflushed after failed lookup\r\n")
            self._flash_hardware(platform, board)

        self.assertEqual(
            os.read(slave_fd, run_device_tests.CONSOLE_DRAIN_CHUNK_SIZE_BYTES),
            b"unflushed after failed lookup\r\n",
        )

    def test_hardware_cleanup_clears_cached_console_pty(self) -> None:
        master_fd, slave_fd, slave_path = self._open_raw_pty()
        board = run_device_tests.HELIPILOT_CONFIG
        self._stub_dut_control(
            f"{board.servo_uart_name}:{slave_path}\n".encode()
        )
        self._stub_subprocess_run()

        with run_device_tests.Hardware() as platform:
            platform.get_console(board)

        os.write(master_fd, b"after cleanup\r\n")
        self._flash_hardware(platform, board)

        self.assertEqual(
            os.read(slave_fd, run_device_tests.CONSOLE_DRAIN_CHUNK_SIZE_BYTES),
            b"after cleanup\r\n",
        )

    def test_power_cycle_hardware_discards_buffered_console_output(
        self,
    ) -> None:
        def fake_power(
            cmd: Sequence[str], **_kwargs: object
        ) -> subprocess.CompletedProcess[str]:
            if cmd[-1].endswith(":off"):
                self.console.prebuffer(b"[trailing before power off]\r\n")
            elif cmd[-1].endswith(":pp3300"):
                self.console.prebuffer(b"[Image: RW, fresh]\r\n")
            return subprocess.CompletedProcess(cmd, 0)

        def fake_sleep(secs: float) -> None:
            self.clock.sleep(secs)
            if len(self.clock.sleeps) == 1:
                self.console.prebuffer(b"[trailing during power-off sleep]\r\n")

        self.enterContext(
            mock.patch.object(
                subprocess, "run", autospec=True, side_effect=fake_power
            )
        )
        self.enterContext(
            mock.patch("run_device_tests.time.sleep", side_effect=fake_sleep)
        )
        with run_device_tests.Hardware() as platform:
            platform.attach_console(self.console)
            self.console.prebuffer(
                b"[Image: RW, helipilot]\r\n[0.001 Inits done]\r\n"
            )

            run_device_tests.power_cycle(
                platform, run_device_tests.HELIPILOT_CONFIG
            )

        self.assertEqual(
            self.console.read(run_device_tests.CONSOLE_DRAIN_CHUNK_SIZE_BYTES),
            b"[Image: RW, fresh]\r\n",
        )
        self.assertEqual(self.clock.sleeps, [3.0, 3.0])

    def test_power_cycle_renode_leaves_buffered_console_output_intact(
        self,
    ) -> None:
        with run_device_tests.Renode() as platform:
            platform.attach_console(self.console)
            self.console.prebuffer(b"[Image: RW, dartmonkey]\r\n")

            run_device_tests.power_cycle(
                platform, run_device_tests.DARTMONKEY_CONFIG
            )

        self.assertEqual(
            self.console.read(run_device_tests.CONSOLE_DRAIN_CHUNK_SIZE_BYTES),
            b"[Image: RW, dartmonkey]\r\n",
        )

    def test_hardware_cleanup_detaches_attached_console(self) -> None:
        with run_device_tests.Hardware() as platform:
            platform.attach_console(self.console)

        self.console.prebuffer(b"after cleanup\r\n")
        platform.discard_console_input()

        self.assertEqual(
            self.console.read(run_device_tests.CONSOLE_DRAIN_CHUNK_SIZE_BYTES),
            b"after cleanup\r\n",
        )

    def test_hardware_get_console_detaches_attached_console(self) -> None:
        board = run_device_tests.HELIPILOT_CONFIG
        self._stub_dut_control(b"")
        with run_device_tests.Hardware() as platform:
            platform.attach_console(self.console)
            self.assertIsNone(platform.get_console(board))
            self.console.prebuffer(b"after get_console\r\n")
            platform.discard_console_input()

        self.assertEqual(
            self.console.read(run_device_tests.CONSOLE_DRAIN_CHUNK_SIZE_BYTES),
            b"after get_console\r\n",
        )

    def test_flash_and_run_test_attaches_console_before_power_cycle(
        self,
    ) -> None:
        self._stub_build_and_run_test()
        fake_socket = _FakeSocket()
        self.enterContext(
            mock.patch.object(
                socket, "socket", autospec=True, return_value=fake_socket
            )
        )
        platform = _FakePlatform()
        args = self._make_args(remote="127.0.0.1", console_port=10000)
        test = run_device_tests.TestConfig(test_name="abort", toggle_power=True)

        passed = run_device_tests.flash_and_run_test(
            test,
            platform,
            run_device_tests.HELIPILOT_CONFIG,
            args,
        )

        self.assertTrue(passed)
        self.assertEqual(
            platform.attached_consoles, [fake_socket.console, None]
        )
        self.assertEqual(
            platform.events,
            [
                "flash",
                "attach_console",
                "hw_write_protect(False)",
                "power(False)",
                "discard_console_input",
                "power(True)",
                "detach_console",
                "cleanup",
            ],
        )

    def test_read_file_gsutil_succeeds_first_attempt(self) -> None:
        cmd = ["gsutil", "cat", "gs://bucket/ro.bin"]
        mock_run = self.enterContext(
            mock.patch.object(
                subprocess,
                "run",
                autospec=True,
                return_value=subprocess.CompletedProcess(
                    cmd, 0, stdout=b"firmware-ro"
                ),
            )
        )

        data = run_device_tests.read_file_gsutil("gs://bucket/ro.bin")

        self.assertEqual(data, b"firmware-ro")
        mock_run.assert_called_once_with(
            cmd, stdout=subprocess.PIPE, check=True
        )
        self.assertEqual(self.clock.sleeps, [])

    def test_read_file_gsutil_retries_then_succeeds(self) -> None:
        cmd = ["gsutil", "cat", "gs://bucket/ro.bin"]
        mock_run = self.enterContext(
            mock.patch.object(
                subprocess,
                "run",
                autospec=True,
                side_effect=[
                    subprocess.CalledProcessError(1, cmd),
                    subprocess.CalledProcessError(1, cmd),
                    subprocess.CompletedProcess(cmd, 0, stdout=b"firmware-ro"),
                ],
            )
        )

        with self.assertLogs(level="WARNING") as logs:
            data = run_device_tests.read_file_gsutil("gs://bucket/ro.bin")

        self.assertEqual(data, b"firmware-ro")
        self.assertEqual(mock_run.call_count, 3)
        self.assertEqual(self.clock.sleeps, [2.0, 4.0])
        self.assertEqual(len(logs.output), 2)

    def test_read_file_gsutil_raises_after_max_attempts(self) -> None:
        cmd = ["gsutil", "cat", "gs://bucket/ro.bin"]
        err = subprocess.CalledProcessError(1, cmd)
        mock_run = self.enterContext(
            mock.patch.object(
                subprocess,
                "run",
                autospec=True,
                side_effect=err,
            )
        )

        with self.assertLogs(level="WARNING") as logs:
            with self.assertRaises(subprocess.CalledProcessError) as ctx:
                run_device_tests.read_file_gsutil("gs://bucket/ro.bin")

        self.assertIs(ctx.exception, err)
        self.assertEqual(
            mock_run.call_count, run_device_tests.GSUTIL_MAX_ATTEMPTS
        )
        self.assertEqual(self.clock.sleeps, [2.0, 4.0, 8.0])
        self.assertEqual(len(logs.output), 3)

    def _wait_for_boot(
        self,
        *,
        target_image: run_device_tests.ImageType = (
            run_device_tests.ImageType.RW
        ),
        logs: list[bytes] | None = None,
        probe_interval: datetime.timedelta = datetime.timedelta(seconds=1),
        deadline: float = 10.0,
    ) -> bool:
        return run_device_tests.wait_for_boot(
            self.console,
            target_image,
            [] if logs is None else logs,
            probe_interval=probe_interval,
            deadline=deadline,
        )

    def test_wait_for_boot_handles_prefixed_and_truncated_banners(
        self,
    ) -> None:
        scripted_lines = [
            b"[Image: RW, interrupted]\r\n",
            b"[Image: RO, helipilot]\r\n",
            b"[0.001 Inits done]\r\n",
            b"[Image: RW\r\n",
            b"[0.002 Inits done]\r\n",
            b"\xff\x1b[0m[Image: RW, helipilot]\r\n",
            b"[0.003 Inits done]\r\n",
        ]
        self.console.feed(*scripted_lines)
        logs: list[bytes] = []

        booted = self._wait_for_boot(logs=logs)

        self.assertTrue(booted)
        self.assertEqual(logs, scripted_lines)

    def test_wait_for_boot_ro_waits_for_inits_done_after_banner(self) -> None:
        scripted_lines = [
            b"[0.001 Inits done]\r\n",
            b"[Image: RO, helipilot]\r\n",
            b"[Reset cause: soft stay-in-ro]\r\n",
            b"[0.002 Inits done]\r\n",
        ]
        self.console.feed(*scripted_lines)
        logs: list[bytes] = []

        booted = self._wait_for_boot(
            target_image=run_device_tests.ImageType.RO,
            logs=logs,
        )

        self.assertTrue(booted)
        self.assertEqual(logs, scripted_lines)

    def test_wait_for_boot_reassembles_line_split_across_probe_timeout(
        self,
    ) -> None:
        self.console.feed(
            b"[Ima",
            None,
            b"ge: RW, dartmonkey]\r\n",
            b"Copy:   RW\r\n",
            b"[0.001 Inits done]\r\n",
        )
        logs: list[bytes] = []

        booted = self._wait_for_boot(logs=logs)

        self.assertTrue(booted)
        self.assertEqual(
            logs,
            [
                b"[Image: RW, dartmonkey]\r\n",
                b"Copy:   RW\r\n",
                b"[0.001 Inits done]\r\n",
            ],
        )

    def test_wait_for_boot_returns_false_on_console_disconnect(self) -> None:
        self.console.feed(b"partial without newline", b"")
        logs: list[bytes] = []

        with self.assertLogs(level="ERROR") as error_logs:
            booted = self._wait_for_boot(logs=logs)

        self.assertFalse(booted)
        self.assertEqual(self.clock.now, 0.0)
        self.assertEqual(self.console.writes, [])
        self.assertEqual(logs, [b"partial without newline"])
        self.assertTrue(
            any("Console disconnected" in msg for msg in error_logs.output)
        )

    def test_wait_for_boot_times_out_when_target_image_never_boots(
        self,
    ) -> None:
        self.clock.now = 100.0
        self.console.feed(
            b"[Image: RO, dartmonkey]\r\n",
            b"[0.001 Inits done]\r\n",
        )

        with self.assertLogs(level="ERROR"):
            booted = self._wait_for_boot(deadline=105.0)

        self.assertFalse(booted)
        self.assertEqual(self.clock.now, 105.0)
        self.assertEqual(self.console.writes, [b"\nsysinfo\n"] * 4)

    def test_wait_for_boot_clamps_probe_read_to_remaining_deadline(
        self,
    ) -> None:
        self.clock.now = 100.0

        with self.assertLogs(level="ERROR"):
            booted = self._wait_for_boot(
                probe_interval=datetime.timedelta(seconds=3),
                deadline=105.0,
            )

        self.assertFalse(booted)
        self.assertEqual(self.clock.now, 105.0)
        self.assertEqual(self.console.writes, [b"\nsysinfo\n"])

    def test_wait_for_boot_falls_back_to_sysinfo_probe(self) -> None:
        self.console.feed(
            None,
            b"Copy:   RO\r\n",
            b"Note: Copy:   RW\r\n",
            b"Copy:   RW extra\r\n",
            None,
            b"\xff> Copy:   RW\r\n",
        )

        booted = self._wait_for_boot(
            probe_interval=datetime.timedelta(milliseconds=500)
        )

        self.assertTrue(booted)
        self.assertEqual(self.clock.now, 2.0)
        self.assertEqual(
            self.console.events,
            [
                ("write", b"\nsysinfo\n"),
                ("read", b"Copy:   RO\r\n"),
                ("read", b"Note: Copy:   RW\r\n"),
                ("read", b"Copy:   RW extra\r\n"),
                ("write", b"\nsysinfo\n"),
                ("read", b"\xff> Copy:   RW\r\n"),
            ],
        )

    def test_wait_for_boot_probes_after_non_target_banner(self) -> None:
        self.console.feed(
            b"[Image: RO, helipilot]\r\n",
            b"[0.001 Inits done]\r\n",
            None,
            b"uart:~$ Copy:   RW\r\n",
        )

        booted = self._wait_for_boot()

        self.assertTrue(booted)
        self.assertEqual(self.clock.now, 1.0)
        self.assertEqual(
            self.console.events,
            [
                ("read", b"[Image: RO, helipilot]\r\n"),
                ("read", b"[0.001 Inits done]\r\n"),
                ("write", b"\nsysinfo\n"),
                ("read", b"uart:~$ Copy:   RW\r\n"),
            ],
        )

    def test_wait_for_boot_ro_falls_back_to_sysinfo_probe(self) -> None:
        self.console.feed(None, b"Copy:   RW\r\n", None, b"Copy:   RO\r\n")

        booted = self._wait_for_boot(
            target_image=run_device_tests.ImageType.RO,
            probe_interval=datetime.timedelta(seconds=3),
        )

        self.assertTrue(booted)
        self.assertEqual(self.clock.now, 6.0)
        self.assertEqual(
            self.console.events,
            [
                ("write", b"\nsysinfo\n"),
                ("read", b"Copy:   RW\r\n"),
                ("write", b"\nsysinfo\n"),
                ("read", b"Copy:   RO\r\n"),
            ],
        )

    def test_wait_for_boot_tracks_latest_banner_and_ignores_sysinfo_copy(
        self,
    ) -> None:
        scripted_lines = [
            b"[Image: RW, helipilot]\r\n",
            b"Copy:   RW\r\n",
            b"[Image: RO, helipilot]\r\n",
            b"[0.000333 Inits done]\r\n",
            b"[Image: RW, helipilot]\r\n",
            b"[3.076290 Inits done]\r\n",
        ]
        self.console.feed(None, *scripted_lines)
        logs: list[bytes] = []

        booted = self._wait_for_boot(
            logs=logs, probe_interval=datetime.timedelta(seconds=3)
        )

        self.assertTrue(booted)
        self.assertEqual(
            self.console.events,
            [
                ("write", b"\nsysinfo\n"),
                *[("read", line) for line in scripted_lines],
            ],
        )
        self.assertEqual(logs, scripted_lines)

    def test_wait_for_boot_resets_probe_schedule_on_banner(self) -> None:
        self.console.feed(
            b"[Image: RW, dartmonkey]\r\n",
            b"[0.500 Inits done]\r\n",
            delay=datetime.timedelta(milliseconds=600),
        )

        booted = self._wait_for_boot(
            probe_interval=datetime.timedelta(seconds=1),
        )

        self.assertTrue(booted)
        self.assertAlmostEqual(self.clock.now, 1.2)
        self.assertEqual(self.console.writes, [])

    def test_run_test_waits_for_rw_inits_done_before_runtest(self) -> None:
        # Simulate slow host wall-clock exceeding DARTMONKEY reboot_timeout=1.0
        # while the MCU is still in RO before jumping to RW.
        boot_lines = [
            b"[Image: RO, dartmonkey_v2.0.2887]\r\n",
            b"[0.000889 Inits done]\r\n",
            b"[0.001554 Verifying RW image...]\r\n",
            b"[1.553204 Jumping to image RW]\r\n",
            b"[Image: RW, dartmonkey_v0.0.1]\r\n",
            b"[Reset cause: reset-pin power-on sysjump]\r\n",
            b"[1.554695 Inits done]\r\n",
        ]
        test_lines = [b"Pass: check 1\r\n", b"Pass!\r\n"]
        self.console.feed(
            *boot_lines, *test_lines, delay=datetime.timedelta(milliseconds=800)
        )
        test = run_device_tests.TestConfig(test_name="panic_data")

        passed = self._run_test(
            test, board=run_device_tests.DARTMONKEY_CONFIG, output=None
        )

        self.assertTrue(passed)
        # Periodic sysinfo probes may interleave during the slow boot, but
        # runtest must only be sent after RW finishes initializing.
        self.assertEqual(
            [e for e in self.console.events if e != ("write", b"\nsysinfo\n")],
            [
                *[("read", line) for line in boot_lines],
                ("write", b"\nruntest \n"),
                *[("read", line) for line in test_lines],
            ],
        )
        self.assertEqual(self.console.writes[-1], b"\nruntest \n")
        self.assertEqual(test.logs, [*boot_lines, *test_lines])
        self.assertEqual(test.num_passes, 1)

    def test_run_test_clamps_boot_probe_read_to_remaining_deadline(
        self,
    ) -> None:
        self.clock.now = 100.0
        test = run_device_tests.TestConfig(
            test_name="aes", timeout=datetime.timedelta(seconds=5)
        )

        with self.assertLogs(level="ERROR") as logs:
            self.assertFalse(self._run_test(test, output=None))
        # 100.0s start + 5.0s timeout (clamped before second 3.0s probe).
        self.assertEqual(self.clock.now, 105.0)
        self.assertEqual(self.console.events, [("write", b"\nsysinfo\n")])
        self.assertTrue(
            any("Initial RW boot failed" in msg for msg in logs.output)
        )

    def test_run_test_ro_drains_buffered_output_before_reboot_ro(self) -> None:
        self.console.prebuffer(
            b"[Image: RW, dartmonkey]\r\n",
            b"[0.001 Inits done]\r\n",
            b"[Image: RO, stale]\r\n",
            b"[0.002 Inits done]\r\n",
        )
        ro_lines = self._feed_boot("RO", board="dartmonkey")
        test = run_device_tests.TestConfig(
            test_name="malloc",
            imagetype_to_use=run_device_tests.ImageType.RO,
        )

        self.assertTrue(self._run_test(test))
        self.assertEqual(
            test.logs,
            [
                b"[Image: RW, dartmonkey]\r\n",
                b"[0.001 Inits done]\r\n",
                b"[Image: RO, stale]\r\n",
                b"[0.002 Inits done]\r\n",
                *ro_lines,
                b"Pass!\r\n",
            ],
        )
        self.assertEqual(
            self.console.events,
            [
                ("write", b"\nreboot ro\n"),
                *[("read", line) for line in ro_lines],
                ("write", b"\nruntest \n"),
                ("read", b"Pass!\r\n"),
            ],
        )

    def test_run_test_returns_false_on_ro_reboot_timeout(self) -> None:
        rw_lines = self._feed_boot()
        test = run_device_tests.TestConfig(
            test_name="malloc",
            imagetype_to_use=run_device_tests.ImageType.RO,
            timeout=datetime.timedelta(seconds=2),
        )

        with self.assertLogs(level="ERROR") as logs:
            passed = self._run_test(
                test, board=run_device_tests.DARTMONKEY_CONFIG, output=None
            )

        self.assertFalse(passed)
        self.assertEqual(self.clock.now, 2.0)
        self.assertEqual(
            self.console.events,
            [
                *[("read", line) for line in rw_lines],
                ("write", b"\nreboot ro\n"),
                ("write", b"\nsysinfo\n"),
            ],
        )
        self.assertTrue(
            any(
                "RO boot failed after 'reboot ro'" in msg for msg in logs.output
            )
        )

    def _flash_renode(
        self,
        board_config: run_device_tests.BoardConfig,
        test_config: run_device_tests.TestConfig,
    ) -> tuple[bool, list[str], str | None]:
        launched_cmds: list[list[str]] = []

        def fake_popen(cmd: list[str], **_kwargs: object) -> _FakeProcess:
            launched_cmds.append(cmd)
            uart_path = Path(cmd[cmd.index("--uart") + 1])
            uart_path.symlink_to("/dev/null")
            return _FakeProcess()

        self.enterContext(
            mock.patch.object(
                subprocess, "Popen", autospec=True, side_effect=fake_popen
            )
        )

        with run_device_tests.Renode() as platform:
            uart_pty = platform.get_console(board_config)
            flashed = platform.flash(
                board_config=board_config,
                image_path="/tmp/panic_data.bin",
                flasher=run_device_tests.JTRACE,
                remote_ip="",
                remote_port=0,
                test_config=test_config,
                zephyr=False,
            )

        self.assertEqual(len(launched_cmds), 1)
        return flashed, launched_cmds[0], uart_pty

    def test_renode_flash_uses_test_build_board_when_set(self) -> None:
        flashed, cmd, uart_pty = self._flash_renode(
            run_device_tests.DARTMONKEY_CONFIG,
            run_device_tests.TestConfig(
                test_name="panic_data",
                build_board="nami_fp",
            ),
        )

        self.assertTrue(flashed)
        self.assertEqual(
            cmd,
            [
                "./util/renode-ec-launch",
                "--board",
                "nami_fp",
                "--uart",
                uart_pty,
                "--gdb-port",
                "0",
                "--ec",
                "panic_data",
            ],
        )

    def test_renode_flash_falls_back_to_board_config_name(self) -> None:
        flashed, cmd, uart_pty = self._flash_renode(
            run_device_tests.DARTMONKEY_CONFIG,
            run_device_tests.TestConfig(test_name="panic_data"),
        )

        self.assertTrue(flashed)
        self.assertEqual(
            cmd,
            [
                "./util/renode-ec-launch",
                "--board",
                "dartmonkey",
                "--uart",
                uart_pty,
                "--gdb-port",
                "0",
                "--ec",
                "panic_data",
            ],
        )

    @mock.patch("sys.stdout")
    @mock.patch("builtins.open", new_callable=mock.mock_open, read_data=b"data")
    @mock.patch("socket.create_connection")
    def test_remote_servo_micro_flash_success(
        self, mock_create_conn, mock_open_file, mock_stdout
    ) -> None:
        hardware = run_device_tests.Hardware()
        mock_sock = mock.MagicMock()
        mock_sock.recv.side_effect = [
            b"Flashing...\n",
            run_device_tests._REMOTE_FLASH_SUCCESS_MSG + b"\n",
            b"",
        ]
        mock_create_conn.return_value.__enter__.return_value = mock_sock

        result = hardware.flash(
            board_config=run_device_tests.DARTMONKEY_CONFIG,
            image_path="/tmp/test_image.bin",
            flasher=run_device_tests.SERVO_MICRO,
            remote_ip="127.0.0.1",
            remote_port=None,
            test_config=mock.MagicMock(),
            zephyr=True,
        )

        self.assertTrue(result)
        mock_create_conn.assert_called_once_with(
            ("127.0.0.1", run_device_tests._DEFAULT_REMOTE_FLASH_PORT),
            timeout=run_device_tests._REMOTE_CONNECT_TIMEOUT_SEC,
        )
        mock_sock.settimeout.assert_called_once_with(
            run_device_tests._REMOTE_FLASH_TIMEOUT_SEC
        )
        mock_open_file.assert_called_once_with("/tmp/test_image.bin", "rb")
        mock_sock.sendfile.assert_called_once_with(mock_open_file.return_value)
        mock_sock.shutdown.assert_called_once_with(socket.SHUT_WR)
        self.assertEqual(mock_stdout.buffer.write.call_count, 2)

    @mock.patch("sys.stdout")
    @mock.patch("builtins.open", new_callable=mock.mock_open, read_data=b"data")
    @mock.patch("socket.create_connection")
    def test_remote_servo_micro_flash_failure(
        self, mock_create_conn, _mock_open_file, _mock_stdout
    ) -> None:
        hardware = run_device_tests.Hardware()
        mock_sock = mock.MagicMock()
        mock_sock.recv.side_effect = [b"REMOTE_FLASH_FAILED\n", b""]
        mock_create_conn.return_value.__enter__.return_value = mock_sock

        result = hardware.flash(
            board_config=run_device_tests.DARTMONKEY_CONFIG,
            image_path="/tmp/test_image.bin",
            flasher=run_device_tests.SERVO_MICRO,
            remote_ip="127.0.0.1",
            remote_port=12345,
            test_config=mock.MagicMock(),
            zephyr=True,
        )

        self.assertFalse(result)
        mock_create_conn.assert_called_once_with(
            ("127.0.0.1", 12345),
            timeout=run_device_tests._REMOTE_CONNECT_TIMEOUT_SEC,
        )

    @mock.patch("socket.create_connection")
    def test_remote_servo_micro_flash_os_error(self, mock_create_conn) -> None:
        hardware = run_device_tests.Hardware()
        mock_create_conn.side_effect = OSError("Connection refused")

        result = hardware.flash(
            board_config=run_device_tests.DARTMONKEY_CONFIG,
            image_path="/tmp/test_image.bin",
            flasher=run_device_tests.SERVO_MICRO,
            remote_ip="127.0.0.1",
            remote_port=None,
            test_config=mock.MagicMock(),
            zephyr=True,
        )

        self.assertFalse(result)

    def test_validate_args_combination_servo_micro_remote(self) -> None:
        args = argparse.Namespace(
            board=run_device_tests.DARTMONKEY,
            flasher=run_device_tests.SERVO_MICRO,
            remote="127.0.0.1",
            jlink_port=None,
            console_port=10000,
        )
        run_device_tests.validate_args_combination(args)

    def _prepare_fpmcu_metadata_directory(
        self,
        content_by_filename: Mapping[str, str],
    ) -> Path:
        """Creates temporary FPMCU metadata and output directories.

        Patches ``ZEPHYR_FPMCU_DIR`` and ``tempfile.gettempdir`` so
        ``build_zephyr`` reads only the test-provided metadata files and writes
        ``test.conf`` into an isolated output directory.

        Args:
            content_by_filename: Mapping from filename under the FPMCU directory
                to its UTF-8 text content.

        Returns:
            Path to the isolated temporary output directory where ``test.conf``
            will be written.
        """
        temporary_root = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, temporary_root)
        fpmcu_directory = temporary_root / "fpmcu"
        output_directory = temporary_root / "out"
        fpmcu_directory.mkdir()
        output_directory.mkdir()
        (fpmcu_directory / "prj_hw_tests.conf").write_text(
            "CONFIG_BASE=y\n", encoding="utf-8"
        )
        for filename, content in content_by_filename.items():
            (fpmcu_directory / filename).write_text(content, encoding="utf-8")
        self.enterContext(
            mock.patch.object(
                run_device_tests, "ZEPHYR_FPMCU_DIR", str(fpmcu_directory)
            )
        )
        self.enterContext(
            mock.patch.object(
                tempfile,
                "gettempdir",
                autospec=True,
                return_value=str(output_directory),
            )
        )
        return output_directory

    def test_given_tests_yaml_when_build_zephyr_then_loads_configs(
        self,
    ) -> None:
        output_directory = self._prepare_fpmcu_metadata_directory(
            {
                "tests.yaml": (
                    "tests:\n"
                    "  aes:\n"
                    "    extra_conf_files:\n"
                    "      - prj_hw_tests.conf\n"
                    "    extra_configs:\n"
                    "      - CONFIG_HW_TEST_AES=y\n"
                ),
            }
        )

        command = run_device_tests.build_zephyr(
            run_device_tests.TestConfig(test_name="aes"),
            "helipilot",
            [],
        )

        overlay_path = output_directory / "test.conf"
        self.assertEqual(
            command,
            [
                "zmake",
                "build",
                "helipilot",
                "--clobber",
                f"-DOVERLAY_CONFIG={overlay_path}",
            ],
        )
        self.assertEqual(
            overlay_path.read_text(encoding="utf-8"),
            "CONFIG_BASE=y\nCONFIG_HW_TEST_AES=y\n",
        )

    def test_given_legacy_testcase_yaml_when_build_zephyr_then_falls_back(
        self,
    ) -> None:
        output_directory = self._prepare_fpmcu_metadata_directory(
            {
                "testcase.yaml": (
                    "tests:\n"
                    "  crc:\n"
                    "    extra_configs:\n"
                    "      - CONFIG_HW_TEST_CRC=y\n"
                ),
            }
        )

        command = run_device_tests.build_zephyr(
            run_device_tests.TestConfig(test_name="crc"),
            "helipilot",
            [],
        )

        overlay_path = output_directory / "test.conf"
        self.assertEqual(command[-1], f"-DOVERLAY_CONFIG={overlay_path}")
        self.assertEqual(
            overlay_path.read_text(encoding="utf-8"),
            "CONFIG_HW_TEST_CRC=y\n",
        )

    def test_given_both_yaml_files_when_build_zephyr_then_prefers_tests_yaml(
        self,
    ) -> None:
        output_directory = self._prepare_fpmcu_metadata_directory(
            {
                "tests.yaml": (
                    "tests:\n"
                    "  aes:\n"
                    "    extra_configs:\n"
                    "      - CONFIG_FROM_TESTS_YAML=y\n"
                ),
                "testcase.yaml": (
                    "tests:\n"
                    "  aes:\n"
                    "    extra_configs:\n"
                    "      - CONFIG_FROM_TESTCASE_YAML=y\n"
                ),
            }
        )

        run_device_tests.build_zephyr(
            run_device_tests.TestConfig(test_name="aes"),
            "helipilot",
            [],
        )

        overlay_path = output_directory / "test.conf"
        self.assertEqual(
            overlay_path.read_text(encoding="utf-8"),
            "CONFIG_FROM_TESTS_YAML=y\n",
        )

    def test_given_no_metadata_file_when_build_zephyr_then_raises_not_found(
        self,
    ) -> None:
        self._prepare_fpmcu_metadata_directory({})

        with self.assertRaises(FileNotFoundError) as error_context:
            run_device_tests.build_zephyr(
                run_device_tests.TestConfig(test_name="aes"),
                "helipilot",
                [],
            )

        self.assertEqual(
            Path(error_context.exception.filename).name, "tests.yaml"
        )

    def test_given_missing_tests_section_when_build_zephyr_then_raises(
        self,
    ) -> None:
        self._prepare_fpmcu_metadata_directory({"tests.yaml": "common: {}\n"})

        with self.assertRaisesRegex(
            ValueError, r'tests\.yaml file doesn\'t contain "tests" section'
        ):
            run_device_tests.build_zephyr(
                run_device_tests.TestConfig(test_name="aes"),
                "helipilot",
                [],
            )

    def test_given_missing_test_when_build_zephyr_then_raises_value_error(
        self,
    ) -> None:
        self._prepare_fpmcu_metadata_directory(
            {"tests.yaml": "tests:\n  aes: {}\n"}
        )

        with self.assertRaisesRegex(
            ValueError, r"unknown not present in tests\.yaml"
        ):
            run_device_tests.build_zephyr(
                run_device_tests.TestConfig(test_name="unknown"),
                "helipilot",
                [],
            )


if __name__ == "__main__":
    unittest.main()
