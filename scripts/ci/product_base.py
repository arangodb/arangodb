#!/usr/bin/env python3
"""Product base pins of the infrastructure pipeline: what new pins change,
why to take them, and the pull request that proposes them.

The product images (scripts/docker/deploy) are built FROM ubuntu:<version>
at PRODUCT_BASE_SHA256 with the packages of the Ubuntu archive snapshot
PRODUCT_BASE_SNAPSHOT (VERSIONS, see scripts/ci/image-pins.sh). The
product-base jobs list the packages of both images' Ubuntu part (the "os"
stage, no ArangoDB) per architecture, with the pins in VERSIONS ("old")
and with new ones ("new"), see scripts/ci/product-base.sh:

    <lists>/<arch>/{old,new}/<image>.txt      "<package><TAB><version>" lines
    <lists>/<arch>/new/<image>.sources.txt    the same, each followed by
                                              "<TAB><source><TAB><source version>"

  compare     prints "changed" or "unchanged" and writes the changes as
              Markdown. New pins change something when the base digest
              differs or any package version of any image on any
              architecture does; a newer snapshot alone changes nothing.
  explain     why to take new pins, written to --out: why.md (the CVEs the
              updates fix, with their Ubuntu priority, and what each
              updated source package changes), changelogs.md (the Ubuntu
              changelog entries of each between its two versions, from
              Launchpad), cves.txt (the CVEs fixed) and packages.txt (each
              updated source package with its new version). A lookup that
              fails is reported in why.md and does not fail the command.
  changelog   puts the CHANGELOG record of new pins (the updated source
              packages with their versions and the CVEs they resolve) on top
              of the first (unreleased) section and removes the one an
              earlier update put there, keeping the packages (the newer
              version) and CVEs it named: one record per section.
  milestone   the GitHub milestone of a branch from its ARANGO-VERSION:
              "devel" for a devel version, else MAJOR.MINOR.PATCH.
  render      the pull request (title, labels, body) from the template.
  start-ci    starts pipelines on a branch through the CircleCI API with
              $COREDB_INFRA_CIRCLECI_TOKEN (a personal API token: they run as
              its owner) and writes their links as Markdown; fails, after
              writing it, if one did not start.
  open-pr     opens the pull request through the GitHub API with
              $GITHUB_TOKEN, or updates the open one of the same head branch
              (a rerun for the same snapshot). Assignees and reviewers come
              from COREDB_INFRA_PR_ASSIGNEES, COREDB_INFRA_PR_REVIEWERS and
              COREDB_INFRA_PR_TEAM_REVIEWERS (comma-separated GitHub logins
              or team slugs, may be empty).

Every run with changes gets a pull request of its own: the pins of its base
branch against the newest snapshot, so it holds every update since then;
older pull requests are not looked at.
"""

import argparse
import html
import json
import os
import re
import sys
import textwrap
import time
import urllib.error
import urllib.parse
import urllib.request
from collections import Counter
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Callable, Dict, Iterable, List, Optional, Set, Tuple

ARCHES = ("amd64", "arm64")
IMAGES = ("core", "client-tools")
PLACEHOLDER = re.compile(r"\{\{\s*([a-z_]+)\s*\}\}")
API = "https://api.github.com"
LAUNCHPAD_API = "https://api.launchpad.net/devel/ubuntu/+archive/primary"
LAUNCHPAD = "https://launchpad.net/ubuntu/+source"
LP_BUGS = "https://bugs.launchpad.net/bugs"
UBUNTU_SECURITY = "https://ubuntu.com/security"
CIRCLECI_API = "https://circleci.com/api/v2"
CIRCLECI_PROJECT = "gh/arangodb/arangodb"
USER_AGENT = "arangodb-infrastructure-pipeline"
# The branches of the pull requests: <HEAD_PREFIX><branch>-<snapshot> (the
# product-base-pr job names them; the testing pipeline runs no push pipeline
# for them, see .circleci/config.yml).
HEAD_PREFIX = "chore/product-base-pins-"
# How the product base record of the CHANGELOG starts.
RECORD = "* Updated the Ubuntu base of the Docker images"
CVE = re.compile(r"\bCVE-\d{4}-\d{4,}\b")
LP_REF = re.compile(r"LP:\s*((?:#\d+(?:,\s*)?)+)")
# Changelog items that say how a version was uploaded, not what it changes.
UPLOAD_NOTE = re.compile(r"(Team|Non-maintainer|QA) upload\.?|Upload to \S+\.?", re.I)
PRIORITIES = ("critical", "high", "medium", "low", "negligible", "unknown")
# Changelog lines shown per source package, at most.
CHANGELOG_LINES = 80

