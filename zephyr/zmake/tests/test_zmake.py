# Copyright 2021 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Do a run of 'zmake build' and check the output"""

import io
import json
import logging
import os
import pathlib
from pathlib import Path
import re
from typing import List, Union
import unittest.mock

# pylint: disable=import-error
import pytest
from testfixtures import LogCapture
from zmake import multiproc
import zmake.__main__ as main
import zmake.build_config
import zmake.jobserver
import zmake.output_packers
import zmake.project
import zmake.signers
import zmake.toolchains
import zmake.zmake as zm


OUR_PATH = os.path.dirname(os.path.realpath(__file__))


class FakeProject:
    """A fake project which requests two builds and does no packing"""

    def __init__(self):
        self.packer = unittest.mock.Mock()
        self.packer.pack_firmware = unittest.mock.Mock(return_value=[])

        self.config = zmake.project.ProjectConfig(
            project_name="fakeproject",
            zephyr_board="fakeboard",
            supported_toolchains=["host/llvm"],
            output_packer=zmake.output_packers.ElfPacker,
            project_dir=pathlib.Path("FakeProjectDir"),
            signer=zmake.signers.NullSigner(),
        )
        self.signer = self.config.signer

    @staticmethod
    def iter_builds():
        """Yield the two builds that zmake normally does"""
        yield "ro", zmake.build_config.BuildConfig()
        yield "rw", zmake.build_config.BuildConfig()

    @staticmethod
    def prune_modules(module_paths):
        """Fake implementation of prune_modules."""
        return module_paths

    @staticmethod
    def find_dts_overlays(_):
        """Fake implementation of find_dts_overlays."""
        return zmake.build_config.BuildConfig()

    @staticmethod
    def find_kconfig_overlays(_):
        """Fake implementation of find_kconfig_overlays."""
        return zmake.build_config.BuildConfig()

    @staticmethod
    def get_toolchain(
        module_paths,
        override=None,
        preferred_toolchain=None,  # pylint: disable=unused-argument
    ):
        """Fake implementation of get_toolchain."""
        return zmake.toolchains.GenericToolchain(
            override or "foo",
            modules=module_paths,
        )


class FakeJobserver(zmake.jobserver.GNUMakeJobServer):
    """A fake jobserver which just runs 'cat' on the provided files"""

    def __init__(self, fnames):
        """Start up a jobserver with two jobs

        Args:
            fnames: Dict of regexp to filename. If the regexp matches the
            command, then the filename will be returned as the output.
        """
        super().__init__(jobs=2)
        self.fnames = fnames

    def get_job(self):
        """Fake implementation of get_job(), which returns a real JobHandle()"""
        return zmake.jobserver.JobHandle(unittest.mock.Mock())

    def popen(
        self, argv: List[Union[str, pathlib.PosixPath]], env=None, **kwargs
    ):
        """Ignores the provided command and just runs 'cat' instead"""
        # Convert to a list of strings
        cmd: List[str] = [
            isinstance(c, pathlib.PosixPath) and c.as_posix() or c for c in argv
        ]  # type: ignore
        for pattern, filename in self.fnames.items():
            if pattern.match(" ".join(cmd)):
                new_cmd = ["cat", filename]
                break
        else:
            raise ValueError(f'No pattern matched "{" ".join(cmd)}"')
        return super().popen(new_cmd, env=env, **kwargs)

    def env(self):
        """Runs test commands with an empty environment for simpler logs."""
        return {}


def get_test_filepath(suffix):
    """Get the filepath for a particular test file

    Args:
        suffix: Suffix of the file to read, e.g. 'ro' or 'ro_INFO'

    Returns:
        Full path to the test file
    """
    return os.path.join(OUR_PATH, "files", f"sample_{suffix}.txt")


