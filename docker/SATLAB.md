# Provisioning and Deploying to Satlab for Dagwood Testing

This guide provides step-by-step instructions for provisioning a new **Satlab**
test station in UFS/Swarming, deploying and persisting the `ec-builder`
container, and running automated tests on **Dagwood** fixtures with ChromeOS EC
Add-In Cards (AICs).

*   For general `ec-builder` usage, see [`README.md`](./README.md).
*   For running Dagwood & EC-AIC tests, see [`DAGWOOD.md`](./DAGWOOD.md).
*   For leasing a Satlab-attached Dagwood devboard via `crosfleet`, see
    [`../docs/dagwood_leasing.md`](../docs/dagwood_leasing.md).

> **Note**: In the commands below, replace `mysatlab` with the real Satlab
> hostname or IP address.

---

## 1. Architecture & Hardware Topology

*   **Satlab Host**: Chromebox running ChromeOS, Docker, the Swarming `drone`
    agent, and `satlab_remote_access`.
*   **Dagwood Fixture**: STM32H7 USB device (`18d1:5214`) providing MECC
    200-pin slot power control, I2C muxing/emulation, power-sequencing
    emulation, and UART console/programming interfaces.
*   **EC-AIC**: The Add-In Card under test (`it8xxx2/it82002aw`,
    `realtek/rts5912`, `npcx9/npcx9m7f`).
*   **`ec-builder` Container**: Standalone container on the Satlab host Docker
    daemon (`192.168.231.1:2376`) containing `zmake`, Zephyr Twister, Coreboot
    SDK toolchains, and host flasher utilities (`itecomdbgr`, `rtkupdate`,
    `uartupdatetool`, `dfu-util`, `openocd`).

When connecting via SSH (`ssh mysatlab`), the session logs in as user `moblab`
inside an isolated `remote-access` container. The host's Docker daemon socket
(`/var/run/docker.sock`) is mounted directly inside the container with
read/write permissions (`0666`), allowing the `docker` CLI inside the SSH
session to interact directly with the host's Docker daemon.

### Serial Interfaces (`/dev/ttyACM*`)

When a single Dagwood fixture is connected to the Satlab Chromebox over USB, it
enumerates three CDC-ACM serial ports:

| Node | Name | Speed | Role |
| :--- | :--- | :--- | :--- |
| `/dev/ttyACM0` | **Dagwood Shell** | 115200 8N1 | Controls MECC slot power (`ec power on/off`), I2C muxes, and Dagwood test emulators. |
| `/dev/ttyACM1` | **EC Console** | 115200 8N1 | Passthrough UART console for the EC Add-In Card (used by Twister `--device-serial`). |
| `/dev/ttyACM2` | **EC Programmer** | Platform | Flashing UART port for AIC bootloaders (`npcx_boot`, `rtkupdate`). |

---

## 2. Deploying `ec-builder` to Satlab

### Automated Deployment Helper (Recommended)

Use `deploy_satlab.py` from your workstation to package, transfer, load, and
configure reboot persistence automatically:

```bash
# Deploy local image to remote Satlab station:
./deploy_satlab.py mysatlab

# Or pull the released image directly from Artifact Registry on Satlab:
./deploy_satlab.py --pull mysatlab

# Optionally lease all Dagwood devboards on the Satlab during deployment
# (pass --keep-lease to hold the leases for post-deploy smoke testing):
./deploy_satlab.py --pull --lease mysatlab
```

### Manual Deployment Procedure

#### 1. Save and Compress the Image Locally
From your local workstation:
```bash
docker save ec-builder:latest | gzip > /tmp/ec-builder_image.tar.gz
```

#### 2. Transfer to Satlab
Copy the tarball to Satlab's `/tmp`:
```bash
scp /tmp/ec-builder_image.tar.gz mysatlab:/tmp/ec-builder_image.tar.gz
```

