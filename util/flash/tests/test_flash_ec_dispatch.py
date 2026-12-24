#!/usr/bin/env vpython3
# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Tests for the FLASH_EC_IMPLEMENTATION dispatch in util/flash_ec."""

from collections.abc import Mapping, Sequence
import os
import pathlib
import signal
import stat
import subprocess
import tempfile
from typing import Optional
import unittest


FLASH_EC = pathlib.Path(__file__).resolve().parents[2] / "flash_ec"


def _find_shflags() -> Optional[pathlib.Path]:
    """Locates ChromeOS shflags (1.2+) on the host or chroot if available."""
    candidates = [pathlib.Path("/usr/share/misc/shflags")]
    if len(FLASH_EC.parents) > 4:
        candidates.append(
            FLASH_EC.parents[4]
            / "chroot"
            / "usr"
            / "share"
            / "misc"
            / "shflags"
        )
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    return None


def run_flash_ec(
    *args: str, impl: str = "", cwd: Optional[str] = None, **env: str
) -> subprocess.CompletedProcess:
    """Runs util/flash_ec with shflags missing, so the bash flow exits early."""
    return subprocess.run(
        [FLASH_EC, *args],
        cwd=cwd,
        env=dict(
            os.environ,
            SHFLAGS="/nonexistent",
            FLASH_EC_IMPLEMENTATION=impl,
            **env,
        ),
        capture_output=True,
        text=True,
        check=False,
    )


class TestFlashEcDispatch(unittest.TestCase):
    """Tests for choosing between flash_ec.py and the bash flash_ec flow."""

    def test_python_success_skips_bash(self) -> None:
        """Run util/flash/flash_ec.py, not a flash/ package in the cwd."""
        with tempfile.TemporaryDirectory() as tmp:
            shadow = pathlib.Path(tmp, "flash")
            shadow.mkdir()
            for name in ("__init__.py", "flash_ec.py"):
                (shadow / name).write_text(
                    "print('SHADOW')\n", encoding="utf-8"
                )
            result = run_flash_ec("--help", impl="python", cwd=tmp)
        self.assertEqual(result.returncode, 0)
        self.assertIn("usage: flash_ec.py", result.stdout)
        self.assertNotIn("SHADOW", result.stdout)
        self.assertNotIn("/nonexistent", result.stderr)

    def test_python_failure_falls_back_to_bash(self) -> None:
        """A flag flash_ec.py rejects (exit 2) falls back to the bash flow."""
        result = run_flash_ec("--not_a_flash_ec_flag", impl="python")
        self.assertIn("flash_ec.py failed (exit 2)", result.stderr)
        self.assertIn("/nonexistent", result.stderr)
        self.assertEqual(result.returncode, 1)

    def test_python_killed_by_signal_skips_bash(self) -> None:
        """Do not fall back if flash_ec.py dies from a signal."""
        with tempfile.TemporaryDirectory() as tmp:
            # sitecustomize runs at interpreter startup, before flash_ec.py.
            pathlib.Path(tmp, "sitecustomize.py").write_text(
                "import os, signal\nos.kill(os.getpid(), signal.SIGKILL)\n",
                encoding="utf-8",
            )
            result = run_flash_ec("--help", impl="python", PYTHONPATH=tmp)
        self.assertEqual(result.returncode, 128 + signal.SIGKILL)
        self.assertNotIn("/nonexistent", result.stderr)

    def test_default_runs_bash_only(self) -> None:
        """Without the opt-in, flash_ec.py is never run."""
        result = run_flash_ec("--help")
        self.assertNotIn("usage: flash_ec.py", result.stdout)
        self.assertNotIn("flash_ec.py", result.stderr)
        self.assertIn("/nonexistent", result.stderr)
        self.assertEqual(result.returncode, 1)


def _write_executable(path: pathlib.Path, content: str) -> None:
    """Writes an executable script file."""
    path.write_text(content, encoding="utf-8")
    path.chmod(path.stat().st_mode | stat.S_IXUSR)


