"""
The copyright year check of the lint workflow (scripts/ci/check_copyright.py):
the files a change touches must name the year of the change in their
ArangoDB copyright line.

Run from the .circleci directory: python -m pytest tests_unit/test_check_copyright.py
"""

import os
import re
import subprocess
import sys
from pathlib import Path

import pytest
import yaml

CIRCLECI = Path(__file__).parent.parent
ROOT = CIRCLECI.parent
SCRIPT = ROOT / "scripts" / "ci" / "check_copyright.py"
sys.path.insert(0, str(SCRIPT.parent))

import check_copyright as cc  # noqa: E402

HEADER = (
    "////////////////////////////////////////////////////////////////////////////////\n"
    "/// DISCLAIMER\n"
    "///\n"
    "/// Copyright {years} ArangoDB GmbH, Cologne, Germany\n"
    "/// Copyright 2004-2014 triAGENS GmbH, Cologne, Germany\n"
    "///\n"
    "////////////////////////////////////////////////////////////////////////////////\n"
)


@pytest.mark.parametrize("years, wrong", [("2014-2026", False), ("2026", False), ("2014-2024", True), ("2021", True)])
def test_findings(years, wrong):
    found = cc.findings(HEADER.format(years=years).encode(), 2026)
    assert bool(found) == wrong
    if wrong:
        assert [(number, last) for number, _, last in found] == [(4, int(years[-4:]))]


@pytest.mark.parametrize(
    "line",
    [
        "Copyright© 2017-2024 ArangoDB GmbH. All rights reserved.",
        "// Copyright 2014-2024, ArangoDB GmbH",
        "// / Copyright 2025 ArangoDB Hyderabad, India",
        "# Copyright (c) 2014-2024 ArangoDB GmbH",
    ],
)
def test_variants(line):
    assert cc.findings(line.encode(), 2026)


def test_other_holders_and_lines_past_the_header():
    assert not cc.findings(b"// Copyright 2005, Google Inc.\n/// Copyright 2004-2014 triAGENS GmbH\n", 2026)
    assert not cc.findings(b"\n" * 30 + b"Copyright 2014-2024 ArangoDB GmbH\n", 2026)


@pytest.mark.parametrize(
    "before, after",
    [
        ("Copyright 2014-2024 ArangoDB GmbH, Cologne", "Copyright 2014-2026 ArangoDB GmbH, Cologne"),
        ("Copyright 2021 ArangoDB GmbH", "Copyright 2021-2026 ArangoDB GmbH"),
        ("Copyright 2026 ArangoDB GmbH", "Copyright 2026 ArangoDB GmbH"),
        ("Copyright© 2017-2024 ArangoDB GmbH.", "Copyright© 2017-2026 ArangoDB GmbH."),
        ("Copyright 2014 - 2024, ArangoDB GmbH", "Copyright 2014 - 2026, ArangoDB GmbH"),
    ],
)
def test_fix(before, after):
    content = f"// {before}\n/// Copyright 2004-2014 triAGENS GmbH\nbody\r\n".encode()
    fixed = cc.fix(content, 2026)
    assert fixed == f"// {after}\n/// Copyright 2004-2014 triAGENS GmbH\nbody\r\n".encode()
    assert not cc.findings(fixed, 2026)


@pytest.mark.parametrize(
    "version, bases",
    [("4.0.0-devel\n", ["devel"]), ("3.12.15", ["3.12.15", "3.12"]), ("4.0.0-beta.1", ["4.0.0", "4.0"]),
     ("3.12.14.1", ["3.12.14", "3.12"])],
)
def test_base_candidates(version, bases):
    assert cc.base_candidates(version) == bases


def git(repo, *args, date="2026-06-01T12:00:00+00:00"):
    env = dict(os.environ, GIT_AUTHOR_NAME="t", GIT_AUTHOR_EMAIL="t@example.com", GIT_COMMITTER_NAME="t",
               GIT_COMMITTER_EMAIL="t@example.com", GIT_AUTHOR_DATE=date, GIT_COMMITTER_DATE=date)
    return subprocess.run(["git", "-C", str(repo), *args], check=True, capture_output=True, text=True,
                          env=env).stdout.strip()


def commit(repo, files, date="2026-06-01T12:00:00+00:00"):
    for name, text in files.items():
        path = repo / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")
    git(repo, "add", "-A")
    git(repo, "commit", "-q", "-m", "change", date=date)
    return git(repo, "rev-parse", "HEAD")


def old(name):
    return HEADER.format(years="2014-2025") + f"// {name}\n"


def make_origin(path, files, feature_files):
    """devel with a 2025 commit and two 2026 ones after the feature branched
    off; feature with one 2026 commit."""
    path.mkdir()
    git(path, "init", "-q", "-b", "devel")
    git(path, "config", "uploadpack.allowAnySHA1InWant", "true")
    base = commit(path, files, date="2025-06-01T12:00:00+00:00")
    commit(path, {"lib/b.cpp": old("b") + "// changed on devel only\n"})
    commit(path, {"lib/devel.txt": "devel\n"})
    git(path, "checkout", "-q", "-b", "feature", base)
    return commit(path, feature_files)