Change = Tuple[str, Optional[str], Optional[str]]
Fetch = Callable[[str], str]
Run = Tuple[str, str, Dict[str, Any]]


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


def read_sources(path: Path) -> Dict[str, Tuple[str, str]]:
    """{package: (source package, source version)}; empty without the file."""
    sources: Dict[str, Tuple[str, str]] = {}
    if not path.is_file():
        return sources
    for line in path.read_text(encoding="utf-8").splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        parts = line.split("\t")
        if len(parts) != 4 or not all(parts):
            raise ValueError(
                f"{path}: not a '<package><TAB><version><TAB><source><TAB><source version>' line: {line!r}"
            )
        sources[parts[0]] = (parts[2], parts[3])
    return sources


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


# ── Debian versions ──────────────────────────────────────────────────────────


def _order(char: str) -> int:
    """dpkg's weight of a character outside digit runs ("" is the end)."""
    if not char or char.isdigit():
        return 0
    if char.isalpha():
        return ord(char)
    if char == "~":
        return -1
    return ord(char) + 256


def _compare_part(a: str, b: str) -> int:
    """dpkg's verrevcmp: an upstream version or a revision."""
    i = j = 0
    while i < len(a) or j < len(b):
        first_diff = 0
        while (i < len(a) and not a[i].isdigit()) or (j < len(b) and not b[j].isdigit()):
            ac = _order(a[i] if i < len(a) else "")
            bc = _order(b[j] if j < len(b) else "")
            if ac != bc:
                return ac - bc
            i += 1
            j += 1
        while i < len(a) and a[i] == "0":
            i += 1
        while j < len(b) and b[j] == "0":
            j += 1
        while i < len(a) and a[i].isdigit() and j < len(b) and b[j].isdigit():
            if not first_diff:
                first_diff = ord(a[i]) - ord(b[j])
            i += 1
            j += 1
        if i < len(a) and a[i].isdigit():
            return 1
        if j < len(b) and b[j].isdigit():
            return -1
        if first_diff:
            return first_diff
    return 0


def split_version(version: str) -> Tuple[int, str, str]:
    """(epoch, upstream version, revision) of a Debian version."""
    epoch, sep, rest = version.partition(":")
    if not sep:
        epoch, rest = "0", version
    if not epoch.isdigit() or not rest:
        raise ValueError(f"not a Debian version: {version!r}")
    upstream, sep, revision = rest.rpartition("-")
    if not sep:
        upstream, revision = rest, ""
    return int(epoch), upstream, revision


def compare_versions(a: str, b: str) -> int:
    """< 0, 0 or > 0 as Debian version a sorts before, with or after b."""
    epoch_a, upstream_a, revision_a = split_version(a)
    epoch_b, upstream_b, revision_b = split_version(b)
    if epoch_a != epoch_b:
        return epoch_a - epoch_b
    return _compare_part(upstream_a, upstream_b) or _compare_part(revision_a, revision_b)


# ── Changelogs ───────────────────────────────────────────────────────────────

ENTRY = re.compile(r"^[a-z0-9][a-z0-9+.-]* \((?P<version>[^()\s]+)\) [^;]*;")


