"""
The copyright year check of the lint workflow (scripts/ci/check_copyright.py):
every ArangoDB copyright line of the sources must end in the year of the last
commit, on every branch.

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


def header(years):
    return HEADER.format(years=years)


@pytest.mark.parametrize("years, wrong", [("2014-2026", False), ("2026", False), ("2014-2024", True), ("2021", True)])
def test_findings(years, wrong):
    found = cc.findings(header(years).encode(), 2026)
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


def make_repo(path, files, date="2026-06-01T12:00:00+00:00"):
    path.mkdir(parents=True)
    git(path, "init", "-q")
    commit(path, files, date)


def check(work, *args):
    return subprocess.run([sys.executable, str(SCRIPT), *args], cwd=work, capture_output=True, text=True)


def reported(result):
    return sorted(set(re.findall(r"^  (\S+):\d+: ", result.stderr, re.M)))


FILES = {
    "lib/ok.cpp": header("2014-2026"),
    "lib/old.cpp": header("2014-2024"),
    "lib/single.cpp": header("2021"),
    "lib/none.cpp": "// no header\n",
    "lib/late.md": "\n" * 30 + "Copyright 2014-2024 ArangoDB GmbH\n",
    "3rdParty/x.c": header("2014-2024"),
    "js/node/node_modules/y/index.js": header("2014-2024"),
}


def test_the_whole_tree(tmp_path):
    """Every file counts, not only changed ones; third-party code and lines
    past the header do not."""
    work = tmp_path / "work"
    make_repo(work, FILES)
    result = check(work)
    assert result.returncode == 1, result.stdout + result.stderr
    assert reported(result) == ["lib/old.cpp", "lib/single.cpp"]
    assert "2 of 3 files do not end their ArangoDB copyright line in 2026" in result.stderr
    fixed = check(work, "--fix")
    assert fixed.returncode == 0, fixed.stderr
    assert "Copyright 2021-2026 ArangoDB GmbH" in (work / "lib" / "single.cpp").read_text(encoding="utf-8")
    assert (work / "3rdParty" / "x.c").read_text(encoding="utf-8") == FILES["3rdParty/x.c"]
    assert check(work).returncode == 0


def test_the_year_of_the_last_commit(tmp_path):
    """The first commit of a new year needs every header updated; --fix does
    it for the whole branch."""
    work = tmp_path / "work"
    make_repo(work, {"lib/a.cpp": header("2014-2026"), "lib/b.cpp": header("2026")})
    assert check(work).returncode == 0
    commit(work, {"lib/c.txt": "x\n"}, date="2027-01-02T00:00:00+00:00")
    assert reported(check(work)) == ["lib/a.cpp", "lib/b.cpp"]
    assert check(work, "--fix").returncode == 0
    assert "Copyright 2026-2027 ArangoDB GmbH" in (work / "lib" / "b.cpp").read_text(encoding="utf-8")
    assert check(work).returncode == 0


def test_enterprise(tmp_path):
    work = tmp_path / "work"
    make_repo(work, {"lib/a.cpp": header("2014-2026")})
    make_repo(work / "enterprise", {"Enterprise/e.cpp": header("2014-2024")})
    result = check(work)
    assert reported(result) == ["enterprise/Enterprise/e.cpp"]
    assert "files and enterprise do not end" in result.stderr


BASE_CONFIG = yaml.safe_load((CIRCLECI / "base_config.yml").read_text(encoding="utf-8"))


def test_the_lint_workflow_runs_the_check():
    job = BASE_CONFIG["jobs"]["check-copyright"]
    assert job["resource_class"] == "small"
    command = next(s["run"]["command"] for s in job["steps"] if isinstance(s, dict) and "run" in s)
    assert command.strip() == "python3 scripts/ci/check_copyright.py"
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