def do_test_with_log_level(zmake_factory_from_dir, log_level, fnames=None):
    """Test filtering using a particular log level

    Args:
        log_level: Level to use
        use_configure: Run the 'configure' subcommand instead of 'build'
        fnames: Dict of regexp to filename. If the regexp matches the
            command, then the filename will be returned as the output.
            (None to use default ro/rw output)

    Returns:
        - List of log strings obtained from the run
    """
    if fnames is None:
        fnames = {
            re.compile(r".*build-ro"): get_test_filepath("ro"),
            re.compile(r".*build-rw"): get_test_filepath("rw"),
        }

    zmk = zmake_factory_from_dir(jobserver=FakeJobserver(fnames))
    multiproc.LogWriter.set_job_name_logging(True)
    with LogCapture(level=log_level) as cap:
        with unittest.mock.patch(
            "zmake.version.get_version_string", return_value="123"
        ), unittest.mock.patch.object(
            zmake.project,
            "find_projects",
            return_value={"fakeproject": FakeProject()},
        ), unittest.mock.patch(
            "zmake.version.write_version_header", autospec=True
        ):
            zmk.build(
                ["fakeproject"],
                clobber=True,
            )
        multiproc.LogWriter.wait_for_log_end()

    recs = [rec.getMessage() for rec in cap.records]
    return recs


class TestFilters:
    """Test filtering of stdout and stderr"""

    @staticmethod
    def test_filter_normal(zmake_factory_from_dir):
        """Test filtering of a normal build (with no errors)"""
        recs = do_test_with_log_level(zmake_factory_from_dir, logging.ERROR)
        assert not recs

    @staticmethod
    def test_filter_info(zmake_factory_from_dir, tmp_path, monkeypatch):
        """Test what appears on the INFO level"""
        monkeypatch.setattr(
            os, "environ", {"TOOL_PATH_ninja": "/usr/bin/ninja"}
        )
        recs = do_test_with_log_level(zmake_factory_from_dir, logging.INFO)
        # TODO: Remove sets and figure out how to check the lines are in the
        # right order.
        expected = {
            "[fakeproject:rw] Configuring.",
            "[fakeproject:ro] Configuring.",
            f"[fakeproject] Building in {tmp_path}/ec/build/zephyr/fakeproject.",
            "[fakeproject:ro] Building: /usr/bin/ninja -C "
            f"{tmp_path / 'ec/build/zephyr/fakeproject/build'}-ro",
            "[fakeproject:rw] Building: /usr/bin/ninja -C "
            f"{tmp_path / 'ec/build/zephyr/fakeproject/build'}-rw",
        }
        for suffix in ["ro", "rw"]:
            with open(
                get_test_filepath(f"{suffix}_INFO"), encoding="utf-8"
            ) as file:
                for line in file:
                    expected.add(f"[fakeproject:{suffix}] {line.strip()}")
        # This produces an easy-to-read diff if there is a difference
        assert expected == set(recs)

    @staticmethod
    def test_filter_devicetree_error(zmake_factory_from_dir):
        """Test that devicetree errors appear"""
        recs = do_test_with_log_level(
            zmake_factory_from_dir,
            logging.ERROR,
            {re.compile(r".*"): get_test_filepath("err")},
        )

        dt_errs = [rec for rec in recs if "adc" in rec]
        assert dt_errs
        assert (
            "devicetree error: 'adc' is marked as required" in list(dt_errs)[0]
        )


