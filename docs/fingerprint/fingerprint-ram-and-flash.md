# Fingerprint MCU RAM and Flash

[TOC]

## Overview

The fingerprint firmware divides flash into three sections: RO, Rollback, and
RW. The RO (Read-only) section contains a minimal set of code to check the
signature of the code in RW; it’s essentially a bootloader and once a device
enters production it never changes. The RW section is the portion of flash that
runs the matching algorithm and is the portion that we update over time. The
Rollback section consists of two separate flash sectors that store the minimum
RW version that is allowed to run; this prevents attacks where an older version
of RW firmware has a security vulnerability, and we want to prevent it from ever
being loaded again (even though it’s valid and will pass the signature check).
The fingerprint firmware also uses the rollback section to store the entropy
used for the encryption key that protects the fingerprint templates.

<!-- mdformat off(b/139308852) -->
*** note
The amount of RAM and flash used is specific to the sensor and matching
algorithm used. After building the FPMCU firmware (e.g.,
`zmake build bloonchipper` for Zephyr or legacy [`make BOARD=bloonchipper`]),
the memory usage summary is printed out. For exact FMAP offsets (`WP_RO`,
`KEY_RO`, `ROLLBACK0`, `ROLLBACK1`, `EC_RW`, `RW_FWID`), inspect
`futility dump_fmap -p ec.bin`, the board devicetrees under
`zephyr/program/fpmcu/`, and [`zephyr/program/fpmcu/BUILD.py`].
***
<!-- mdformat on -->

## STM32H743 (Dartmonkey)

Total Flash: [2 MB]

Total SRAM: [1 MB], but [864 KB is "user SRAM"]. See [Section 2.4 Embedded SRAM]
for more details.

### Flash

Flash section   | Size                                        | Amount Used
--------------- | ------------------------------------------- | -----------
Read-only (RO)  | [768 KB]                                    | See `zmake build dartmonkey` (or legacy [`make BOARD=dartmonkey`]) output.
Rollback        | [256 KB total][256 KB] (two 128 KB sectors) | [44 bytes in each of the two sections]
Read-write (RW) | [1024 KB]                                   | See `zmake build dartmonkey` (or legacy [`make BOARD=dartmonkey`]) output.

In the Zephyr layout ([`dartmonkey.dts`]), [`KEY_RO`][dartmonkey KEY_RO] (1 KB)
is at `0xbfc00` and [`RW_FWID`][dartmonkey RW_FWID] is pinned at `0x10029c`.

#### Layout

Flash sector | Flash sector size | Offset             | Firmware Region
------------ | ----------------- | ------------------ | -------------------
1            | 128 KB            | 0                  | RO ([768 KB])
2            | 128 KB            | 0x20000 (131072)   | ...
3            | 128 KB            | 0x40000 (262144)   | ...
4            | 128 KB            | 0x60000 (393216)   | ...
5            | 128 KB            | 0x80000 (524288)   | ...
6            | 128 KB            | 0xA0000 (655360)   | ...
7            | 128 KB            | 0xC0000 (786432)   | Rollback ([256 KB])
8            | 128 KB            | 0xE0000 (917504)   | ...
9            | 128 KB            | 0x100000 (1048576) | RW ([1024 KB])
10           | 128 KB            | 0x120000 (1179648) | ...
11           | 128 KB            | 0x140000 (1310720) | ...
12           | 128 KB            | 0x160000 (1441792) | ...
13           | 128 KB            | 0x180000 (1572864) | ...
14           | 128 KB            | 0x1A0000 (1703936) | ...
15           | 128 KB            | 0x1C0000 (1835008) | ...
16           | 128 KB            | 0x1E0000 (1966080) | ...