@dataclass
class Entry:
    """A Debian changelog entry; its trailer without the e-mail address."""

    version: str
    text: str

    def cves(self) -> List[str]:
        return list(dict.fromkeys(CVE.findall(self.text)))

    def items(self) -> List[str]:
        """Its top-level items ("  * "), continuation lines joined, each
        followed by the CVEs its sub-items name if it does not name them;
        no upload notes ("Team upload.")."""
        items: List[str] = []
        blocks: List[str] = []
        in_sub = False
        for line in self.text.splitlines()[1:]:
            if line.startswith("  * "):
                items.append(line[4:].strip())
                blocks.append(line)
                in_sub = False
            elif not items or line.startswith(" -- "):
                continue
            else:
                blocks[-1] += "\n" + line
                if re.match(r"^    [-+*] ", line):
                    in_sub = True
                elif not in_sub and re.match(r"^    \S", line):
                    items[-1] += " " + line.strip()
        result = []
        for item, block in zip(items, blocks):
            if UPLOAD_NOTE.fullmatch(item):
                continue
            missing = [cve for cve in dict.fromkeys(CVE.findall(block)) if cve not in item]
            result.append(f"{item} ({', '.join(missing)})" if missing else item)
        return result


def parse_changelog(text: str) -> List[Entry]:
    """The complete entries of a Debian changelog, newest first."""
    entries: List[Entry] = []
    lines: Optional[List[str]] = None
    version = ""
    for line in text.splitlines():
        match = ENTRY.match(line)
        if match:
            lines, version = [line], match["version"]
        elif lines is not None:
            if line.startswith(" -- "):
                lines.append(re.sub(r"\s*<[^<>]*>", "", line))
                entries.append(Entry(version, "\n".join(lines).strip("\n")))
                lines = None
            else:
                lines.append(line)
    return entries


def entries_between(entries: List[Entry], old: Optional[str], new: str) -> List[Entry]:
    """The entries after version old up to version new (only the one of new
    without old: a new package)."""
    chosen: List[Entry] = []
    for entry in entries:
        try:
            if compare_versions(entry.version, new) > 0:
                continue
            if old is not None and compare_versions(entry.version, old) <= 0:
                break
        except ValueError:
            continue
        chosen.append(entry)
        if old is None:
            break
    return chosen


@dataclass
class SourceUpdate:
    """An updated source package: the lowest old version of its updated
    packages (None if all of them are new) and its new version."""

    source: str
    old: Optional[str]
    new: str
    packages: Set[str] = field(default_factory=set)
    entries: List[Entry] = field(default_factory=list)
    error: str = ""

    def cves(self) -> List[str]:
        return list(dict.fromkeys(cve for entry in self.entries for cve in entry.cves()))

    def page(self) -> str:
        return f"{LAUNCHPAD}/{urllib.parse.quote(self.source)}/{urllib.parse.quote(self.new, safe=':+~')}"


def source_updates(lists: Path) -> List[SourceUpdate]:
    """The source packages of the updated and added packages of every image
    and architecture."""
    updates: Dict[Tuple[str, str], SourceUpdate] = {}
    for arch in ARCHES:
        for image in IMAGES:
            new_dir = lists / arch / "new"
            sources = read_sources(new_dir / f"{image}.sources.txt")
            changes = package_changes(
                read_list(lists / arch / "old" / f"{image}.txt"), read_list(new_dir / f"{image}.txt")
            )
            for name, old, new in changes:
                if new is None:
                    continue
                source, version = sources.get(name, (name, new))
                update = updates.setdefault((source, version), SourceUpdate(source, old, version))
                update.packages.add(name)
                if old is not None and (update.old is None or compare_versions(old, update.old) < 0):
                    update.old = old
    return sorted(updates.values(), key=lambda u: (u.source, u.new))


