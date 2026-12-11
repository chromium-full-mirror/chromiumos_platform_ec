#!/usr/bin/env vpython3
# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Unit tests for ServoDriver and flash_ec CLI entrypoint."""

import json
import os
import pathlib
import signal
import stat
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from unittest.mock import MagicMock
from unittest.mock import patch

from flash.flash_ec import main
from flash.flash_ec import parse_args
from flash.servo_utils import claim_pty
from flash.servo_utils import release_pty
from flash.servo_utils import ServoDriver
from flash.servo_utils import ServoError


class TestServoDriver(unittest.TestCase):
    """Tests for ServoDriver wrapper around dut-control."""

    @patch("flash.servo_utils.subprocess.run")
    def test_dual_servo_prefix_and_effective_type(
        self, mock_run: MagicMock
    ) -> None:
        """Normalize servo_type and set prefix when dual-v4 second controller active."""
        mock_run.side_effect = [
            subprocess.CompletedProcess(
                ["dut-control"],
                0,
                stdout="servo_v4_with_servo_micro_and_ccd_cr50\n",
                stderr="",
            ),
            subprocess.CompletedProcess(
                ["dut-control"], 0, stdout="ccd_cr50\n", stderr=""
            ),
        ]
        servo = ServoDriver(host="localhost", port=9999)
        self.assertEqual(servo.prefix, "ccd_cr50.")
        self.assertEqual(servo.get("servo_type"), "servo_v4_with_ccd_cr50")

    @patch("flash.servo_utils.subprocess.run")
    def test_given_dual_servo_prefix_when_unprefixed_then_omits_prefix(
        self, mock_run: MagicMock
    ) -> None:
        """Omits dual-servo prefix when get/set is called with unprefixed."""
        mock_run.side_effect = [
            subprocess.CompletedProcess(
                ["dut-control"],
                0,
                stdout="servo_v4p1_with_c2d2_and_ccd_gsc\n",
                stderr="",
            ),
            subprocess.CompletedProcess(
                ["dut-control"], 0, stdout="ccd_gsc\n", stderr=""
            ),
            subprocess.CompletedProcess(
                ["dut-control"], 0, stdout="[]\n", stderr=""
            ),
            subprocess.CompletedProcess(
                ["dut-control"], 0, stdout="", stderr=""
            ),
        ]
        servo = ServoDriver(host="localhost", port=9999)
        self.assertEqual(servo.prefix, "ccd_gsc.")

        devices_value = servo.get("devices", unprefixed=True)
        servo.set("watchdog_remove", "TI50-0001", unprefixed=True)

        self.assertEqual(devices_value, "[]")
        self.assertEqual(
            mock_run.call_args_list[2].args[0],
            ["dut-control", "--port=9999", "-o", "devices"],
        )
        self.assertEqual(
            mock_run.call_args_list[3].args[0],
            ["dut-control", "--port=9999", "watchdog_remove:TI50-0001"],
        )

    @patch.object(subprocess, "run", autospec=True)
    def test_given_single_servo_when_disable_watchdogs_then_skips_root_hub(
        self, mock_subprocess_run: MagicMock
    ) -> None:
        """Removes DUT controller watchdogs while preserving the root hub."""
        devices_json = json.dumps(
            [
                {
                    "prefix": ["root", "servo_v4p1"],
                    "type": "servo_v4p1",
                    "serial": "SERVOV4P1-S-0001",
                },
                {
                    "prefix": ["", "ccd_gsc", "main"],
                    "type": "ccd_gsc",
                    "serial": "TI50-0001",
                },
            ]
        )
        mock_subprocess_run.side_effect = [
            subprocess.CompletedProcess(
                ["dut-control"],
                0,
                stdout="servo_v4p1_with_ccd_gsc\n",
                stderr="",
            ),
            subprocess.CompletedProcess(
                ["dut-control"], 0, stdout=f"{devices_json}\n", stderr=""
            ),
            subprocess.CompletedProcess(
                ["dut-control"], 0, stdout="", stderr=""
            ),
        ]
        servo_driver = ServoDriver(host="localhost", port=9999)

        servo_driver.disable_watchdogs()

        invoked_commands = [
            call_args.args[0]
            for call_args in mock_subprocess_run.call_args_list[1:]
        ]
        self.assertEqual(
            invoked_commands,
            [
                ["dut-control", "--port=9999", "-o", "devices"],
                ["dut-control", "--port=9999", "watchdog_remove:TI50-0001"],
            ],
        )

    @patch.object(subprocess, "run", autospec=True)
    def test_given_dual_servo_when_disable_watchdogs_then_unprefixed_non_root(
        self, mock_subprocess_run: MagicMock
    ) -> None:
        """Uses unprefixed controls and skips root hubs on dual-servo setups."""
        devices_json = json.dumps(
            [
                {
                    "prefix": ["root", "servo_v4p1"],
                    "type": "servo_v4p1",
                    "serial": "SERVOV4P1-S-0003",
                },
                {"type": "servo_v4", "serial": "SERVOV4-NO-PREFIX"},
                {"prefix": ["root"], "type": "custom_hub", "serial": "HUB-1"},
                {
                    "prefix": ["", "c2d2", "main"],
                    "type": "c2d2",
                    "serial": "C2D2-0003",
                },
                {
                    "prefix": ["", "c2d2", "main"],
                    "type": "c2d2",
                    "serial": "C2D2-0003",
                },
                {"prefix": ["ccd_gsc"], "type": "ccd_gsc", "serial": ""},
            ]
        )
        mock_subprocess_run.side_effect = [
            subprocess.CompletedProcess(
                ["dut-control"],
                0,
                stdout="servo_v4p1_with_c2d2_and_ccd_gsc\n",
                stderr="",
            ),
            subprocess.CompletedProcess(
                ["dut-control"], 0, stdout="ccd_gsc\n", stderr=""
            ),
            subprocess.CompletedProcess(
                ["dut-control"], 0, stdout=f"{devices_json}\n", stderr=""
            ),
            subprocess.CompletedProcess(
                ["dut-control"], 0, stdout="", stderr=""
            ),
            subprocess.CompletedProcess(
                ["dut-control"], 0, stdout="", stderr=""
            ),
        ]
        servo_driver = ServoDriver(host="localhost", port=9999)
        self.assertEqual(servo_driver.prefix, "ccd_gsc.")

        servo_driver.disable_watchdogs()

        invoked_commands = [
            call_args.args[0]
            for call_args in mock_subprocess_run.call_args_list[2:]
        ]
        self.assertEqual(
            invoked_commands,
            [
                ["dut-control", "--port=9999", "-o", "devices"],
                ["dut-control", "--port=9999", "watchdog_remove:C2D2-0003"],
                ["dut-control", "--port=9999", "watchdog_remove:ccd_gsc"],
            ],
        )

    @patch.object(subprocess, "run", autospec=True)
    def test_given_invalid_devices_when_disable_watchdogs_then_warns_and_skips(
        self, mock_subprocess_run: MagicMock
    ) -> None:
        """Logs a warning and skips watchdog_remove on invalid devices JSON."""
        for devices_json in ("", "not-json", "{}"):
            with self.subTest(devices_json=devices_json):
                mock_subprocess_run.reset_mock()
                mock_subprocess_run.side_effect = [
                    subprocess.CompletedProcess(
                        ["dut-control"],
                        0,
                        stdout="servo_v4p1_with_ccd_gsc\n",
                        stderr="",
                    ),
                    subprocess.CompletedProcess(
                        ["dut-control"],
                        0,
                        stdout=f"{devices_json}\n",
                        stderr="",
                    ),
                ]
                servo_driver = ServoDriver(host="localhost", port=9999)

                with self.assertLogs("flash.servo_utils", level="WARNING"):
                    servo_driver.disable_watchdogs()

                invoked_commands = [
                    call_args.args[0]
                    for call_args in mock_subprocess_run.call_args_list[1:]
                ]
                self.assertEqual(
                    invoked_commands,
                    [["dut-control", "--port=9999", "-o", "devices"]],
                )

    @patch.object(subprocess, "run", autospec=True)
    def test_given_watchdog_error_when_disable_watchdogs_then_continues(
        self, mock_subprocess_run: MagicMock
    ) -> None:
        """Continues removing remaining watchdogs if one device fails."""
        devices_json = json.dumps(
            [
                {
                    "prefix": ["root", "servo_v4p1"],
                    "type": "servo_v4p1",
                    "serial": "SERVOV4P1-S-0004",
                },
                {
                    "prefix": ["", "c2d2", "main"],
                    "type": "c2d2",
                    "serial": "C2D2-0004",
                },
                {
                    "prefix": ["ccd_gsc"],
                    "type": "ccd_gsc",
                    "serial": "TI50-0004",
                },
            ]
        )
        mock_subprocess_run.side_effect = [
            subprocess.CompletedProcess(
                ["dut-control"],
                0,
                stdout="servo_v4p1_with_c2d2_and_ccd_gsc\n",
                stderr="",
            ),
            subprocess.CompletedProcess(
                ["dut-control"], 0, stdout="ccd_gsc\n", stderr=""
            ),
            subprocess.CompletedProcess(
                ["dut-control"], 0, stdout=f"{devices_json}\n", stderr=""
            ),
            subprocess.CalledProcessError(
                returncode=1,
                cmd=["dut-control", "watchdog_remove:C2D2-0004"],
                output="",
                stderr="busy",
            ),
            subprocess.CompletedProcess(
                ["dut-control"], 0, stdout="", stderr=""
            ),
        ]
        servo_driver = ServoDriver(host="localhost", port=9999)

        with self.assertLogs("flash.servo_utils", level="WARNING"):
            servo_driver.disable_watchdogs()

        invoked_commands = [
            call_args.args[0]
            for call_args in mock_subprocess_run.call_args_list[2:]
        ]
        self.assertEqual(
            invoked_commands,
            [
                ["dut-control", "--port=9999", "-o", "devices"],
                ["dut-control", "--port=9999", "watchdog_remove:C2D2-0004"],
                ["dut-control", "--port=9999", "watchdog_remove:TI50-0004"],
            ],
        )

    @patch("flash.servo_utils.subprocess.run")
    def test_save_and_restore_state(self, mock_run: MagicMock) -> None:
        """Save controls and restore them in LIFO order."""
        mock_run.side_effect = [
            subprocess.CompletedProcess(
                ["dut-control"], 0, stdout="ccd_cr50\n", stderr=""
            ),
            subprocess.CompletedProcess(
                ["dut-control"], 0, stdout="", stderr=""
            ),
            subprocess.CompletedProcess(
                ["dut-control"], 0, stdout="off\n", stderr=""
            ),
            subprocess.CompletedProcess(
                ["dut-control"], 0, stdout="", stderr=""
            ),
            subprocess.CompletedProcess(
                ["dut-control"], 0, stdout="", stderr=""
            ),
            subprocess.CompletedProcess(
                ["dut-control"], 0, stdout="", stderr=""
            ),
        ]
        servo = ServoDriver(host="127.0.0.1", port=9998)
        servo.save_state("cold_reset")
        servo.save_state("ec_flash_select", override_restore_val="off")
        servo.restore_state()
        base = ["dut-control", "--port=9998", "--host=127.0.0.1"]
        self.assertEqual(
            [call.args[0] for call in mock_run.call_args_list],
            [
                base + ["-o", "servo_type"],
                base + ["-i", "cold_reset"],
                base + ["-o", "cold_reset"],
                base + ["-i", "ec_flash_select"],
                base + ["ec_flash_select:off"],
                base + ["cold_reset:off"],
            ],
        )
        mock_run.reset_mock()
        servo.restore_state()
        mock_run.assert_not_called()

    @patch.object(subprocess, "run", autospec=True)
    def test_restore_state_skips_specified_controls(
        self, mock_subprocess_run: MagicMock
    ) -> None:
        """Skips controls listed in skip_controls while restoring the rest."""
        mock_subprocess_run.side_effect = [
            subprocess.CompletedProcess(
                ["dut-control"],
                0,
                stdout="servo_v4p1_with_ccd_ti50\n",
                stderr="",
            ),
            subprocess.CompletedProcess(
                ["dut-control"], 0, stdout="", stderr=""
            ),
            subprocess.CompletedProcess(
                ["dut-control"], 0, stdout="", stderr=""
            ),
            subprocess.CompletedProcess(
                ["dut-control"], 0, stdout="", stderr=""
            ),
            subprocess.CompletedProcess(
                ["dut-control"], 0, stdout="", stderr=""
            ),
        ]
        servo_driver = ServoDriver(host="127.0.0.1", port=9998)
        servo_driver.save_state("cold_reset", override_restore_val="off")
        servo_driver.save_state("gsc_ec_reset", override_restore_val="off")
        servo_driver.save_state("ec_flash_select", override_restore_val="off")

        mock_subprocess_run.reset_mock()
        servo_driver.restore_state(skip_controls=("cold_reset", "gsc_ec_reset"))

        base_cmd = ["dut-control", "--port=9998", "--host=127.0.0.1"]
        self.assertEqual(
            [
                call_args.args[0]
                for call_args in mock_subprocess_run.call_args_list
            ],
            [base_cmd + ["ec_flash_select:off"]],
        )
        mock_subprocess_run.reset_mock()
        servo_driver.restore_state()
        mock_subprocess_run.assert_not_called()

    @patch("flash.servo_utils.subprocess.run")
    def test_save_state_skips_missing_control(
        self, mock_run: MagicMock
    ) -> None:
        """Ignore unsupported controls without querying or restoring."""
        mock_run.side_effect = [
            subprocess.CompletedProcess(
                ["dut-control"], 0, stdout="ccd_cr50\n", stderr=""
            ),
            subprocess.CompletedProcess(
                ["dut-control"], 1, stdout="", stderr="No control"
            ),
            subprocess.CompletedProcess(
                ["dut-control"], 1, stdout="", stderr="No control"
            ),
        ]
        servo = ServoDriver(host="127.0.0.1", port=9998)
        servo.save_state("missing_ctrl")
        servo.save_state("missing_override", override_restore_val="off")
        base = ["dut-control", "--port=9998", "--host=127.0.0.1"]
        self.assertEqual(
            [call.args[0] for call in mock_run.call_args_list],
            [
                base + ["-o", "servo_type"],
                base + ["-i", "missing_ctrl"],
                base + ["-i", "missing_override"],
            ],
        )
        mock_run.reset_mock()
        servo.restore_state()
        mock_run.assert_not_called()

    @patch("flash.servo_utils.subprocess.run")
    def test_dry_run_skips_mutations(self, mock_run: MagicMock) -> None:
        """Do not execute mutating dut-control calls when dry_run is True."""
        mock_run.return_value = subprocess.CompletedProcess(
            ["dut-control"], 0, stdout="ccd_cr50\n", stderr=""
        )
        servo = ServoDriver(dry_run=True)
        mock_run.reset_mock()
        servo.set("cold_reset", "on")
        mock_run.assert_not_called()

    @patch("flash.servo_utils.os.kill")
    @patch("flash.servo_utils.subprocess.run")
    def test_claim_pty_skips_fission_grpc_server_setup(
        self, mock_run: MagicMock, mock_kill: MagicMock
    ) -> None:
        """Skip stopping fission grpc_server_setup in claim_pty (b/577188307).

        hdctools-fission-2025 runs the servod data plane in a separate process
        (grpc_server_setup.py) whose cmdline does not contain 'servod'. Freezing
        it triggers bols_servod 20s keepalive watchdog timeouts.
        """

        def fake_run(cmd, **_kwargs):
            if cmd[0] == "dut-control":
                if "-o" in cmd and "servo_type" in cmd:
                    return subprocess.CompletedProcess(
                        cmd, 0, stdout="", stderr=""
                    )
                if "-o" in cmd and "ec_ec3po_interp_connect" in cmd:
                    return subprocess.CompletedProcess(
                        cmd, 0, stdout="on\n", stderr=""
                    )
                return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
            if cmd[0] == "lsof":
                # Output 4 processes: fission grpc, servod, init, and third-party terminal
                output = "p101\nR1\np102\nR1\np103\nR0\np104\nR1\n"
                return subprocess.CompletedProcess(
                    cmd, 0, stdout=output, stderr=""
                )
            if cmd[0] == "ps":
                pid = cmd[3]
                if pid == "101":
                    cmdline = (
                        "/usr/bin/python3 "
                        "/usr/lib/python3/dist-packages/servo/data/grpc_server/"
                        "grpc_server_setup.py --port=9999"
                    )
                elif pid == "102":
                    cmdline = "/usr/local/bin/servod -b veluza -p 9999"
                elif pid == "103":
                    cmdline = "/sbin/init splash"
                elif pid == "104":
                    cmdline = "/usr/bin/minicom -D /dev/pts/12"
                else:
                    cmdline = ""
                return subprocess.CompletedProcess(
                    cmd, 0, stdout=cmdline, stderr=""
                )
            return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")

        mock_run.side_effect = fake_run

        servo = ServoDriver(host="localhost", port=9999)
        claimed = servo.claim_pty("/dev/pts/12")

        # Only minicom (104) should be frozen; 101 (grpc_server_setup),
        # 102 (servod), and 103 (/sbin/init) MUST be skipped.
        self.assertEqual(claimed, [104])
        self.assertEqual(servo.frozen_pids, [104])
        mock_kill.assert_called_once_with(104, signal.SIGSTOP)

        # Restore state must release PID 104 with SIGCONT and clear frozen_pids
        mock_kill.reset_mock()
        servo.restore_state()
        mock_kill.assert_called_once_with(104, signal.SIGCONT)
        self.assertEqual(servo.frozen_pids, [])

    @patch("flash.servo_utils.os.kill")
    @patch("flash.servo_utils.subprocess.run")
    def test_claim_pty_empty_path_returns_empty(
        self, mock_run: MagicMock, mock_kill: MagicMock
    ) -> None:
        """Return empty list when pty_path is empty without running lsof."""
        mock_run.return_value = subprocess.CompletedProcess(
            ["dut-control"], 0, stdout="", stderr=""
        )
        servo = ServoDriver(host="localhost", port=9999)
        self.assertEqual(servo.claim_pty(""), [])
        mock_kill.assert_not_called()

    @patch("flash.servo_utils.os.kill")
    @patch("flash.servo_utils.subprocess.run")
    def test_claim_pty_dry_run_skips_signals(
        self, mock_run: MagicMock, mock_kill: MagicMock
    ) -> None:
        """In dry_run mode, do not send actual SIGSTOP or SIGCONT signals."""

        def fake_run(cmd, **_kwargs):
            if cmd[0] == "dut-control":
                return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
            if cmd[0] == "lsof":
                return subprocess.CompletedProcess(
                    cmd, 0, stdout="p205\n", stderr=""
                )
            if cmd[0] == "ps":
                return subprocess.CompletedProcess(
                    cmd, 0, stdout="cat /dev/pts/12", stderr=""
                )
            return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")

        mock_run.side_effect = fake_run

        servo = ServoDriver(host="localhost", port=9999, dry_run=True)
        claimed = servo.claim_pty("/dev/pts/12")
        self.assertEqual(claimed, [205])
        mock_kill.assert_not_called()

        servo.release_pty()
        mock_kill.assert_not_called()

    @patch("flash.servo_utils.os.kill")
    @patch("flash.servo_utils.subprocess.run")
    def test_module_helpers_claim_and_release_pty(
        self, mock_run: MagicMock, mock_kill: MagicMock
    ) -> None:
        """Verify module-level claim_pty and release_pty helper functions."""

        def fake_run(cmd, **_kwargs):
            if cmd[0] == "dut-control":
                return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
            if cmd[0] == "lsof":
                return subprocess.CompletedProcess(
                    cmd, 0, stdout="p301\n", stderr=""
                )
            if cmd[0] == "ps":
                return subprocess.CompletedProcess(
                    cmd, 0, stdout="screen /dev/pts/5", stderr=""
                )
            return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")

        mock_run.side_effect = fake_run
        servo = ServoDriver(host="localhost", port=9999)

        claimed = claim_pty("/dev/pts/5", servo=servo)
        self.assertEqual(claimed, [301])
        mock_kill.assert_called_once_with(301, signal.SIGSTOP)

        mock_kill.reset_mock()
        release_pty(servo=servo)
        mock_kill.assert_called_once_with(301, signal.SIGCONT)


