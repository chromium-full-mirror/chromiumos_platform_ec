---
trigger: model_decision
description: >-
  Enforce the Dagwood Intent Review scope boundary (zephyr/test/ec-aic/ and
  zephyr/program/ec-aic/), hardware testing gates, and owner escalation rules
  when authoring or reviewing EC AIC CLs in platform/ec.
---

# EC Add-In Card (AIC) Intent Review Rules

Changes in `chromiumos/platform/ec` that support Dagwood fixtures or EC AIC
testing may use the Dagwood Intent Review process
(`../dagwood/INTENT_REVIEW.md`) **only** when strictly confined to:

*   `zephyr/test/ec-aic/**`
*   `zephyr/program/ec-aic/**`

## 1. Strict Path Boundary and Escalation

*   **Eligible:** Every modified file in the CL is inside `zephyr/test/ec-aic/`
    or `zephyr/program/ec-aic/`, and none of the escalation triggers below (or
    any trigger in `../dagwood/INTENT_REVIEW.md` Section 6) apply.
*   **Ineligible (Owner Review Required):** Flag the CL for full standard EC
    owner review whenever any of the following apply:
    *   **Out-of-scope paths:** The CL modifies **any** file outside
        `zephyr/test/ec-aic/` and `zephyr/program/ec-aic/` (for example,
        `common/`, `driver/`, `zephyr/drivers/`, `zephyr/shim/`,
        `zephyr/subsys/`, or another board under `zephyr/program/`).
    *   **Shared harness, build entry points, and supply-chain configs:** The CL
        modifies `zephyr/test/ec-aic/conftest.py`, `**/BUILD.py` (including
        `zephyr/program/ec-aic/BUILD.py`, which `zmake` executes via `exec()` on
        all EC builds), `**/west.yml`, `**/*.cfg`, pytest configs
        (`**/pytest.ini`, `**/pyproject.toml`, `**/tox.ini`), or non-test
        executable scripts (`**/*.sh`, `+x` / `#!`).
    *   **Risky host behavior in per-test build, manifest, or pytest files:**
        Routine per-test or board `CMakeLists.txt`, `*.cmake`, `Kconfig*`,
        `testcase.yaml`, `sample.yaml`, and `zephyr/test/ec-aic/**/test_*.py`
        files remain Intent-Review eligible. Escalate them to full owner review
        when they add host command execution (`execute_process()`,
        `$(shell,...)`, `harness: script`, `subprocess`, CMake hook overrides in
        `extra_args` such as `CMAKE_PROJECT_INCLUDE`), add `native_sim` or
        `unit_testing` targets, suppress tests (`skip: true`,
        `build_only: true`), or bypass `conftest.py` / `dagwood_utils` for USB
        selection.
    *   **Policy, presubmit, metadata, or agent-config files (at any depth):**
        The CL modifies any `**/OWNERS*` file (including
        `zephyr/test/ec-aic/OWNERS`, `zephyr/program/ec-aic/OWNERS`, or new
        subdirectory `OWNERS` files), `**/PRESUBMIT*`, `**/DIR_METADATA`, or any
        AI agent instruction, hook, or tool-config file/directory
        (`**/AGENTS.md`, `**/GEMINI.md`, `**/CLAUDE.md`, `**/.agents/**`,
        `**/.gemini/**`, `**/.claude/**`, `**/.cursor/**`).
    *   **Any other Section 6 escalation trigger:** Including explicit author or
        reviewer request for full review.
*   **Required action when out-of-scope files are needed:**
    1.  Prefer splitting the shared or production EC change into its own CL for
        standard `platform/ec` owner review, and link the `ec-aic` CL with
        `Cq-Depend:`.
    2.  If the change cannot be split, explicitly state in the CL description
        and Gerrit comment that it touches paths outside `ec-aic` (or hits an
        escalation trigger) and requires full EC owner review.

## 2. Mandatory Hardware Verification

Before sending an `ec-aic` CL for review:

*   **Satlab container hardening:** When using a leased `ec-dagwood` board on a
    shared Satlab host (`docs/dagwood_leasing.md`), follow least-privilege
    isolation:
    *   Drop all Linux capabilities with `--cap-drop=ALL --cap-add=DAC_OVERRIDE
        --security-opt=no-new-privileges:true` instead of `--privileged`.
    *   Use USB-only `--device-cgroup-rule="c 189:* rw"` (no `m` permission) and
        `-v /dev/bus/usb:/dev/bus/usb` instead of `c *:* rmw`, `-v /dev:/dev`,
        or `-v /dev/shm:/dev/shm`. Note that `-v /dev/bus/usb` + `c 189:* rw`
        still relies on cooperative `--board-id` checks across neighbor Dagwood
        boards.
    *   Guard `${DUT_NAME:?}`, `${BOARD_SERIAL:?}`, and `${DAGWOOD_BOARD_ID:?}`
        so commands fail closed when unset.
    *   Mount a per-DUT workspace
        (`/usr/local/ec-workspaces/${DUT_NAME:?}:/workspace`), never the shared
        `/usr/local/ec-workspace`.
    *   For interactive containers, omit `--net=host`, build a bash array adding
        both `-v "/dev/${d##*/}:/dev/${d##*/}"` and per-device
        `--device-cgroup-rule="c $(cat "$d/dev") rw"` for only `/dev/ttyACM*`
        nodes whose `device/../serial` matches `${BOARD_SERIAL:?}`, and fail
        closed if `tty_args` is empty.
    *   For non-interactive USB DFU flashing, keep `--net=host` (required for
        udev hotplug and `\0dagwood-dfu.lock`) and invoke
        `/workspace/src/platform/dagwood/build_from_chroot.py -f --force
        --flasher dfu --board-id "${BOARD_SERIAL:?}"` directly without
        `-w /workspace/src/platform/dagwood` or `bash -c`.
*   **Modified or new tests (`zephyr/test/ec-aic/`):** Run every modified test
    (and every new test across all targeted AIC platforms: `it8xxx2/it82002aw`,
    `realtek/rts5912`, `npcx9/npcx9m7f`) on a local or leased `ec-dagwood` board
    using:

    ```bash
    ./dagwood --board-id "${DAGWOOD_BOARD_ID:?}" -p <platform> -T zephyr/test/ec-aic -s <scenario>
    ```

    Confirm new assertions catch failures rather than false-passing.

*   **EC AIC firmware (`zephyr/program/ec-aic/`):** Build the affected project
    (`zmake --checkout /workspace build <project>` inside `ec-builder`, where
    `--checkout /workspace` is required because `/workspace` has no `.repo`
    directory; `--checkout` is optional inside `cros_sdk`), flash it onto the
    matching AIC board, and verify boot and expected behavior on hardware:

    ```bash
    zmake --checkout /workspace build <ite-aic|ite-aic-rtk-pdc|npcx-aic|rtk-aic>
    ../dagwood/flash.py -b <project> --board-id "${DAGWOOD_BOARD_ID:?}"
    ```

*   **Commit message:** Include `Intent:`, `Changes:`, and `Scope:` sections
    plus specific `TEST=` evidence (board/platform and passing commands).

## 3. Agent Review Expectations

Intent Review relaxes **human** line-by-line scrutiny only. When reviewing an
`ec-aic` CL, agents must still inspect the full diff, verify every touched file
is inside `zephyr/test/ec-aic/` or `zephyr/program/ec-aic/`, escalate any CL
matching Section 1 above or `../dagwood/INTENT_REVIEW.md` Section 6, flag
missing hardware `TEST=` evidence, and check test assertions for false-pass
bugs.