def http_get(url: str, attempts: int = 3) -> str:
    error: Exception = RuntimeError("not tried")
    for attempt in range(attempts):
        if attempt:
            time.sleep(5 * attempt)
        request = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
        try:
            with urllib.request.urlopen(request, timeout=30) as response:
                return str(response.read().decode("utf-8", errors="replace"))
        except urllib.error.HTTPError as err:
            error = err
            if err.code < 500 and err.code != 429:
                break
        except (urllib.error.URLError, OSError) as err:
            error = err
    raise RuntimeError(f"GET {url}: {error}")


def launchpad_changelog(source: str, version: str, fetch: Fetch) -> str:
    """The Debian changelog of a source package version, from Launchpad."""
    query = urllib.parse.urlencode(
        {"ws.op": "getPublishedSources", "source_name": source, "version": version, "exact_match": "true"}
    )
    publications = json.loads(fetch(f"{LAUNCHPAD_API}?{query}")).get("entries") or []
    if not publications:
        raise RuntimeError(f"Launchpad publishes no {source} {version}")
    for publication in publications:
        url = json.loads(fetch(f"{publication['self_link']}?ws.op=changelogUrl"))
        if url:
            return fetch(str(url))
    raise RuntimeError(f"Launchpad has no changelog of {source} {version}")


@dataclass
class CveInfo:
    id: str
    priority: str = "unknown"
    cvss: Optional[float] = None
    notices: List[str] = field(default_factory=list)


def cve_info(cve: str, fetch: Fetch) -> CveInfo:
    """Priority, CVSS score and notices of a CVE in the Ubuntu CVE tracker."""
    try:
        data = json.loads(fetch(f"{UBUNTU_SECURITY}/cves/{cve}.json"))
    except (RuntimeError, ValueError):
        return CveInfo(cve)
    cvss = data.get("cvss3")
    priority = str(data.get("priority") or "unknown").lower()
    return CveInfo(
        cve,
        priority if priority in PRIORITIES else "unknown",
        float(cvss) if isinstance(cvss, (int, float)) else None,
        [str(notice) for notice in data.get("notices_ids") or []],
    )


def cve_key(cve: str) -> Tuple[int, int]:
    _, year, number = cve.split("-")
    return int(year), int(number)


def cell(text: str) -> str:
    return text.replace("\n", " ").replace("|", "\\|")


def shorten(text: str, limit: int) -> str:
    return text if len(text) <= limit else text[: limit - 3].rstrip() + "..."


def linkify(text: str) -> str:
    """CVE and Launchpad bug references as links."""
    text = CVE.sub(lambda m: f"[{m[0]}]({UBUNTU_SECURITY}/{m[0]})", text)
    return LP_REF.sub(
        lambda m: "LP: " + ", ".join(f"[#{n}]({LP_BUGS}/{n})" for n in re.findall(r"\d+", m[1])), text
    )


def base_history(base_ref: str) -> str:
    """The digest history of an official image tag (docker-library/repo-info)."""
    repo, _, tag = base_ref.partition(":")
    return f"https://github.com/docker-library/repo-info/commits/master/repos/{repo}/remote/{tag}.md"


