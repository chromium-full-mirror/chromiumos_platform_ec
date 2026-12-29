# RTK Flame

The code in this directory builds the Realtek flash upload monitor binary, named
`rts5915_flash_upload.bin`. This binary executes from RAM and provides routines
for erasing, programming, and verifying the internal SPI flash on Realtek ECs.

> **Note** - If you make changes to this project, you must uprev the
> binary file used in the servo dockerfile. See instructions below.

## Updating the servo dockerfile

Whenever you make changes to the `rtk_flame` project, you must manually update the
version installed into the servo dockerfile.

1. Build and test your changes.
1. Upload a CL with your changes for review.
1. Add the current date to the new filename. For example
  `rts5915_flash_upload-2026.05.08.bin`.
1. Upload the renamed file to Google Cloud Storage (GCS).
    * Use the `gcloud storage` command to upload the file.
    * Note that the name of the file must be unique. The `-n` option prevents
      overwriting an existing file.
    * The `-a publicRead` option makes the file publicly readable.
```bash
    gcloud storage cp -n -a publicRead rts5915_flash_upload-2026.05.08.bin \
        gs://chromeos-localmirror/distfiles/cros_ec/rtk_flame/
```

1. Edit the binary installed by the [servo dockerfile]
    * Find the instruction that fetches the Realtek upload binary from GCS.
    * Modify the `wget` instruction to point to the new file uploaded
      above.
    * Upload a CL to the `third_party/hdctools` repository with your dockerfile
      change.

## Build instructions

### Building standalone

You can build the upload binary using the `rtk_flame` zmake project.

```bash
zmake build rtk_flame
```

The binary is located in the build output directory.

```bash
./build/zephyr/rtk_flame/build-singleimage/rts5915_flash_upload.bin
```

## UART Update Workflow

Realtek ECs can be reprogrammed using a UART interface via the `rtkupdate` host
utility. This workflow is implemented in the [`flash_ec`] script (refer to the
`flash_rtk_uart` function).

The update process involves several steps to ensure the EC is in the correct
state, write protection is disabled, and the programming routines are loaded
into RAM before flashing.

1. **Prepare the EC for UART update**. This typically involves asserting reset, enabling the UART update strap pins (boot0), and releasing reset.
    *(When using servod, this is handled via controls like `gsc_ec_reset:on` and `ccd_ec_boot_mode_uut:on`)*.
1. **Disable Write Protection**. Before loading the monitor or flashing, ensure write protection is disabled.
```bash
    rtkupdate --method=wp --protect=0 --uart_device=<tty-dev>
```
1. **Load the Flame Monitor Binary**. Use the `frame` method to load the upload routines into EC RAM.
```bash
    rtkupdate --method=frame --uart_device=<tty-dev> --file=build/zephyr/rtk_flame/build-singleimage/rts5915_flash_upload.bin
```
1. **Program the Firmware Image**. Once the frame routines are active, flash the actual firmware binary.
```bash
    rtkupdate --method=flash --spi_start=0 --uart_device=<tty-dev> --file=<fw.bin>
```
1. **(Optional) Verify the Flashed Image**. You can read back the image to verify it.
```bash
    rtkupdate --method=read_bin --spi_start=0 --uart_device=<tty-dev> --file=<read_back.bin> --bin_length=<size>
```

## Theory of Operations

### Bootrom Transport Constraints

The RTS5915 bootrom remains active between rounds: `spic_flash_upload()` runs
one operation and returns `*flag_upload` to the bootrom, which reports `0x06`
followed by the low status byte. Host `rtkupdate` writes the monitor binary,
per-round upload headers, round data, and command registers using bootrom
Packet A frames: `[0x09, len - 1, addr_be32, payload[len], sum16_be]` (8 bytes
of framing overhead).

*   **56-byte Packet A payload cap (b/154958780, b/359582898, b/600921064):**
    `servod`'s `stm32uart` splits writes into 64-byte chunks with 1 ms sleeps.
    Scheduling or USB jitter between chunks can trip the bootrom's mid-packet
    RX timeout. Because the bootrom retains stale bytes in an un-cleared
    Packet A receive buffer, a truncated prefix whose 16-bit additive sum
    matches the prior packet triggers a false `0x09` ACK and writes spliced
    data into SRAM. `rtkupdate` therefore caps Packet A payloads at 56 bytes
    (64-byte wire frame) so each packet fits in a single USB Full-Speed bulk
    transfer.
*   **`ec_watchdog:off` ordering (b/502343064):** Before resetting the EC into
    UUT mode, `flash_ec` (before `ec_ec3po_interp_connect:off` and
    `gsc_ec_reset:on`) and `util/flash/rtk_flasher.py` (before `cold_reset`)
    set `ec_watchdog:off` when supported so entering the bootloader does not
    record `PANIC_SW_WATCHDOG_HARD` (`0xDEAD6669`).

### SRAM Map

Shared constants and `compute_round_crc32()` live in
`zephyr/chip/rtk_flame/rtk_flame_protocol.h`.

