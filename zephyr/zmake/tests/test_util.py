# Copyright 2021 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Tests for zmake util."""

import pathlib
import tempfile

# pylint:disable=import-error
import hypothesis
import hypothesis.strategies as st
import pytest
from zmake import util


# Strategies for use with hypothesis
version_integers = st.integers(min_value=0)
version_tuples = st.tuples(version_integers, version_integers, version_integers)


@hypothesis.given(version_tuples)
@hypothesis.settings(deadline=60000)
def test_read_zephyr_version(version_tuple):
    """Test reading the zephyr version."""
    with tempfile.TemporaryDirectory() as zephyr_base:
        with open(
            pathlib.Path(zephyr_base) / "VERSION", "w", encoding="utf-8"
        ) as file:
            for name, value in zip(
                ("VERSION_MAJOR", "VERSION_MINOR", "PATCHLEVEL"), version_tuple
            ):
                file.write(f"{name} = {value}\n")

        assert util.read_zephyr_version(zephyr_base) == version_tuple


@hypothesis.given(st.integers())
@hypothesis.settings(deadline=60000)
def test_read_kconfig_autoconf_value(value):
    """Test reading the kconfig autoconf."""
    with tempfile.TemporaryDirectory() as temp_dir:
        path = pathlib.Path(temp_dir)
        with open(path / "autoconf.h", "w", encoding="utf-8") as file:
            file.write(f"#define TEST {value}")
        read_value = util.read_kconfig_autoconf_value(path, "TEST")
        assert int(read_value) == value


@pytest.mark.parametrize(
    ["input_str", "expected_result"],
    [
        ("", '""'),
        ("TROGDOR ABC-123", '"TROGDOR ABC-123"'),
        ("hello world", '"hello world"'),
        ("hello\nworld", r'"hello\nworld"'),
        ('hello"world', r'"hello\"world"'),
        ("hello\\world", '"hello\\\\world"'),
    ],
)
def test_c_str(input_str, expected_result):
    """Test the util.c_str function."""
    assert util.c_str(input_str) == expected_result


@pytest.mark.parametrize(
    ["marker", "is_dir"],
    [
        (".repo", True),
        (".supermanifest", False),
    ],
)
def test_locate_cros_checkout(tmp_path, monkeypatch, marker, is_dir):
    """Test locate_cros_checkout with .repo and .supermanifest checkouts."""
    subdir = tmp_path / "src" / "platform" / "ec"
    subdir.mkdir(parents=True)
    if is_dir:
        (tmp_path / marker).mkdir()
    else:
        (tmp_path / marker).touch()

    monkeypatch.delenv("CROS_WORKON_SRCROOT", raising=False)
    monkeypatch.chdir(subdir)

    assert util.locate_cros_checkout() == tmp_path.resolve()


def test_locate_cros_checkout_from_file(tmp_path, monkeypatch):
    """Test locate_cros_checkout falls back to __file__ parents."""
    checkout = tmp_path / "cros"
    (checkout / ".repo").mkdir(parents=True)

    monkeypatch.delenv("CROS_WORKON_SRCROOT", raising=False)
    monkeypatch.chdir(tmp_path)
    monkeypatch.setattr(util, "__file__", str(checkout / "ec/util.py"))

    assert util.locate_cros_checkout() == checkout


def test_get_default_build_dir(tmp_path):
    """Test get_default_build_dir returns <ec_dir>/build/zephyr."""
    ec_dir = tmp_path / "src/platform/ec"
    expected = tmp_path / "src/platform/ec/build/zephyr"
    assert util.get_default_build_dir(ec_dir) == expected
    assert util.get_default_build_dir(str(ec_dir)) == expected


def test_get_default_build_dir_citc(tmp_path, monkeypatch):
    """Test get_default_build_dir in a CitC checkout outside the chroot."""
    id_file = tmp_path / "citc/.citc/workspace_id"
    id_file.parent.mkdir(parents=True)
    id_file.write_text("user/123\n", encoding="utf-8")
    ec_dir = tmp_path / "citc/src/platform/ec"
    out_rel = "cros/cog/workspaces/user/123/out/build/zephyr"

    monkeypatch.setenv("XDG_STATE_HOME", str(tmp_path / "xdg"))
    assert util.get_default_build_dir(ec_dir) == tmp_path / "xdg" / out_rel

    monkeypatch.delenv("XDG_STATE_HOME")
    monkeypatch.setenv("HOME", str(tmp_path))
    assert util.get_default_build_dir(ec_dir) == (
        tmp_path / ".local/state" / out_rel
    )


@pytest.mark.parametrize(
    ("workspace_id", "ec_dir", "expected"),
    (
        ("user/123", "/mnt/host/source/src/platform/ec", "/build/zephyr"),
        (
            None,
            "/mnt/host/source/src/platform/ec",
            "/mnt/host/source/src/platform/ec/build/zephyr",
        ),
        (
            "user/123",
            "/tmp/shadow/src/platform/ec",
            "/tmp/shadow/src/platform/ec/build/zephyr",
        ),
    ),
)
def test_get_default_build_dir_chroot(
    monkeypatch, workspace_id, ec_dir, expected
):
    """Test get_default_build_dir inside the chroot."""
    monkeypatch.delenv("CROS_COG_WORKSPACE_ID", raising=False)
    if workspace_id:
        monkeypatch.setenv("CROS_COG_WORKSPACE_ID", workspace_id)

    assert util.get_default_build_dir(ec_dir) == pathlib.Path(expected)