def why_markdown(
    base_ref: str,
    old_pins: Tuple[str, str],
    new_pins: Tuple[str, str],
    updates: List[SourceUpdate],
    fixed: Dict[str, SourceUpdate],
    infos: Dict[str, CveInfo],
) -> str:
    lines: List[str] = []
    if old_pins[0] != new_pins[0]:
        lines.append(
            f"- **Base image:** a new `{base_ref}` image, `{new_pins[0][:19]}` instead of "
            f"`{old_pins[0][:19]}` ([history]({base_history(base_ref)}))."
        )
    if fixed:
        counts = Counter(infos[cve].priority for cve in fixed)
        summary = ", ".join(f"{counts[p]} {p}" for p in PRIORITIES if counts[p])
        lines.append(f"- **Security:** fixes {len(fixed)} CVE{'s' if len(fixed) > 1 else ''} ({summary}).")
    elif updates:
        lines.append("- **Security:** no CVE fixes.")
    failed = [u.source for u in updates if u.error]
    if failed:
        lines.append(f"- **Not explained:** no changelog of {', '.join(failed)}, see their Launchpad pages.")
    if updates:
        lines.append(f"- **Updates:** {len(updates)} source package{'s' if len(updates) > 1 else ''}, below.")
    if fixed:
        lines += ["", "| CVE | Priority | CVSS | Source package | Fixed in | Notice |", "|---|---|---|---|---|---|"]
        order = sorted(fixed, key=lambda c: (PRIORITIES.index(infos[c].priority), cve_key(c)))
        for cve in order:
            info, update = infos[cve], fixed[cve]
            version = next((e.version for e in reversed(update.entries) if cve in e.text), update.new)
            notices = ", ".join(f"[{n}]({UBUNTU_SECURITY}/notices/{n})" for n in info.notices)
            cvss = f"{info.cvss:g}" if info.cvss is not None else ""
            lines.append(f"| {linkify(cve)} | {info.priority} | {cvss} | {update.source} | {version} | {notices} |")
    if updates:
        lines += ["", "| Source package | VERSIONS | New | Changes |", "|---|---|---|---|"]
        for update in updates:
            if update.error:
                changes = cell(f"Not available: {update.error}")
            else:
                # the version heads the items of each entry when there are several
                several = len(update.entries) > 1
                changes = "<br>".join(
                    linkify(cell(shorten(f"{entry.version}: {item}" if several and not number else item, 300)))
                    for entry in update.entries
                    for number, item in enumerate(entry.items())
                ) or "See the changelog below."
            lines.append(f"| [{update.source}]({update.page()}) | {update.old or 'new'} | {update.new} | {changes} |")
    if not lines:
        lines.append("Nothing to explain.")
    return "\n".join(lines) + "\n"


def changelogs_markdown(updates: List[SourceUpdate]) -> str:
    blocks: List[str] = []
    for update in updates:
        title = f"{update.source} {update.old or '(new)'} to {update.new} ({', '.join(sorted(update.packages))})"
        if update.entries:
            text = "\n\n".join(entry.text for entry in update.entries).splitlines()
            if len(text) > CHANGELOG_LINES:
                text = text[:CHANGELOG_LINES] + ["[...]"]
            body = "```\n" + "\n".join(text).replace("```", "'''") + "\n```"
        else:
            body = f"Not available: {update.error}"
        blocks.append(
            f"<details><summary>{html.escape(title)}</summary>\n\n{body}\n\n"
            f"[Launchpad]({update.page()})\n</details>"
        )
    return "\n\n".join(blocks) + "\n" if blocks else "No package updates.\n"


@dataclass
class Explanation:
    why: str
    changelogs: str
    cves: List[str]
    # each updated source package with its (newest) new version
    packages: Dict[str, str]


def explain(lists: Path, base_ref: str, old: str, new: str, fetch: Fetch = http_get) -> Explanation:
    old_pins, new_pins = parse_pins(old), parse_pins(new)
    updates = source_updates(lists)
    for update in updates:
        try:
            entries = parse_changelog(launchpad_changelog(update.source, update.new, fetch))
            update.entries = entries_between(entries, update.old, update.new)
            if not update.entries:
                update.error = f"the changelog of {update.new} has no entry for it"
        except (RuntimeError, ValueError, KeyError, TypeError, AttributeError) as err:
            update.error = str(err)
    fixed: Dict[str, SourceUpdate] = {}
    for update in updates:
        for cve in update.cves():
            fixed.setdefault(cve, update)
    infos = {cve: cve_info(cve, fetch) for cve in fixed}
    return Explanation(
        why=why_markdown(base_ref, old_pins, new_pins, updates, fixed, infos),
        changelogs=changelogs_markdown(updates),
        cves=sorted(fixed, key=cve_key),
        packages=merge_packages(*({u.source: u.new} for u in updates)),
    )


