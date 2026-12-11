#!/usr/bin/env python3
"""Checks that the files a change touches name the year of the change in
their ArangoDB copyright line, so the years follow the changes and no mass
update is needed when a year begins.

The change is what HEAD adds to its base branch: the files it adds or
modifies since the merge base, in this repository and in enterprise/ when
that is checked out on a branch of its own. A file counts if one of its
first 30 lines is an ArangoDB copyright line, e.g. "Copyright 2014-2026
ArangoDB GmbH, Cologne, Germany" or "Copyright 2026 ArangoDB GmbH"; its last
year must be the year of HEAD's commit (UTC). 3rdParty and node_modules are
not checked, nor are devel and the release branches themselves: their
changes were checked in their pull requests.

    check_copyright.py [--branch <branch>] [--base <branch>] [--fix]

  --branch  the branch of HEAD (default: $CIRCLE_BRANCH, else the current
            branch)
  --base    the branch the change goes into (default: devel for a devel
            ARANGO-VERSION, else its MAJOR.MINOR.PATCH or MAJOR.MINOR branch)
  --fix     set the years instead of failing

In a shallow clone (CI) the history down to the merge base is fetched, at
most 1000 commits deep; without a merge base there it passes with a notice.
"""

import argparse
import os
import re
import subprocess
import sys
from datetime import datetime, timezone
from pathlib import Path
from typing import List, Optional, Tuple

HEADER_LINES = 30
COPYRIGHT = re.compile(
    rb"(Copyright\s*(?:\xc2\xa9|\([cC]\))?\s*)(\d{4})(?:(\s*-\s*)(\d{4}))?(,?\s+ArangoDB\b)"
)
NOT_CHECKED = re.compile(r"(^|/)(3rdParty|node_modules)/")
BASE_BRANCH = re.compile(r"devel|\d+\.\d+(?:\.\d+)*")
DEPTHS = (100, 1000)

# line number, line, its last year
Finding = Tuple[int, str, int]


def git(repo: Path, *args: str) -> "subprocess.CompletedProcess[str]":
    return subprocess.run(["git", "-C", str(repo), *args], capture_output=True, text=True)


def out(repo: Path, *args: str) -> str:
    """The output of a git command that must succeed."""
    result = git(repo, *args)
    if result.returncode != 0:
        raise RuntimeError(f"git {' '.join(args)}: {result.stderr.strip()}")
    return result.stdout.strip()


def findings(content: bytes, year: int) -> List[Finding]:
    """The ArangoDB copyright lines among the first lines of a file whose
    last year is not year."""
    found: List[Finding] = []
    for number, line in enumerate(content.splitlines()[:HEADER_LINES], 1):
        for match in COPYRIGHT.finditer(line):
            last = int(match[4] or match[2])
            if last != year:
                found.append((number, line.decode("utf-8", "replace").strip(), last))
    return found


def fix(content: bytes, year: int) -> bytes:
    """The content with its ArangoDB copyright lines ending in year."""

    def update(match: "re.Match[bytes]") -> bytes:
        first = int(match[2])
        if first > year:
            return match[0]
        years = b"%d" % year if first == year else match[2] + (match[3] or b"-") + b"%d" % year
        return match[1] + years + match[5]

    lines = content.splitlines(keepends=True)
    return b"".join([COPYRIGHT.sub(update, line) for line in lines[:HEADER_LINES]] + lines[HEADER_LINES:])


def base_candidates(version: str) -> List[str]:
    """The branches a change of this ARANGO-VERSION goes into, likeliest first."""
    match = re.fullmatch(r"(\d+)\.(\d+)\.(\d+)(\S*)", version.strip())
    if not match:
        raise ValueError(f"not an ArangoDB version: {version.strip()!r}")
    if "devel" in match[4]:
        return ["devel"]
    return [f"{match[1]}.{match[2]}.{match[3]}", f"{match[1]}.{match[2]}"]


def has_branch(repo: Path, branch: str) -> bool:
    if git(repo, "rev-parse", "--verify", "--quiet", f"refs/remotes/origin/{branch}").returncode == 0:
        return True
    return bool(git(repo, "ls-remote", "--heads", "origin", f"refs/heads/{branch}").stdout.strip())


