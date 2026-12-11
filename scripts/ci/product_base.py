#!/usr/bin/env python3
"""Product base pins of the infrastructure pipeline: what new pins change,
and the pull request that proposes them.

The product images (scripts/docker/deploy) are built FROM ubuntu:<version>
at PRODUCT_BASE_SHA256 with the packages of the Ubuntu archive snapshot
PRODUCT_BASE_SNAPSHOT (VERSIONS, see scripts/ci/image-pins.sh). The
product-base jobs list the packages of both images' Ubuntu part (the "os"
stage, no ArangoDB) per architecture, with the pins in VERSIONS ("old")
and with new ones ("new"):

    <lists>/<arch>/{old,new}/<image>.txt    "<package><TAB><version>" lines

  compare     prints "changed" or "unchanged" and writes the changes as
              Markdown. New pins change something when the base digest
              differs or any package version of any image on any
              architecture does; a newer snapshot alone changes nothing.
  milestone   the GitHub milestone of a branch from its ARANGO-VERSION:
              "devel" for a devel version, else MAJOR.MINOR.PATCH.
  render      the pull request (title, labels, body) from the template.
  open-pr     opens the pull request, or updates the open one of the same
              head branch, through the GitHub API with $GITHUB_TOKEN.
              Assignees and reviewers come from COREDB_INFRA_PR_ASSIGNEES,
              COREDB_INFRA_PR_REVIEWERS and COREDB_INFRA_PR_TEAM_REVIEWERS
              (comma-separated GitHub logins or team slugs, may be empty).
"""

import argparse
import json
import os
import re
import sys
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

ARCHES = ("amd64", "arm64")
IMAGES = ("core", "client-tools")
PLACEHOLDER = re.compile(r"\{\{\s*([a-z_]+)\s*\}\}")
API = "https://api.github.com"

Change = Tuple[str, Optional[str], Optional[str]]


def read_list(path: Path) -> Dict[str, str]:
    packages: Dict[str, str] = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        # recorded lists (scripts/docker/deploy/packages) start with a comment
        if not line.strip() or line.startswith("#"):
            continue
        name, sep, version = line.partition("\t")
        if not sep or not name or not version:
            raise ValueError(f"{path}: not a '<package><TAB><version>' line: {line!r}")
        packages[name] = version
    if not packages:
        raise ValueError(f"{path} lists no packages")
    return packages


def package_changes(old: Dict[str, str], new: Dict[str, str]) -> List[Change]:
    return [
        (name, old.get(name), new.get(name))
        for name in sorted(set(old) | set(new))
        if old.get(name) != new.get(name)
    ]


def parse_pins(pins: str) -> Tuple[str, str]:
    parts = pins.split()
    if (
        len(parts) != 2
        or not re.fullmatch(r"sha256:[0-9a-f]{64}", parts[0])
        or not re.fullmatch(r"\d{8}T\d{6}Z", parts[1])
    ):
        raise ValueError(f"not '<sha256:digest> <snapshot>': {pins!r}")
    return parts[0], parts[1]


def collect_changes(lists: Path) -> Dict[str, Dict[str, List[Change]]]:
    """{image: {arch: changes}} for every image and architecture."""
    return {
        image: {
            arch: package_changes(
                read_list(lists / arch / "old" / f"{image}.txt"),
                read_list(lists / arch / "new" / f"{image}.txt"),
            )
            for arch in ARCHES
        }
        for image in IMAGES
    }


def table(rows: List[Tuple[str, str, str]]) -> List[str]:
    lines = ["| | VERSIONS | New |", "|---|---|---|"]
    lines += [f"| {a} | {b} | {c} |" for a, b, c in rows]
    return lines


def changes_markdown(
    base_ref: str,
    old_pins: Tuple[str, str],
    new_pins: Tuple[str, str],
    changes: Dict[str, Dict[str, List[Change]]],
) -> str:
    lines = table(
        [
            (f"Base image `{base_ref}`", f"`{old_pins[0]}`", f"`{new_pins[0]}`"),
            ("Package snapshot", f"`{old_pins[1]}`", f"`{new_pins[1]}`"),
        ]
    )
    for image in IMAGES:
        per_arch = changes[image]
        if all(per_arch[arch] == per_arch[ARCHES[0]] for arch in ARCHES):
            groups = [(", ".join(ARCHES), per_arch[ARCHES[0]])]
        else:
            groups = [(arch, per_arch[arch]) for arch in ARCHES]
        for arches, image_changes in groups:
            lines.append("")
            if not image_changes:
                lines.append(f"**{image}** ({arches}): no package changes.")
                continue
            lines += [f"**{image}** ({arches}):", ""]
            lines += ["| Package | VERSIONS | New |", "|---|---|---|"]
            lines += [
                f"| {name} | {old or ''} | {new or ''} |" for name, old, new in image_changes
            ]
    return "\n".join(lines) + "\n"