#### 3. Load Image into Docker on Satlab
Load the image into the Docker daemon:
```bash
ssh mysatlab 'PATH=/usr/local/bin:$PATH docker load -i /tmp/ec-builder_image.tar.gz'
```

#### 4. Configure Reboot Persistence (Critical)

> **Why this step is required**:
> On Satlab boot, the startup script (`/compose_startup.sh`) executes:
> ```bash
> docker system prune --filter "label!=skip.while.pruning.docker.system=yes" -f
> docker image prune -a -f
> ```
> `docker image prune -a -f` deletes **all unused images** (any image without an
> associated running or stopped container). Because `ec-builder` is typically
> run interactively with `--rm`, no container exists on reboot, causing the
> image to be deleted during boot up.

To protect `ec-builder` from being pruned across reboots, create a permanent
sentinel container bearing Satlab's prune-exemption label:

```bash
ssh mysatlab '
export PATH=/usr/local/bin:$PATH
docker rm -f ec-builder-keepalive 2>/dev/null || true
docker create \
  --name ec-builder-keepalive \
  --label "skip.while.pruning.docker.system=yes" \
  ec-builder:latest
'
```

#### 5. Verify the New Image and Sentinel Container
```bash
ssh mysatlab '
export PATH=/usr/local/bin:$PATH
docker images | grep ec-builder
docker ps -a --filter "name=ec-builder-keepalive"
'
```

---

## 3. Initial Dagwood Firmware Bootstrap & Manual DFU Recovery (`BOOT0`)

The `test_dagwood_firmware` LUCI recipe automatically checks and updates
Dagwood fixture firmware over USB DFU (`./build_from_chroot.py -f --flasher dfu`)
before each test run.

However, a brand-new Dagwood board, a board running older firmware without
software-triggered DFU support, or a board that fails to enter DFU mode from
software must be flashed manually by entering STM32 USB DFU mode (`0483:df11`)
with the **`BOOT0`** button. No ST-Link is required.

> **Important**: `build_from_chroot.py` requires **only one Dagwood board** to
> be connected to the Satlab during bootstrap flashing. If this Satlab is
> already registered in UFS/Swarming, lease all Dagwood boards on it first from
> your workstation (`platform/ec`) so CI jobs do not collide with the update:
>
> ```bash
> ./docker/deploy_satlab.py --pull --tag autopush --lease --keep-lease mysatlab
> ```

1. **Disconnect all Dagwood boards** from the Satlab.

2. **Connect one Dagwood board** to the Satlab. Note the attached EC Add-In
   Card silkscreen (`it82002aw`, `rts5912` / `REALTEK MECC`, or `npcx9m7f`).

3. **Enter STM32 DFU mode manually**:
   Press and hold the **`BOOT0`** button on the Dagwood baseboard, then press
   and release the **`NRST`** button. When the board is in DFU mode, the green
   LED stays **off** instead of flashing.

4. **Flash Dagwood firmware over USB DFU** from `ssh mysatlab`:
   ```bash
   docker run --rm \
     --privileged \
     --net=host \
     -v "/usr/local/ec-workspaces/temp:/workspace" \
     -v /dev:/dev \
     -v /dev/shm:/dev/shm \
     -v /run/udev:/run/udev:ro \
     ec-builder:latest \
     bash -c "cd /workspace/src/platform/dagwood && ./build_from_chroot.py -f --flasher dfu"
   ```

5. **Reset the board**: Press the **`NRST`** button on the Dagwood baseboard to
   boot the new firmware.

6. **Verify the firmware version and record `Board id`**:
   ```bash
   docker run --rm \
     --privileged \
     --net=host \
     -v "/usr/local/ec-workspaces/temp:/workspace" \
     -v /dev:/dev \
     -v /dev/shm:/dev/shm \
     -v /run/udev:/run/udev:ro \
     ec-builder:latest \
     bash -c "cd /workspace/src/platform/dagwood && ./flash.py -l"
   ```
   Expected output (save the 24-character `Board id` and EC model for
   Section 4):
   ```text
   Board id: 363538313432511900320019 version: dagwood-0.0.0-58fb029
   ```