def merge_base(repo: Path, base: str) -> Optional[str]:
    """The merge base of HEAD with origin's base branch; in a shallow clone
    fetched down to it, as far as DEPTHS go."""
    ref = f"refs/remotes/origin/{base}"
    if out(repo, "rev-parse", "--is-shallow-repository") != "true":
        if git(repo, "rev-parse", "--verify", "--quiet", ref).returncode != 0:
            raise RuntimeError(f"{ref} is missing: fetch {base} from origin, or name the base with --base")
        return git(repo, "merge-base", ref, "HEAD").stdout.strip() or None
    head = out(repo, "rev-parse", "HEAD")
    for depth in DEPTHS:
        out(repo, "fetch", "--quiet", "--no-tags", f"--depth={depth}", "origin", f"+refs/heads/{base}:{ref}", head)
        found = git(repo, "merge-base", ref, "HEAD").stdout.strip()
        if found:
            return found
    return None


def enterprise_base(repo: Path, base: str) -> Optional[str]:
    """The merge base of the enterprise checkout with base; None without a
    checkout, or with one on a base branch (no changes of its own)."""
    if not (repo / ".git").exists():
        return None
    on = out(repo, "for-each-ref", "--contains", "HEAD", "--format=%(refname:lstrip=3)", "refs/remotes/origin")
    if any(BASE_BRANCH.fullmatch(name) for name in on.split()):
        return None
    ref = f"refs/remotes/origin/{base}"
    if git(repo, "rev-parse", "--verify", "--quiet", ref).returncode != 0:
        return None
    return git(repo, "merge-base", ref, "HEAD").stdout.strip() or None


def changed(repo: Path, since: str) -> List[str]:
    """The files added or modified since a commit, 3rdParty and node_modules aside."""
    names = out(repo, "diff", "--name-only", "--no-renames", "--diff-filter=AM", "-z", since, "HEAD")
    return [name for name in names.split("\0") if name and not NOT_CHECKED.search(name)]


def change_year(repo: Path) -> int:
    return datetime.fromtimestamp(int(out(repo, "log", "-1", "--format=%ct", "HEAD")), timezone.utc).year


def main(argv: List[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--branch", default=os.environ.get("CIRCLE_BRANCH", ""))
    parser.add_argument("--base", default="")
    parser.add_argument("--fix", action="store_true")
    args = parser.parse_args(argv)
    try:
        root = Path(out(Path.cwd(), "rev-parse", "--show-toplevel"))
        branch = args.branch or git(root, "symbolic-ref", "--short", "-q", "HEAD").stdout.strip()
        if not args.base and BASE_BRANCH.fullmatch(branch):
            print(f"{branch} is a base branch: its changes were checked in their pull requests.")
            return 0
        base = args.base or next(
            (b for b in base_candidates((root / "ARANGO-VERSION").read_text(encoding="utf-8")) if has_branch(root, b)),
            "",
        )
        if not base:
            raise RuntimeError("no base branch for ARANGO-VERSION on origin: name it with --base")
        since = merge_base(root, base)
        if since is None:
            print(f"No merge base with {base} within {DEPTHS[-1]} commits: nothing checked.")
            return 0
        files = [(root, name) for name in changed(root, since)]
        enterprise = root / "enterprise"
        enterprise_since = enterprise_base(enterprise, base)
        if enterprise_since:
            files += [(enterprise, name) for name in changed(enterprise, enterprise_since)]
        year = change_year(root)
        wrong = []
        for repo, name in files:
            path = repo / name
            if path.is_symlink() or not path.is_file():
                continue
            content = path.read_bytes()
            found = findings(content, year)
            if found:
                wrong.append((path.relative_to(root), found))
                if args.fix:
                    path.write_bytes(fix(content, year))
        scope = f"{len(files)} files changed since {base} (merge base {since[:11]})"
        if not files:
            print(f"No files changed since {base} (merge base {since[:11]}).")
            return 0
        if not wrong:
            print(f"The {scope} name {year} in their ArangoDB copyright line, if they have one.")
            return 0
        if args.fix:
            print(f"Set the copyright year to {year} in:")
            for path, _ in wrong:
                print(f"  {path}")
            return 0
        print(f"Of the {scope}, {len(wrong)} do not name {year} in their ArangoDB copyright line:", file=sys.stderr)
        for path, found in wrong:
            for number, line, _ in found:
                print(f"  {path}:{number}: {line}", file=sys.stderr)
        print(f"Make it <first year>-{year}, or run: python3 scripts/ci/check_copyright.py --fix", file=sys.stderr)
        return 1
    except (RuntimeError, ValueError, OSError) as err:
        print(f"ERROR: {err}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
