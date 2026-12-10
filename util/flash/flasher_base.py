# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Base EC flasher lifecycle abstraction."""

import abc
import argparse
import logging
import time
from typing import Optional

from flash.servo_utils import ServoDriver
from flash.servo_utils import ServoError


logger = logging.getLogger(__name__)


_COLD_RESET_CONTROLS = frozenset({"cold_reset"})
_GSC_EC_RESET_CONTROLS = frozenset({"gsc_ec_reset"})
_CCD_RESET_CONTROLS = frozenset({"cold_reset", "gsc_ec_reset"})


class BaseEcFlasher(abc.ABC):
    """Abstract base class for all EC chip flashing strategies."""

    def __init__(self, servo: Optional[ServoDriver], args: argparse.Namespace):
        self.servo = servo
        self.args = args
        self._hold_reset_active = False
        self._held_controls: frozenset[str] = frozenset()

    @abc.abstractmethod
    def prepare_dut(self) -> None:
        """Configure servo muxes, power states, and resets prior to flashing."""

    @abc.abstractmethod
    def execute_flash(self) -> None:
        """Execute the external flashing binary to read/write the image."""

    @abc.abstractmethod
    def cleanup_dut(self) -> None:
        """Restore chip-specific states and release resets after flashing."""

    def verify_flash(self) -> None:
        """Verify the written image if not handled natively by the tool."""

    def _hold_reset_requested(self) -> bool:
        """Returns True if --hold_reset was explicitly enabled."""
        return getattr(self.args, "hold_reset", False) is True

    def _validate_hold_reset(self) -> None:
        """Validates that --hold_reset is compatible with the active config."""
        if not self._hold_reset_requested():
            return
        if getattr(self.args, "try_apshutdown", False) is True:
            raise ValueError(
                "--hold_reset cannot be used with --try_apshutdown"
            )
        if (
            getattr(self.args, "usbc_charging", False) is True
            or getattr(self.args, "chip", "") == "ite_i2c_usbc_charging"
        ):
            raise ValueError(
                "--hold_reset cannot be used with --usbc_charging or "
                "ite_i2c_usbc_charging"
            )
        if self.servo is None:
            raise ValueError("--hold_reset requires a servo connection")

    def _hold_mcu_reset(self) -> frozenset[str]:
        """Asserts the target MCU reset control and returns controls to hold."""
        if not self.servo:
            return frozenset()
        servo_type = self.servo.get("servo_type", default="")
        # On C2D2, cold_reset asserts h1_reset (holding GSC in reset), so use
        # gsc_ec_reset to hold only the EC. On CCD, prefer gsc_ec_reset so
        # boards like rts5915 (ccd_wdt_cold_reset) do not run EC UART commands
        # while the EC is halted in bootloader.
        if "c2d2" in servo_type:
            self.servo.set("gsc_ec_reset", "on")
            return _GSC_EC_RESET_CONTROLS
        if "ccd" in servo_type:
            if self.servo.has_control("gsc_ec_reset"):
                self.servo.set("gsc_ec_reset", "on")
            elif self.servo.has_control("cold_reset"):
                self.servo.set("cold_reset", "on")
            else:
                raise ServoError(
                    "No reset control available to hold EC in reset"
                )
            return _CCD_RESET_CONTROLS
        if self.servo.has_control("cold_reset"):
            self.servo.set("cold_reset", "on")
            return _COLD_RESET_CONTROLS
        raise ServoError("No reset control available to hold EC in reset")

    def _restore_servo_state(self) -> None:
        """Restores saved servo controls, preserving held reset when active."""
        if not self.servo:
            return
        if self._hold_reset_active:
            self.servo.restore_state(skip_controls=self._held_controls)
        else:
            self.servo.restore_state()

    def _try_apshutdown(self) -> None:
        """Send 'apshutdown' to the EC console if --try_apshutdown is set."""
        if not self.servo or not getattr(self.args, "try_apshutdown", False):
            return
        try:
            self.servo.set("ec_uart_regexp", "None")
            count = getattr(self.args, "try_apshutdown_count", 16)
            for _ in range(count):
                self.servo.set("ec_uart_cmd", "apshutdown")
                time.sleep(0.1)
        except ServoError as err:
            logger.warning("Failed to try apshutdown: %s", err)

    def run(self) -> None:
        """Execute the complete flashing lifecycle with guaranteed cleanup."""
        self._validate_hold_reset()
        self._hold_reset_active = False
        self._held_controls = frozenset()
        try:
            logger.info("Preparing DUT for flashing...")
            if self.servo:
                # Always release the EC from reset at the end so it boots,
                # even if it was held in reset before flashing.
                self.servo.save_state("cold_reset", override_restore_val="off")
                self._try_apshutdown()

            self.prepare_dut()

            logger.info("Executing flash operation...")
            self.execute_flash()

            if self.args.verify and not self.args.read:
                self.verify_flash()

            if self._hold_reset_requested():
                self._held_controls = self._hold_mcu_reset()
                self._hold_reset_active = True

            logger.info("Flashing completed successfully.")
        finally:
            logger.info("Cleaning up DUT state...")
            try:
                self.cleanup_dut()
            except (ServoError, RuntimeError, OSError) as err:
                logger.error("Error during flasher cleanup: %s", err)

            if self.servo:
                if self._hold_reset_active:
                    logger.info("Keeping MCU held in reset (--hold_reset).")
                    self._restore_servo_state()
                else:
                    try:
                        self._try_apshutdown()
                    finally:
                        self.servo.restore_state()