7. **Repeat for remaining boards**: Disconnect this board and repeat Steps 2–6
   for each remaining Dagwood board on the Satlab. Once all boards are flashed,
   reconnect all Dagwood boards (and abandon any active leases if this was a
   recovery on an existing Satlab).

---

## 4. Registering the Satlab & Dagwood in UFS / Swarming

Because the Dagwood fixture is an EC testbed attached over USB rather than a
full Chromebook DUT with a Servo V4, register each board in UFS as a **Devboard**
(`-type devboard` asset + `shivas add devboard-lse`) with `-board dagwood`, a
per-EC `-model` (`it82002aw`, `rts5912`, or `npcx9m7f`), and
`-debugger-serial <BOARD_ID>`.

> **Important**: Run the `shivas` commands in this section from your
> **workstation**. The `/usr/local/bin/shivas` bundled in Satlab's
> `satlab_remote_access` container on current Satlab `release` and `beta`
> images does not yet support `-type devboard -board dagwood`. Install the CIPD
> `prod` build of `shivas` and log in:
>
> ```bash
> mkdir -p ~/bin
> echo 'infra/shivas/${platform} prod' | cipd ensure -ensure-file - -root ~/bin
> export PATH="${HOME}/bin:${PATH}"
> shivas login
>
> # Confirm Dagwood support (prints the -debugger-serial help line):
> shivas add devboard-lse -help 2>&1 | grep -i dagwood
> ```
>
> Once the Satlab-bundled `shivas` prints the same `dagwood` help line, you can
> instead run these commands inside `ssh mysatlab` using
> `/usr/local/bin/shivas` with
> `-service-account-json /home/satlab/keys/pubsub-key-do-not-delete.json`.

### Step 1: Set Common Variables and Verify Docker TLS on Your Workstation
Run Steps 1–4 in the **same workstation shell** so the variables (including
the `ALL_DUTS` list of newly added boards) persist across steps. Replace
`mysatlab` with the real Satlab hostname or IP address:

```bash
SATLAB="mysatlab"
SATLAB_ID="$(ssh "${SATLAB}" /usr/local/bin/get_host_identifier | tr '[:upper:]' '[:lower:]')"
RACK="satlab-${SATLAB_ID}-rack"
POOLS="ec-dagwood,satlab-${SATLAB_ID}"
ALL_DUTS=()
echo "SATLAB_ID=${SATLAB_ID}"
```

Before registering boards in `ec-dagwood`, verify that the Satlab `drone`
container has Docker TLS configured (required by `test_dagwood_firmware` to
launch `ec-builder` on `192.168.231.1:2376`):

```bash
ssh "${SATLAB}" 'PATH=/usr/local/bin:$PATH docker inspect -f "{{range .Config.Env}}{{println .}}{{end}}" drone | grep -E "^DOCKER_(HOST|CERT_PATH|TLS_VERIFY)="'
```

Expected output:

```text
DOCKER_CERT_PATH=/home/chromeos-test/.docker/certs
DOCKER_HOST=tcp://192.168.231.1:2376
DOCKER_TLS_VERIFY=true
```