@pytest.mark.parametrize(
    [
        "all_project_names",
        "project_name_args",
        "fmt",
        "search_dir",
        "expected_output",
    ],
    [
        (
            ["link", "samus"],
            [],
            "{config.project_name}\n",
            None,
            "link\nsamus\n",
        ),
        (
            ["link", "samus"],
            [],
            "{config.project_name}\n",
            pathlib.Path("/foo/bar"),
            "link\nsamus\n",
        ),
        (
            [],
            [],
            "{config.project_name}\n",
            None,
            "",
        ),
        (
            ["link"],
            [],
            "",
            None,
            "",
        ),
        (
            ["link"],
            [],
            "{config.zephyr_board}\n",
            None,
            "some_board\n",
        ),
        (
            ["link"],
            [],
            "{config.project_name} {config.zephyr_board}\n",
            None,
            "link some_board\n",
        ),
        (
            ["proj1", "proj2", "proj3", "other_proj"],
            ["proj1", "proj2"],
            "{config.project_name}\n",
            None,
            "proj1\nproj2\n",
        ),
        (
            ["proj1", "proj2", "proj3", "other_proj"],
            ["proj*"],
            "{config.project_name}\n",
            None,
            "proj1\nproj2\nproj3\n",
        ),
    ],
)
def test_list_projects(
    all_project_names,
    project_name_args,
    fmt,
    search_dir,
    expected_output,
    capsys,
    zmake_factory_from_dir,
):
    """Test listing projects with default directory."""
    fake_projects = {
        name: zmake.project.Project(
            zmake.project.ProjectConfig(
                project_name=name,
                zephyr_board="some_board",
                supported_toolchains=["coreboot-sdk"],
                output_packer=zmake.output_packers.RawBinPacker,
            )
        )
        for name in all_project_names
    }

    zmk = zmake_factory_from_dir(
        projects_dirs=[search_dir] if search_dir else None
    )
    with unittest.mock.patch(
        "zmake.project.find_projects",
        autospec=True,
        return_value=fake_projects,
    ):
        zmk.list_projects(fmt=fmt, project_names=project_name_args)

    captured = capsys.readouterr()
    assert captured.out == expected_output


def test_find_projects(zmake_factory_from_dir):
    """Test searching projects using specific names and wildcard expressions"""

    fake_names_and_dirs = (
        # (Project name, project directory)
        ("project1", "root/program_a/"),
        ("project2", "root/program_a/"),
        ("project", "root/program_a/"),
        ("some_project", "root/program_b/"),
        ("prj", "root/program_b/"),
    )

    fake_projects = {
        name: zmake.project.Project(
            zmake.project.ProjectConfig(
                project_name=name,
                project_dir=Path(dir),
                zephyr_board="some_board",
                supported_toolchains=["coreboot-sdk"],
                output_packer=zmake.output_packers.RawBinPacker,
            )
        )
        for name, dir in fake_names_and_dirs
    }
    # Add this filtered project separately, since it's not in fake_names_and_dirs
    # it should not be a part of the expected list when passing
    # select_all_projects=True
    fake_projects["filtered_project"] = zmake.project.Project(
        zmake.project.ProjectConfig(
            project_name="filtered_project",
            project_dir=Path("root/program_c/"),
            zephyr_board="some_board",
            supported_toolchains=["coreboot-sdk"],
            output_packer=zmake.output_packers.RawBinPacker,
            skip_build_all=True,
        )
    )

    zmk = zmake_factory_from_dir()

    # pylint: disable=W0212
    with unittest.mock.patch(
        "zmake.project.find_projects",
        autospec=True,
        return_value=fake_projects,
    ):
        # Select all projects
        assert {
            p.config.project_name
            for p in zmk._resolve_projects([], select_all_projects=True)
        } == {name for name, _ in fake_names_and_dirs}

        # Select single project
        assert {
            p.config.project_name
            for p in zmk._resolve_projects(["some_project"])
        } == {"some_project"}

        # Select multiple projects
        assert {
            p.config.project_name
            for p in zmk._resolve_projects(["some_project", "project"])
        } == {"some_project", "project"}

        # Wildcard searches
        assert {
            p.config.project_name for p in zmk._resolve_projects(["project*"])
        } == {"project", "project1", "project2"}

        assert {
            p.config.project_name for p in zmk._resolve_projects(["project?"])
        } == {"project1", "project2"}

        assert {
            p.config.project_name for p in zmk._resolve_projects(["p*r*j*"])
        } == {"project1", "project2", "project", "prj"}

        # Mixture of wildcard and specific projects
        assert {
            p.config.project_name
            for p in zmk._resolve_projects(["project*", "some_project"])
        } == {"project1", "project2", "project", "some_project"}

        # Select by program name
        assert {
            p.config.project_name for p in zmk._resolve_projects(["%program_a"])
        } == {"project1", "project2", "project"}

        assert {
            p.config.project_name
            for p in zmk._resolve_projects(["%program_a", "some_project"])
        } == {"project1", "project2", "project", "some_project"}

        assert {
            p.config.project_name for p in zmk._resolve_projects(["%program*"])
        } == {
            "filtered_project",
            "project1",
            "project2",
            "project",
            "some_project",
            "prj",
        }

        # Invalid project names, program names, or wildcard strings
        with pytest.raises(KeyError):
            zmk._resolve_projects(["invalid"])

        with pytest.raises(KeyError):
            zmk._resolve_projects(["bad_wildcard*"])

        with pytest.raises(KeyError):
            zmk._resolve_projects(["invalid", "bad_wildcard*"])

        with pytest.raises(KeyError):
            zmk._resolve_projects(["%invalid"])
    # pylint: enable=W0212