@pytest.fixture
def origin(tmp_path):
    files = {"ARANGO-VERSION": "4.0.0-devel\n", "lib/a.cpp": old("a"), "lib/b.cpp": old("b"),
             "3rdParty/x.c": old("x")}
    feature = {"lib/a.cpp": old("a") + "// changed\n", "lib/c.cpp": old("c"), "lib/d.cpp": "// no header\n",
               "3rdParty/x.c": old("x") + "// changed\n"}
    head = make_origin(tmp_path / "origin", files, feature)
    return tmp_path / "origin", head


def check(work, *args):
    return subprocess.run([sys.executable, str(SCRIPT), "--branch", "feature", *args], cwd=work,
                          capture_output=True, text=True)


def reported(result):
    return sorted(set(re.findall(r"^  (\S+):\d+: ", result.stderr, re.M)))


def test_a_clone(tmp_path, origin):
    """Only the files of the feature branch with a header count; 3rdParty and
    what changed on devel meanwhile do not."""
    work = tmp_path / "work"
    subprocess.run(["git", "clone", "-q", "-b", "feature", str(origin[0]), str(work)], check=True)
    result = check(work)
    assert result.returncode == 1, result.stdout + result.stderr
    assert reported(result) == ["lib/a.cpp", "lib/c.cpp"]
    assert "Of the 3 files changed since devel" in result.stderr
    fixed = check(work, "--fix")
    assert fixed.returncode == 0, fixed.stderr
    assert "Copyright 2014-2026 ArangoDB GmbH" in (work / "lib" / "c.cpp").read_text(encoding="utf-8")
    assert check(work).returncode == 0


def test_a_shallow_checkout_as_on_ci(tmp_path, origin):
    """As minimal-checkout leaves it: one commit, fetched by its id."""
    path, head = origin
    work = tmp_path / "work"
    work.mkdir()
    git(work, "init", "-q")
    git(work, "remote", "add", "origin", f"file://{path}")
    git(work, "fetch", "-q", "--depth", "1", "origin", head)
    git(work, "checkout", "-q", head)
    result = check(work)
    assert result.returncode == 1, result.stdout + result.stderr
    assert reported(result) == ["lib/a.cpp", "lib/c.cpp"]


def test_base_branches_are_not_checked(tmp_path, origin):
    work = tmp_path / "work"
    subprocess.run(["git", "clone", "-q", "-b", "devel", str(origin[0]), str(work)], check=True)
    for branch in ("devel", "3.12", "4.0.0"):
        result = subprocess.run([sys.executable, str(SCRIPT), "--branch", branch], cwd=work, capture_output=True,
                                text=True)
        assert result.returncode == 0 and "is a base branch" in result.stdout, result.stderr


def test_enterprise(tmp_path, origin):
    """enterprise/ counts when it is on a branch of its own."""
    work = tmp_path / "work"
    subprocess.run(["git", "clone", "-q", "-b", "feature", str(origin[0]), str(work)], check=True)
    enterprise_origin = tmp_path / "enterprise-origin"
    make_origin(enterprise_origin, {"Enterprise/e.cpp": old("e"), "Enterprise/f.cpp": old("f")},
                {"Enterprise/e.cpp": old("e") + "// changed\n"})
    subprocess.run(["git", "clone", "-q", "-b", "feature", str(enterprise_origin), str(work / "enterprise")],
                   check=True)
    assert reported(check(work)) == ["enterprise/Enterprise/e.cpp", "lib/a.cpp", "lib/c.cpp"]
    git(work / "enterprise", "checkout", "-q", "devel")
    assert reported(check(work)) == ["lib/a.cpp", "lib/c.cpp"]


BASE_CONFIG = yaml.safe_load((CIRCLECI / "base_config.yml").read_text(encoding="utf-8"))


def test_the_lint_workflow_runs_the_check():
    job = BASE_CONFIG["jobs"]["check-copyright"]
    assert job["resource_class"] == "small"
    command = next(s["run"]["command"] for s in job["steps"] if isinstance(s, dict) and "run" in s)
    assert "python3 scripts/ci/check_copyright.py --branch" in command
    lint = BASE_CONFIG["workflows"]["lint"]["jobs"]
    entry = next(e["check-copyright"] for e in lint if isinstance(e, dict) and "check-copyright" in e)
    assert entry["requires"] == ["minimal-checkout"]


def test_the_script_is_in_the_unit_test_checkout():
    """The testing pipeline runs these tests in the sparse checkout of its
    generate-config job."""
    config = (CIRCLECI / "config.yml").read_text(encoding="utf-8")
    sparse = re.search(r"git sparse-checkout set --no-cone ([^\n]*)", config)[1].split()
    assert "/scripts/ci/check_copyright.py" in sparse
    assert re.search(r"mv [^\n]*scripts/ci/check_copyright\.py[^\n]* \.\./scripts/ci/", config)
