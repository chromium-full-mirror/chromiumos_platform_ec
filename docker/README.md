# EC Firmware Docker Environment (`ec-builder`)

This directory contains the Docker and scripting configuration to set up an
isolated, automated build and test environment for building ChromiumOS EC
firmware and running tests on the Dagwood test fixture.

The Docker build clones all repositories needed to build EC firmware images and
run Twister-based tests.

When entering the container, `entrypoint.sh` populates `/workspace` from the
repositories cached in the image on first run and leaves existing checkouts
untouched on subsequent entries.

## Documentation

*   **`README.md`** (this file): Building and running the `ec-builder`
    container, `zmake` builds, and host-based Twister tests.
*   **[`DAGWOOD.md`](./DAGWOOD.md)**: Building and flashing Dagwood fixture
    firmware and running hardware-in-the-loop (HIL) EC Add-In Card (AIC) tests.
*   **[`SATLAB.md`](./SATLAB.md)**: Provisioning a Satlab test station,
    deploying and persisting `ec-builder`, and automated Artifact Registry
    publishing.
*   **[`../docs/dagwood_leasing.md`](../docs/dagwood_leasing.md)**: Leasing
    Satlab-attached Dagwood EC devboards via `crosfleet`.

---

## Directory Structure Overview

The workspace directory structure matches standard expectations of ChromiumOS
`zmake` module lookups, using a `src/` nested repository layout:
*   `Dockerfile`: Builds the optimized Ubuntu-based environment with compiler
    pre-requisites.
*   `entrypoint.sh`: Runs on container startup to populate missing checkouts
    from the image cache, initialize the Python virtual environment, and
    configure editable `zmake`.
*   `compose.yaml`: How the container runs: its workspace mount, hardware
    access, and named task services.
*   `run_docker.sh`: Starts the container with `docker compose run --rm`.
*   `workspace/`: Bind mount source for the container. Tracked, but empty, so
    that a fresh checkout owns it; everything below it is ignored.
*   `workspace/src/platform/ec/`: The Chromium OS EC firmware source.
*   `workspace/src/platform/dagwood/`: The Dagwood test/verification tool.
*   `workspace/src/third_party/zephyrproject/`: Zephyr RTOS project
    dependencies.
*   `workspace/src/third_party/pigweed/`: Google's Pigweed libraries.
*   `workspace/src/third_party/u-boot/`: U-Boot tools repository (contains
    `binman` python signing packages).
*   `workspace/src/third_party/chromiumos-overlay/`: A sparse-checkout
    containing eclass files needed to resolve SDK dependencies.
*   `workspace/.cache/coreboot-sdk/`: Persistent cache folder on the host
    storing the downloaded cross-compilation toolchains.
*   `workspace/.venv/`: The Python virtual environment inside the container.

---

## Getting Started

### Prerequisites
Ensure you have **Docker** and the **Docker Compose** plugin (`docker compose`)
installed and running on your workstation.

Run `docker compose` commands from `docker/`. Unlike `docker compose`,
`run_docker.sh` works from any directory.

### 1. Build the Docker Image
Run the following command inside this directory to build the image:

```bash
docker compose build
```

### 2. Run the Container (Interactive Development)
To spin up the container, map your persistent local workspace, and drop into a
bash shell with all dependencies ready:

```bash
docker compose run --rm shell
```

Or using the helper script:
```bash
./run_docker.sh
```

`run_docker.sh` runs `docker compose run --rm shell` with the configuration in
`compose.yaml`, and passes its arguments on as the command to run.

> **The container runs as the owner of `workspace/`.** That directory is part
> of the checkout, so it belongs to whoever cloned the tree, and build
> artifacts land on the host owned by them. Do not delete it: Docker recreates
> a missing bind mount source as `root:root`, leaving the container no way to
> tell who started it, so it runs everything as root instead. To recover, run
> `sudo chown -R "$(id -u):$(id -g)" workspace`.

> **Only `--rm` containers are supported.** `run_docker.sh` always passes
> `--rm`. Each time a container starts, the entrypoint creates a user for the
> owner of `workspace/`, so a stopped container cannot be started again: it
> exits with `useradd: user 'hostuser' already exists`. For the same reason,
> do not start the container with `docker compose up` or `docker compose
> start`.