If any of these values are empty, see the Docker TLS entry in
[Section 7: Troubleshooting & Recovery](#7-troubleshooting--recovery) before
joining `ec-dagwood`.

### Step 2: Register Each Dagwood Board (Repeat per Board)

#### 2.1 Connect One Dagwood Board and Discover Its `BOARD_ID`
If you already recorded each board's 24-character `Board id` and EC model from
`flash.py -l` during Section 3, you can skip this lookup and reuse those values
directly. Otherwise, connect one Dagwood fixture at a time so each newly listed
24-character STM32 USB serial (`18d1:5214`) can be unambiguously matched to its
physical EC Add-In Card (`it82002aw`, `rts5912`, or `npcx9m7f`). List connected
serials via sysfs on the Satlab host (the `remote-access` SSH container does
not expose `/dev/serial/by-id/`):

```bash
ssh "${SATLAB}" 'for d in /sys/bus/usb/devices/*; do
  [ "$(cat "$d/idVendor" 2>/dev/null):$(cat "$d/idProduct" 2>/dev/null)" = "18d1:5214" ] && cat "$d/serial"
done'
```

#### 2.2 Set Per-Board Variables
Set `BOARD_ID`, `EC_MODEL`, and the next unused `SLOT` (`1`, `2`, `3`, ...):

```bash
BOARD_ID="<new-24-char-serial>"
EC_MODEL="it82002aw"   # or rts5912 / npcx9m7f
SLOT="1"               # increment for each board on this Satlab

ASSET_NAME="dagwood-${BOARD_ID}"
DUT_NAME="satlab-${SATLAB_ID}-dagwood-${SLOT}"
ALL_DUTS+=("${DUT_NAME}")
```

#### 2.3 Register the Devboard Asset in UFS
Create the underlying asset entity in UFS. Naming the asset
`dagwood-${BOARD_ID}` keeps it globally unique across Satlab stations and
matches the `dut_id` Swarming dimension read by `test_dagwood_firmware`:

```bash
shivas add asset \
  -namespace os \
  -name "${ASSET_NAME}" \
  -board dagwood \
  -model "${EC_MODEL}" \
  -type devboard \
  -zone satlab \
  -rack "${RACK}"
```

*(To convert an existing `dut` asset in-place to a devboard asset, run
`shivas update asset -namespace os -name "${ASSET_NAME}" -type devboard`.)*

#### 2.4 Register the Devboard LSE in UFS
Create the Devboard MachineLSE and assign it to `ec-dagwood`. The `hive` is
inferred automatically from the `satlab-${SATLAB_ID}-...` hostname:

```bash
shivas add devboard-lse \
  -namespace os \
  -name "${DUT_NAME}" \
  -asset "${ASSET_NAME}" \
  -board dagwood \
  -model "${EC_MODEL}" \
  -debugger-serial "${BOARD_ID}" \
  -pools "${POOLS}"
```

Repeat **Step 2** for each additional Dagwood board on this Satlab.

### Step 3: Confirm All Devboards in UFS
After all boards have been added, verify that every Devboard LSE appears under
the Satlab rack:

```bash
shivas get devboard-lse -namespace os -rack "${RACK}"
```

### Step 4: Transition All Newly Added Devboards to `ready`
Run a single `shivas repair-duts` command across all newly added devboards so
Paris (`CrosDevBoardConfig`) transitions them from `REGISTERED` / `needs_deploy`
to `ready` (~1–2 minutes):

```bash
shivas repair-duts -namespace os "${ALL_DUTS[@]}"
```

### Step 5: Verify the Bots in Swarming
Satlab's `drone` container synchronizes with UFS within 2–5 minutes and launches
a Swarming bot named `crossk-${DUT_NAME}` for each board. Verify their status
and dimensions (`dut_state: ready`, `dut_id: dagwood-<BOARD_ID>`,
`label-board: dagwood`, `label-model: <EC_MODEL>`, `label-pool: ec-dagwood`) on
the ChromeOS Swarming dashboard:

*   **Bot Page**:
    `https://chromeos-swarming.appspot.com/bot?id=crossk-<DUT_NAME>`
*   **Pool Bot List (`label-pool:ec-dagwood`)**:
    [ec-dagwood Swarming bots](https://chromeos-swarming.appspot.com/botlist?c=id&c=task&c=dut_state&c=dut_id&c=label-board&c=label-model&f=label-pool%3Aec-dagwood)

---

## 5. Automated CI Publishing and Distribution (Artifact Registry & Watchtower)

For fleet-wide deployment across Satlab bots without manual `docker load` steps:

1. **Publish to Google Artifact Registry**:
   Use Cloud Build (`docker/cloudbuild.yaml`, which publishes automated builds
   to `:autopush`) or `publish_image.py` to build and push to the internal
   Satlab firmware plugins registry:
   ```bash
   ./publish_image.py --build
   # Pushes to:
   #   us-docker.pkg.dev/chromeos-partner-moblab/satlab-firmware-plugins-internal/ec-builder:release
   ```

2. **Pulling from the Private Registry on Satlab**:
   Because `satlab-firmware-plugins-internal` is a private registry and
   `satlab_remote_access` does not mount `docker_config`, pull via the
   authenticated `compose` container (which `deploy_satlab.py --pull` does
   automatically):
   ```bash
   REGISTRY_IMG="us-docker.pkg.dev/chromeos-partner-moblab/satlab-firmware-plugins-internal/ec-builder:release"
   docker exec compose /usr/local/bin/docker pull "${REGISTRY_IMG}"
   docker tag "${REGISTRY_IMG}" ec-builder:latest
   docker create \
     --name ec-builder-keepalive \
     --label "skip.while.pruning.docker.system=yes" \
     "${REGISTRY_IMG}"
   ```
   On Satlab, Watchtower periodically scans registered containers for image
   updates from Artifact Registry (`WATCHTOWER_POLL_INTERVAL=3600`).

---

## 6. Running & Scheduling Tests on Satlab

### Interactive Container Execution on Satlab

1. **Connect to Satlab**:
   ```bash
   ssh mysatlab
   ```

2. **Launch `ec-builder`**: Include docker run options to include a bindmount
to the satlab stateful partition and the options needed to access the Dagwood
TTY and USB endpoints. Because the `remote-access` SSH container does not
expose `/dev/ttyACM*` in its own `/dev`, query `/sys/class/tty/ttyACM*` to
dynamically bind-mount only the `/dev/ttyACM` devices currently present on the
Satlab host. Set `DAGWOOD_BOARD_ID` to the 24-character USB serial of the board
you want to test (see Section 4, Step 2.1):

   > **Caution**: Satlab hosts usually have several Dagwood boards attached,
   > and scheduled CI builds may be using them. Lease the board first via
   > [`../docs/dagwood_leasing.md`](../docs/dagwood_leasing.md), and always
   > pass `--board-id` so tests and flashing touch only that board.

   ```bash
   DAGWOOD_BOARD_ID="<BOARD_ID>"
   docker run -it --rm \
     --privileged \
     -e "DAGWOOD_BOARD_ID=${DAGWOOD_BOARD_ID}" \
     -v /usr/local/ec-workspace:/workspace \
     -v /dev/bus/usb:/dev/bus/usb \
     $(for d in /sys/class/tty/ttyACM*; do [ -e "$d" ] && echo "-v /dev/${d##*/}:/dev/${d##*/}"; done) \
     ec-builder:latest \
     bash
   ```

3. **Verify endpoints and execute tests**: Inside the running container:
   ```bash
   # Verify Dagwood TTY nodes are present
   ls -la /dev/ttyACM*

   # Run all the Dagwood tests on the selected board's EC (e.g. ITE or Realtek)
   cd /workspace/src/platform/ec
   ./dagwood --board-id "${DAGWOOD_BOARD_ID}" -p it8xxx2/it82002aw --sram
   # or: ./dagwood --board-id "${DAGWOOD_BOARD_ID}" -p realtek/rts5912 --sram
   ```

### Triggering and Monitoring LUCI Builds (`ec-dagwood-*-nightly`)

Each EC family runs on its own scheduled builder targeting the matching
`label-model` in `ec-dagwood`:

*   **LUCI Builder Pages**:
    *   ITE (`it82002aw`):
        `https://ci.chromium.org/ui/p/chromeos/builders/test_runner/ec-dagwood-ite-nightly`
    *   Realtek (`rts5912`):
        `https://ci.chromium.org/ui/p/chromeos/builders/test_runner/ec-dagwood-rtk-nightly`
    *   Nuvoton (`npcx9m7f`):
        `https://ci.chromium.org/ui/p/chromeos/builders/test_runner/ec-dagwood-npcx-nightly`
*   **Testhaus Results (`board:dagwood`)**:
    `https://cros-test-analytics.appspot.com/p/chromeos/search?rowAxes=suite&rowAxes=test&columnAxes=model&filters=board%3Adagwood&exclude_acts=false&exclude_non_prod_builders=false&exclude_non_release=false&exclude_non_account_results=false`
    *(If searching manually in the Testhaus UI, open **Options** and clear
    **Exclude ACTS**, **Exclude non-prod builders**, **Exclude non-release
    builds**, and **Exclude non-account results**.)*
*   **Manually Trigger a Build via `bb` CLI**:
    ```bash
    bb add chromeos/test_runner/ec-dagwood-ite-nightly
    bb add chromeos/test_runner/ec-dagwood-rtk-nightly
    bb add chromeos/test_runner/ec-dagwood-npcx-nightly
    ```
*   **Lease a Dagwood Devboard via `crosfleet` for Interactive Debugging**:
    To reserve a board in `ec-dagwood` and isolate multi-board access, follow
    [`../docs/dagwood_leasing.md`](../docs/dagwood_leasing.md):
    ```bash
    crosfleet dut lease -pool ec-dagwood -board dagwood -model it82002aw -minutes 60
    ```

---

## 7. Troubleshooting & Recovery

| Issue | Cause | Fix |
| :--- | :--- | :--- |
| `Entity not found Name:dagwood-<BOARD_ID>` | `shivas add devboard-lse` run before `shivas add asset`. | Run `shivas add asset` first with `-type devboard -zone satlab`. |
| `Error: Docker TLS certs not found in DOCKER_CERT_PATH or /var/run/docker-certs` | Satlab `drone` container has empty `DOCKER_CERT_PATH` / `DOCKER_HOST` / `DOCKER_TLS_VERIFY` (older ChromeOS Satlab OS image, failed `satlab-dockerd` boot, or Ubuntu Satlab where `DOCKER_TLS_ARGS` is commented out in `satlab_compose`). | Verify `docker volume ls \| grep docker_tls` and `docker inspect drone`. On ChromeOS Satlab, update to a current Satlab OS image and reboot so `satlab-dockerd` generates `/var/docker/certs/.env` and `docker_tls`. On Ubuntu Satlab, use a ChromeOS Satlab image or enable `DOCKER_TLS_ARGS` in `satlab_compose`. |
| `Timed out waiting for Dagwood to enter DFU mode (0483:df11)` | Missing `--net=host` / `-v /run/udev:/run/udev:ro` on container, or Dagwood is running pre-DFU firmware. | Pass `--net=host -v /dev:/dev -v /run/udev:/run/udev:ro` (without `-t`) to `docker run`; if firmware lacks software DFU support, flash once using `BOOT0` + USB DFU (Section 3) or ST-Link / OpenOCD (Section 8). |
| `Permission denied /dev/ttyACM*` | Container missing device cgroup permissions. | Pass `--privileged` or `--device-cgroup-rule="c *:* rmw"` with `-v /dev:/dev`. |
| `0 devices found on i2c4` | MECC slot power is off or mux unconfigured. | On `/dev/ttyACM0`: run `ec power on` and `i2c_mux i2c-mux-a 0`. |

---

## 8. Reference: Flashing Dagwood via ST-Link / OpenOCD

If USB DFU via `BOOT0` (Section 3) is unavailable and you have an ST-Link
debugger attached to the Dagwood board, you can flash the firmware using
OpenOCD instead:

```bash
ssh mysatlab
docker run --rm \
  --privileged \
  --net=host \
  -v /usr/local/ec-workspace:/workspace \
  -v /dev:/dev \
  -v /dev/shm:/dev/shm \
  -v /run/udev:/run/udev:ro \
  ec-builder:latest \
  bash -c "cd /workspace/src/platform/dagwood && ./build_from_chroot.py -f --flasher openocd"
```