def test_failed_builds_sorting(monkeypatch):
    """Test that failed projects are sorted alphabetically when logged."""
    monkeypatch.delenv("MAKEFLAGS", raising=False)
    monkeypatch.setenv("ZMAKE_WORKSPACE_PREPARED", "1")
    # Mock maybe_reexec and find_toolchains to do nothing
    monkeypatch.setattr(main, "maybe_reexec", lambda argv: None)
    monkeypatch.setattr(main, "find_toolchains", lambda: None)

    # Mock the Zmake class constructor
    mock_zmake = unittest.mock.Mock()
    mock_zmake.cmp_failed_projects = {
        "binary": ["zebra", "apple", "monkey"],
        "config": ["cat", "dog", "bear"],
    }
    mock_zmake.failed_projects = [
        "zebra",
        "apple",
        "monkey",
        "cat",
        "dog",
        "bear",
    ]
    mock_zmake.executor.wait.return_value = 0

    # Mock call_with_namespace to return mock_zmake when building Zmake,
    # or return 0 when calling subcommands.
    def mock_call_with_namespace(func, _namespace, **_kwargs):
        if func == zm.Zmake:
            return mock_zmake
        return 0

    monkeypatch.setattr(main, "call_with_namespace", mock_call_with_namespace)

    # Capture logs
    with LogCapture(level=logging.ERROR) as cap:
        main.main(argv=["build", "-a"])

    recs = [rec.getMessage() for rec in cap.records]
    assert recs == [
        "Failed projects by diff in binary: apple, monkey, zebra",
        "Failed projects by diff in config: bear, cat, dog",
        "All failed projects: apple bear cat dog monkey zebra",
    ]


def test_configure_default_build_dir(
    zmake_factory_from_dir, tmp_path, monkeypatch
):
    """Test configure defaults to get_default_build_dir and sets USER_CACHE_DIR."""
    build_dir = tmp_path / "custom_build"
    monkeypatch.setattr(zm.util, "get_default_build_dir", lambda _: build_dir)
    do_test_with_log_level(zmake_factory_from_dir, logging.ERROR)

    cfg = json.loads(
        (build_dir / "fakeproject/cfg-ro.json").read_text(encoding="utf-8")
    )
    assert cfg["cmake_defs"]["USER_CACHE_DIR"] == str(build_dir / "user-cache")