# ── CHANGELOG ────────────────────────────────────────────────────────────────


# A space textwrap does not break at: a package and its version stay on one line.
NBSP = " "
SOURCE_PACKAGE = re.compile(r"[a-z0-9][a-z0-9+.-]*")


def join_words(words: List[str]) -> str:
    return words[0] if len(words) == 1 else f"{', '.join(words[:-1])} and {words[-1]}"


def merge_packages(*maps: Dict[str, str]) -> Dict[str, str]:
    """One version per source package: the newest of all the maps."""
    merged: Dict[str, str] = {}
    for packages in maps:
        for name, version in packages.items():
            try:
                newer = name not in merged or compare_versions(version, merged[name]) >= 0
            except ValueError:
                newer = True
            if newer:
                merged[name] = version
    return merged


def changelog_record(date: str, packages: Dict[str, str], cves: Iterable[str]) -> List[str]:
    """The record: the updated source packages with their versions, then the
    CVEs they resolve, wrapped at 80 columns."""
    text = f"{RECORD} to the {date} package snapshot"
    if packages:
        text += ": " + join_words([f"{name}{NBSP}{packages[name]}" for name in sorted(packages)])
    listed = sorted(set(cves), key=cve_key)
    if listed:
        text += f"{',' if packages else ''} to resolve {join_words(listed)}"
    lines = textwrap.wrap(
        text + ".", width=80, subsequent_indent="  ", break_long_words=False, break_on_hyphens=False
    )
    return [line.replace(NBSP, " ") for line in lines]


def record_contents(record: str) -> Tuple[Dict[str, str], Set[str]]:
    """The source packages and CVEs a product base record names (also one
    that names CVEs only, as the first records did)."""
    text = " ".join(record.split())
    packages: Dict[str, str] = {}
    match = re.search(r"package snapshot: (.*?)(?:, to resolve .*)?\.$", text)
    if match:
        for item in re.split(r", | and ", match[1]):
            name, _, version = item.partition(" ")
            if SOURCE_PACKAGE.fullmatch(name) and version and " " not in version:
                packages[name] = version
    return packages, set(CVE.findall(text))


def update_changelog(
    text: str, date: str, cves: Iterable[str], packages: Optional[Dict[str, str]] = None
) -> str:
    """The record of new pins on top of the first section, which keeps no
    other product base record; the packages (in the newer version) and CVEs
    an earlier one named stay named."""
    lines = text.split("\n")
    if len(lines) < 3 or not lines[0].strip() or not re.fullmatch(r"-{3,}", lines[1]):
        raise ValueError("the CHANGELOG does not start with a section header")
    end = next(
        (
            i
            for i in range(2, len(lines) - 1)
            if lines[i].strip()
            and not lines[i].startswith((" ", "*"))
            and re.fullmatch(r"-{3,}", lines[i + 1])
        ),
        len(lines),
    )
    section = lines[2:end]
    kept: List[str] = []
    carried_packages: Dict[str, str] = {}
    carried_cves: Set[str] = set()
    i = 0
    while i < len(section):
        if not section[i].startswith(RECORD):
            kept.append(section[i])
            i += 1
            continue
        j = i + 1
        while j < len(section) and section[j].strip():
            j += 1
        earlier_packages, earlier_cves = record_contents("\n".join(section[i:j]))
        carried_packages = merge_packages(carried_packages, earlier_packages)
        carried_cves |= earlier_cves
        i = j + 1  # and the blank line after it
    while kept and not kept[0].strip():
        kept.pop(0)
    record = changelog_record(
        date, merge_packages(carried_packages, packages or {}), set(cves) | carried_cves
    )
    return "\n".join(lines[:2] + [""] + record + [""] + kept + lines[end:])


# ── Pull request ─────────────────────────────────────────────────────────────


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


