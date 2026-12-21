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
    monkeypatch.delenv("EXTRA_ZEPHYR_MODULES", raising=False)
    monkeypatch.delenv("ZEPHYR_EXTRA_MODULES", raising=False)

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


def _create_zephyr_module(
    module_directory: pathlib.Path,
    *,
    metadata_filename: str = "module.yml",
    use_cmake_kconfig: bool = False,
) -> pathlib.Path:
    """Creates a minimal valid Zephyr module layout under module_directory.

    Args:
        module_directory: Root directory for the fake Zephyr module.
        metadata_filename: Module metadata filename under zephyr/.
        use_cmake_kconfig: When True, creates zephyr/CMakeLists.txt and
            zephyr/Kconfig instead of module metadata YAML.

    Returns:
        The created module_directory path.
    """
    zephyr_directory = module_directory / "zephyr"
    zephyr_directory.mkdir(parents=True, exist_ok=True)
    if use_cmake_kconfig:
        (zephyr_directory / "CMakeLists.txt").touch()
        (zephyr_directory / "Kconfig").touch()
    else:
        (zephyr_directory / metadata_filename).write_text(
            "name: test\n", encoding="utf-8"
        )
    return module_directory


def test_given_modules_when_run_twister_then_exports_valid_extra_modules(
    twister_env: types.SimpleNamespace,
    tmp_path: pathlib.Path,
) -> None:
    """Exports only valid Zephyr modules in EXTRA_ZEPHYR_MODULES."""
    modules_root = (
        twister_env.shadow_co
        / "src"
        / "third_party"
        / "zephyrproject"
        / "modules"
    )
    cmsis_directory = _create_zephyr_module(
        modules_root / "hal" / "cmsis_6", metadata_filename="module.yaml"
    )
    picolibc_directory = _create_zephyr_module(
        modules_root / "lib" / "picolibc"
    )
    empty_stub_directory = modules_root / "hal" / "stm32"
    empty_stub_directory.mkdir(parents=True)
    partial_metadata_directory = modules_root / "hal" / "intel"
    (partial_metadata_directory / "zephyr").mkdir(parents=True)
    (partial_metadata_directory / "zephyr" / "CMakeLists.txt").touch()
    cmake_module_directory = _create_zephyr_module(
        modules_root / "lib" / "nanopb",
        use_cmake_kconfig=True,
    )
    _create_zephyr_module(twister_env.shadow_ec)
    output_directory = tmp_path / "out"

    return_code = twister_env.launcher.main(["-O", str(output_directory)])

    assert return_code == 0
    command, environment = twister_env.run_calls[-1]
    expected_cmake_modules = [
        str(cmsis_directory.resolve()),
        str(picolibc_directory.resolve()),
        str(empty_stub_directory.resolve()),
        str(partial_metadata_directory.resolve()),
        str(cmake_module_directory.resolve()),
        str(twister_env.shadow_ec),
        str(twister_env.shadow_co / "src" / "third_party" / "pigweed"),
    ]
    assert f"-x=ZEPHYR_MODULES={';'.join(expected_cmake_modules)}" in command
    assert "--board-root" not in command
    assert environment["EXTRA_ZEPHYR_MODULES"].split(";") == [
        str(cmsis_directory.resolve()),
        str(picolibc_directory.resolve()),
        str(cmake_module_directory.resolve()),
        str(twister_env.shadow_ec),
    ]
    assert "ZEPHYR_EXTRA_MODULES" not in environment


def test_given_caller_modules_when_shadow_run_then_merges_and_deduplicates(
    twister_env: types.SimpleNamespace,
    tmp_path: pathlib.Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    """Merges caller module variables, remaps shadow paths, and deduplicates."""
    _create_zephyr_module(twister_env.shadow_ec)
    remapped_module_origin = (
        twister_env.real_co / "src" / "third_party" / "remapped_module"
    )
    remapped_module_origin.mkdir(parents=True)
    remapped_module_shadow = (
        twister_env.shadow_co / "src" / "third_party" / "remapped_module"
    )
    remapped_module_shadow.mkdir(parents=True)
    origin_only_module = (
        twister_env.real_co / "src" / "third_party" / "origin_only_module"
    )
    origin_only_module.mkdir(parents=True)
    custom_module = tmp_path / "custom_module"
    custom_module.mkdir()
    custom_symlink = tmp_path / "custom_module_link"
    custom_symlink.symlink_to(custom_module)
    relative_module = tmp_path / "relative_module"
    relative_module.mkdir()
    output_directory = tmp_path / "out"

    monkeypatch.chdir(tmp_path)
    monkeypatch.setenv(
        "EXTRA_ZEPHYR_MODULES",
        ";".join(
            [
                "",
                "   ",
                str(twister_env.real_ec),
                str(remapped_module_origin),
                str(origin_only_module),
                "relative_module",
            ]
        ),
    )
    monkeypatch.setenv(
        "ZEPHYR_EXTRA_MODULES",
        f";{custom_module};{custom_symlink};",
    )

    return_code = twister_env.launcher.main(["-O", str(output_directory)])

    assert return_code == 0
    _, environment = twister_env.run_calls[-1]
    assert "ZEPHYR_EXTRA_MODULES" not in environment
    assert environment["EXTRA_ZEPHYR_MODULES"].split(";") == [
        str(twister_env.shadow_ec),
        str(remapped_module_shadow.resolve()),
        str(origin_only_module),
        str(relative_module.resolve()),
        str(custom_module),
    ]


def test_given_no_valid_modules_when_no_shadow_then_exports_empty_string(
    twister_env: types.SimpleNamespace,
    tmp_path: pathlib.Path,
) -> None:
    """Exports an empty EXTRA_ZEPHYR_MODULES when no valid modules exist."""
    output_directory = tmp_path / "out"

    return_code = twister_env.launcher.main(
        ["--no-shadow", "-O", str(output_directory)]
    )

    assert return_code == 0
    _, environment = twister_env.run_calls[-1]
    assert environment["EXTRA_ZEPHYR_MODULES"] == ""
    assert "ZEPHYR_EXTRA_MODULES" not in environment
