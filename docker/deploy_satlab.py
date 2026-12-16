#!/usr/bin/env python3
# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Deploys ec-builder Docker image to a Satlab station with persistence."""

import argparse
import contextlib
import json
import os
import re
import shlex
import subprocess
import sys
import tempfile
from typing import Iterator, List, Optional


DEFAULT_REGISTRY_IMAGE = (
    "us-docker.pkg.dev/chromeos-partner-moblab/"
    "satlab-firmware-plugins-internal/ec-builder"
)
SETUP_SCRIPT_NAME = "setup_satlab.sh"
DEFAULT_LEASE_MINUTES = 60
LEASE_REASON = "deploy ec-builder"
_LEASE_ID_RE = re.compile(r"Internal Scheduke lease ID[^:]*:\s*(\d+)")


def run_cmd(
    cmd: List[str], check: bool = True, capture_output: bool = False
) -> subprocess.CompletedProcess:
    """Executes a command and logs failure details if check fails."""
    try:
        return subprocess.run(
            cmd, check=check, text=True, capture_output=capture_output
        )
    except subprocess.CalledProcessError as err:
        print(f"Error executing command: {' '.join(cmd)}", file=sys.stderr)
        if err.stdout:
            print(f"STDOUT:\n{err.stdout}", file=sys.stderr)
        if err.stderr:
            print(f"STDERR:\n{err.stderr}", file=sys.stderr)
        raise


def run_ssh_cmd(
    target_host: str,
    cmd: List[str],
    check: bool = True,
    capture_output: bool = False,
) -> subprocess.CompletedProcess:
    """Executes a single command over SSH on the Satlab host with PATH set."""
    quoted_cmd = [shlex.quote(arg) for arg in cmd]
    return run_cmd(
        ["ssh", target_host, "PATH=/usr/local/bin:$PATH", *quoted_cmd],
        check=check,
        capture_output=capture_output,
    )


def _get_satlab_dagwood_duts(target_host: str) -> List[str]:
    """Returns Dagwood devboard hostnames registered on target_host in UFS."""
    id_res = run_ssh_cmd(
        target_host,
        ["/usr/local/bin/get_host_identifier"],
        capture_output=True,
    )
    satlab_id = id_res.stdout.strip().lower()
    if not satlab_id:
        raise RuntimeError(
            f"Empty Satlab host identifier returned by {target_host}"
        )

    rack = f"satlab-{satlab_id}-rack"
    shivas_res = run_cmd(
        [
            "shivas",
            "get",
            "devboard-lse",
            "-namespace",
            "os",
            "-rack",
            rack,
            "-json",
        ],
        capture_output=True,
    )
    raw = shivas_res.stdout.strip()
    if not raw:
        return []

    entries = json.loads(raw)
    duts: List[str] = []
    for entry in entries:
        devboard = (
            entry.get("chromeosMachineLse", {})
            .get("deviceLse", {})
            .get("devboard", {})
        )
        if devboard.get(
            "devboardType"
        ) == "DEVBOARD_TYPE_DAGWOOD" and entry.get("name"):
            duts.append(entry["name"])
    return sorted(duts)


def _abandon_leases(lease_ids: List[str]) -> None:
    """Releases the given Scheduke lease IDs via crosfleet."""
    if not lease_ids:
        return
    print(f"[*] Releasing Scheduke lease(s): {', '.join(lease_ids)}...")
    run_cmd(
        [
            "crosfleet",
            "dut",
            "abandon",
            "-lease-ids",
            ",".join(lease_ids),
            "-reason",
            f"{LEASE_REASON} done",
        ],
        check=False,
    )


@contextlib.contextmanager
def _lease_satlab_dagwoods(
    target_host: str,
    lease_minutes: int,
    keep_lease: bool,
) -> Iterator[List[str]]:
    """Leases all Dagwood devboards on target_host for the duration of a block.

    Always releases any acquired leases on error, or on normal exit unless
    keep_lease is True.
    """
    duts = _get_satlab_dagwood_duts(target_host)
    if not duts:
        raise RuntimeError(
            f"No Dagwood devboards found in UFS for {target_host}"
        )

    lease_ids: List[str] = []
    succeeded = False
    try:
        for dut in duts:
            print(f"[*] Leasing {dut} for {lease_minutes}m via crosfleet...")
            res = run_cmd(
                [
                    "crosfleet",
                    "dut",
                    "lease",
                    "-host",
                    dut,
                    "-minutes",
                    str(lease_minutes),
                    "-reason",
                    LEASE_REASON,
                ],
                capture_output=True,
            )
            match = _LEASE_ID_RE.search(res.stdout)
            if not match:
                raise RuntimeError(
                    f"Failed to parse Scheduke lease ID for {dut} from "
                    f"crosfleet output:\n{res.stdout}"
                )
            lease_id = match.group(1)
            lease_ids.append(lease_id)
            print(f"[*] Acquired lease {lease_id} for {dut}.")

        yield lease_ids
        succeeded = True
    finally:
        if lease_ids:
            if keep_lease and succeeded:
                ids_str = ",".join(lease_ids)
                print(
                    f"[*] Keeping active lease(s): {', '.join(lease_ids)}\n"
                    f"    Release when done: "
                    f"crosfleet dut abandon -lease-ids {ids_str}"
                )
            else:
                _abandon_leases(lease_ids)


