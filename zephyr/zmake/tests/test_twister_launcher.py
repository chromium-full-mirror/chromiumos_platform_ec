# Copyright 2026 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Tests for util/twister_launcher.py workspace preparation integration."""

import contextlib
import importlib.util
import os
import pathlib
import sys
import types
from unittest import mock

# pylint: disable=import-error
import pytest
from zmake.repository_prep import remap_to_shadow
from zmake.repository_prep import RepositoryPrepError


# pylint: enable=import-error


@pytest.fixture(name="twister_env")
def fixture_twister_env(tmp_path, monkeypatch):
    """Load util/twister_launcher.py with mocked checkout, prep, and run."""
    launcher_path = (
        pathlib.Path(__file__).resolve().parents[3] / "util/twister_launcher.py"
    )
    if not launcher_path.exists():
        pytest.skip("util/twister_launcher.py unavailable")

    monkeypatch.setattr(sys, "path", list(sys.path))
    monkeypatch.delenv("ZMAKE_WORKSPACE_PREPARED", raising=False)
    monkeypatch.delenv("ZMAKE_ORIGIN_CHECKOUT", raising=False)

    spec = importlib.util.spec_from_file_location(
        "twister_launcher", launcher_path
    )
    launcher = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(launcher)

    real_co = tmp_path / "cros"
    real_ec = real_co / "src" / "platform" / "ec"
    real_zp = real_co / "src" / "third_party" / "zephyrproject" / "zephyr"
    (real_co / ".repo").mkdir(parents=True)
    (real_ec / "zephyr").mkdir(parents=True)
    real_zp.mkdir(parents=True)

    shadow_co = tmp_path / "shadow"
    shadow_ec = shadow_co / "src" / "platform" / "ec"
    shadow_zp = shadow_co / "src" / "third_party" / "zephyrproject" / "zephyr"
    (shadow_ec / "zephyr").mkdir(parents=True)
    shadow_zp.mkdir(parents=True)

    monkeypatch.setenv("CROS_WORKON_SRCROOT", str(real_co))
    monkeypatch.setenv("ZEPHYR_BASE", str(real_zp))
    monkeypatch.setattr(launcher, "in_cros_sdk", lambda: False)
    monkeypatch.setattr(launcher, "is_tool", lambda _name: False)

    prep_calls = []
    run_calls = []
    symlinks_calls = []
    lcov_calls = []

    @contextlib.contextmanager
    def fake_prep(opts, checkout=None):
        prep_calls.append(
            (opts.no_shadow, opts.zephyr_base, opts.outdir, checkout)
        )
        if opts.no_shadow:
            yield None
            return
        opts.checkout = shadow_co
        if opts.zephyr_base:
            opts.zephyr_base = remap_to_shadow(
                opts.zephyr_base,
                real_co.resolve(),
                shadow_co.resolve(),
                pathlib.Path("src/third_party/zephyrproject/zephyr"),
            )
        env_patch = {
            "ZMAKE_WORKSPACE_PREPARED": "1",
            "CROS_WORKON_SRCROOT": str(shadow_co),
            "ZMAKE_ORIGIN_CHECKOUT": str(real_co),
        }
        with mock.patch.dict(os.environ, env_patch):
            yield shadow_ec

    def fake_run(cmd, env=None, **_kwargs):
        run_calls.append((cmd, env))
        return types.SimpleNamespace(returncode=0)

    monkeypatch.setattr(launcher, "prepared_workspace", fake_prep)
    monkeypatch.setattr(
        launcher, "fix_symlinks", lambda *args: symlinks_calls.append(args)
    )
    monkeypatch.setattr(
        launcher, "fix_lcov_info_paths", lambda *args: lcov_calls.append(args)
    )
    monkeypatch.setattr(launcher.subprocess, "run", fake_run)

    return types.SimpleNamespace(
        launcher=launcher,
        real_co=real_co,
        real_ec=real_ec,
        real_zp=real_zp,
        shadow_co=shadow_co,
        shadow_ec=shadow_ec,
        shadow_zp=shadow_zp,
        prep_calls=prep_calls,
        run_calls=run_calls,
        symlinks_calls=symlinks_calls,
        lcov_calls=lcov_calls,
    )


