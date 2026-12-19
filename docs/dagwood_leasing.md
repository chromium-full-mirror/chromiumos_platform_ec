# Leasing Dagwood EC Devboards (`ec-dagwood`)

[TOC]

## Overview

Satlab-attached **Dagwood** fixtures with ChromeOS EC Add-In Cards (AICs) are
registered in UFS and ChromeOS Swarming under the unified **`ec-dagwood`** pool
(`label-board: dagwood`), differentiated by EC `label-model`. Developers can
reserve individual Dagwood + EC-AIC boards via `crosfleet dut lease` to
coordinate exclusive access with other developers and scheduled CI builders.

*   For leasing full Chromebook or Android (ALOS) DUTs, see
    [`lease_and_test_ec.md`](./lease_and_test_ec.md).
*   For `ec-builder` container usage and Dagwood test commands, see
    [`../docker/README.md`](../docker/README.md) and
    [`../docker/DAGWOOD.md`](../docker/DAGWOOD.md).
*   For Satlab station provisioning and `ec-builder` deployment, see
    [`../docker/SATLAB.md`](../docker/SATLAB.md).

### Supported Models in `ec-dagwood`

| `-model` (`label-model`) | Zephyr Platform (`-p`) | EC Family |
| :--- | :--- | :--- |
| `it82002aw` | `it8xxx2/it82002aw` | ITE IT82002AW |
| `rts5912` | `realtek/rts5912` | Realtek RTS5912 |
| `npcx9m7f` | `npcx9/npcx9m7f` | Nuvoton NPCX9M7F |

