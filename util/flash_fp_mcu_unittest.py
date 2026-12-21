#!/usr/bin/env python3
# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Unit tests for GPIO process lifecycle handling in util/flash_fp_mcu."""

from collections.abc import Iterator
import contextlib
import os
import pathlib
import shutil
import signal
import subprocess
import tempfile
import textwrap
import time
import unittest


FLASH_FP_MCU = pathlib.Path(__file__).resolve().parent / "flash_fp_mcu"
GPIO_CHIP = "gpiochip0"
BOOT0_SIGNAL = "22"
PWREN_SIGNAL = "267"
EXPECTED_EXIT_CODE = 42
PROCESS_TIMEOUT_SECS = 5

FAKE_GPIOSET_SCRIPT = textwrap.dedent(
    """\
    #!/bin/bash
    signal="${3%%=*}"
    lock_dir="${STATE_DIR}/lock_${signal}"
    blocker_pid=""

    on_term() {
      if [[ -f "${STATE_DIR}/gate_term_${signal}" ]]; then
        rm -f "${STATE_DIR}/gate_term_${signal}"
        touch "${STATE_DIR}/term_${signal}"
        read -r _ < "${STATE_DIR}/release_${signal}"
      fi
      if [[ -n "${blocker_pid}" ]]; then
        kill "${blocker_pid}" 2>/dev/null || true
        wait "${blocker_pid}" 2>/dev/null || true
      fi
      rmdir "${lock_dir}" 2>/dev/null || true
      exit 143
    }
    trap on_term TERM

    if ! mkdir "${lock_dir}" 2>/dev/null; then
      echo "EBUSY:${signal}" >> "${STATE_DIR}/ebusy"
      echo "EBUSY" > "${STATE_DIR}/ready_${signal}"
      exit 1
    fi
    sleep 60 </dev/null >/dev/null 2>&1 &
    blocker_pid=$!
    echo "OK" > "${STATE_DIR}/ready_${signal}"
    wait "${blocker_pid}"
    """
)

SHFLAGS_STUB = textwrap.dedent(
    """\
    FLAGS_TRUE=0
    FLAGS_FALSE=1
    DEFINE_boolean() { :; }
    DEFINE_integer() { :; }
    """
)