class TestBashFlashEcHoldReset(unittest.TestCase):
    """End-to-end tests for --hold_reset in legacy bash util/flash_ec."""

    def setUp(self) -> None:
        self.shflags = _find_shflags()
        if self.shflags is None:
            self.skipTest("shflags not found")

    def _run_bash_flash_ec(
        self,
        extra_args: Sequence[str],
        *,
        board: str = "fakeboard_for_test",
        servo_type: str = "servo_v4p1_with_ccd_ti50",
        active_dut_controller: str = "",
        initial_cold_reset: str = "off",
        supported_controls: tuple[str, ...] = (
            "cold_reset",
            "gsc_ec_reset",
        ),
        failing_sets: tuple[str, ...] = (),
        fail_after_tool: bool = False,
        tool_exit_code: int = 0,
    ) -> tuple[subprocess.CompletedProcess, list[str]]:
        """Runs bash util/flash_ec with fake dut-control and flasher tools."""
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = pathlib.Path(tmp)
            bin_dir = tmp_path / "bin"
            bin_dir.mkdir()
            log_file = tmp_path / "calls.log"
            log_file.write_text("", encoding="utf-8")
            image_file = tmp_path / "ec.bin"
            image_file.write_bytes(b"\x00" * 64)
            (tmp_path / "npcx_monitor.bin").write_bytes(b"\x00" * 16)
            (tmp_path / "rts5915_flash_upload.bin").write_bytes(b"\x00" * 16)

            supported_list = " ".join(supported_controls)
            failing_sets_list = " ".join(failing_sets)
            dut_control_script = f"""#!/bin/bash
log_file="{log_file}"
args=()
mode=""
for arg in "$@"; do
  case "${{arg}}" in
    --port=*|--host=*) ;;
    -i) mode="info" ;;
    --value_only|-o) mode="get" ;;
    *) args+=("${{arg}}") ;;
  esac
done
if [[ "${{mode}}" == "info" ]]; then
  echo "INFO ${{args[*]}}" >> "${{log_file}}"
  for ctrl in {supported_list}; do
    if [[ "${{args[0]}}" == "${{ctrl}}" ]]; then
      exit 0
    fi
  done
  exit 1
fi
if [[ "${{mode}}" == "get" ]]; then
  ctrl="${{args[0]}}"
  base="${{ctrl##*.}}"
  case "${{base}}" in
    servo_type) echo "{servo_type}" ;;
    active_dut_controller) echo "{active_dut_controller}" ;;
    raw_*_uart_pty|*_uart_pty) echo "/dev/pts/99" ;;
    h1_vref_present) echo "on" ;;
    *) echo "off" ;;
  esac
  exit 0
fi
if [[ "${{#args[@]}}" -eq 1 && "${{args[0]}}" != *:* ]]; then
  ctrl="${{args[0]}}"
  base="${{ctrl##*.}}"
  case "${{base}}" in
    cold_reset) echo "${{ctrl}}:{initial_cold_reset}" ;;
    *_ec3po_interp_connect) echo "${{ctrl}}:on" ;;
    *) echo "${{ctrl}}:off" ;;
  esac
  exit 0
fi
echo "SET ${{args[*]}}" >> "${{log_file}}"
if [[ "{int(fail_after_tool)}" -eq 0 ]] || grep -q '^TOOL ' "${{log_file}}"; then
  for bad in {failing_sets_list}; do
    if [[ "${{args[0]}}" == "${{bad}}" ]]; then
      exit 1
    fi
  done
fi
"""
            _write_executable(bin_dir / "dut-control", dut_control_script)
            for tool in ("uartupdatetool", "stm32mon", "iteflash", "rtkupdate"):
                _write_executable(
                    bin_dir / tool,
                    f"""#!/bin/bash
echo "TOOL {tool} $*" >> "{log_file}"
exit {tool_exit_code}
""",
                )
            _write_executable(bin_dir / "lsof", "#!/bin/bash\nexit 0\n")
            _write_executable(bin_dir / "sleep", "#!/bin/bash\nexit 0\n")

            env = dict(
                os.environ,
                PATH=f"{bin_dir}:{os.environ.get('PATH', '')}",
                SHFLAGS=str(self.shflags),
                FLASH_EC_IMPLEMENTATION="",
            )
            cmd = [
                str(FLASH_EC),
                f"--board={board}",
                f"--image={image_file}",
                "--no_preserve",
                *extra_args,
            ]
            result = subprocess.run(
                cmd,
                env=env,
                capture_output=True,
                text=True,
                check=False,
            )
            calls = log_file.read_text(encoding="utf-8").splitlines()
            return result, calls

    def test_hold_reset_rejects_incompatible_flags(self) -> None:
        """Rejects --hold_reset with incompatible flags before touching servo."""
        cases = (
            (
                "try_apshutdown",
                ["--chip=npcx_uut", "--hold_reset", "--try_apshutdown"],
                "Cannot use --hold_reset with --try_apshutdown",
            ),
            (
                "usbc_charging",
                ["--chip=npcx_uut", "--hold_reset", "--usbc_charging"],
                "Cannot use --hold_reset with --usbc_charging",
            ),
            (
                "ite_i2c_usbc_charging",
                ["--chip=ite_i2c_usbc_charging", "--hold_reset"],
                "Cannot use --hold_reset with --usbc_charging or "
                "ite_i2c_usbc_charging",
            ),
            (
                "stm32_dfu",
                ["--chip=stm32_dfu", "--hold_reset"],
                "--hold_reset requires a servo connection",
            ),
        )
        for case_name, extra_args, expected_err in cases:
            with self.subTest(case=case_name):
                result, calls = self._run_bash_flash_ec(extra_args)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(expected_err, result.stderr)
                self.assertFalse(
                    any(line.startswith("SET ") for line in calls),
                    f"Unexpected servo writes on rejected flags: {calls}",
                )

    def test_hold_reset_ccd_holds_gsc_ec_reset_and_skips_ec_reset(self) -> None:
        """Asserts gsc_ec_reset:on after flash on CCD and never releases it."""
        result, calls = self._run_bash_flash_ec(
            ["--chip=npcx_uut", "--hold_reset"],
            servo_type="servo_v4p1_with_ccd_ti50",
            supported_controls=("cold_reset", "gsc_ec_reset"),
        )
        self.assertEqual(result.returncode, 0, msg=result.stderr)
        last_tool_idx = max(
            idx for idx, line in enumerate(calls) if line.startswith("TOOL ")
        )
        post_flash = calls[last_tool_idx + 1 :]
        self.assertIn("SET gsc_ec_reset:on", post_flash)
        self.assertIn("SET ec_ec3po_interp_connect:on", post_flash)
        self.assertIn("SET ccd_ec_boot_mode_uut:off", post_flash)
        self.assertNotIn("SET cold_reset:off", post_flash)
        self.assertNotIn("SET gsc_ec_reset:off", post_flash)

    def test_hold_reset_c2d2_holds_gsc_ec_reset_and_restores_cold_reset(
        self,
    ) -> None:
        """Holds gsc_ec_reset on C2D2 while restoring cold_reset (H1)."""
        result, calls = self._run_bash_flash_ec(
            ["--chip=npcx_uut", "--hold_reset"],
            servo_type="servo_v4p1_with_c2d2",
            supported_controls=("cold_reset", "gsc_ec_reset"),
        )
        self.assertEqual(result.returncode, 0, msg=result.stderr)
        last_tool_idx = max(
            idx for idx, line in enumerate(calls) if line.startswith("TOOL ")
        )
        post_flash = calls[last_tool_idx + 1 :]
        self.assertIn("SET gsc_ec_reset:on", post_flash)
        self.assertIn("SET cold_reset:off", post_flash)
        self.assertNotIn("SET gsc_ec_reset:off", post_flash)

    def test_hold_reset_dual_servo_ccd_uses_prefixed_controls(self) -> None:
        """Uses active controller prefix for dut_has_control and hold_reset."""
        result, calls = self._run_bash_flash_ec(
            ["--chip=npcx_uut", "--hold_reset"],
            servo_type="servo_v4p1_with_servo_micro_and_ccd_gsc",
            active_dut_controller="ccd_gsc",
            supported_controls=("ccd_gsc.cold_reset", "ccd_gsc.gsc_ec_reset"),
        )
        self.assertEqual(result.returncode, 0, msg=result.stderr)
        last_tool_idx = max(
            idx for idx, line in enumerate(calls) if line.startswith("TOOL ")
        )
        post_flash = calls[last_tool_idx + 1 :]
        self.assertIn("INFO ccd_gsc.gsc_ec_reset", post_flash)
        self.assertIn("SET ccd_gsc.gsc_ec_reset:on", post_flash)
        self.assertNotIn("SET ccd_gsc.cold_reset:off", post_flash)
        self.assertNotIn("SET ccd_gsc.gsc_ec_reset:off", post_flash)

    def test_hold_reset_restores_normally_when_flashing_fails(self) -> None:
        """Restores cold_reset and runs normal ec_reset if flashing fails."""
        result, calls = self._run_bash_flash_ec(
            ["--chip=npcx_uut", "--hold_reset"],
            servo_type="servo_v4p1_with_ccd_ti50",
            supported_controls=("cold_reset", "gsc_ec_reset"),
            tool_exit_code=1,
        )
        self.assertNotEqual(result.returncode, 0)
        last_tool_idx = max(
            idx for idx, line in enumerate(calls) if line.startswith("TOOL ")
        )
        post_flash = calls[last_tool_idx + 1 :]
        self.assertNotIn("SET gsc_ec_reset:on", post_flash)
        self.assertIn("SET cold_reset:off", post_flash)

    def test_cleanup_propagates_hard_reset_on_failure(self) -> None:
        """Does not mask cold_reset:on failure when cold_reset:off succeeds."""
        for servo_type in ("servo_v4p1_with_ccd_ti50", "c2d2"):
            with self.subTest(servo_type=servo_type):
                result, calls = self._run_bash_flash_ec(
                    ["--chip=npcx_uut"],
                    servo_type=servo_type,
                    supported_controls=("cold_reset", "gsc_ec_reset"),
                    failing_sets=("cold_reset:on",),
                    fail_after_tool=True,
                    tool_exit_code=0,
                )
                self.assertNotEqual(result.returncode, 0)
                last_tool_idx = max(
                    idx
                    for idx, line in enumerate(calls)
                    if line.startswith("TOOL ")
                )
                post_flash = calls[last_tool_idx + 1 :]
                self.assertIn("SET cold_reset:on", post_flash)
                self.assertIn("SET cold_reset:off", post_flash)
                self.assertIn("Cleanup encountered errors", result.stderr)

    def test_cleanup_propagates_servo_v2_ftdi_i2c_reinit_failure(self) -> None:
        """Does not mask ftdii2c_cmd failure behind FTDI_I2C_CLOSED=0."""
        result, calls = self._run_bash_flash_ec(
            ["--chip=ite_i2c", "--no_preserve"],
            servo_type="servo_v2",
            supported_controls=("cold_reset",),
            failing_sets=("ftdii2c_cmd:init",),
            tool_exit_code=0,
        )
        self.assertNotEqual(result.returncode, 0)
        last_tool_idx = max(
            idx for idx, line in enumerate(calls) if line.startswith("TOOL ")
        )
        post_flash = calls[last_tool_idx + 1 :]
        self.assertIn("SET ftdii2c_cmd:init", post_flash)
        self.assertIn("SET ftdii2c_cmd:open", post_flash)
        self.assertIn("SET ftdii2c_cmd:setclock", post_flash)
        self.assertIn("Cleanup encountered errors", result.stderr)

    def test_cleanup_restores_interp_and_resets_ec_on_flash_failure(
        self,
    ) -> None:
        """Restores ec3po_interp_connect and resets EC on non-zero exit."""
        result, calls = self._run_bash_flash_ec(
            ["--chip=npcx_uut"],
            servo_type="servo_v4p1_with_ccd_ti50",
            supported_controls=("cold_reset", "gsc_ec_reset"),
            tool_exit_code=1,
        )
        self.assertNotEqual(result.returncode, 0)
        last_tool_idx = max(
            idx for idx, line in enumerate(calls) if line.startswith("TOOL ")
        )
        post_flash = calls[last_tool_idx + 1 :]
        self.assertIn("SET ec_ec3po_interp_connect:on", post_flash)
        self.assertIn("SET ccd_ec_boot_mode_uut:off", post_flash)
        self.assertIn("SET cold_reset:on", post_flash)
        self.assertIn("SET cold_reset:off", post_flash)

    def test_cleanup_continues_after_restore_error_and_propagates_status(
        self,
    ) -> None:
        """Continues cleanup past restore errors without masking status."""
        for tool_rc in (1, 0):
            result, calls = self._run_bash_flash_ec(
                ["--chip=npcx_uut"],
                servo_type="servo_v4p1_with_ccd_ti50",
                supported_controls=("cold_reset", "gsc_ec_reset"),
                failing_sets=("ec_ec3po_interp_connect:on",),
                tool_exit_code=tool_rc,
            )
            self.assertNotEqual(result.returncode, 0)
            last_tool_idx = max(
                idx
                for idx, line in enumerate(calls)
                if line.startswith("TOOL ")
            )
            post_flash = calls[last_tool_idx + 1 :]
            self.assertIn("SET ec_ec3po_interp_connect:on", post_flash)
            self.assertIn("SET cold_reset:on", post_flash)
            self.assertIn("SET cold_reset:off", post_flash)
            if tool_rc == 0:
                self.assertIn("Cleanup encountered errors", result.stderr)
            else:
                self.assertNotIn("Cleanup encountered errors", result.stderr)

    def test_rtk_uart_disables_ec_watchdog_before_claim_pty(self) -> None:
        """Disables ec_watchdog before disconnecting ec3po on rtk_uart."""
        result, calls = self._run_bash_flash_ec(
            ["--chip=rtk_uart"],
            servo_type="servo_v4p1_with_ccd_ti50",
            supported_controls=("cold_reset", "gsc_ec_reset", "ec_watchdog"),
        )
        self.assertEqual(result.returncode, 0, msg=result.stderr)
        wdt_idx = calls.index("SET ec_watchdog:off")
        interp_idx = calls.index("SET ec_ec3po_interp_connect:off")
        rst_idx = calls.index("SET gsc_ec_reset:on")
        self.assertLess(wdt_idx, interp_idx)
        self.assertLess(wdt_idx, rst_idx)

        result, calls = self._run_bash_flash_ec(
            ["--chip=rtk_uart"],
            servo_type="servo_v4p1_with_ccd_ti50",
            supported_controls=("cold_reset", "gsc_ec_reset"),
        )
        self.assertEqual(result.returncode, 0, msg=result.stderr)
        self.assertNotIn("SET ec_watchdog:off", calls)

        result, calls = self._run_bash_flash_ec(
            ["--chip=rtk_uart"],
            servo_type="servo_v4p1_with_ccd_ti50",
            supported_controls=("cold_reset", "gsc_ec_reset", "ec_watchdog"),
            failing_sets=("ec_watchdog:off",),
        )
        self.assertEqual(result.returncode, 0, msg=result.stderr)
        self.assertIn("SET ec_watchdog:off", calls)
        self.assertIn("Failed to disable ec_watchdog", result.stderr)

    def test_rtk_uart_dual_servo_ccd_disables_prefixed_ec_watchdog(
        self,
    ) -> None:
        """Uses active controller prefix for ec_watchdog on dual-servo."""
        result, calls = self._run_bash_flash_ec(
            ["--chip=rtk_uart"],
            servo_type="servo_v4p1_with_servo_micro_and_ccd_gsc",
            active_dut_controller="ccd_gsc",
            supported_controls=(
                "ccd_gsc.cold_reset",
                "ccd_gsc.gsc_ec_reset",
                "ccd_gsc.ec_watchdog",
            ),
        )
        self.assertEqual(result.returncode, 0, msg=result.stderr)
        self.assertIn("INFO ccd_gsc.ec_watchdog", calls)
        wdt_idx = calls.index("SET ccd_gsc.ec_watchdog:off")
        interp_idx = calls.index("SET ccd_gsc.ec_ec3po_interp_connect:off")
        rst_idx = calls.index("SET ccd_gsc.gsc_ec_reset:on")
        self.assertLess(wdt_idx, interp_idx)
        self.assertLess(wdt_idx, rst_idx)

    def test_hold_reset_fpmcu_skips_cold_reset_restore(self) -> None:
        """Holds fpmcu_reset and skips cold_reset:off (aliases fpmcu_reset)."""
        result, calls = self._run_bash_flash_ec(
            ["--chip=stm32", "--hold_reset"],
            board="bloonchipper",
            servo_type="servo_micro",
            supported_controls=("cold_reset", "fpmcu_reset"),
        )
        self.assertEqual(result.returncode, 0, msg=result.stderr)
        last_tool_idx = max(
            idx for idx, line in enumerate(calls) if line.startswith("TOOL ")
        )
        post_flash = calls[last_tool_idx + 1 :]
        self.assertIn("SET fpmcu_reset:on", post_flash)
        self.assertIn("SET fpmcu_boot_mode:off", post_flash)
        self.assertNotIn("SET cold_reset:off", post_flash)
        self.assertNotIn("SET fpmcu_reset:off", post_flash)

    def test_hold_reset_c2d2_does_not_restore_initial_cold_reset_on(
        self,
    ) -> None:
        """Keeps H1 awake on C2D2 even if cold_reset started on."""
        result, calls = self._run_bash_flash_ec(
            ["--chip=npcx_uut", "--hold_reset"],
            servo_type="servo_v4p1_with_c2d2",
            initial_cold_reset="on",
            supported_controls=("cold_reset", "gsc_ec_reset"),
        )
        self.assertEqual(result.returncode, 0, msg=result.stderr)
        last_tool_idx = max(
            idx for idx, line in enumerate(calls) if line.startswith("TOOL ")
        )
        post_flash = calls[last_tool_idx + 1 :]
        self.assertIn("SET gsc_ec_reset:on", post_flash)
        self.assertNotIn("SET cold_reset:on", post_flash)
        self.assertNotIn("SET gsc_ec_reset:off", post_flash)

    def test_hold_reset_servo_micro_and_ccd_fallback_use_cold_reset(
        self,
    ) -> None:
        """Falls back to cold_reset on servo_micro and CCD without gsc_ec_reset."""
        for servo_type in ("servo_v4_with_servo_micro", "servo_v4p1_with_ccd"):
            with self.subTest(servo_type=servo_type):
                result, calls = self._run_bash_flash_ec(
                    ["--chip=npcx_uut", "--hold_reset"],
                    servo_type=servo_type,
                    supported_controls=("cold_reset",),
                )
                self.assertEqual(result.returncode, 0, msg=result.stderr)
                last_tool_idx = max(
                    idx
                    for idx, line in enumerate(calls)
                    if line.startswith("TOOL ")
                )
                post_flash = calls[last_tool_idx + 1 :]
                self.assertIn("SET cold_reset:on", post_flash)
                self.assertNotIn("SET cold_reset:off", post_flash)

    def test_hold_reset_fails_when_no_reset_control_available(self) -> None:
        """Fails cleanly and restores servo when no reset control exists."""
        result, calls = self._run_bash_flash_ec(
            ["--chip=npcx_uut", "--hold_reset"],
            servo_type="servo_v4_with_servo_micro",
            supported_controls=(),
        )
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(
            "No reset control available to hold ec in reset", result.stderr
        )
        last_tool_idx = max(
            idx for idx, line in enumerate(calls) if line.startswith("TOOL ")
        )
        post_flash = calls[last_tool_idx + 1 :]
        self.assertIn("SET cold_reset:off", post_flash)

    def test_hold_reset_servo_v2_ite_reopens_ftdi_i2c_before_hold(
        self,
    ) -> None:
        """Reinitializes servo_v2 FTDI I2C before asserting cold_reset:on."""
        result, _ = self._run_bash_flash_ec(
            ["--chip=ite_i2c", "--hold_reset", "--dry_run"],
            servo_type="servo_v2",
            supported_controls=("cold_reset",),
        )
        self.assertEqual(result.returncode, 0, msg=result.stderr)
        dry_lines = [
            line for line in result.stderr.splitlines() if "DRY RUN:" in line
        ]
        open_idx = max(
            idx
            for idx, line in enumerate(dry_lines)
            if "ftdii2c_cmd:open" in line
        )
        hold_idx = max(
            idx for idx, line in enumerate(dry_lines) if "cold_reset:on" in line
        )
        self.assertLess(open_idx, hold_idx)
        self.assertFalse(
            any("cold_reset:off" in line for line in dry_lines[hold_idx:]),
            f"Unexpected cold_reset:off after hold: {dry_lines[hold_idx:]}",
        )


