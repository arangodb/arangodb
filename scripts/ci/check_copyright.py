#!/usr/bin/env python3
"""Checks that every ArangoDB copyright line of the sources ends in the year
of the last commit (UTC): the whole tree of this repository and of
enterprise/ when it is checked out, the same on every branch.

A line counts if it is among the first 30 lines of a tracked file, e.g.
"Copyright 2014-2026 ArangoDB GmbH, Cologne, Germany" or "Copyright 2026
ArangoDB GmbH". Third-party code (3rdParty, node_modules) is not checked.

    check_copyright.py [--fix]

  --fix  set the last year of every such line instead of failing; at the
         turn of a year this updates the whole branch at once
"""

import argparse
import re
import subprocess
import sys
from datetime import datetime, timezone
from pathlib import Path
from typing import List, Tuple

HEADER_LINES = 30
COPYRIGHT = re.compile(
    rb"(Copyright\s*(?:\xc2\xa9|\([cC]\))?\s*)(\d{4})(?:(\s*-\s*)(\d{4}))?(,?\s+ArangoDB\b)"
)
NOT_CHECKED = re.compile(r"(^|/)(3rdParty|node_modules)/")
# how many wrong lines are listed
SHOWN = 50

# line number, line, its last year
Line = Tuple[int, str, int]


def out(repo: Path, *args: str) -> str:
    """The output of a git command that must succeed."""
    result = subprocess.run(["git", "-C", str(repo), *args], capture_output=True, text=True)
    if result.returncode != 0:
        raise RuntimeError(f"git {' '.join(args)}: {result.stderr.strip()}")
    return result.stdout


def copyright_lines(content: bytes) -> List[Line]:
    """The ArangoDB copyright lines among the first lines of a file."""
    return [
        (number, line.decode("utf-8", "replace").strip(), int(match[4] or match[2]))
        for number, line in enumerate(content.splitlines()[:HEADER_LINES], 1)
        for match in COPYRIGHT.finditer(line)
    ]


def findings(content: bytes, year: int) -> List[Line]:
    """The ArangoDB copyright lines of a file that do not end in year."""
    return [line for line in copyright_lines(content) if line[2] != year]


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


def candidates(repo: Path) -> List[str]:
    """The tracked text files of a repository naming ArangoDB as copyright
    holder anywhere, third-party code aside."""
    result = subprocess.run(
        ["git", "-C", str(repo), "grep", "-l", "-I", "-z", "-E", "Copyright.*ArangoDB"],
        capture_output=True, text=True,
    )
    # 1: no match
    if result.returncode not in (0, 1):
        raise RuntimeError(f"git grep in {repo}: {result.stderr.strip()}")
    return [name for name in result.stdout.split("\0") if name and not NOT_CHECKED.search(name)]


def header(path: Path) -> bytes:
    with path.open("rb") as stream:
        return b"".join(stream.readline(4096) for _ in range(HEADER_LINES))


def commit_year(repo: Path) -> int:
    return datetime.fromtimestamp(int(out(repo, "log", "-1", "--format=%ct", "HEAD")), timezone.utc).year


def main(argv: List[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--fix", action="store_true")
    args = parser.parse_args(argv)
    try:
        root = Path(out(Path.cwd(), "rev-parse", "--show-toplevel").strip())
        year = commit_year(root)
        repos = [root] + ([root / "enterprise"] if (root / "enterprise" / ".git").exists() else [])
        files = 0
        wrong: List[Tuple[Path, List[Line]]] = []
        for repo in repos:
            for name in candidates(repo):
                path = repo / name
                if path.is_symlink() or not path.is_file():
                    continue
                lines = copyright_lines(header(path))
                if not lines:
                    continue
                files += 1
                found = [line for line in lines if line[2] != year]
                if found:
                    wrong.append((path.relative_to(root), found))
                    if args.fix:
                        path.write_bytes(fix(path.read_bytes(), year))
        where = " and enterprise" if len(repos) > 1 else ""
        if not wrong:
            print(f"All {files} files with an ArangoDB copyright line{where} end it in {year}.")
            return 0
        if args.fix:
            print(f"Set the copyright year to {year} in {len(wrong)} of {files} files{where}.")
            return 0
        print(f"{len(wrong)} of {files} files{where} do not end their ArangoDB copyright line in {year}, "
              "the year of the last commit:", file=sys.stderr)
        shown = [(path, line) for path, found in wrong for line in found]
        for path, (number, text, _) in shown[:SHOWN]:
            print(f"  {path}:{number}: {text}", file=sys.stderr)
        if len(shown) > SHOWN:
            print(f"  ... and {len(shown) - SHOWN} more", file=sys.stderr)
        print(f"Make them <first year>-{year}, or run: python3 scripts/ci/check_copyright.py --fix", file=sys.stderr)
        return 1
    except (RuntimeError, OSError) as err:
        print(f"ERROR: {err}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