[2 MB]: https://www.st.com/resource/en/datasheet/stm32h743vi.pdf
[1 MB]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/chip/stm32/memory_regions.inc;l=10-16;drc=eee7778fcfc5e555d119cff65caa7c045343e356
[864 KB is "user SRAM"]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/chip/stm32/memory_regions.inc;l=13;drc=eee7778fcfc5e555d119cff65caa7c045343e356
[Section 2.4 Embedded SRAM]: https://www.st.com/resource/en/reference_manual/dm00314099-stm32h742-stm32h743-753-and-stm32h750-value-line-advanced-arm-based-32-bit-mcus-stmicroelectronics.pdf#page=135
[`make BOARD=dartmonkey`]: ./fingerprint.md
[`make BOARD=bloonchipper`]: ./fingerprint.md
[`make BOARD=helipilot`]: ./fingerprint.md
[256 KB]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/board/nocturne_fp/board.h;l=62;drc=ed42e86fd3c444982aa7c313c4530ad89c310191
[768 KB]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/board/nocturne_fp/board.h;l=58;drc=ed42e86fd3c444982aa7c313c4530ad89c310191
[1024 KB]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/board/nocturne_fp/board.h;l=66-67;drc=ed42e86fd3c444982aa7c313c4530ad89c310191
[44 bytes in each of the two sections]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/common/rollback_private.h;l=21-29;drc=675f3a1a481aae3247e2d2af3e603b149cdaf4aa
[`dartmonkey.dts`]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/zephyr/program/fpmcu/dartmonkey/dartmonkey.dts;l=75-113;drc=be2006084b7b24ddcc4d70677108064b86db7b7a
[dartmonkey KEY_RO]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/zephyr/program/fpmcu/dartmonkey/rwsig.dtsi;l=9-14;drc=be2006084b7b24ddcc4d70677108064b86db7b7a
[dartmonkey RW_FWID]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/zephyr/program/fpmcu/BUILD.py;l=237;drc=be2006084b7b24ddcc4d70677108064b86db7b7a

## STM32F412CG (Bloonchipper)

Total Flash: [1 MB][1 MB STM32F412]

Total SRAM: [256 KB]

### Flash

Flash section   | Size                                              | Amount Used
--------------- | ------------------------------------------------- | -----------
Read-only (RO)  | [128 KB]                                          | See `zmake build bloonchipper` (or legacy [`make BOARD=bloonchipper`]) output.
Rollback        | [256 KB (two 128 KB sectors)][STM32F412 Rollback] | [44 bytes in each of the two sections]
Read-write (RW) | 640 KB                                            | See `zmake build bloonchipper` (or legacy [`make BOARD=bloonchipper`]) output.

In the Zephyr layout ([`bloonchipper.dts`]), [`KEY_RO`][bloonchipper KEY_RO]
(1 KB) is at `0x1fc00` and [`RW_FWID`][bloonchipper RW_FWID] is pinned at
`0x601c8`.

#### Layout

Flash sector | Flash sector size | Offset           | Firmware Region
------------ | ----------------- | ---------------- | ---------------
1            | 16 KB             | 0                | RO ([128 KB])
2            | 16 KB             | 0x4000 (16384)   | ...
3            | 16 KB             | 0x8000 (32768)   | ...
4            | 16 KB             | 0xC000 (49152)   | ...
5            | 64 KB             | 0x10000 (65536)  | ...
6            | 128 KB            | 0x20000 (131072) | Rollback ([256 KB][STM32F412 Rollback])
7            | 128 KB            | 0x40000 (262144) | ...
8            | 128 KB            | 0x60000 (393216) | RW (640KB)
9            | 128 KB            | 0x80000 (524288) | ...
10           | 128 KB            | 0xA0000 (655360) | ...
11           | 128 KB            | 0xC0000 (786432) | ...
12           | 128 KB            | 0xE0000 (917504) | ...

[1 MB STM32F412]: https://www.st.com/resource/en/datasheet/stm32f412cg.pdf
[256 KB]: https://www.st.com/resource/en/datasheet/stm32f412cg.pdf
[128 KB]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/board/hatch_fp/board.h;l=66;drc=643635b91ee40def104188cf9623a9a28f25bd4f
[STM32F412 Rollback]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/board/hatch_fp/board.h;l=70;drc=643635b91ee40def104188cf9623a9a28f25bd4f
[`bloonchipper.dts`]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/zephyr/program/fpmcu/bloonchipper/bloonchipper.dts;l=74-112;drc=e5db19ea4b81e6b896909fb29b44f31dd11a2d80
[bloonchipper KEY_RO]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/zephyr/program/fpmcu/bloonchipper/rwsig.dtsi;l=9-14;drc=9e1e1d8919ccb60540ab7c20f98329dfda245152
[bloonchipper RW_FWID]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/zephyr/program/fpmcu/BUILD.py;l=63;drc=be2006084b7b24ddcc4d70677108064b86db7b7a

## NPCX99FP (Helipilot, Buccaneer)

Total Flash: [1 MB][NPCX99FP Reference Manual]

Total SRAM: [512 KB][NPCX99FP Reference Manual]

`helipilot` and `buccaneer` differ from the XIP FPMCU boards in that they do not
execute code directly from Flash. Instead, code is loaded into RAM and executed
from RAM, so SRAM is partitioned into Code RAM and Data RAM.

### RAM Partition

