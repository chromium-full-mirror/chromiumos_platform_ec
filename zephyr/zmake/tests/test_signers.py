# Copyright 2023 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Tests for signers."""

import logging
from pathlib import Path
import subprocess
from unittest import mock

# pylint: disable=import-error
import pytest
from zmake import multiproc
from zmake import signers
from zmake import util


def test_null_signer(tmp_path):
    """Test NullSigner yields all files unchanged."""
    signer = signers.NullSigner()

    packer_output = [
        (Path("a"), "ec.bin"),
        (Path("b"), "zephyr.ro.elf"),
        (Path("c"), "zephyr.rw.elf"),
    ]

    signed = list(signer.sign(packer_output, tmp_path, None))
    assert signed == packer_output


@mock.patch.object(signers.RwsigSigner, "_run_futility")
def test_rwsig_sign(mock_futility, tmpdir):
    """Test rwsig signing.

    We can't call futility here, so this test only verifies the
    number of bytes to sign is good.
    """

    signer = signers.RwsigSigner(Path())

    # fake files: 1000 bytes EC_RW and 100 bytes signature
    with open(tmpdir / "ec_rw", "wb") as ec_rw:
        ec_rw.write(b"\0" * 1000)
    with open(tmpdir / "ec.sig", "wb") as sig:
        sig.write(b"\0" * 100)

    packer_output = [
        (Path("a"), "ec.bin"),
        (Path("b"), "zephyr.ro.elf"),
        (Path("c"), "zephyr.rw.elf"),
    ]

    signed = list(signer.sign(packer_output, tmpdir, None))

    mock_futility.assert_any_call(
        ["sign", "--type", "rwsig", "--data_size", "900"] + [mock.ANY] * 4,
        mock.ANY,
        mock.ANY,
    )

    # expect only path to ec.bin changed.
    assert signed[0][1] == "ec.bin"
    assert signed[1][1] == "key.vbprik2"
    assert signed[2] == (Path("b"), "zephyr.ro.elf")
    assert signed[3] == (Path("c"), "zephyr.rw.elf")


@mock.patch.object(signers.RochksumSigner, "_run_futility")
def test_rochksum_sign(mock_futility, tmp_path):
    """Test rochksum signing uses a single futility call with an output file."""

    signer = signers.RochksumSigner()

    packer_output = [
        (Path("a"), "ec.bin"),
        (Path("b"), "zephyr.ro.elf"),
        (Path("c"), "zephyr.rw.elf"),
    ]

    signed = list(signer.sign(packer_output, tmp_path, None))

    mock_futility.assert_called_once_with(
        [
            "sign",
            "--type",
            "ro_chksum",
            Path("a"),
            tmp_path / "ec-rochksum.bin",
        ],
        tmp_path,
        None,
    )

    # Expect only path to ec.bin changed, leaving input binary intact.
    assert signed == [
        (tmp_path / "ec-rochksum.bin", "ec.bin"),
        (Path("b"), "zephyr.ro.elf"),
        (Path("c"), "zephyr.rw.elf"),
    ]


@mock.patch.object(signers.BaseSigner, "_run_futility")
def test_chained_rwsig_and_rochksum(mock_futility, tmp_path):
    """Test chaining RwsigSigner followed by RochksumSigner."""
    (tmp_path / "ec_rw").write_bytes(b"\0" * 1000)
    (tmp_path / "ec.sig").write_bytes(b"\0" * 100)

    files = [
        (Path("a"), "ec.bin"),
        (Path("b"), "zephyr.ro.elf"),
        (Path("c"), "zephyr.rw.elf"),
    ]

    for signer in [
        signers.RwsigSigner(Path("dev_key.pem")),
        signers.RochksumSigner(),
    ]:
        files = signer.sign(files, tmp_path, None)

    signed = list(files)

    assert mock_futility.call_args_list[-1] == mock.call(
        [
            "sign",
            "--type",
            "ro_chksum",
            tmp_path / "ec-signed.bin",
            tmp_path / "ec-rochksum.bin",
        ],
        tmp_path,
        None,
    )
    assert signed == [
        (tmp_path / "ec-rochksum.bin", "ec.bin"),
        (tmp_path / "key.vbprik2", "key.vbprik2"),
        (Path("b"), "zephyr.ro.elf"),
        (Path("c"), "zephyr.rw.elf"),
    ]


@mock.patch.object(multiproc.LogWriter, "log_output")
@mock.patch.object(
    util, "get_tool_path", return_value=Path("/usr/bin/futility")
)
def test_run_futility_success(_mock_tool, mock_log_output, tmp_path):
    """Test BaseSigner._run_futility succeeds on zero exit status."""
    proc = mock.Mock(returncode=0, stdout=mock.Mock(), stderr=mock.Mock())
    jobclient = mock.Mock()
    jobclient.popen.return_value = proc

    signer = signers.RochksumSigner()
    signed = list(signer.sign([(Path("a"), "ec.bin")], tmp_path, jobclient))

    expected_cmd = [
        Path("/usr/bin/futility"),
        "sign",
        "--type",
        "ro_chksum",
        Path("a"),
        tmp_path / "ec-rochksum.bin",
    ]
    jobclient.popen.assert_called_once_with(
        expected_cmd,
        cwd=tmp_path,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        encoding="utf-8",
    )
    assert mock_log_output.call_args_list == [
        mock.call(signer.logger, logging.DEBUG, proc.stdout),
        mock.call(signer.logger, logging.ERROR, proc.stderr),
    ]
    proc.wait.assert_called_once_with(timeout=60)
    assert signed == [(tmp_path / "ec-rochksum.bin", "ec.bin")]


@mock.patch.object(multiproc.LogWriter, "log_output")
@mock.patch.object(
    util, "get_tool_path", return_value=Path("/usr/bin/futility")
)
def test_run_futility_nonzero_exit(_mock_tool, _mock_log_output, tmp_path):
    """Test BaseSigner._run_futility raises CalledProcessError on failure."""
    proc = mock.Mock(
        returncode=1,
        args=["/usr/bin/futility", "sign"],
        stdout=mock.Mock(),
        stderr=mock.Mock(),
    )
    jobclient = mock.Mock()
    jobclient.popen.return_value = proc

    signer = signers.RochksumSigner()
    with pytest.raises(subprocess.CalledProcessError) as exc_info:
        list(signer.sign([(Path("a"), "ec.bin")], tmp_path, jobclient))

    assert exc_info.value.returncode == 1


@mock.patch.object(multiproc.LogWriter, "log_output")
@mock.patch.object(
    util, "get_tool_path", return_value=Path("/usr/bin/futility")
)
def test_run_futility_timeout(_mock_tool, _mock_log_output, tmp_path):
    """Test BaseSigner._run_futility kills and reaps process on timeout."""
    proc = mock.Mock(returncode=0, stdout=mock.Mock(), stderr=mock.Mock())
    proc.wait.side_effect = [
        subprocess.TimeoutExpired(cmd=["/usr/bin/futility"], timeout=60),
        0,
    ]
    jobclient = mock.Mock()
    jobclient.popen.return_value = proc

    signer = signers.RochksumSigner()
    with pytest.raises(subprocess.TimeoutExpired):
        list(signer.sign([(Path("a"), "ec.bin")], tmp_path, jobclient))

    proc.kill.assert_called_once_with()
    assert proc.wait.call_args_list == [mock.call(timeout=60), mock.call()]
