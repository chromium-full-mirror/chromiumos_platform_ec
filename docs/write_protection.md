# Firmware Write Protection

[TOC]

This is a somewhat tricky topic since write protection implementations can
differ between chips, and the hardware write protection has changed over time,
so please edit or open a bug if something is not clear.

## Terminology

## RO and RW

MCUs running the EC code have read-only (RO) and read-write (RW) firmware.
Coming out of reset, the MCU boots into its RO firmware.

In the case of the EC, the RO firmware boots the host and asks it to verify a
hash of the RW firmware (software sync). If the RW firmware is invalid, it is
updated from a copy in the host's RW firmware.

In the case of the FPMCU, the RO firmware uses the public key embedded in it to
validate the signature of the RW firmware. If the RW firmware is invalid it does
not jump to the RW firmware.

Once the RW firmware is validated, the MCU jumps to it (without rebooting). The
RO firmware is locked in the factory and is never changed. The RW firmware can
be updated later by pushing a new system firmware containing an updated RW
region.

Note that both the RO and RW firmware regions are normally protected once write
protect has been turned on.

In the case of the EC, the RW region is unprotected at MCU boot until it has
been verified by the host. The RW region is protected before the Linux kernel is
loaded.

In the case of the FPMCU, the RW region is protected before jumping the RO
firmware jumps to it.

## Hardware Write Protect {#hw_wp}

On modern Chrome OS devices, the Cr50 (aka GSC / TPM) provides a "hardware write
protect" GPIO that is connected to the AP SPI flash, EC SPI flash, EEPROM, and
FPMCU via a [GPIO][write_protect_gpio]. This "hardware write protect" can only
be disabled with [Servo] or [SuzyQ](["CCD open"]) and corresponds to
[`OverrideWP`] in ccd. Disabling this write protect disables it for everything
connected to this signal.

In the case of SPI/UART FPMCUs on STM32, the hardware write protect GPIO is tied
to the STM32 `BOOT0` pin, which is what tells the MCU to enter the STM32
bootloader mode.

You may see various references to a
[write protect screw in documentation][wp_screw]. Older Chrome OS devices had a
write protect screw that had to be physically removed. More details on this
history can be found here: http://go/cros-wp-status.

Another way of disabling hardware write protection is to remove the battery;
this method is mainly used during bringup.

### USB FPMCU External Write Protection {#usb-external-wp}