class TestBashFlashEcSpiVrefAndReset(unittest.TestCase):
    """End-to-end tests for bash util/flash_ec SPI vref and cold_reset."""

    def setUp(self) -> None:
        self.shflags = _find_shflags()
        if self.shflags is None:
            self.skipTest("shflags not found")

    def _run_bash_flashrom(
        self,
        *,
        board: str,
        chip: str,
        servo_type: str = "servo_v4_with_servo_micro",
        active_dut_controller: str = "",
        extra_controls: Mapping[str, str] | None = None,
        extra_flags: Sequence[str] = (),
        flashrom_size_exit: int = 0,
        flashrom_size_stdout: str = "64",
    ) -> tuple[subprocess.CompletedProcess, list[str]]:
        """Runs bash util/flash_ec through flash_flashrom with fake tools."""
        ctrl_map = dict(extra_controls or {})
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = pathlib.Path(tmp)
            bin_dir = tmp_path / "bin"
            bin_dir.mkdir()
            log_file = tmp_path / "calls.log"
            log_file.write_text("", encoding="utf-8")
            image_file = tmp_path / "ec.bin"
            image_file.write_bytes(b"\x00" * 64)

            info_cases = "\n".join(
                f"    {k}) exit 0 ;;" for k in sorted(ctrl_map)
            )
            get_cases = "\n".join(
                f'    {k}) echo "{v}" ;;' for k, v in sorted(ctrl_map.items())
            )
            dut_control_script = f"""#!/bin/bash
log_file="{log_file}"
args=()
mode=""
for arg in "$@"; do
  case "${{arg}}" in
    --port=*|--host=*) ;;
    -i) mode="info" ;;
    --value_only|-o) mode="get" ;;
    *) args+=("${{arg}}") ;;
  esac
done
if [[ "${{mode}}" == "info" ]]; then
  ctrl="${{args[0]}}"
  base="${{ctrl##*.}}"
  case "${{base}}" in
    cold_reset|spi1_vref|spi1_buf_en|dev_mode|fw_up) exit 0 ;;
{info_cases}
    *) exit 1 ;;
  esac
fi
if [[ "${{mode}}" == "get" ]]; then
  ctrl="${{args[0]}}"
  base="${{ctrl##*.}}"
  case "${{base}}" in
    servo_type) echo "{servo_type}" ;;
    active_dut_controller) echo "{active_dut_controller}" ;;
    *serialname) echo "SM123" ;;
{get_cases}
    *) echo "off" ;;
  esac
  exit 0
fi
if [[ "${{#args[@]}}" -eq 1 && "${{args[0]}}" != *:* ]]; then
  echo "${{args[0]}}:off"
  exit 0
fi
echo "SET ${{args[*]}}" >> "${{log_file}}"
"""
            _write_executable(bin_dir / "dut-control", dut_control_script)
            _write_executable(
                bin_dir / "sudo",
                f'#!/bin/bash\necho "SUDO $*" >> "{log_file}"\nexec "$@"\n',
            )
            _write_executable(
                bin_dir / "timeout",
                f"""#!/bin/bash
echo "TIMEOUT $*" >> "{log_file}"
while [[ $# -gt 0 ]]; do
  case "$1" in
    -k|-s) shift 2 ;;
    -*) shift ;;
    *) shift; break ;;
  esac
done
exec "$@"
""",
            )
            _write_executable(
                bin_dir / "flashrom",
                f"""#!/bin/bash
echo "FLASHROM $*" >> "{log_file}"
for arg in "$@"; do
  if [[ "${{arg}}" == "--flash-size" ]]; then
    printf '%s\\n' "{flashrom_size_stdout}"
    exit {flashrom_size_exit}
  fi
done
exit 0
""",
            )
            _write_executable(bin_dir / "sleep", "#!/bin/bash\nexit 0\n")

            env = dict(
                os.environ,
                PATH=f"{bin_dir}:{os.environ.get('PATH', '')}",
                SHFLAGS=str(self.shflags),
                FLASH_EC_IMPLEMENTATION="",
            )
            cmd = [
                str(FLASH_EC),
                f"--board={board}",
                f"--chip={chip}",
                "--no_preserve",
                *extra_flags,
            ]
            if not any(flag.startswith("--read") for flag in extra_flags):
                cmd.append(f"--image={image_file}")
            result = subprocess.run(
                cmd,
                env=env,
                capture_output=True,
                text=True,
                check=False,
            )
            calls = log_file.read_text(encoding="utf-8").splitlines()
            return result, calls

    def test_bash_reef_family_uses_pp1800_and_holds_cold_reset(self) -> None:
        """Bash util/flash_ec protects pyro/sand/snappy/coral models at 1.8V."""
        for board in (
            "pyro",
            "PYRO",
            "sand",
            "snappy",
            "astronaut",
            "lava",
            "nasher360",
        ):
            with self.subTest(board=board):
                result, calls = self._run_bash_flashrom(
                    board=board, chip="npcx_spi"
                )
                self.assertEqual(result.returncode, 0, msg=result.stderr)
                first_flash_idx = next(
                    i
                    for i, line in enumerate(calls)
                    if line.startswith("FLASHROM ")
                )
                pre_flash = calls[:first_flash_idx]
                self.assertIn("SET spi1_vref:pp1800 spi1_buf_en:on", pre_flash)
                self.assertIn("SET cold_reset:on", pre_flash)
                self.assertNotIn("SET cold_reset:off", pre_flash)

    def test_given_fizz_family_when_bash_flashing_then_holds_cold_reset_3300mv(
        self,
    ) -> None:
        """Verifies fizz-family bash flashing holds cold_reset at pp3300."""
        for board in (
            "endeavour",
            "excelsior",
            "fizz",
            "jax",
            "kalista",
            "karma",
            "KARMA",
            "kench",
            "sion",
            "teemo",
            "wukong",
        ):
            with self.subTest(board=board):
                result, calls = self._run_bash_flashrom(
                    board=board, chip="npcx_spi"
                )
                self.assertEqual(result.returncode, 0, msg=result.stderr)
                first_flash_index = next(
                    index
                    for index, line in enumerate(calls)
                    if line.startswith("FLASHROM ")
                )
                pre_flash_calls = calls[:first_flash_index]
                self.assertIn(
                    "SET spi1_vref:pp3300 spi1_buf_en:on", pre_flash_calls
                )
                self.assertIn("SET cold_reset:on", pre_flash_calls)
                self.assertNotIn("SET cold_reset:off", pre_flash_calls)

    def test_bash_npcx_3300mv_boards_keep_pp3300_and_release_reset(
        self,
    ) -> None:
        """Bash util/flash_ec keeps 3.3V npcx_spi/npcx_int_spi boards at pp3300."""
        for board, chip in (("eve", "npcx_spi"), ("atlas", "npcx_int_spi")):
            with self.subTest(board=board, chip=chip):
                result, calls = self._run_bash_flashrom(board=board, chip=chip)
                self.assertEqual(result.returncode, 0, msg=result.stderr)
                first_flash_idx = next(
                    i
                    for i, line in enumerate(calls)
                    if line.startswith("FLASHROM ")
                )
                pre_flash = calls[:first_flash_idx]
                self.assertIn("SET spi1_vref:pp3300 spi1_buf_en:on", pre_flash)
                self.assertIn("SET cold_reset:off", pre_flash)

    def test_bash_honors_servod_ec_spi_vref_and_hold_cold_reset(self) -> None:
        """Bash util/flash_ec honors servod ec_spi_vref/hold_cold_reset."""
        result, calls = self._run_bash_flashrom(
            board="future_reef_model",
            chip="npcx_spi",
            servo_type="servo_v4_with_servo_micro_and_ccd_cr50",
            active_dut_controller="servo_micro",
            extra_controls={
                "ec_spi_vref": "pp1800",
                "ec_spi_hold_cold_reset": "yes",
            },
        )
        self.assertEqual(result.returncode, 0, msg=result.stderr)
        first_flash_idx = next(
            i for i, line in enumerate(calls) if line.startswith("FLASHROM ")
        )
        pre_flash = calls[:first_flash_idx]
        self.assertIn("SET spi1_vref:pp1800 spi1_buf_en:on", pre_flash)
        self.assertIn("SET cold_reset:on", pre_flash)
        self.assertNotIn("SET cold_reset:off", pre_flash)

        # Empty ec_spi_vref preserves it8xxx2 pp1800 chip default.
        result, calls = self._run_bash_flashrom(
            board="krabby",
            chip="it8xxx2",
            extra_controls={
                "ec_spi_vref": "",
                "ec_spi_hold_cold_reset": "no",
            },
        )
        self.assertEqual(result.returncode, 0, msg=result.stderr)
        first_flash_idx = next(
            i for i, line in enumerate(calls) if line.startswith("FLASHROM ")
        )
        pre_flash = calls[:first_flash_idx]
        self.assertIn("SET spi1_vref:pp1800 spi1_buf_en:on", pre_flash)

        # Servod hold_cold_reset="yes" without ec_spi_vref or --board keeps
        # pp3300 and holds cold_reset (e.g. fizz/kalista overlays).
        result, calls = self._run_bash_flashrom(
            board="",
            chip="npcx_spi",
            extra_controls={"ec_spi_hold_cold_reset": "yes"},
        )
        self.assertEqual(result.returncode, 0, msg=result.stderr)
        first_flash_index = next(
            index
            for index, line in enumerate(calls)
            if line.startswith("FLASHROM ")
        )
        pre_flash_calls = calls[:first_flash_index]
        self.assertIn("SET spi1_vref:pp3300 spi1_buf_en:on", pre_flash_calls)
        self.assertIn("SET cold_reset:on", pre_flash_calls)
        self.assertNotIn("SET cold_reset:off", pre_flash_calls)

        # Unrecognized non-empty ec_spi_vref warns and falls back safely.
        result, calls = self._run_bash_flashrom(
            board="pyro",
            chip="npcx_spi",
            extra_controls={
                "ec_spi_vref": "1800mv",
                "ec_spi_hold_cold_reset": "no",
            },
        )
        self.assertEqual(result.returncode, 0, msg=result.stderr)
        self.assertIn("Ignoring unrecognized ec_spi_vref value", result.stderr)
        first_flash_idx = next(
            i for i, line in enumerate(calls) if line.startswith("FLASHROM ")
        )
        pre_flash = calls[:first_flash_idx]
        self.assertIn("SET spi1_vref:pp1800 spi1_buf_en:on", pre_flash)
        self.assertNotIn("SET cold_reset:off", pre_flash)

    def test_bash_flashrom_graceful_timeout_and_probe_cap(self) -> None:
        """Bash util/flash_ec uses graceful timeout (no -s 9) and bounds probe."""
        result, calls = self._run_bash_flashrom(board="pyro", chip="npcx_spi")
        self.assertEqual(result.returncode, 0, msg=result.stderr)
        timeout_calls = [line for line in calls if line.startswith("TIMEOUT ")]
        self.assertGreaterEqual(len(timeout_calls), 2, msg=calls)
        self.assertTrue(
            any(
                "--flash-size" in line and "-k 10 60 " in line
                for line in timeout_calls
            ),
            msg=f"Expected bounded --flash-size timeout, got: {timeout_calls}",
        )
        self.assertTrue(
            any(
                " -w " in line and "-k 10 600 " in line
                for line in timeout_calls
            ),
            msg=f"Expected graceful write timeout, got: {timeout_calls}",
        )
        for line in timeout_calls:
            self.assertNotIn("-s", line.split(), msg=f"Unexpected -s: {line}")

        # Small --timeout caps both probe and write.
        result, calls = self._run_bash_flashrom(
            board="pyro", chip="npcx_spi", extra_flags=("--timeout=30",)
        )
        self.assertEqual(result.returncode, 0, msg=result.stderr)
        timeout_calls = [line for line in calls if line.startswith("TIMEOUT ")]
        self.assertTrue(
            any(
                "--flash-size" in line and "-k 10 30 " in line
                for line in timeout_calls
            ),
            msg=f"Expected 30s probe cap, got: {timeout_calls}",
        )
        self.assertTrue(
            any(
                " -w " in line and "-k 10 30 " in line for line in timeout_calls
            ),
            msg=f"Expected 30s write timeout, got: {timeout_calls}",
        )

        # --read honors custom --timeout without -s 9.
        with tempfile.TemporaryDirectory() as tmp:
            read_out = pathlib.Path(tmp, "out.bin")
            result, calls = self._run_bash_flashrom(
                board="pyro",
                chip="npcx_spi",
                extra_flags=(f"--read={read_out}", "--timeout=120"),
            )
        self.assertEqual(result.returncode, 0, msg=result.stderr)
        timeout_calls = [line for line in calls if line.startswith("TIMEOUT ")]
        self.assertTrue(
            any(
                " -r " in line and "-k 10 120 " in line
                for line in timeout_calls
            ),
            msg=f"Expected 120s read timeout, got: {timeout_calls}",
        )
        for line in timeout_calls:
            self.assertNotIn("-s", line.split(), msg=f"Unexpected -s: {line}")

    def test_bash_flash_size_timeout_fails_fast_and_rejects_bad_timeout(
        self,
    ) -> None:
        """Timeout exit 124 on --flash-size fails fast; --timeout<=0 rejected."""
        result, calls = self._run_bash_flashrom(
            board="pyro",
            chip="npcx_spi",
            flashrom_size_stdout="flashrom v1.2-1234",
            flashrom_size_exit=124,
        )
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Failed to determine chip size!", result.stderr)
        self.assertFalse(
            any(" -w " in line for line in calls),
            msg=f"Should not invoke flashrom -w after probe timeout: {calls}",
        )

        for bad_timeout in ("0", "-5"):
            with self.subTest(timeout=bad_timeout):
                result, calls = self._run_bash_flashrom(
                    board="pyro",
                    chip="npcx_spi",
                    extra_flags=(f"--timeout={bad_timeout}",),
                )
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(
                    "--timeout must be a positive integer", result.stderr
                )
                self.assertFalse(
                    any(line.startswith("SET ") for line in calls),
                    msg=f"Unexpected servo writes on invalid timeout: {calls}",
                )


if __name__ == "__main__":
    unittest.main()