> **Updating Repositories**: Container startup never modifies existing git
> checkouts so local edits and commits stay untouched and startup remains fast
> and offline-friendly. To refresh repositories in a standalone `workspace/`,
> either run `git fetch` / `git rebase` manually inside the repositories under
> `workspace/src/` or rebuild the Docker image (`docker compose build
> --no-cache`) and re-populate a clean `workspace/src/`.

### 3. Hardware Access (Flashing and Device Testing)
The container, as configured by `compose.yaml`, can access the host's USB
devices, serial ports, and `udev` hotplug events, including devices that appear
or re-enumerate after the container starts. A board that resets into its USB DFU
bootloader and returns under a different USB address or `ttyACM` number remains
usable.

---

## Using the Tools (Inside the Container)

Once you have entered the container, the virtual environment is automatically
activated and environment variables are exported globally. The shell, and any
command passed to the container, starts in the EC checkout,
`/workspace/src/platform/ec`.

### Verify `zmake` is working
```bash
zmake --help
```

### Run `zmake` Builds
To build a specific board configuration (e.g., `skyrim`):
```bash
zmake --checkout /workspace build skyrim
```

Because `zmake` is not running inside a full `cros_sdk` checkout, you must
always specify the `--checkout /workspace` option when running `zmake` commands.

The final firmware image will be populated on your host filesystem at
`workspace/src/platform/ec/build/zephyr/skyrim/output/ec.bin`.

### Run Host-Based Twister Emulation Tests
To run host-based emulation tests using Zephyr's Twister inside the container:

```bash
./twister -ivc -s hibernate_z5.default
```

*(For running on-device tests on a Dagwood fixture, see [`DAGWOOD.md`](./DAGWOOD.md).)*

### Direct Command Execution (Without Entering Container)
You can trigger builds or run tests directly from your host machine:

**For builds:**
```bash
docker compose run --rm shell zmake --checkout /workspace build skyrim
```

**For Twister tests:**
```bash
docker compose run --rm shell ./twister -ivc -s hibernate_z5.default
```

Or using `run_docker.sh`:
```bash
./run_docker.sh zmake --checkout /workspace build skyrim
./run_docker.sh ./twister -ivc -s hibernate_z5.default
```

---

## Named Compose Services

`compose.yaml` also defines named services for common tasks. They can be
run directly with `docker compose run --rm <service>`:

| Task | Command |
|---|---|
| Build EC firmware | `docker compose run --rm zmake build skyrim` |
| Host-based emulation tests | `docker compose run --rm twister -ivc -s hibernate_z5.default` |
| Test on Dagwood | `docker compose run --rm dagwood -p realtek/rts5912` |
| Flash an EC image onto the AIC | `docker compose run --rm flash-dagwood-aic -b <project>` |
| List Dagwood boards | `docker compose run --rm flash-dagwood-aic -l` |
| Build and flash the Dagwood fixture firmware (DFU) | `docker compose run --rm flash-dagwood-fixture` |

---

## Local Development vs. CI

For local development, build the Docker image locally and launch it with
`./run_docker.sh` or `docker compose run --rm`. Because the container mounts
the persistent local `workspace/` directory rather than the outer checkout,
incremental development via Docker requires making (or syncing) code changes in
`workspace/` and copying build outputs out of `workspace/`. Existing checkouts
and local edits are never modified by `entrypoint.sh`.

CI workflows download a prebuilt Docker image independently of the host SDK
checkout. On initial run, `entrypoint.sh` populates the workspace checkouts
from the image cache, and the LUCI recipe ([`test_dagwood_firmware`])
explicitly syncs each repository to a pinned `chromiumos/manifest` snapshot
commit before running builds or tests. See [`SATLAB.md`](./SATLAB.md) for
deploying and running `ec-builder` on Satlab bots.

[`test_dagwood_firmware`]: https://source.chromium.org/chromiumos/chromiumos/codesearch/+/main:infra/recipes/recipes/test_dagwood_firmware.py