USB-connected FPMCUs (see the
[FPMCU hardware table](fingerprint/fingerprint.md#hardware)) do not have a
physical hardware write-protect GPIO. Instead, they enable
`CONFIG_PLATFORM_EC_WP_EXTERNAL` ([`zephyr/drivers/wp/wp_external.c`]), which
treats write protection as asserted in RAM on every boot until cleared by an
authenticated `EC_CMD_FP_UNLOCK_DEV_OPTIONS` command.

Additional reference:
https://chromium.googlesource.com/chromiumos/docs/+/HEAD/write_protection.md

## Changing Hardware Write Protection

Modifying the state of hardware write protection (via Cr50 GPIO) can be done if
the ["CCD open"] process has been completed.

<!-- mdformat off(b/139308852) -->
*** note
`servod` *must* be running for `dut-control` to work. See the [Servo] page for
details.
***
<!-- mdformat on -->

### Enable Hardware Write Protection

```bash
(chroot)$ dut-control fw_wp_state:force_on
```

### Disable Hardware Write Protection

```bash
(chroot)$ dut-control fw_wp_state:force_off
```

### Enable/Disable Hardware Write Protection via Cr50 Console

You can use the following commands from the [Cr50 console]:

```bash
wp disable
```

```bash
wp enable
```

```bash
wp follow_batt_pres
```

## Software Write Protect

Software-based write protect state stored in non-volatile memory. If hardware
write protect is enabled, software write protect can be enabled but can’t be
disabled. If hardware write protect is disabled, software write protect can be
enabled or disabled (note that some implementations require an EC reset to
disable software write protect).

The underlying mechanism implementing software write protect may differ between
EC chips. However, the common requirements are that software write protect can
only be disabled when hardware write protect is off and that the RO firmware
must be protected before jumping to RW firmware if protection is enabled.

Additional reference:
https://www.google.com/chromeos/partner/fe/docs/cpfe/firmwaretestmanual.html#software-write-protect

## Changing Software Write Protection

<!-- mdformat off(b/139308852) -->
*** note
*NOTE*: You cannot disable software write protect if hardware write protect is
enabled.
***
<!-- mdformat on -->

Software write protection can be toggled with `ectool --name=cros_fp
flashprotect enable/disable`, which sends the `EC_CMD_FLASH_PROTECT` command
toggling `EC_FLASH_PROTECT_RO_AT_BOOT` (changing `--name` to target different
ECs).

### Changing Software Write Protection with ectool

#### ectool flashprotect

Print out current flash protection state.

```
Flash protect flags: 0x0000000f wp_gpio_asserted ro_at_boot ro_now all_now
Valid flags:         0x0000003f wp_gpio_asserted ro_at_boot ro_now all_now STUCK INCONSISTENT
Writable flags:      0x00000000
```

`Flash protect flags` - Current flags that are set.

`Valid flags` - All the options for flash protection.

`Writable flags` - The flags that currently can be changed. (In this case, no
flags can be changed).

Flags:

*   `wp_gpio_asserted` - Whether the hardware write protect GPIO is currently
    asserted (read only).

*   `ro_at_boot` - Whether the EC will write protect the RO firmware on the next
    boot of the EC.

*   `all_at_boot` - Request protecting the entire flash on boot (used as a
    fallback if `all_now` fails). On USB FPMCUs, `all_at_boot` is also reported
    as set while `all_now` is active in RW; on USB FPMCUs and NPCX99FP, it does
    not survive reset.

*   `ro_now` - Protect the read-only portion of flash immediately. Requires
    hardware WP be enabled.

*   `all_now` - Protect the entire flash (including RW) immediately. Requires
    hardware WP be enabled.

*   `STUCK` - Flash protection settings have been fused and can’t be cleared
    (should not happen during normal operation. Read only.)

*   `INCONSISTENT` - One or more banks of flash is not protected when it should
    be (should not happen during normal operation. Read only.).

#### ectool flashprotect enable

Set `ro_at_boot` flag. A cold reset is required to finish locking the device
(applying `all_now`, latching STM32 option bytes and [RDP1](#rdp1), and
refreshing cached `system_is_locked()`). Note that some chips (including
STM32, NPCX99FP, and USB FPMCUs) already report `ro_now` immediately once
`ro_at_boot` is written while HWWP is asserted.

#### ectool flashprotect enable now

Set `ro_at_boot` `ro_now all_now` flags and immediately protect the flash. Note
that this will fail if hardware write protect is disabled.

#### ectool flashprotect disable

Clear `ro_at_boot` flag. This can only be cleared when hardware write protect is
disabled (and not latched by the chip driver).

Note that you must reset the EC to clear write protect after removing the screw
or deasserting HWWP. On many chips, if `ro_at_boot` is set and the EC resets
with HWWP disabled, the EC leaves flash unprotected (`ro_now` and `all_now`
clear) while leaving `ro_at_boot` set until explicitly cleared. Chip-specific
caveats:

*   **STM32 with RDP1 (`CONFIG_CROS_FLASH_READOUT_PROTECTION=y`):** `ro_at_boot`
    is backed by [RDP1](#rdp1), which is a one-way latch in firmware and cannot
    be cleared via `EC_CMD_FLASH_PROTECT` even when HWWP is off. Dropping HWWP
    only lets RO clear the sector write-protect bits (`nWRP` on STM32F412,
    `WRPSn` on STM32H743) at boot; returning to RDP0 requires the ROM
    bootloader (e.g., `stm32mon -U`), which triggers a mass erase.
*   **NPCX99FP:** `ro_now` reflects the flash status-register `BP` range
    regardless of HWWP, and `WP_IF` stays latched until reset. Clearing
    `ro_at_boot` requires deasserting HWWP, resetting so `WP_IF` is not
    asserted, and then running `ectool flashprotect disable`.
*   **USB FPMCUs (`CONFIG_PLATFORM_EC_WP_EXTERNAL`):** First clear the RAM
    external WP flag in RW via `EC_CMD_FP_UNLOCK_DEV_OPTIONS`, then clear SWWP
    **in the same boot before resetting** (resetting re-asserts external WP in
    RAM). Because locked USB FPMCUs report `all_at_boot` as set while in RW,
    `ectool flashprotect disable` alone (which only masks `ro_at_boot`) leaves
    `all_at_boot` set and is a no-op; clearing `ro_at_boot` from locked RW
    requires `EC_CMD_FLASH_PROTECT` with both `EC_FLASH_PROTECT_RO_AT_BOOT` and
    `EC_FLASH_PROTECT_ALL_AT_BOOT` masked to `0` (which immediately clears
    `*_at_boot` and `*_now`), followed by a reset to refresh cached
    `system_is_locked()`.

## system_is_locked()

The [`system_is_locked()`] function in the EC code returns false if the HW write
protect GPIO is disabled, or the read-only firmware is not protected.

`system_is_locked()` caches its result in a `static` variable on first call
(`common/system.c`), so it does not reflect later write-protect changes within
the same boot until a reset (for example, after `EC_CMD_FP_UNLOCK_DEV_OPTIONS`
clears external WP on USB FPMCUs).

One way this is used in the FPMCU source is to compile test or debug
functionality into the firmware. Guarding the test functionality with
`system_is_locked` allows us to execute the test code in automated testing by
disabling the hardware write protection; this means we can run the automated
tests against the exact same firmware we ship, rather than a different version
that has test functionality compiled in or out.

## RDP1 {#rdp1}

Stands for Readout Protection Level 1.

Protects user flash memory against a debugger (JTAG/SWD) or potential malicious
code stored in RAM by disabling access (a bus error is generated when read
access is requested). Otherwise (no debugger connected and no boot in RAM set),
all read/program/erase operations from/to flash are allowed.

When switching to a lower level of RDP (i.e., setting to 0), the user flash
memory is mass erased (set to all `0xFF`).

Note that this completely destroys *all* of the firmware, including the RO
section.

### Additional References

https://chromium-review.googlesource.com/c/chromiumos/platform/ec/+/1222094

## EC Flash Read/Write Command Write Protection Checks

The EC code command handlers (`command_flash_erase`, `command_flash_write`,
etc.) return an error if `EC_FLASH_PROTECT_ALL_NOW` is set.

["CCD open"]: https://chromium.googlesource.com/chromiumos/platform/ec/+/cr50_stab/docs/case_closed_debugging_gsc.md#ccd-open
[Cr50 console]: https://chromium.googlesource.com/chromiumos/platform/ec/+/cr50_stab/docs/case_closed_debugging_gsc.md#consoles
[Servo]: https://chromium.googlesource.com/chromiumos/third_party/hdctools/+/HEAD/README.md
[`OverrideWP`]: https://chromium.googlesource.com/chromiumos/platform/ec/+/cr50_stab/docs/case_closed_debugging_gsc.md
[`system_is_locked()`]: https://chromium.googlesource.com/chromiumos/platform/ec/+/aaba1d5efd51082d143ce2ac64e6caf9cb14d5e5/common/system.c#195
[wp_screw]: https://www.chromium.org/chromium-os/firmware-porting-guide/firmware-ec-write-protection
[write_protect_gpio]: https://chromium.googlesource.com/chromiumos/platform/ec/+/aaba1d5efd51082d143ce2ac64e6caf9cb14d5e5/include/ec_commands.h#1599
[SuzyQ]: https://chromium.googlesource.com/chromiumos/third_party/hdctools/+/HEAD/docs/ccd.md#SuzyQ-SuzyQable
[`zephyr/drivers/wp/wp_external.c`]: ../zephyr/drivers/wp/wp_external.c