def test_shadow_workspace_remaps_paths_and_fixes_external_outdir(
    twister_env, tmp_path, monkeypatch
):
    """Test shadow prep remaps external ZEPHYR_BASE, -T, and external outdir."""
    ext_zephyr = tmp_path / "external_zephyr"
    ext_zephyr.mkdir()
    ext_tests = tmp_path / "external_tests"
    ext_tests.mkdir()
    out_dir = tmp_path / "out"
    monkeypatch.setenv("ZEPHYR_BASE", str(ext_zephyr))

    rc = twister_env.launcher.main(
        [
            "-C",
            "-T",
            str(twister_env.real_ec / "zephyr"),
            "-T",
            str(ext_tests),
            "-O",
            str(out_dir),
        ]
    )

    assert rc == 0
    assert twister_env.prep_calls == [
        (False, str(ext_zephyr), str(out_dir), twister_env.real_co)
    ]

    cmd, env = twister_env.run_calls[-1]
    t_roots = [cmd[i + 1] for i, tok in enumerate(cmd) if tok == "-T"]
    assert t_roots == [
        str(twister_env.shadow_ec.resolve() / "zephyr"),
        str(ext_tests),
    ]
    q_idx = cmd.index("--quarantine-list")
    assert cmd[q_idx + 1] == str(
        twister_env.shadow_ec / "util" / "broken_tests.yaml"
    )
    assert env["ZEPHYR_BASE"] == str(twister_env.shadow_zp.resolve())

    expected_fix = (
        out_dir,
        twister_env.shadow_co.resolve(),
        twister_env.real_co.resolve(),
    )
    assert twister_env.symlinks_calls == [expected_fix]
    assert twister_env.lcov_calls == [expected_fix]


def test_nested_shadow_workspace_and_in_shadow_outdir(twister_env, monkeypatch):
    """Test nested shadow run skips prep and fixes in-shadow lcov paths."""
    monkeypatch.setenv("ZMAKE_WORKSPACE_PREPARED", "1")
    monkeypatch.setenv("CROS_WORKON_SRCROOT", str(twister_env.shadow_co))
    monkeypatch.setenv("ZMAKE_ORIGIN_CHECKOUT", str(twister_env.real_co))
    monkeypatch.setenv("ZEPHYR_BASE", str(twister_env.real_zp))
    in_shadow_out = twister_env.shadow_ec / "twister-out"

    rc = twister_env.launcher.main(
        [
            "-C",
            "-T",
            str(twister_env.real_ec / "zephyr"),
            "-O",
            str(in_shadow_out),
        ]
    )

    assert rc == 0
    assert twister_env.prep_calls == []

    cmd, env = twister_env.run_calls[-1]
    assert cmd[cmd.index("-T") + 1] == str(
        twister_env.shadow_ec.resolve() / "zephyr"
    )
    assert env["ZEPHYR_BASE"] == str(twister_env.shadow_zp.resolve())
    assert twister_env.symlinks_calls == []
    assert twister_env.lcov_calls == [
        (
            in_shadow_out,
            twister_env.real_co.resolve(),
            twister_env.shadow_co.resolve(),
        )
    ]


def test_no_shadow_skip_conditions_and_prep_error(
    twister_env, tmp_path, monkeypatch
):
    """Test --no-shadow, skip guards, same-checkout checkouts, and prep errors."""
    out_dir = tmp_path / "out"

    rc = twister_env.launcher.main(["--no-shadow", "-O", str(out_dir)])
    assert rc == 0
    assert twister_env.prep_calls[-1][0] is True
    assert "--no-shadow" not in twister_env.run_calls[-1][0]

    prep_count_before = len(twister_env.prep_calls)
    assert twister_env.launcher.main(["--help"]) == 0
    (twister_env.real_co / "src" / ".workspace_prepared").touch()
    assert twister_env.launcher.main(["-O", str(out_dir)]) == 0
    assert len(twister_env.prep_calls) == prep_count_before

    monkeypatch.setenv("CROS_WORKON_SRCROOT", str(twister_env.real_co))
    monkeypatch.setenv("ZMAKE_ORIGIN_CHECKOUT", str(twister_env.real_co))
    assert twister_env.launcher.find_shadow_checkouts() == (None, None)

    monkeypatch.delenv("ZMAKE_ORIGIN_CHECKOUT", raising=False)
    (twister_env.real_co / "src" / ".workspace_prepared").unlink()
    monkeypatch.setattr(
        twister_env.launcher,
        "prepared_workspace",
        mock.Mock(side_effect=RepositoryPrepError("prep failed")),
    )
    assert twister_env.launcher.main(["-O", str(out_dir)]) == 1