def github_from_env(repo: str) -> GitHub:
    token = os.environ.get("GITHUB_TOKEN", "")
    if not token:
        raise RuntimeError("GITHUB_TOKEN is not set")
    return GitHub(token, repo)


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
    github = github_from_env(args.repo)
    title, labels, body = render(Path(args.template).read_text(encoding="utf-8"), template_values(args))
    # Only a rerun for the same snapshot finds an open pull request of its
    # branch; it updates that one.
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
    # Requested once, when the pull request is opened.
    if created and (reviewers or teams):
        github.call(
            "POST",
            f"/pulls/{number}/requested_reviewers",
            {"reviewers": reviewers, "team_reviewers": teams},
        )
    return f"{'Opened' if created else 'Updated'} {pr['html_url']}"


def template_values(args: argparse.Namespace) -> Dict[str, str]:
    def read(path: str) -> str:
        return Path(path).read_text(encoding="utf-8")

    return {
        "why": read(args.why),
        "changes": read(args.changes),
        "changelogs": read(args.changelogs),
        "diff": read(args.diff),
        "ci": read(args.ci),
        "run_url": args.run_url,
        "branch": args.base,
        "version": parse_version(read(args.version_file))[0],
        "snapshot_date": snapshot_date(args.new_pins),
    }


# ── CI of the pull request ───────────────────────────────────────────────────


def circleci_post(token: str, path: str, data: Dict[str, Any]) -> Any:
    request = urllib.request.Request(
        f"{CIRCLECI_API}{path}",
        method="POST",
        data=json.dumps(data).encode(),
        headers={
            "Circle-Token": token,
            "Content-Type": "application/json",
            "Accept": "application/json",
            "User-Agent": USER_AGENT,
        },
    )
    try:
        with urllib.request.urlopen(request, timeout=60) as response:
            text = response.read().decode()
    except urllib.error.HTTPError as err:
        raise RuntimeError(f"HTTP {err.code}: {err.read().decode(errors='replace')[:300]}") from err
    except (urllib.error.URLError, OSError) as err:
        raise RuntimeError(str(err)) from err
    return json.loads(text) if text else None


def parse_run(spec: str) -> Run:
    """'<label>|<pipeline definition id>|<parameters as a JSON object>'."""
    label, _, rest = spec.partition("|")
    definition, _, parameters = rest.partition("|")
    if not label or not re.fullmatch(r"[0-9a-f]{8}(-[0-9a-f]{4}){3}-[0-9a-f]{12}", definition):
        raise ValueError(f"not '<label>|<pipeline definition id>|<parameters>': {spec!r}")
    values = json.loads(parameters)
    if not isinstance(values, dict):
        raise ValueError(f"the parameters of {label} are no JSON object: {parameters!r}")
    return label, definition, values


def start_ci(
    token: str, branch: str, runs: List[Run], post: Callable[[str, str, Dict[str, Any]], Any] = circleci_post
) -> Tuple[str, bool]:
    """Starts each run's pipeline on branch: (Markdown links, all started)."""
    lines: List[str] = []
    started = True
    for label, definition, parameters in runs:
        shown = f"{label} `{json.dumps(parameters, sort_keys=True)}`"
        try:
            if not token:
                raise RuntimeError("COREDB_INFRA_CIRCLECI_TOKEN is not set (coredb-automated-push context)")
            result = post(
                token,
                f"/project/{CIRCLECI_PROJECT}/pipeline/run",
                {
                    "definition_id": definition,
                    "config": {"branch": branch},
                    "checkout": {"branch": branch},
                    "parameters": parameters,
                },
            )
            number = int(result["number"])
            lines.append(f"- {shown}: [pipeline {number}](https://app.circleci.com/pipelines/{CIRCLECI_PROJECT}/{number})")
        except (RuntimeError, KeyError, TypeError, ValueError) as err:
            started = False
            lines.append(f"- {shown}: not started ({err})")
    return "\n".join(lines) + "\n", started