def compare(
    lists: Path, base_ref: str, old: str, new: str
) -> Tuple[bool, str]:
    old_pins, new_pins = parse_pins(old), parse_pins(new)
    changes = collect_changes(lists)
    changed = old_pins[0] != new_pins[0] or any(
        image_changes for per_arch in changes.values() for image_changes in per_arch.values()
    )
    return changed, changes_markdown(base_ref, old_pins, new_pins, changes)


def parse_version(version: str) -> Tuple[str, str]:
    """(MAJOR.MINOR.PATCH, the rest) of an ARANGO-VERSION."""
    match = re.fullmatch(r"(\d+\.\d+\.\d+)(\S*)", version.strip())
    if not match:
        raise ValueError(f"not an ArangoDB version: {version!r}")
    return match[1], match[2]


def milestone(version: str) -> str:
    plain, rest = parse_version(version)
    return "devel" if re.match(r"[-.]?devel\b", rest) else plain


def snapshot_date(pins: str) -> str:
    """YYYY-MM-DD of the snapshot in '<digest> <snapshot>'."""
    snapshot = parse_pins(pins)[1]
    return f"{snapshot[0:4]}-{snapshot[4:6]}-{snapshot[6:8]}"


def render(template: str, values: Dict[str, str]) -> Tuple[str, List[str], str]:
    """(title, labels, body) of a template: a front matter with "title:" and
    "labels:" (comma-separated) between two "---" lines, then the body. Title
    and body take {{name}} placeholders, each of which must have a value."""
    match = re.match(r"---\n(.*?)\n---\n(.*)\Z", template, re.S)
    if not match:
        raise ValueError("the template starts with no front matter between two '---' lines")
    meta: Dict[str, str] = {}
    for line in match[1].splitlines():
        key, sep, value = line.partition(":")
        if not sep or key.strip() not in ("title", "labels"):
            raise ValueError(f"unknown front matter line {line!r} (title, labels)")
        meta[key.strip()] = value.strip()
    title = meta.get("title", "")
    if not title:
        raise ValueError("the template has no title")
    labels = [label.strip() for label in meta.get("labels", "").split(",") if label.strip()]
    missing = sorted(
        {name for name in PLACEHOLDER.findall(title + match[2]) if name not in values}
    )
    if missing:
        raise ValueError(f"no value for {missing}")
    title = PLACEHOLDER.sub(lambda m: values[m[1]].strip(), title)
    if "\n" in title:
        raise ValueError(f"the title spans lines: {title!r}")
    body = PLACEHOLDER.sub(lambda m: values[m[1]].rstrip("\n"), match[2])
    return title, labels, body


def logins(variable: str) -> List[str]:
    return [name.strip() for name in os.environ.get(variable, "").split(",") if name.strip()]


class GitHub:
    def __init__(self, token: str, repo: str):
        self.token = token
        self.repo = repo

    def call(self, method: str, path: str, data: Optional[Dict[str, Any]] = None) -> Any:
        url = path if path.startswith("https://") else f"{API}/repos/{self.repo}{path}"
        request = urllib.request.Request(
            url,
            method=method,
            data=None if data is None else json.dumps(data).encode(),
            headers={
                "Authorization": f"Bearer {self.token}",
                "Accept": "application/vnd.github+json",
                "X-GitHub-Api-Version": "2022-11-28",
                "Content-Type": "application/json",
            },
        )
        try:
            with urllib.request.urlopen(request, timeout=60) as response:
                text = response.read().decode()
        except urllib.error.HTTPError as err:
            detail = err.read().decode(errors="replace")
            raise RuntimeError(f"{method} {url}: HTTP {err.code}: {detail}") from err
        return json.loads(text) if text else None


def find_milestone(github: GitHub, title: str) -> Optional[int]:
    page = 1
    while True:
        found = github.call("GET", f"/milestones?state=open&per_page=100&page={page}")
        for item in found:
            if item["title"] == title:
                return int(item["number"])
        if len(found) < 100:
            return None
        page += 1