def deploy_remote(target_host: str, remote_image: Optional[str]) -> int:
    """Deploys and configures persistence on a Satlab station over SSH."""
    print(f"=== Deploying ec-builder to {target_host} ===")

    if remote_image:
        print(f"[*] Pulling {remote_image} on {target_host}...")
        run_ssh_cmd(
            target_host,
            [
                "docker",
                "exec",
                "compose",
                "/usr/local/bin/docker",
                "pull",
                remote_image,
            ],
        )
        run_ssh_cmd(
            target_host, ["docker", "tag", remote_image, "ec-builder:latest"]
        )
    else:
        with tempfile.NamedTemporaryFile(
            suffix="_ec-builder.tar.gz", delete=False
        ) as tmp_file:
            tar_path = tmp_file.name

        remote_tar: Optional[str] = None
        try:
            print(f"[*] Saving local ec-builder:latest image to {tar_path}...")
            with open(tar_path, "wb") as f_out:
                with (
                    subprocess.Popen(
                        ["docker", "save", "ec-builder:latest"],
                        stdout=subprocess.PIPE,
                    ) as p1,
                    subprocess.Popen(
                        ["gzip"], stdin=p1.stdout, stdout=f_out
                    ) as p2,
                ):
                    if p1.stdout:
                        p1.stdout.close()
                    p2.communicate()
                if p1.returncode != 0 or p2.returncode != 0:
                    raise RuntimeError("Failed to save and compress image")

            remote_tar = "/tmp/ec-builder_image.tar.gz"
            print(f"[*] Transferring image to {target_host}:{remote_tar}...")
            run_cmd(["scp", tar_path, f"{target_host}:{remote_tar}"])

            print(f"[*] Loading image on {target_host}...")
            run_ssh_cmd(target_host, ["docker", "load", "-i", remote_tar])
        finally:
            if os.path.exists(tar_path):
                os.remove(tar_path)
            if remote_tar is not None:
                run_ssh_cmd(target_host, ["rm", "-f", remote_tar], check=False)

    print(f"[*] Configuring persistence on {target_host}...")
    local_setup_script = os.path.join(
        os.path.dirname(os.path.abspath(__file__)),
        SETUP_SCRIPT_NAME,
    )
    remote_setup_script = f"/tmp/{SETUP_SCRIPT_NAME}"
    run_cmd(
        [
            "scp",
            "-p",
            local_setup_script,
            f"{target_host}:{remote_setup_script}",
        ]
    )
    setup_cmd = [remote_setup_script]
    if remote_image:
        setup_cmd.append(remote_image)
    try:
        run_ssh_cmd(target_host, setup_cmd)
    finally:
        run_ssh_cmd(target_host, ["rm", "-f", remote_setup_script], check=False)

    print(f"=== Deployment to {target_host} Complete! ===")
    return 0


def main() -> int:
    """Main CLI entry point."""
    parser = argparse.ArgumentParser(
        description="Deploy ec-builder Docker image to a Satlab station."
    )
    parser.add_argument(
        "hostname",
        help="Satlab hostname or IP address",
    )
    parser.add_argument(
        "--pull",
        action="store_true",
        help="Pull released image from Artifact Registry directly on Satlab",
    )
    parser.add_argument(
        "--tag",
        default="release",
        help="Image tag to pull when --pull is specified (default: release)",
    )
    parser.add_argument(
        "--lease",
        action="store_true",
        help=(
            "Lease all Dagwood devboards attached to the Satlab via crosfleet "
            "during deployment to prevent concurrent CI/developer runs"
        ),
    )
    parser.add_argument(
        "--lease-minutes",
        type=int,
        default=DEFAULT_LEASE_MINUTES,
        help=(
            "Lease duration in minutes when --lease is specified "
            f"(default: {DEFAULT_LEASE_MINUTES})"
        ),
    )
    parser.add_argument(
        "--keep-lease",
        action="store_true",
        help=(
            "Keep acquired leases after deployment succeeds (requires --lease)"
        ),
    )

    args = parser.parse_args()

    if args.keep_lease and not args.lease:
        parser.error("--keep-lease requires --lease")
    if args.lease_minutes <= 0:
        parser.error("--lease-minutes must be positive")

    remote_image = None
    if args.pull:
        remote_image = f"{DEFAULT_REGISTRY_IMAGE}:{args.tag}"

    if args.lease:
        with _lease_satlab_dagwoods(
            args.hostname,
            lease_minutes=args.lease_minutes,
            keep_lease=args.keep_lease,
        ):
            return deploy_remote(args.hostname, remote_image)

    return deploy_remote(args.hostname, remote_image)


if __name__ == "__main__":
    sys.exit(main())