class TestFlashEcCli(unittest.TestCase):
    """Tests for flash_ec CLI argument parsing and main entrypoint."""

    def test_parse_args_defaults(self) -> None:
        """Verify default timeout (600s), port, region, and OpenOCD flags."""
        with patch.dict(os.environ):
            os.environ.pop("SERVOD_PORT", None)
            args = parse_args(["--board=veluza", "--ocd_chip_cfg=custom.cfg"])
        self.assertEqual(args.board, "veluza")
        self.assertEqual(args.timeout, 600)
        self.assertEqual(args.port, 9999)
        self.assertEqual(args.ocd_chip_cfg, "custom.cfg")
        self.assertTrue(args.verify)
        self.assertFalse(args.ro)
        self.assertFalse(args.rw)
        self.assertFalse(args.hold_reset)

    def test_parse_args_hold_reset_aliases(self) -> None:
        """Verifies --hold_reset and its shflags-compatible aliases."""
        for flag in ("--hold_reset", "--hold-reset"):
            with self.subTest(flag=flag):
                self.assertTrue(parse_args(["--board=veluza", flag]).hold_reset)

        for flag in (
            "--no_hold_reset",
            "--nohold_reset",
            "--no-hold-reset",
            "--noholdreset",
        ):
            with self.subTest(flag=flag):
                args = parse_args(["--board=veluza", "--hold_reset", flag])
                self.assertFalse(args.hold_reset)

    def test_parse_args_stm32_flags(self) -> None:
        """Verify default and custom --bitbang_rate and -L/--logfile flags."""
        defaults = parse_args(["--board=kukui"])
        self.assertEqual(defaults.bitbang_rate, 57600)
        self.assertIsNone(defaults.logfile)

        args = parse_args(
            ["--board=kukui", "--bitbang_rate=19200", "-L", "/tmp/stm32.log"]
        )
        self.assertEqual(args.bitbang_rate, 19200)
        self.assertEqual(args.logfile, "/tmp/stm32.log")

        args_hyphen = parse_args(
            [
                "--board=kukui",
                "--bitbang-rate=38400",
                "--logfile=/tmp/stm32_alt.log",
            ]
        )
        self.assertEqual(args_hyphen.bitbang_rate, 38400)
        self.assertEqual(args_hyphen.logfile, "/tmp/stm32_alt.log")

    @patch.dict(os.environ, {"SERVOD_PORT": "9901"})
    def test_parse_args_port_from_servod_port(self) -> None:
        """Default --port to $SERVOD_PORT like bash flash_ec; --port wins."""
        self.assertEqual(parse_args(["--board=veluza"]).port, 9901)
        args = parse_args(["--board=veluza", "--port=9905"])
        self.assertEqual(args.port, 9905)
        os.environ["SERVOD_PORT"] = ""
        self.assertEqual(parse_args(["--board=veluza"]).port, 9999)

    def test_parse_args_region_flags(self) -> None:
        """Verify --ro and --rw select the region to flash."""
        args = parse_args(["--board=veluza", "--ro"])
        self.assertTrue(args.ro)
        self.assertFalse(args.rw)
        args = parse_args(["--board=veluza", "--rw"])
        self.assertFalse(args.ro)
        self.assertTrue(args.rw)
        with patch("sys.stderr"), self.assertRaises(SystemExit):
            parse_args(["--board=veluza", "--ro", "--rw"])

    def test_parse_args_negated_boolean_aliases(self) -> None:
        """Verify shflags-compatible negated boolean aliases on CLI flags."""
        args = parse_args(
            [
                "--board=veluza",
                "--no-verify",
                "--unprotect",
                "--no-unprotect",
                "--dry-run",
                "--nodryrun",
                "--verbose",
                "--noverbose",
                "--raiden",
                "--noraiden",
                "--bitbang",
                "--nobitbang",
                "--usbc-charging",
                "--nousbc_charging",
                "--ro",
                "--noro",
                "--norw",
                "--try-apshutdown",
                "--notry_apshutdown",
                "--nopreserve",
            ]
        )
        self.assertFalse(args.verify)
        self.assertFalse(args.unprotect)
        self.assertFalse(args.dry_run)
        self.assertFalse(args.verbose)
        self.assertFalse(args.raiden)
        self.assertFalse(args.bitbang)
        self.assertFalse(args.usbc_charging)
        self.assertFalse(args.ro)
        self.assertFalse(args.rw)
        self.assertFalse(args.try_apshutdown)
        self.assertTrue(args.no_preserve)

        args_preserve = parse_args(
            ["--board=veluza", "--no-preserve", "--preserve"]
        )
        self.assertFalse(args_preserve.no_preserve)

        for bad_flag in ("--verify_ec_type", "--noverify_ec_type", "--no_pres"):
            with patch("sys.stderr"), self.assertRaises(SystemExit) as ctx:
                parse_args(["--board=veluza", bad_flag])
            self.assertEqual(ctx.exception.code, 2)

    @patch("flash.flash_ec.FlasherFactory.create")
    @patch("flash.flash_ec.ServoDriver")
    def test_main_success(
        self, _mock_servo: MagicMock, mock_create: MagicMock
    ) -> None:
        """Verify main() returns 0 when flasher.run() succeeds."""
        ret = main(["--board=veluza", "--image=/tmp/ec.bin"])
        self.assertEqual(ret, 0)
        mock_create.return_value.run.assert_called_once()

    @patch(
        "flash.flash_ec.ServoDriver",
        side_effect=ServoError("servod unreachable"),
    )
    def test_main_error_returns_1(self, _mock_servo: MagicMock) -> None:
        """Verify main() returns 1 when ServoError is raised."""
        ret = main(["--board=veluza", "--image=/tmp/ec.bin"])
        self.assertEqual(ret, 1)

    @patch("flash.flash_ec.FlasherFactory.create")
    @patch("flash.flash_ec.ServoDriver")
    def test_main_requires_image(
        self, _mock_servo: MagicMock, mock_create: MagicMock
    ) -> None:
        """Verify main() fails without --image unless --read is given."""
        self.assertEqual(main(["--board=veluza"]), 1)
        mock_create.assert_not_called()
        self.assertEqual(main(["--board=veluza", "--read=/tmp/ec.bin"]), 0)

    @patch("flash.flash_ec.FlasherFactory.create")
    @patch("flash.flash_ec.ServoDriver")
    def test_main_rejects_non_positive_timeout(
        self, mock_servo: MagicMock, mock_create: MagicMock
    ) -> None:
        """Verify main() rejects --timeout <= 0 before touching servo."""
        for bad in ("0", "-5"):
            with self.subTest(timeout=bad):
                self.assertEqual(
                    main(
                        [
                            "--board=veluza",
                            "--image=/tmp/ec.bin",
                            f"--timeout={bad}",
                        ]
                    ),
                    1,
                )
        mock_servo.assert_not_called()
        mock_create.assert_not_called()

    def test_main_sigterm_runs_cleanup_and_exits_143(self) -> None:
        """SIGTERM during flashing unwinds finally: cleanup even if repeated."""
        util_dir = str(pathlib.Path(__file__).resolve().parents[2])
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = pathlib.Path(tmp)
            bin_dir = tmp_path / "bin"
            bin_dir.mkdir()
            log_file = tmp_path / "servo.log"
            ready_file = tmp_path / "ready"
            image_file = tmp_path / "ec.bin"
            image_file.write_bytes(b"\x00" * 64)

            dut_ctrl = bin_dir / "dut-control"
            dut_ctrl.write_text(
                f"""#!/bin/bash
log="{log_file}"
mode=""
args=()
for arg in "$@"; do
  case "${{arg}}" in
    --port=*|--host=*) ;;
    -i) mode="info" ;;
    -o|--value_only) mode="get" ;;
    *) args+=("${{arg}}") ;;
  esac
done
if [[ "${{mode}}" == "info" ]]; then
  exit 0
fi
if [[ "${{mode}}" == "get" ]]; then
  if [[ "${{args[0]}}" == "servo_type" ]]; then
    echo "servo_micro"
  else
    echo "off"
  fi
  exit 0
fi
for arg in "${{args[@]}}"; do
  echo "SET ${{arg}}" >> "${{log}}"
done
""",
                encoding="utf-8",
            )
            dut_ctrl.chmod(dut_ctrl.stat().st_mode | stat.S_IXUSR)

            harness = """
import os, pathlib, signal, sys, time
from unittest.mock import patch
from flash.flash_ec import main
from flash.flashrom_flasher import FlashromFlasher

ready_path, image_path = sys.argv[1], sys.argv[2]
orig_cleanup = FlashromFlasher.cleanup_dut

def block_flash(self):
    del self
    pathlib.Path(ready_path).write_text("ready", encoding="utf-8")
    time.sleep(30)

def cleanup_with_reentrant_sigterm(self):
    # A second SIGTERM mid-cleanup must be ignored so servo restore finishes.
    os.kill(os.getpid(), signal.SIGTERM)
    orig_cleanup(self)

with patch.object(FlashromFlasher, "execute_flash", block_flash), patch.object(
    FlashromFlasher, "cleanup_dut", cleanup_with_reentrant_sigterm
):
    sys.exit(
        main([
            "--board=pyro",
            "--chip=npcx_spi",
            f"--image={image_path}",
            "--no_preserve",
        ])
    )
"""
            env = dict(
                os.environ,
                PATH=f"{bin_dir}:{os.environ.get('PATH', '')}",
                PYTHONPATH=util_dir,
            )
            with subprocess.Popen(
                [
                    sys.executable,
                    "-c",
                    harness,
                    str(ready_file),
                    str(image_file),
                ],
                env=env,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            ) as proc:
                try:
                    deadline = time.monotonic() + 10.0
                    while not ready_file.exists():
                        if proc.poll() is not None:
                            _, err_out = proc.communicate(timeout=5)
                            self.fail(
                                f"Process exited early ({proc.returncode}): "
                                f"{err_out}"
                            )
                        if time.monotonic() > deadline:
                            self.fail("Timed out waiting for flasher to start")
                        time.sleep(0.05)

                    os.kill(proc.pid, signal.SIGTERM)
                    _, stderr = proc.communicate(timeout=10)
                finally:
                    if proc.poll() is None:
                        proc.kill()
                        proc.wait(timeout=5)

                self.assertEqual(
                    proc.returncode,
                    128 + signal.SIGTERM,
                    msg=f"stderr: {stderr}",
                )

            calls = log_file.read_text(encoding="utf-8").splitlines()
            self.assertIn("SET spi1_vref:pp1800", calls)
            buf_on_idx = calls.index("SET spi1_buf_en:on")
            buf_off_idx = calls.index("SET spi1_buf_en:off")
            vref_off_idx = calls.index("SET spi1_vref:off")
            self.assertLess(buf_on_idx, buf_off_idx)
            self.assertLess(buf_on_idx, vref_off_idx)

    @patch("flash.flash_ec.FlasherFactory.create")
    @patch("flash.flash_ec.ServoDriver")
    def test_main_sigterm_preserves_143_on_post_sigterm_oserror(
        self, mock_servo: MagicMock, mock_create: MagicMock
    ) -> None:
        """A PermissionError killing sudo on SIGTERM still returns 143."""
        del mock_servo

        def simulate_sudo_kill_eperm() -> None:
            try:
                os.kill(os.getpid(), signal.SIGTERM)
            except SystemExit as exc:
                raise PermissionError("cannot signal root sudo") from exc

        mock_create.return_value.run.side_effect = simulate_sudo_kill_eperm
        prev = signal.getsignal(signal.SIGTERM)
        ret = main(["--board=veluza", "--image=/tmp/ec.bin"])
        self.assertEqual(ret, 128 + signal.SIGTERM)
        self.assertEqual(signal.getsignal(signal.SIGTERM), prev)

    @patch("flash.flash_ec.FlasherFactory.create")
    @patch("flash.flash_ec.ServoDriver")
    def test_main_restores_sigterm_and_supports_worker_thread(
        self, mock_servo: MagicMock, mock_create: MagicMock
    ) -> None:
        """main() restores prior SIGTERM handler and runs in worker threads."""
        del mock_servo, mock_create
        prev = signal.getsignal(signal.SIGTERM)
        self.assertEqual(main(["--board=veluza", "--image=/tmp/ec.bin"]), 0)
        self.assertEqual(signal.getsignal(signal.SIGTERM), prev)
        self.assertEqual(main(["--board=veluza"]), 1)
        self.assertEqual(signal.getsignal(signal.SIGTERM), prev)

        results: list[int] = []

        def run_in_thread() -> None:
            results.append(main(["--board=veluza", "--image=/tmp/ec.bin"]))

        worker = threading.Thread(target=run_in_thread)
        worker.start()
        worker.join(timeout=5)
        self.assertEqual(results, [0])


if __name__ == "__main__":
    unittest.main()