class TestFlashFpMcuGpioLifecycle(unittest.TestCase):
    """Tests for _gpioset_hold and cleanup_gpios in util/flash_fp_mcu."""

    def setUp(self) -> None:
        """Creates fake gpioset binary, shflags stub, and test environment."""
        tmp_path = pathlib.Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, tmp_path)

        bin_dir = tmp_path / "bin"
        self.state_dir = tmp_path / "state"
        bin_dir.mkdir()
        self.state_dir.mkdir()

        gpioset = bin_dir / "gpioset"
        gpioset.write_text(FAKE_GPIOSET_SCRIPT, encoding="utf-8")
        gpioset.chmod(0o755)

        shflags = tmp_path / "shflags_stub"
        shflags.write_text(SHFLAGS_STUB, encoding="utf-8")

        self.env = dict(
            os.environ,
            FLASH_FP_MCU_SOURCE_ONLY="1",
            PATH=f"{bin_dir}:{os.environ.get('PATH', '')}",
            SHFLAGS=str(shflags),
            STATE_DIR=str(self.state_dir),
        )

    def _make_ready_fifo(self, gpio_signal: str) -> None:
        """Creates a ready FIFO for a simulated GPIO line."""
        os.mkfifo(self.state_dir / f"ready_{gpio_signal}")

    def _add_term_gate(self, gpio_signal: str) -> int:
        """Creates a one-shot SIGTERM gate and returns its writable fd."""
        (self.state_dir / f"gate_term_{gpio_signal}").touch()
        release = self.state_dir / f"release_{gpio_signal}"
        os.mkfifo(release)
        fd = os.open(release, os.O_RDWR)
        self.addCleanup(os.close, fd)
        return fd

    @contextlib.contextmanager
    def _start_bash(self, script: str) -> Iterator[subprocess.Popen[str]]:
        """Sources flash_fp_mcu in a new bash session and kills it on exit."""
        full_script = (
            f'set -e\nsource "{FLASH_FP_MCU}"\nklog() {{ :; }}\n'
            + textwrap.dedent(script)
        )
        with subprocess.Popen(
            ["bash", "-c", full_script],
            env=self.env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            start_new_session=True,
        ) as proc:
            try:
                yield proc
            finally:
                with contextlib.suppress(ProcessLookupError):
                    os.killpg(proc.pid, signal.SIGKILL)
                proc.wait()

    def _run_bash(self, script: str) -> subprocess.CompletedProcess[str]:
        """Runs a bash script and returns its CompletedProcess result."""
        with self._start_bash(script) as proc:
            stdout, stderr = proc.communicate(timeout=PROCESS_TIMEOUT_SECS)
        return subprocess.CompletedProcess(
            proc.args, proc.returncode, stdout, stderr
        )

    def _wait_for_path(
        self,
        path: pathlib.Path,
        proc: subprocess.Popen[str],
        *,
        exists: bool = True,
    ) -> None:
        """Waits for path presence/absence, failing fast if proc exits."""
        deadline = time.monotonic() + PROCESS_TIMEOUT_SECS
        while path.exists() != exists:
            if proc.poll() is not None:
                state = "creating" if exists else "removing"
                self.fail(
                    f"Process exited ({proc.returncode}) before {state} "
                    f"{path.name}"
                )
            if time.monotonic() >= deadline:
                state = "creation" if exists else "removal"
                self.fail(f"Timed out waiting for {state} of {path.name}")
            time.sleep(0.01)

    def test_gpioset_hold_waits_for_previous_process_to_exit(self) -> None:
        """Verifies _gpioset_hold waits for old gpioset to release the line."""
        self._make_ready_fifo(BOOT0_SIGNAL)
        release_fd = self._add_term_gate(BOOT0_SIGNAL)

        script = f"""\
            _gpioset_hold {GPIO_CHIP} {BOOT0_SIGNAL} 1
            read -r _ < "${{STATE_DIR}}/ready_{BOOT0_SIGNAL}"
            _gpioset_hold {GPIO_CHIP} {BOOT0_SIGNAL} 0
            read -r status < "${{STATE_DIR}}/ready_{BOOT0_SIGNAL}"
            echo "${{status}}"
            """
        with self._start_bash(script) as proc:
            # First gpioset received SIGTERM and is still holding the line.
            self._wait_for_path(self.state_dir / f"term_{BOOT0_SIGNAL}", proc)
            self.assertTrue((self.state_dir / f"lock_{BOOT0_SIGNAL}").is_dir())
            self.assertFalse((self.state_dir / "ebusy").exists())
            self.assertIsNone(proc.poll())

            # Allow first gpioset to release the line and exit.
            os.write(release_fd, b"\n")
            stdout, stderr = proc.communicate(timeout=PROCESS_TIMEOUT_SECS)

        self.assertEqual(proc.returncode, 0)
        self.assertEqual(stdout.strip(), "OK")
        self.assertEqual(stderr, "")
        self.assertFalse((self.state_dir / "ebusy").exists())
        self.assertFalse((self.state_dir / f"lock_{BOOT0_SIGNAL}").exists())

    def test_cleanup_gpios_waits_for_all_pids_and_preserves_exit_code(
        self,
    ) -> None:
        """Verifies EXIT trap waits for all gpioset PIDs and keeps exit code."""
        self._make_ready_fifo(BOOT0_SIGNAL)
        self._make_ready_fifo(PWREN_SIGNAL)
        boot0_release_fd = self._add_term_gate(BOOT0_SIGNAL)
        pwren_release_fd = self._add_term_gate(PWREN_SIGNAL)

        script = f"""\
            _gpioset_hold {GPIO_CHIP} {BOOT0_SIGNAL} 1
            read -r _ < "${{STATE_DIR}}/ready_{BOOT0_SIGNAL}"
            _gpioset_hold {GPIO_CHIP} {PWREN_SIGNAL} 1
            read -r _ < "${{STATE_DIR}}/ready_{PWREN_SIGNAL}"
            exit {EXPECTED_EXIT_CODE}
            """
        with self._start_bash(script) as proc:
            self._wait_for_path(self.state_dir / f"term_{BOOT0_SIGNAL}", proc)
            self._wait_for_path(self.state_dir / f"term_{PWREN_SIGNAL}", proc)
            # Shell must remain blocked in cleanup_gpios until both exit.
            self.assertIsNone(proc.poll())

            os.write(boot0_release_fd, b"\n")
            self._wait_for_path(
                self.state_dir / f"lock_{BOOT0_SIGNAL}", proc, exists=False
            )
            self.assertIsNone(proc.poll())
            self.assertTrue((self.state_dir / f"lock_{PWREN_SIGNAL}").is_dir())

            os.write(pwren_release_fd, b"\n")
            _, stderr = proc.communicate(timeout=PROCESS_TIMEOUT_SECS)

        self.assertEqual(proc.returncode, EXPECTED_EXIT_CODE)
        self.assertEqual(stderr, "")
        self.assertFalse((self.state_dir / f"lock_{BOOT0_SIGNAL}").exists())
        self.assertFalse((self.state_dir / f"lock_{PWREN_SIGNAL}").exists())

    def test_cleanup_gpios_direct_call_clears_active_pids_idempotently(
        self,
    ) -> None:
        """Verifies cleanup_gpios clears GPIO_ACTIVE_PIDS and is idempotent."""
        self._make_ready_fifo(BOOT0_SIGNAL)

        script = f"""\
            _gpioset_hold {GPIO_CHIP} {BOOT0_SIGNAL} 1
            read -r _ < "${{STATE_DIR}}/ready_{BOOT0_SIGNAL}"
            cleanup_gpios
            test ! -d "${{STATE_DIR}}/lock_{BOOT0_SIGNAL}"
            echo "${{#GPIO_ACTIVE_PIDS[@]}}"
            cleanup_gpios
            """
        result = self._run_bash(script)

        self.assertEqual(result.returncode, 0)
        self.assertEqual(result.stdout.strip(), "0")
        self.assertEqual(result.stderr, "")
        self.assertFalse((self.state_dir / f"lock_{BOOT0_SIGNAL}").exists())

    def test_gpioset_hold_handles_already_exited_previous_process(self) -> None:
        """Verifies _gpioset_hold handles an already-exited PID under set -e."""
        self._make_ready_fifo(BOOT0_SIGNAL)

        script = f"""\
            true &
            stale_pid=$!
            wait "${{stale_pid}}"
            GPIO_ACTIVE_PIDS[{BOOT0_SIGNAL}]="${{stale_pid}}"
            _gpioset_hold {GPIO_CHIP} {BOOT0_SIGNAL} 0
            read -r status < "${{STATE_DIR}}/ready_{BOOT0_SIGNAL}"
            echo "${{status}}"
            """
        result = self._run_bash(script)

        self.assertEqual(result.returncode, 0)
        self.assertEqual(result.stdout.strip(), "OK")
        self.assertEqual(result.stderr, "")

    def test_gpioset_hold_tracks_distinct_signals_independently(self) -> None:
        """Verifies _gpioset_hold tracks multiple GPIO signals concurrently."""
        self._make_ready_fifo(BOOT0_SIGNAL)
        self._make_ready_fifo(PWREN_SIGNAL)

        script = f"""\
            _gpioset_hold {GPIO_CHIP} {BOOT0_SIGNAL} 1
            read -r _ < "${{STATE_DIR}}/ready_{BOOT0_SIGNAL}"
            _gpioset_hold {GPIO_CHIP} {PWREN_SIGNAL} 0
            read -r _ < "${{STATE_DIR}}/ready_{PWREN_SIGNAL}"
            test -d "${{STATE_DIR}}/lock_{BOOT0_SIGNAL}"
            test -d "${{STATE_DIR}}/lock_{PWREN_SIGNAL}"
            echo "${{#GPIO_ACTIVE_PIDS[@]}}"
            """
        result = self._run_bash(script)

        self.assertEqual(result.returncode, 0)
        self.assertEqual(result.stdout.strip(), "2")
        self.assertEqual(result.stderr, "")

    def test_cleanup_gpios_with_empty_active_pids_succeeds(self) -> None:
        """Verifies EXIT trap succeeds when GPIO_ACTIVE_PIDS is empty."""
        result = self._run_bash(f"exit {EXPECTED_EXIT_CODE}\n")

        self.assertEqual(result.returncode, EXPECTED_EXIT_CODE)
        self.assertEqual(result.stderr, "")

    def test_cleanup_gpios_handles_already_exited_and_live_pids(self) -> None:
        """Verifies cleanup_gpios handles mixed exited and live PIDs."""
        self._make_ready_fifo(PWREN_SIGNAL)

        script = f"""\
            true &
            stale_pid=$!
            wait "${{stale_pid}}"
            GPIO_ACTIVE_PIDS[{BOOT0_SIGNAL}]="${{stale_pid}}"
            _gpioset_hold {GPIO_CHIP} {PWREN_SIGNAL} 1
            read -r _ < "${{STATE_DIR}}/ready_{PWREN_SIGNAL}"
            cleanup_gpios
            test ! -d "${{STATE_DIR}}/lock_{PWREN_SIGNAL}"
            echo "${{#GPIO_ACTIVE_PIDS[@]}}"
            """
        result = self._run_bash(script)

        self.assertEqual(result.returncode, 0)
        self.assertEqual(result.stdout.strip(), "0")
        self.assertEqual(result.stderr, "")
        self.assertFalse((self.state_dir / f"lock_{PWREN_SIGNAL}").exists())


if __name__ == "__main__":
    unittest.main()