def test_given_switch_labels_when_filtering_lcov_then_zero_hit_labels_dropped(
    tmp_path,
):
    """Verify 0-hit switch case/default label DA lines are dropped."""
    source_file = tmp_path / "sensor.c"
    source_file.write_text(
        "\n".join(
            [
                "void handle(int value) {",
                "\tswitch (value) {",
                "\tcase 1:",
                "\t\tdo_one();",
                "\t\tbreak;",
                "\tcase ':': /* colon char literal */",
                "\tcase 2 ... 4: // range case",
                "\tcase LedColor::BLUE:",
                "\t\tdo_range();",
                "\t\tbreak;",
                "\tcase 5: do_inline(); break;",
                "\tdefault:",
                "\t\tbreak;",
                "\t}",
                "}",
            ]
        )
        + "\n",
        encoding="utf-8",
    )
    raw_lcov = (
        "TN:bandit\n"
        f"SF:{source_file}\n"
        "DA:2,0\n"
        "DA:3,0\n"
        "DA:4,0,abc123\n"
        "DA:6,0,def456\n"
        "DA:7,0\n"
        "DA:8,0\n"
        "DA:9,0\n"
        "DA:11,0\n"
        "DA:12,0\n"
        "DA:13,0\n"
        "LF:10\n"
        "LH:0\n"
        "end_of_record\n"
    )
    output_buffer = io.StringIO()

    zm._filter_lcov_stream(  # pylint: disable=protected-access
        raw_lcov.splitlines(keepends=True), output_buffer
    )

    assert output_buffer.getvalue() == (
        "TN:bandit\n"
        f"SF:{source_file.resolve()}\n"
        "DA:2,0\n"
        "DA:4,0,abc123\n"
        "DA:9,0\n"
        "DA:11,0\n"
        "DA:13,0\n"
        "LF:5\n"
        "LH:0\n"
        "end_of_record\n"
    )


def test_given_nonzero_hit_switch_label_when_filtering_lcov_then_kept(
    tmp_path,
):
    """Verify non-zero-hit switch label DA lines are preserved."""
    source_file = tmp_path / "fallthrough.c"
    source_file.write_text("case FOO:\ndefault:\n\tbreak;\n", encoding="utf-8")
    raw_lcov = (
        f"SF:{source_file}\n"
        "DA:1,3\n"
        "DA:2,0\n"
        "DA:3,3\n"
        "LF:3\n"
        "LH:2\n"
        "end_of_record\n"
    )
    output_buffer = io.StringIO()

    zm._filter_lcov_stream(  # pylint: disable=protected-access
        raw_lcov.splitlines(keepends=True), output_buffer
    )

    assert output_buffer.getvalue() == (
        f"SF:{source_file.resolve()}\n"
        "DA:1,3\n"
        "DA:3,3\n"
        "LF:2\n"
        "LH:2\n"
        "end_of_record\n"
    )


def test_given_missing_source_when_filtering_lcov_then_da_lines_preserved(
    tmp_path,
):
    """Verify DA lines are kept when the SF source file cannot be opened."""
    missing_file = tmp_path / "nonexistent.c"
    raw_lcov = f"SF:{missing_file}\nDA:1,0\nLF:1\nLH:0\nend_of_record\n"
    output_buffer = io.StringIO()

    zm._filter_lcov_stream(  # pylint: disable=protected-access
        raw_lcov.splitlines(keepends=True), output_buffer
    )

    assert output_buffer.getvalue() == (
        f"SF:{missing_file.resolve()}\nDA:1,0\nLF:1\nLH:0\nend_of_record\n"
    )


@pytest.mark.parametrize(
    ("coverage", "expected_preferred_toolchain"),
    [
        (True, "host/llvm"),
        (False, None),
    ],
)
def test_given_coverage_flag_when_configuring_then_passes_preferred_toolchain(
    zmake_factory_from_dir,
    coverage,
    expected_preferred_toolchain,
):
    """Verify Zmake.configure prefers host/llvm only when coverage is enabled."""
    fnames = {
        re.compile(r".*build-ro"): get_test_filepath("ro"),
        re.compile(r".*build-rw"): get_test_filepath("rw"),
    }
    zmk = zmake_factory_from_dir(jobserver=FakeJobserver(fnames))
    fake_project = FakeProject()
    with unittest.mock.patch.object(
        zmake.project,
        "find_projects",
        return_value={"fakeproject": fake_project},
    ), unittest.mock.patch.object(
        fake_project,
        "get_toolchain",
        wraps=fake_project.get_toolchain,
    ) as mock_get_toolchain:
        zmk.configure(["fakeproject"], clobber=True, coverage=coverage)

    mock_get_toolchain.assert_called_once_with(
        zmk.module_paths,
        override=None,
        preferred_toolchain=expected_preferred_toolchain,
    )