def main(argv: List[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    cmp = sub.add_parser("compare")
    cmp.add_argument("--lists", required=True, type=Path)
    cmp.add_argument("--base-ref", required=True, help="e.g. ubuntu:26.04")
    cmp.add_argument("--old", required=True, help="'<digest> <snapshot>' in VERSIONS")
    cmp.add_argument("--new", required=True, help="'<digest> <snapshot>' of this run")
    cmp.add_argument("--markdown", required=True, type=Path)
    exp = sub.add_parser("explain")
    exp.add_argument("--lists", required=True, type=Path)
    exp.add_argument("--base-ref", required=True, help="e.g. ubuntu:26.04")
    exp.add_argument("--old", required=True, help="'<digest> <snapshot>' replaced")
    exp.add_argument("--new", required=True, help="'<digest> <snapshot>' proposed")
    exp.add_argument("--out", required=True, type=Path)
    log = sub.add_parser("changelog")
    log.add_argument("--file", required=True, type=Path, help="the CHANGELOG, changed in place")
    log.add_argument("--pins", required=True, help="'<digest> <snapshot>' proposed")
    log.add_argument("--cves", required=True, type=Path, help="the CVEs fixed, one per line")
    log.add_argument("--packages", required=True, type=Path,
                     help="the updated source packages, '<name> <version>' per line")
    mil = sub.add_parser("milestone")
    mil.add_argument("version_file", type=Path)
    ci = sub.add_parser("start-ci")
    ci.add_argument("--branch", required=True)
    ci.add_argument("--run", required=True, action="append", type=parse_run,
                    help="'<label>|<pipeline definition id>|<parameters as JSON>', repeatable")
    ci.add_argument("--markdown", required=True, type=Path)
    for name in ("render", "open-pr"):
        pr = sub.add_parser(name)
        pr.add_argument("--template", required=True)
        for option in ("why", "changes", "changelogs", "diff", "ci"):
            pr.add_argument(f"--{option}", required=True, help="a file")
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
        elif args.command == "explain":
            result = explain(args.lists, args.base_ref, args.old, args.new)
            args.out.mkdir(parents=True, exist_ok=True)
            (args.out / "why.md").write_text(result.why, encoding="utf-8")
            (args.out / "changelogs.md").write_text(result.changelogs, encoding="utf-8")
            (args.out / "cves.txt").write_text("".join(f"{cve}\n" for cve in result.cves), encoding="utf-8")
            (args.out / "packages.txt").write_text(
                "".join(f"{name} {result.packages[name]}\n" for name in sorted(result.packages)), encoding="utf-8"
            )
            print(result.why)
        elif args.command == "changelog":
            cves = args.cves.read_text(encoding="utf-8").split()
            if any(not CVE.fullmatch(cve) for cve in cves):
                raise ValueError(f"{args.cves} lists something else than CVEs: {cves}")
            packages: Dict[str, str] = {}
            for line in args.packages.read_text(encoding="utf-8").splitlines():
                parts = line.split()
                if not parts:
                    continue
                if len(parts) != 2 or not SOURCE_PACKAGE.fullmatch(parts[0]):
                    raise ValueError(f"{args.packages}: not a '<source package> <version>' line: {line!r}")
                packages[parts[0]] = parts[1]
            text = update_changelog(
                args.file.read_text(encoding="utf-8"), snapshot_date(args.pins), cves, packages
            )
            args.file.write_text(text, encoding="utf-8")
        elif args.command == "milestone":
            print(milestone(args.version_file.read_text(encoding="utf-8")))
        elif args.command == "start-ci":
            markdown, started = start_ci(os.environ.get("COREDB_INFRA_CIRCLECI_TOKEN", ""), args.branch, args.run)
            args.markdown.write_text(markdown, encoding="utf-8")
            print(markdown, end="")
            return 0 if started else 1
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