def open_pr(args: argparse.Namespace) -> str:
    token = os.environ.get("GITHUB_TOKEN", "")
    if not token:
        raise RuntimeError("GITHUB_TOKEN is not set")
    title, labels, body = render(
        Path(args.template).read_text(encoding="utf-8"), template_values(args)
    )
    github = GitHub(token, args.repo)
    owner = args.repo.split("/")[0]
    query = urllib.parse.urlencode(
        {"state": "open", "head": f"{owner}:{args.head}", "base": args.base}
    )
    existing = github.call("GET", f"/pulls?{query}")
    if existing:
        number = int(existing[0]["number"])
        pr = github.call("PATCH", f"/pulls/{number}", {"title": title, "body": body})
        created = False
    else:
        pr = github.call(
            "POST", "/pulls", {"title": title, "head": args.head, "base": args.base, "body": body}
        )
        number = int(pr["number"])
        created = True
    if labels:
        github.call("POST", f"/issues/{number}/labels", {"labels": labels})
    wanted = milestone(Path(args.version_file).read_text(encoding="utf-8"))
    print(f"{title}\nmilestone {wanted}, labels {labels}")
    milestone_number = find_milestone(github, wanted)
    if milestone_number is None:
        print(f"WARNING: no open milestone {wanted!r}, the pull request gets none", file=sys.stderr)
    else:
        github.call("PATCH", f"/issues/{number}", {"milestone": milestone_number})
    assignees = logins("COREDB_INFRA_PR_ASSIGNEES")
    if assignees:
        issue = github.call("POST", f"/issues/{number}/assignees", {"assignees": assignees})
        ignored = sorted(set(assignees) - {a["login"] for a in issue.get("assignees", [])})
        if ignored:
            print(f"WARNING: GitHub did not assign {ignored}", file=sys.stderr)
    reviewers = logins("COREDB_INFRA_PR_REVIEWERS")
    teams = logins("COREDB_INFRA_PR_TEAM_REVIEWERS")
    # Requested once, when the pull request is opened; later updates are
    # force-pushes the reviewers are notified of anyway.
    if created and (reviewers or teams):
        github.call(
            "POST",
            f"/pulls/{number}/requested_reviewers",
            {"reviewers": reviewers, "team_reviewers": teams},
        )
    return f"{'Opened' if created else 'Updated'} {pr['html_url']}"


def template_values(args: argparse.Namespace) -> Dict[str, str]:
    return {
        "changes": Path(args.changes).read_text(encoding="utf-8"),
        "diff": Path(args.diff).read_text(encoding="utf-8"),
        "run_url": args.run_url,
        "branch": args.base,
        "version": parse_version(Path(args.version_file).read_text(encoding="utf-8"))[0],
        "snapshot_date": snapshot_date(args.new_pins),
    }


def main(argv: List[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    cmp = sub.add_parser("compare")
    cmp.add_argument("--lists", required=True, type=Path)
    cmp.add_argument("--base-ref", required=True, help="e.g. ubuntu:26.04")
    cmp.add_argument("--old", required=True, help="'<digest> <snapshot>' in VERSIONS")
    cmp.add_argument("--new", required=True, help="'<digest> <snapshot>' of this run")
    cmp.add_argument("--markdown", required=True, type=Path)
    mil = sub.add_parser("milestone")
    mil.add_argument("version_file", type=Path)
    for name in ("render", "open-pr"):
        pr = sub.add_parser(name)
        pr.add_argument("--template", required=True)
        pr.add_argument("--changes", required=True)
        pr.add_argument("--diff", required=True)
        pr.add_argument("--base", required=True, help="the branch the pull request goes into")
        pr.add_argument("--run-url", required=True)
        pr.add_argument("--version-file", required=True, help="ARANGO-VERSION")
        pr.add_argument("--new-pins", required=True, help="'<digest> <snapshot>' proposed")
        if name == "open-pr":
            pr.add_argument("--repo", required=True)
            pr.add_argument("--head", required=True)
    args = parser.parse_args(argv)
    try:
        if args.command == "compare":
            changed, markdown = compare(args.lists, args.base_ref, args.old, args.new)
            args.markdown.write_text(markdown, encoding="utf-8")
            print("changed" if changed else "unchanged")
        elif args.command == "milestone":
            print(milestone(args.version_file.read_text(encoding="utf-8")))
        elif args.command == "render":
            title, labels, body = render(
                Path(args.template).read_text(encoding="utf-8"), template_values(args)
            )
            print(json.dumps({"title": title, "labels": labels, "body": body}, indent=1))
        else:
            print(open_pr(args))
    except (ValueError, RuntimeError, OSError) as err:
        print(f"ERROR: {err}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