*   **Swarming Pool Bot List**:
    [ec-dagwood Swarming bots](https://chromeos-swarming.appspot.com/botlist?c=id&c=task&c=dut_state&c=dut_id&c=label-board&c=label-model&f=label-pool%3Aec-dagwood)

---

## Step 1: Lease a Dagwood Devboard via `crosfleet`

> **Important**: Always pass `-pool ec-dagwood` when leasing by `-board` and
> `-model`. When `-pool` is omitted, `crosfleet dut lease` defaults to
> `label-pool: DUT_POOL_QUOTA` and fails with `no matching DUTs found`.

Lease an available board by EC model (`it82002aw`, `rts5912`, or `npcx9m7f`):

```bash
crosfleet dut lease \
  -pool ec-dagwood \
  -board dagwood \
  -model it82002aw \
  -minutes 60 \
  -reason "dagwood debug"
```

Or lease a specific devboard hostname directly (find hostnames in the
[ec-dagwood Swarming bots](https://chromeos-swarming.appspot.com/botlist?c=id&c=task&c=dut_state&c=dut_id&c=label-board&c=label-model&f=label-pool%3Aec-dagwood)
list):

```bash
crosfleet dut lease -host satlab-0wgatfqi22088091-dagwood-1 -minutes 60 -reason "dagwood debug"
```

Verify your active lease and note the leased hostname (`DUT_HOSTNAME`) and the
numeric lease ID, then save the hostname for the commands below:

```bash
crosfleet dut leases
DUT_NAME="<DUT_HOSTNAME>"   # e.g. satlab-0wgatfqi22088091-dagwood-1
```

---

## Step 2: Resolve the Satlab Host IP and Dagwood USB Serial

Unlike a Chromebook DUT, a Dagwood fixture is a USB device (`18d1:5214`)
attached to a Satlab Chromebox rather than an SSH-reachable host of its own.
Query Swarming for your leased `${DUT_NAME}` to look up:

*   `drone_server`: IP address of the Satlab Chromebox (`<SATLAB_IP>`).
*   `dut_id`: Formatted as `dagwood-<BOARD_SERIAL>`, where `<BOARD_SERIAL>` is
    the 24-character STM32 USB serial number of your leased Dagwood board.

```bash
swarming bots -S chromeos-swarming.appspot.com -dimension "dut_name=${DUT_NAME}" \
  | grep -E '"(drone_server|dut_id|label-model)"' -A 2
```

---

## Step 3: Use the Leased Board Safely (Multi-Board Isolation)

Multiple Dagwood boards are physically attached to the same Satlab host, and
scheduled CI jobs or other developers may be actively testing on neighbor
boards while your lease is active.

> **Caution**: Always export `DAGWOOD_BOARD_ID=<BOARD_SERIAL>`, pass
> `--board-id <BOARD_SERIAL>` to Dagwood and EC flashing/testing tools, and
> mount a per-DUT (or per-user) workspace directory rather than the shared
> `/usr/local/ec-workspace`. Running `./dagwood`, `flash.py`, or
> `./build_from_chroot.py` without `--board-id` can reset or reflash an
> unleased board on the same Satlab.

1.  **SSH to the Satlab host and set board variables**:
    Shell variables from your workstation do not carry over the SSH session, so
    set them again on the Satlab host. Do not run `mkdir -p` under `/usr/local`
    from the SSH `remote-access` container (`moblab` lacks write access there);
    the Satlab host Docker daemon creates `/usr/local/ec-workspaces/${DUT_NAME}`
    automatically when `-v` bind-mounts it:
    ```bash
    ssh moblab@<SATLAB_IP>
    DUT_NAME="<DUT_HOSTNAME>"
    BOARD_SERIAL="<BOARD_SERIAL>"   # dut_id without the "dagwood-" prefix
    ```

2.  **(Optional) Update Dagwood STM32 fixture firmware over USB DFU first**: Run
    DFU flashing non-interactively (without `-t`) before starting an interactive
    shell, mounting `/dev/bus/usb` and `/run/udev:ro` with USB-only device
    cgroup rules (`c 189:* rw`) and dropped capabilities. Keep `--net=host` here
    so `libusb` receives udev hotplug events and containers share the
    `\0dagwood-dfu.lock` abstract socket. Do **not** pass
    `-w /workspace/src/platform/dagwood`, because Docker pre-creates an empty
    working directory before `entrypoint.sh` initializes a fresh workspace:

    ```bash
    docker run --rm \
      --cap-drop=ALL --cap-add=DAC_OVERRIDE \
      --security-opt=no-new-privileges:true \
      --device-cgroup-rule="c 189:* rw" \
      --net=host \
      -v "/usr/local/ec-workspaces/${DUT_NAME:?}:/workspace" \
      -v /dev/bus/usb:/dev/bus/usb \
      -v /run/udev:/run/udev:ro \
      ec-builder:latest \
      /workspace/src/platform/dagwood/build_from_chroot.py -f --force --flasher dfu --board-id "${BOARD_SERIAL:?}"
    ```

3.  **Launch an interactive `ec-builder` container scoped to your leased
    board**: For an interactive `-it` shell on Satlab, omit `--net=host`, mount
    `/dev/bus/usb` and only the `/dev/ttyACM*` nodes matching
    `${BOARD_SERIAL:?}` with per-device `rw` cgroup rules, and fail closed if no
    matching TTY nodes are found. Note that mounting `/dev/bus/usb` with
    `c 189:* rw` still relies on cooperative `--board-id` checks across neighbor
    Dagwood boards:

    ```bash
    tty_args=()
    for d in /sys/class/tty/ttyACM*; do
      if [ -e "$d" ] && [ "$(cat "$d/device/../serial" 2>/dev/null)" = "${BOARD_SERIAL:?}" ]; then
        tty_args+=(-v "/dev/${d##*/}:/dev/${d##*/}" --device-cgroup-rule="c $(cat "$d/dev") rw")
      fi
    done
    [ "${#tty_args[@]}" -gt 0 ] || { echo "No /dev/ttyACM* nodes found for ${BOARD_SERIAL:?}" >&2; false; }
    docker run -it --rm \
      --cap-drop=ALL --cap-add=DAC_OVERRIDE \
      --security-opt=no-new-privileges:true \
      --device-cgroup-rule="c 189:* rw" \
      -e "DAGWOOD_BOARD_ID=${BOARD_SERIAL:?}" \
      -v "/usr/local/ec-workspaces/${DUT_NAME:?}:/workspace" \
      -v /dev/bus/usb:/dev/bus/usb \
      -v /run/udev:/run/udev:ro \
      "${tty_args[@]}" \
      ec-builder:latest \
      bash
    ```

4.  **Run tests inside the container with `--board-id`**:

    ```bash
    # Confirm your leased board is attached (prints its sysfs serial path):
    grep -Fxl -- "${DAGWOOD_BOARD_ID:?}" /sys/bus/usb/devices/*/serial

    # Run Twister / Dagwood tests on your leased board only:
    cd /workspace/src/platform/ec
    ./dagwood --board-id "${DAGWOOD_BOARD_ID:?}" -p it8xxx2/it82002aw --sram -T zephyr/test/ec-aic
    ```

---

## Step 4: Relinquish the Lease

### 4.1 Close All Containers and Serial Sessions

Exit your interactive `ec-builder` container and close any `minicom`,
`picocom`, or `tio` sessions holding `/dev/ttyACM*` or USB interfaces for your
leased board.

### 4.2 Abandon the Lease (If Still Active)

From your workstation, look up your active `<LEASE_ID>` and abandon it:

```bash
crosfleet dut leases
crosfleet dut abandon -lease-ids <LEASE_ID>
```

### 4.3 Confirm the Devboard Returned to `ready`

After the lease ends, the devboard should show `dut_state: ready` again within a
few minutes. No manual `shivas update dut-state` step is required. Verify from
the same workstation shell used in Step 1:

```bash
swarming bots -S chromeos-swarming.appspot.com -dimension "dut_name=${DUT_NAME}" \
  | grep -E '"(dut_state|task_id)"' -A 2
```

*(If a devboard ever remains out of `ready`, for example in `needs_repair` or
`repair_failed`, trigger Paris recovery with
`shivas repair-duts -namespace os "${DUT_NAME}"`.)*