Description                | Zephyr                                                                                                     | Legacy ECOS
-------------------------- | ---------------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------------
Code RAM                   | 320 KB (`0x10058000`) ([`helipilot`][helipilot Zephyr Code RAM], [`buccaneer`][buccaneer Zephyr Code RAM]) | [352 KB][helipilot Code RAM] (`helipilot`) / [320 KB][buccaneer Legacy RAM] (`buccaneer`)
Data RAM                   | 188 KB (`0x200a8000`) ([`helipilot`][helipilot Zephyr Data RAM], [`buccaneer`][buccaneer Zephyr Data RAM]) | [156 KB][helipilot Data RAM] (`helipilot`) / [188 KB][buccaneer Legacy RAM] (`buccaneer`)
Data RAM for ROM functions | [4 KB (`0x200d7000`)][npcx9mfp ROM Data RAM]                                                               | [4 KB][helipilot ROM Data RAM]

[helipilot Code RAM]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/baseboard/helipilot/base_board.h;l=65-71;drc=c0f65dc488d48c4c9634276520337dcde4f57107
[helipilot Data RAM]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/baseboard/helipilot/base_board.h;l=73-79;drc=c0f65dc488d48c4c9634276520337dcde4f57107
[helipilot ROM Data RAM]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/baseboard/helipilot/base_board.h;l=81-86;drc=c0f65dc488d48c4c9634276520337dcde4f57107
[buccaneer Legacy RAM]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/board/buccaneer/board.h;l=22-29;drc=a8457ce6eb6669b71624894409bf4c6e082b49b2
[helipilot Zephyr Code RAM]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/zephyr/program/fpmcu/helipilot/helipilot.dts;l=146-148;drc=e5db19ea4b81e6b896909fb29b44f31dd11a2d80
[buccaneer Zephyr Code RAM]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/zephyr/program/fpmcu/helipilot/buccaneer.dts;l=128-130;drc=e5db19ea4b81e6b896909fb29b44f31dd11a2d80
[helipilot Zephyr Data RAM]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/zephyr/program/fpmcu/helipilot/helipilot.dts;l=153-156;drc=e5db19ea4b81e6b896909fb29b44f31dd11a2d80
[buccaneer Zephyr Data RAM]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/zephyr/program/fpmcu/helipilot/buccaneer.dts;l=135-138;drc=e5db19ea4b81e6b896909fb29b44f31dd11a2d80
[npcx9mfp ROM Data RAM]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/third_party/zephyrproject/zephyr/dts/arm/nuvoton/npcx9mfp.dtsi;l=37-41;drc=a02ec4c409d148e3a707230d4f8ef1f1bca5ea85

### Flash

Flash section        | Offset    | Size                                                                                                            | Notes / Amount Used
-------------------- | --------- | --------------------------------------------------------------------------------------------------------------- | -----------
Read-only (`WP_RO`)  | `0x0`     | [128 KB][helipilot Zephyr WP_RO]                                                                                | Both legacy ECOS ([`CONFIG_RO_STORAGE_OFF = 64`][helipilot RO], [NPCX firmware header]) and Zephyr ([`ecst.py`][NPCX Zephyr header], [`ro-frid`][helipilot ro-frid]) place the 64-byte [Nuvoton bootloader header] at `0x0` followed immediately at `0x40` by RO (`124 KB` / `0x1f000`: [`CONFIG_RO_SIZE`][helipilot RO] in ECOS, [`CONFIG_CROS_EC_RO_SIZE=0x1F000`][helipilot Zephyr RO size] in Zephyr). In legacy ECOS, `KEY_RO` was at `0x1ec40` leaving `4 KB - 64 B` unused at the end of `WP_RO`; in Zephyr, `KEY_RO` (1 KB) is at [`0x1ec40`][helipilot KEY_RO] (`helipilot`) or [`0x1fc00`][buccaneer KEY_RO] (`buccaneer`).
Rollback             | `0x20000` | [128 KB (two 64 KB sectors)][helipilot Rollback] ([Zephyr][helipilot Zephyr Rollback])                          | [44 bytes in each of the two sections]
Read-write (`EC_RW`) | `0x40000` | [320 KB (`0x50000`)][helipilot Zephyr RW] usable of 768 KB remaining ([limited by SRAM][helipilot RW] / [ECOS RO][helipilot ECOS RO limit]) | See `zmake build helipilot` / `buccaneer` (or legacy [`make BOARD=helipilot`]) output. `RW_FWID` is pinned at `0x40144` ([`helipilot`][helipilot RW_FWID], [`buccaneer`][buccaneer RW_FWID]).