| Address | Size | Purpose |
| :--- | :--- | :--- |
| `0x20010000`–`0x20010013` | 20 B | `struct monitor_header_tag` (`tag = 0x4352544B` `"KTRC"`, `size`, `src_addr = 0x20020000`, `dest_addr`, followed by unused clock/mode/reserved fields). `rtkupdate` writes the first 16 bytes via Packet A. |
| `0x20010020`–`0x2001FFFF` | `0xFFE0` B | `CODERAM` (`spi_upload.ld`). Bootrom Packet B (`0x06`) jumps to `0x20010020` (`spic_flash_upload()`). |
| `0x20018000` | 4 B | `RTS_SPI_PROGRAMMING_FLAG` status word (inside `CODERAM`, so `rts5915_flash_upload.bin` must stay under `0x7FE0` bytes). |
| `0x20020000`–`0x20020FFF` | 4 KiB | `RTS_TEMP_DATA_ADDR` per-round data buffer. |
| `0x2005F000` | 4 B | `RTS_CMD_SEL_ADDR`: `0x00000000` (legacy write), `0xA5A5A5A5` (read), `0x5A5A5A5A` (legacy erase-only), `0x3C3C3C3C` (CRC-32 write), `0xC3C3C3C3` (CRC-32 erase-only). |
| `0x2005F004` | 4 B | `RTS_CMD_CRC_ADDR`: little-endian IEEE 802.3 CRC-32 for CRC-32 commands. |

### Feature Probe Format

Before flashing, `rtkupdate` sends an upload header with
`dest_addr = 0x50524F42` (`RTS_CMD_PROBE_CAP_OFFSET`) and `size = 0`, then
issues Packet B and waits for the initial `0x06` ACK:

*   **Legacy monitor:** ignores zero-byte writes and returns `0x06 0x03`.
*   **Metadata-capable monitor:** streams the 40-byte `struct rtk_flame_metadata`
    (`magic = 0x464C414D`, `char version[32]`, `uint32_t features`) followed by
    `0x06 0x03`.

The `features` bitmask advertises optional monitor capabilities:

| Bit | Flag | Description |
| :--- | :--- | :--- |
| 0 | `RTK_FLAME_FEATURE_ERASE_ONLY` | Supports `RTS_CMD_ERASE_ONLY` (`0x5A5A5A5A`) to erase all-`0xFF` rounds without transferring payload bytes. |
| 1 | `RTK_FLAME_FEATURE_CRC32` | Supports `RTS_CMD_WRITE_CRC32` (`0x3C3C3C3C`) and `RTS_CMD_ERASE_ONLY_CRC32` (`0xC3C3C3C3`) per-round IEEE 802.3 CRC-32 verification. |

### CRC-32 Arming and Header Invalidation Flow

Because a sub-64-byte gap (including a 1-byte gap after `0x09`) can still cause
a stale ACK even with 56-byte payloads, monitors advertising
`RTK_FLAME_FEATURE_CRC32` use per-round integrity checks:

1.  **Arm before round 0:** `arm_crc32_mode()` writes a zero-byte header
    (`dest_addr = 0`, `size = 0`) and `(RTS_CMD_WRITE_CRC32, 0)` until the
    monitor returns `0x06 0x51` (`WRITE_TO_FLASH_CRC_ERROR |
    WRITE_TO_FLASH_COMPLETE`). If a truncated `CMD_SEL` write leaves the
    monitor on a legacy command, `size = 0` is a no-op returning `0x06 0x03`
    instead of erasing flash.
2.  **Upload round:** `rtkupdate` sends the upload header, up to 4 KiB of data
    (omitted for all-`0xFF` erase-only rounds when `ERASE_ONLY` is supported),
    and `(cmd, crc32)` computed over little-endian `(cmd, spi_offset, sz_image)`
    plus payload bytes (for writes) using polynomial `0xEDB88320`.
3.  **Verify before erase:** `spic_flash_upload()` checks
    `0 < size <= 0x1000`, `src_addr == 0x20020000`, and the CRC-32 before
    calling `write_to_flash()`. Any mismatch returns `0x06 0x51` without
    modifying SPI flash.
4.  **Invalidate cached header:** After `WRITE_TO_FLASH_VERIFIED` succeeds,
    `spic_flash_upload()` overwrites `monitor_header->size` with `0x1001` so a
    replayed header/`CMD_SEL` on the next round cannot pass validation and
    silently skip flashing. It sets `WRITE_TO_FLASH_CRC_VERIFIED` (`0x08`),
    returning `0x06 0x0B` instead of legacy `0x06 0x03`.
5.  **Retry and cleanup:** On `0x06 0x51` or unexpected `0x06 0x03`,
    `rtkupdate` re-syncs (`0x5A` -> `0xA5`) and retries the full round (up to
    `ROUND_CRC_RETRY_CNT = 5`, re-arming on `0x03`). `exec_monitor()` flushes
    stale RX bytes before sending Packet B. On completion, `rtkupdate` resets
    `CMD_SEL` to `0`.

### Legacy Compatibility Matrix

| `rtkupdate` | `rtk_flame` | Behavior |
| :--- | :--- | :--- |
| Legacy | Legacy | Unverified legacy writes (`CMD_SEL = 0` or `0x5A5A5A5A`), returns `0x06 0x03`. |
| Legacy | CRC-32 | Legacy commands remain supported; CRC-32 stays dormant, returns `0x06 0x03`. |
| CRC-32 | Legacy | Probe reports `CRC32` clear; falls back to legacy commands with 56-byte Packet A framing. |
| CRC-32 | CRC-32 | Arms CRC-32 mode; verifies every 4 KiB round before erasing, returns `0x06 0x0B` (or `0x06 0x51` on mismatch). |

### Current Limitations

*   **`read_bin()` integrity (b/601341430):** `RTS_CMD_FLASH_READ` reads up to
    4095 bytes per chunk and does not invalidate `monitor_header->size` or
    attach a per-chunk CRC. A 1-byte UART gap on `send_upload_header()` can
    still replay a stale `0x09` ACK and silently duplicate the preceding chunk.
*   **Initial monitor upload:** `--method=frame` writes
    `rts5915_flash_upload.bin` via Packet A without a bootrom-side post-load
    checksum check (b/600921064).

[`flash_ec`]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/util/flash_ec
[servo dockerfile]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/third_party/hdctools/dockerfiles/Dockerfile.base