[helipilot RO]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/baseboard/helipilot/base_board.h;l=120-122;drc=c0f65dc488d48c4c9634276520337dcde4f57107
[helipilot Rollback]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/baseboard/helipilot/base_board.h;l=297;drc=c0f65dc488d48c4c9634276520337dcde4f57107
[helipilot RW]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/baseboard/helipilot/base_board.h;l=141-148;drc=c0f65dc488d48c4c9634276520337dcde4f57107
[Nuvoton bootloader header]: http://go/cros-fp-npcx99fp-bootloader
[NPCX firmware header]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/chip/npcx/header.c;l=43-58;drc=88684b2a25d0349bcd57cdba2a5aadb60d7bef07
[NPCX Zephyr header]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/third_party/zephyrproject/zephyr/soc/nuvoton/npcx/common/ecst/ecst.py;l=26-43;drc=4514f0ddea7d2970a5c6fefbbc40bf3f53725de7
[helipilot Zephyr WP_RO]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/zephyr/program/fpmcu/helipilot/helipilot.dts;l=50-55;drc=e5db19ea4b81e6b896909fb29b44f31dd11a2d80
[helipilot ro-frid]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/zephyr/program/fpmcu/helipilot/helipilot.dts;l=68-76;drc=e5db19ea4b81e6b896909fb29b44f31dd11a2d80
[helipilot Zephyr RO size]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/zephyr/program/fpmcu/helipilot/prj.conf;l=66;drc=02d2ee7c8f8fcd9495cc19de9a1b56a04e1bb324
[helipilot KEY_RO]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/zephyr/program/fpmcu/helipilot/rwsig.dtsi;l=10-15;drc=9e1e1d8919ccb60540ab7c20f98329dfda245152
[buccaneer KEY_RO]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/zephyr/program/fpmcu/helipilot/buccaneer/rwsig.dtsi;l=10-15;drc=9e1e1d8919ccb60540ab7c20f98329dfda245152
[helipilot Zephyr Rollback]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/zephyr/program/fpmcu/helipilot/helipilot.dts;l=81-93;drc=e5db19ea4b81e6b896909fb29b44f31dd11a2d80
[helipilot Zephyr RW]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/zephyr/program/fpmcu/helipilot/helipilot.dts;l=95-98;drc=e5db19ea4b81e6b896909fb29b44f31dd11a2d80
[helipilot ECOS RO limit]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/zephyr/program/fpmcu/helipilot/helipilot.dts;l=116-120;drc=e5db19ea4b81e6b896909fb29b44f31dd11a2d80
[helipilot RW_FWID]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/zephyr/program/fpmcu/BUILD.py;l=117;drc=be2006084b7b24ddcc4d70677108064b86db7b7a
[buccaneer RW_FWID]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/zephyr/program/fpmcu/BUILD.py;l=94;drc=be2006084b7b24ddcc4d70677108064b86db7b7a

### Flash Layout

NPCX99FP supports erase sizes of 64 KB, 32 KB, and 4 KB. Both legacy ECOS
([uniform 64 KB sector size][NPCX99FP sector size]) and Zephyr `helipilot` /
`buccaneer`
([`CONFIG_CROS_FLASH_NPCX_ERASE_SIZE=0x10000`][helipilot erase size]) configure
a 64 KB erase and protection bank size
([`CONFIG_FLASH_BANK_SIZE=0x10000`][npcx flash bank size]), matching the two
64 KB `ROLLBACK0` / `ROLLBACK1` sectors. The underlying Zephyr SPI NOR driver
([`flash_npcx_nor_erase()`]) dynamically issues 64 KB block erases or 4 KB
sector erases based on request alignment and length.

[NPCX99FP sector size]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/chip/npcx/config_flash_layout.h;l=103-110;drc=29c7712541e8f85c53bac4d23147604585a764d8
[NPCX99FP Reference Manual]: http://go/cros-fp-npcx99fp-ref-manual
[helipilot erase size]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/zephyr/program/fpmcu/helipilot/prj.conf;l=18;drc=02d2ee7c8f8fcd9495cc19de9a1b56a04e1bb324
[npcx flash bank size]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/platform/ec/zephyr/shim/chip/npcx/include/flash_chip.h;l=13-25;drc=dce3480b76cc821862bf61dfaf9421e9601e048a
[`flash_npcx_nor_erase()`]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:src/third_party/zephyrproject/zephyr/drivers/flash/flash_npcx_fiu_nor.c;l=376-392;drc=a1bd78740120c2eeb799312356800548ee8be579
[`zephyr/program/fpmcu/BUILD.py`]: ../../zephyr/program/fpmcu/BUILD.py
