#!/usr/bin/env python3
"""Maintain the download hub feed of arango.ai/downloads (download-hub-v2.json).

The feed lists per branch ("4.0", "3.12", ...) the releases, previews and the one
latest nightly with all artifact names, sizes (MiB, floor) and SHA256 sums.

  migrate  convert the old feed (donwload-hub.json) into the v2 layout
  release  add/replace a release or preview from the meta.json that the release
           build (oskar makeSnippets) writes to stage1/stage2 snippets
  nightly  replace the branch's nightly from the published nightly tree
           (gs://download.arangodb.com/nightly/<X.Y> or its https URL)

--hub (default: $DOWNLOAD_HUB_URL) and --out may be local files or gs://
objects. Writing to gs:// is safe:
the object is read once with its generation, an unchanged result is not
written, otherwise exactly one backup (<object>.backup, overwritten each time)
is copied from that very generation and the new content is uploaded with
if-generation-match, so a concurrent writer makes this run fail instead of
being overwritten. Needs gcloud (preferred) or gsutil for gs://.
"""
import argparse
import hashlib
import os
import html
import json
import re
import shutil
import subprocess
import sys
import tempfile
import urllib.error
import urllib.request

DOWNLOAD = "https://download.arangodb.com"
HUB_ENV = "DOWNLOAD_HUB_URL"
CACHE_CONTROL = "public, max-age=300"
MIB = 1024 * 1024
UA = {"User-Agent": "arangodb-download-hub/1"}
CHANNELS = ("releases", "nightlies", "previews")
SECRET_KEYS = re.compile(r"LICENSE_KEY")
ARCH_OF = {"amd64": "x86_64", "x86_64": "x86_64", "arm64": "aarch64", "aarch64": "aarch64"}
SBOMS = (".sbom.cdx.json", ".sbom.spdx.json")
TRIVY = (".trivy.json", ".trivy.log")


def die(msg):
    sys.exit(f"download-hub: {msg}")


# ---------------------------------------------------------------- versions

VRE = re.compile(r"^(\d+)\.(\d+)\.(\d+)(.*)$")
PRE = {"devel": 0, "alpha": 1, "beta": 2, "milestone": 3, "preview": 4, "rc": 5}  # oskar order


def vparts(v):
    m = VRE.match(v)
    if not m:
        die(f"bad version {v!r}")
    return int(m[1]), int(m[2]), int(m[3]), m[4]


def branch_of(v):
    major, minor, _, _ = vparts(v)
    return f"{major}.{minor}"


def packages_of(v):
    major, minor, _, _ = vparts(v)
    return f"{major}.{minor}"


def channel_of(v):
    rest = vparts(v)[3]
    if "nightly" in rest:
        return "nightlies"
    if re.match(r"^-(devel|alpha|beta|milestone|preview|rc)", rest):
        return "previews"
    return "releases"


def vkey(v):
    """3.12.9 < 3.12.9-1 < 3.12.9-4 < 3.12.10; 4.0.0-alpha.1 < -beta.1 < -rc.1 < 4.0.0"""
    major, minor, patch, rest = vparts(v)
    m = re.match(r"^-(devel|alpha|beta|milestone|preview|rc)\.?(\d*)", rest)
    if m:
        tail = (0, PRE[m[1]], int(m[2] or 0))
    elif re.match(r"^-(\d+)$", rest):
        tail = (1, int(rest[1:]), 0)
    else:
        tail = (1, 0, 0)  # GA, also "-nightly.<date>" (compared by date below)
    m = re.search(r"nightly\.(\d+)", rest)
    return (major, minor, patch) + tail + (int(m[1]) if m else 0,)


def bkey(b):
    return tuple(int(x) for x in b.split("."))


# ---------------------------------------------------------------- storage

class Store:
    """Local file or gs:// object; remembers the generation read."""

    def __init__(self, path):
        self.path = path
        self.gs = path.startswith("gs://")
        self.generation = None
        self.tool = None
        if self.gs:
            self.tool = "gcloud" if shutil.which("gcloud") else "gsutil" if shutil.which("gsutil") else None
            if not self.tool:
                die("gcloud or gsutil is needed for gs://")

    def _run(self, args, data=None, check=True):
        r = subprocess.run(args, input=data, capture_output=True)
        if check and r.returncode:
            die(f"{' '.join(args[:3])} failed: {r.stderr.decode(errors='replace').strip()}")
        return r

    def read(self):
        """returns bytes or None if missing"""
        if not self.gs:
            try:
                with open(self.path, "rb") as f:
                    return f.read()
            except FileNotFoundError:
                return None
        if self.tool == "gcloud":
            r = self._run(["gcloud", "storage", "objects", "describe", self.path,
                           "--format=value(generation)"], check=False)
            if r.returncode:
                if b"NotFound" in r.stderr or b"not found" in r.stderr.lower() or b"404" in r.stderr:
                    self.generation = 0
                    return None
                die(f"describe {self.path}: {r.stderr.decode(errors='replace').strip()}")
            self.generation = int(r.stdout.decode().strip())
            return self._run(["gcloud", "storage", "cat", f"{self.path}#{self.generation}"]).stdout
        r = self._run(["gsutil", "stat", self.path], check=False)
        if r.returncode:
            if b"No URLs matched" in r.stderr:
                self.generation = 0
                return None
            die(f"stat {self.path}: {r.stderr.decode(errors='replace').strip()}")
        self.generation = int(re.search(rb"Generation:\s+(\d+)", r.stdout)[1])
        return self._run(["gsutil", "cat", f"{self.path}#{self.generation}"]).stdout

    def write(self, data, old):
        """data/old: bytes; old is what read() returned (None = did not exist)"""
        if old == data:
            print(f"{self.path}: unchanged, nothing written")
            return
        if not self.gs:
            if old is not None:
                with open(self.path + ".backup", "wb") as f:
                    f.write(old)
            with open(self.path, "wb") as f:
                f.write(data)
            print(f"{self.path}: written" + (" (previous in .backup)" if old is not None else ""))
            return
        if self.generation is None:
            die("internal: write without read")
        if old is not None:
            src = f"{self.path}#{self.generation}"
            if self.tool == "gcloud":
                self._run(["gcloud", "storage", "cp", src, self.path + ".backup"])
            else:
                self._run(["gsutil", "cp", src, self.path + ".backup"])
        with tempfile.NamedTemporaryFile(suffix=".json") as tmp:
            tmp.write(data)
            tmp.flush()
            if self.tool == "gcloud":
                r = self._run(["gcloud", "storage", "cp", tmp.name, self.path,
                               f"--if-generation-match={self.generation}",
                               "--content-type=application/json",
                               f"--cache-control={CACHE_CONTROL}"], check=False)
            else:
                r = self._run(["gsutil", "-h", f"x-goog-if-generation-match:{self.generation}",
                               "-h", "Content-Type:application/json",
                               "-h", f"Cache-Control:{CACHE_CONTROL}",
                               "cp", tmp.name, self.path], check=False)
        if r.returncode:
            err = r.stderr.decode(errors="replace")
            if "412" in err or "Precondition" in err or "precondition" in err:
                die(f"{self.path} was changed by someone else meanwhile (generation "
                    f"{self.generation}); nothing overwritten, just run again")
            die(f"upload {self.path}: {err.strip()}")
        print(f"{self.path}: written" + (" (previous generation in .backup)" if old is not None else ""))


def load_json(data, what):
    try:
        return json.loads(data)
    except ValueError as e:
        die(f"{what} is not valid JSON: {e}")


def dump(hub):
    return (json.dumps(hub, indent="\t", ensure_ascii=False) + "\n").encode()


# ---------------------------------------------------------------- hub shape

def empty_branch():
    return {"status": "active", "eol_date": None, "releases": {}, "nightlies": {}, "previews": {}}


def normalize(hub):
    """latest first, branches newest first, versions newest first"""
    latest = hub.get("latest") or {}
    out = {"latest": {"stable": dict(sorted((latest.get("stable") or {}).items(), key=lambda x: bkey(x[0]), reverse=True)),
                      "preview": dict(sorted((latest.get("preview") or {}).items(), key=lambda x: bkey(x[0]), reverse=True))}}
    for b in sorted((k for k in hub if k != "latest"), key=bkey, reverse=True):
        br = hub[b]
        for ch in CHANNELS:
            br[ch] = dict(sorted(br.get(ch, {}).items(), key=lambda x: vkey(x[0]), reverse=True))
        out[b] = br
    return out


def validate(hub):
    if set(hub["latest"]) != {"stable", "preview"}:
        die("latest must have exactly stable and preview")
    for b, br in hub.items():
        if b == "latest":
            continue
        if not re.match(r"^\d+(\.\d+)?$", b):
            die(f"unexpected top level key {b!r}")
        for ch in CHANNELS:
            for v, e in br[ch].items():
                if branch_of(v) != b or channel_of(v) != ch:
                    die(f"{v} does not belong to {b}/{ch}")
                if not e.get("artifacts"):
                    die(f"{v} has no artifacts")
                for a, fields in e["artifacts"].items():
                    for k, val in fields.items():
                        if SECRET_KEYS.search(k):
                            die(f"{v}/{a} carries {k}")
                        if not isinstance(val, str):
                            die(f"{v}/{a}/{k} is not a string")
        if len(br["nightlies"]) > 1:
            die(f"{b} has more than one nightly")
    for ch, m in hub["latest"].items():
        for b, v in m.items():
            src = br_get = hub.get(b, {}).get("releases" if ch == "stable" else "previews", {})
            if v not in src:
                die(f"latest.{ch}.{b} = {v} is not in {b}")
    return hub


def put_entry(hub, version, artifacts, extra=None):
    b, ch = branch_of(version), channel_of(version)
    br = hub.setdefault(b, empty_branch())
    entry = {"edition": "enterprise"}
    entry.update(extra or {})
    entry["artifacts"] = artifacts
    if ch == "nightlies":
        br["nightlies"] = {}  # one nightly per branch
    br[ch][version] = entry
    if ch != "nightlies":
        lane = hub["latest"]["stable" if ch == "releases" else "preview"]
        cur = lane.get(b)
        newer = cur is None or vkey(version) >= vkey(cur)
        # a branch with a stable release has no "latest preview" any more
        if ch == "previews" and hub["latest"]["stable"].get(b):
            newer = False
        if newer:
            lane[b] = version
        if ch == "releases":
            hub["latest"]["preview"].pop(b, None)
    return b, ch


# ---------------------------------------------------------------- artifact helpers

OPTIONAL = re.compile(r"^(SIGNATURE_SUFFIX|SBOM_SUFFIXES|TRIVY_SUFFIXES|DOCKER_IMAGE_FIPS|DOCKER_FIPS_IMAGE|"
                      r"DOCKER_REPORTS_URL|DOCKER_DEB_IMAGE|TARGZ_(NAME|SHA256|SIZE)_DEBUG_SYMBOLS)$")


def clean(fields):
    """no secrets; optional fields only when they have a value"""
    return {k: v for k, v in sorted(fields.items())
            if not SECRET_KEYS.search(k) and not (OPTIONAL.match(k) and v == "")}


def split_targz(art):
    """old feed/meta: TARGZ_* inside debian/rpm (old) or tgz-enterprise-<arch> (meta)
    -> linux-enterprise-<x86_64|aarch64>; deb/rpm lose their TARGZ_* copy"""
    out = {}
    linux = {}
    for name, fields in art.items():
        fields = clean(fields)
        m = re.match(r"^(debian|rpm)-enterprise-(\w+)$", name)
        t = re.match(r"^tgz-enterprise-(\w+)$", name)
        if t:
            linux[ARCH_OF[t[1]]] = fields
            continue
        if m and any(k.startswith("TARGZ_") for k in fields):
            arch = ARCH_OF[m[2]]
            tgz = {k: v for k, v in fields.items() if k.startswith("TARGZ_")}
            if m[1] == "debian" or arch not in linux:
                base = {k: v for k, v in fields.items()
                        if (k.startswith("ARANGODB_") and not k.startswith("ARANGODB_RPM_")) or k == "DOWNLOAD_LINK"}
                if arch in linux and {k: v for k, v in linux[arch].items() if k.startswith("TARGZ_")} != tgz:
                    die(f"{name}: TARGZ_* differ between debian and rpm")
                linux[arch] = dict(sorted({**base, **tgz}.items()))
            fields = {k: v for k, v in fields.items() if not k.startswith("TARGZ_")}
        out[name] = fields
    for arch in sorted(linux, reverse=True):  # x86_64, aarch64 like the draft
        out[f"linux-enterprise-{arch}"] = linux[arch]
    return out


def split_docker(fields, major, fips):
    """4.x: one server, one client tools and optionally a FIPS server image"""
    fields = clean(fields)
    if major < 4:
        return fields
    out = {k: v for k, v in fields.items() if not k.startswith("DOCKER_") or k == "DOCKER_REPORTS_URL"}
    server = fields.get("DOCKER_SERVER_IMAGE") or fields.get("DOCKER_IMAGE")
    client = fields.get("DOCKER_CLIENT_IMAGE") or fields.get("DOCKER_IMAGE_CLIENT")
    fimage = fields.get("DOCKER_FIPS_IMAGE") or fields.get("DOCKER_IMAGE_FIPS")
    out["DOCKER_SERVER_IMAGE"] = server
    if client:
        out["DOCKER_CLIENT_IMAGE"] = client
    if fips and fimage:
        out["DOCKER_FIPS_IMAGE"] = fimage
    return dict(sorted(out.items()))


# ---------------------------------------------------------------- migrate

def cmd_migrate(old, drop):
    hub = {"latest": {"stable": {}, "preview": {}}}
    latest = old.get("latest") or {}
    if "stable" in latest or "preview" in latest:
        hub["latest"] = {"stable": dict(latest.get("stable") or {}), "preview": dict(latest.get("preview") or {})}
    else:
        hub["latest"]["stable"] = dict(latest)
    for b, br in old.items():
        if not isinstance(br, dict) or "releases" not in br or b in drop:
            continue
        nb = {"status": br.get("status", "active"), "eol_date": br.get("eol_date")}
        for ch in CHANNELS:
            nb[ch] = {}
            for v, e in (br.get(ch) or {}).items():
                ne = {k: x for k, x in e.items() if k != "artifacts"}
                art = split_targz(e.get("artifacts") or {})
                major = vparts(v)[0]
                for a in list(art):
                    if a.startswith(("docker-", "k8s-")):
                        art[a] = split_docker(art[a], major, True) if a.startswith("docker-") else clean(art[a])
                ne["artifacts"] = art
                nb[ch][v] = ne
        hub[b] = nb
    for lane in hub["latest"].values():
        for b in [b for b in lane if b in drop]:
            del lane[b]
    return hub


# ---------------------------------------------------------------- release

def cmd_release(hub, meta, source_meta, fips, pkg_dir=None, deb_image=False):
    version = None
    for k, v in meta.items():
        if isinstance(v, dict) and v.get("ARANGODB_VERSION"):
            version = v["ARANGODB_VERSION"]
            break
    if not version:
        die("meta.json has no ARANGODB_VERSION")
    major = vparts(version)[0]
    art = {}
    src = (source_meta or {}).get("source") or meta.get("source")
    if src:
        if src.get("ARANGODB_VERSION") != version:
            die(f"source meta is for {src.get('ARANGODB_VERSION')}, not {version}")
        art["source"] = clean(src)
    for k, v in meta.items():
        if k in ("serial", "source") or not isinstance(v, dict):
            continue
        if v.get("ARANGODB_VERSION") != version:
            die(f"meta {k} is for {v.get('ARANGODB_VERSION')}, not {version}")
        if k.endswith("-community"):
            continue
        art[k] = v
    if major >= 4 and "docker-enterprise" in art:
        dock = art["docker-enterprise"]
        art["docker-enterprise"] = split_docker(dock, major, fips)
        if "k8s-enterprise" in art:
            k8s = clean(art["k8s-enterprise"])
            fimage = dock.get("DOCKER_IMAGE_FIPS") or dock.get("DOCKER_FIPS_IMAGE")
            if fips and fimage:
                k8s["DOCKER_FIPS_IMAGE"] = fimage
            art["k8s-enterprise"] = dict(sorted(k8s.items()))
    if major < 4 and deb_image and "docker-enterprise" in art:
        dock = clean(art["docker-enterprise"])
        dock["DOCKER_DEB_IMAGE"] = dock["DOCKER_IMAGE"] + "-deb"
        art["docker-enterprise"] = dict(sorted(dock.items()))
    art = split_targz(art)
    if pkg_dir:
        enrich_from_packages(art, version, pkg_dir)
    return version, art


def sha256_of(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def enrich_from_packages(art, version, pkg_dir):
    """what the release meta.json does not carry, from the release's
    Enterprise/Linux directory (stage2): the debug symbols TAR.GZ, signature and
    SBOM presence (404/408a) and the download directory URL"""
    import os
    for name, fields in art.items():
        m = re.match(r"^(linux|objectfiles)-enterprise-(x86_64|aarch64)$", name)
        if not m:
            continue
        files = []
        if m[1] == "linux":
            server = fields.get("TARGZ_NAME_SERVER", "")
            dbg = server.replace("-linux-", "-dbg-linux-", 1)
            if dbg != server and "TARGZ_NAME_DEBUG_SYMBOLS" not in fields and os.path.isfile(f"{pkg_dir}/{dbg}"):
                fields["TARGZ_NAME_DEBUG_SYMBOLS"] = dbg
                fields["TARGZ_SHA256_DEBUG_SYMBOLS"] = sha256_of(f"{pkg_dir}/{dbg}")
                fields["TARGZ_SIZE_DEBUG_SYMBOLS"] = mib(os.path.getsize(f"{pkg_dir}/{dbg}"))
            files = [fields[k] for k in fields if k.startswith("TARGZ_NAME_") and fields[k]]
        else:
            files = [fields["OBJECTFILES_TAR_GZ"]]
        for f in files:
            if not os.path.isfile(f"{pkg_dir}/{f}"):
                die(f"{f} ({name}) is not in {pkg_dir}")
        if all(os.path.isfile(f"{pkg_dir}/{f}.asc") for f in files):
            fields["SIGNATURE_SUFFIX"] = ".asc"
        if m[1] == "linux" and all(os.path.isfile(f"{pkg_dir}/{f}{s}") for f in files for s in SBOMS):
            fields["SBOM_SUFFIXES"] = " ".join(SBOMS)
        if m[1] == "linux" and all(os.path.isfile(f"{pkg_dir}/{f}{s}") for f in files for s in TRIVY):
            fields["TRIVY_SUFFIXES"] = " ".join(TRIVY)
        if fields.get("DOWNLOAD_LINK") and fields.get("ARANGODB_REPO"):
            fields["DOWNLOAD_BASE_URL"] = (f"{DOWNLOAD}/{fields['DOWNLOAD_LINK'].lstrip('/')}/"
                                           f"{fields['ARANGODB_REPO']}/Enterprise/Linux/")
        art[name] = dict(sorted(fields.items()))


# ---------------------------------------------------------------- nightly

def fetch(url):
    if url.startswith("gs://"):
        tool = ["gcloud", "storage", "cat"] if shutil.which("gcloud") else ["gsutil", "cat"]
        r = subprocess.run(tool + [url], capture_output=True)
        return r.stdout if r.returncode == 0 else None
    try:
        with urllib.request.urlopen(urllib.request.Request(url, headers=UA), timeout=60) as r:
            return r.read()
    except urllib.error.HTTPError as e:
        if e.code == 404:
            return None
        raise


def listing(root):
    """{relative path: size in bytes} below root (gs:// or https)"""
    if root.startswith("gs://"):
        if shutil.which("gcloud"):
            args = ["gcloud", "storage", "ls", "-l", "-r", root + "/"]
        else:
            args = ["gsutil", "ls", "-l", "-r", root + "/"]
        r = subprocess.run(args, capture_output=True, text=True)
        if r.returncode:
            die(f"listing {root}: {r.stderr.strip()}")
        out = {}
        for line in r.stdout.splitlines():
            m = re.match(r"^\s*(\d+)\s+\S+\s+(gs://\S+)$", line)
            if m and m[2].startswith(root + "/"):
                out[m[2][len(root) + 1:]] = int(m[1])
        return out
    out = {}

    def walk(rel):
        page = fetch(f"{root}/{rel}index.html")
        if page is None:
            return
        for href in re.findall(r'href="([^"]+)"', page.decode(errors="replace")):
            href = html.unescape(href)
            if href.startswith(("..", "/", "http")) or href == "index.html":
                continue
            if href.endswith("/index.html"):
                walk(rel + href[:-len("index.html")])
            else:
                out[rel + href] = None
    walk("")
    for p in out:
        if re.search(r"\.(tar\.gz|deb|rpm)$", p):
            req = urllib.request.Request(f"{root}/{p}", method="HEAD", headers=UA)
            with urllib.request.urlopen(req, timeout=60) as r:
                out[p] = int(r.headers["Content-Length"])
    return out


def mib(n):
    return str(n // MIB)


def cmd_nightly(hub, root):
    root = root.rstrip("/")
    info = fetch(f"{root}/sourceInfo.json")
    if info is None:
        die(f"{root}/sourceInfo.json not found")
    version = load_json(info, "sourceInfo.json")["VERSION"]
    major = vparts(version)[0]
    pk = packages_of(version)
    if channel_of(version) != "nightlies":
        die(f"{version} is not a nightly version")
    pkg = f"arangodb{major}e"
    report = f"Linux/{pkg}-{version}.txt"
    txt = fetch(f"{root}/{report}")
    if txt is None:
        die(f"{root}/{report} not found")
    files = listing(root)
    sha = {}
    arch_dir = None
    for line in txt.decode(errors="replace").splitlines():
        m = re.match(r"^(x86_64|aarch64):\s*$", line)
        if m:
            arch_dir = m[1]
        m = re.match(r"^\s+(\S+\.(?:tar\.gz|deb|rpm))\s+[\d.]+\s+([0-9a-f]{64})\s*$", line)
        if m and arch_dir:
            sha[f"Linux/{arch_dir}/{m[1]}"] = m[2]
    if not sha:
        die(f"no packages in {report}")
    for p in sha:
        if p not in files:
            die(f"{p} is in {report} but not published")

    web = f"{DOWNLOAD}/nightly/{pk}"

    def base(arch_dir):
        return {"ARANGODB_DOWNLOAD_WARNING": "", "ARANGODB_EDITION": "Enterprise",
                "ARANGODB_PACKAGES": pk, "ARANGODB_PKG_NAME": pkg,
                "ARANGODB_REPO": f"nightly/{pk}", "ARANGODB_VERSION": version,
                "ARANGODB_VERSION_RELEASE_NUMBER": "", "DOWNLOAD_LINK": "",
                "DOWNLOAD_BASE_URL": f"{web}/Linux/{arch_dir}/"}

    def extras(paths, sbom=True):
        out = {}
        if all(p + ".asc" in files for p in paths):
            out["SIGNATURE_SUFFIX"] = ".asc"
        if sbom and all(p + s in files for p in paths for s in SBOMS):
            out["SBOM_SUFFIXES"] = " ".join(SBOMS)
        if sbom and all(p + s in files for p in paths for s in TRIVY):
            out["TRIVY_SUFFIXES"] = " ".join(TRIVY)
        return out

    def fill(d, prefix, role, path):
        name = path.rsplit("/", 1)[1]
        d[f"{prefix}_NAME_{role}"] = name
        d[f"{prefix}_SHA256_{role}"] = sha[path]
        d[f"{prefix}_SIZE_{role}"] = mib(files[path])

    v = re.escape(version)
    art = {}
    for arch_dir in ("x86_64", "aarch64"):
        mine = sorted(p for p in sha if p.startswith(f"Linux/{arch_dir}/"))
        groups = {"tgz": {}, "obj": {}, "deb": {}, "rpm": {}}
        debver = rpmup = rpmrev = None
        for p in mine:
            n = p.rsplit("/", 1)[1]
            m = re.match(rf"^{pkg}-(client-|dbg-)?linux-{v}_(x86_64|arm64)\.tar\.gz$", n)
            if m:
                groups["tgz"][{"client-": "CLIENT", "dbg-": "DEBUG_SYMBOLS"}.get(m[1], "SERVER")] = p
                continue
            m = re.match(rf"^{pkg}-linux-object_files_RelWithDebInfo-{v}_(x86_64|aarch64)\.tar\.gz$", n)
            if m:
                groups["obj"]["TAR_GZ"] = p
                continue
            m = re.match(rf"^{pkg}(-client|-dbg)?_(\S+)_(amd64|arm64)\.deb$", n)
            if m:
                groups["deb"][{"-client": "CLIENT", "-dbg": "DEBUG_SYMBOLS"}.get(m[1], "SERVER")] = p
                debver = m[2]
                continue
            m = re.match(rf"^{pkg}(-client|-debuginfo)?-([^-]+)-([^-]+)\.(x86_64|aarch64)\.rpm$", n)
            if m:
                groups["rpm"][{"-client": "CLIENT", "-debuginfo": "DEBUG_SYMBOLS"}.get(m[1], "SERVER")] = p
                rpmup, rpmrev = m[2], m[3]
                continue
            die(f"unknown package {p}")
        deb_arch = "amd64" if arch_dir == "x86_64" else "arm64"
        if groups["deb"]:
            d = base(arch_dir)
            d["DEBIAN_VERSION"] = debver
            for role, p in groups["deb"].items():
                fill(d, "DEBIAN", role, p)
            d.update(extras(list(groups["deb"].values())))
            art[f"debian-enterprise-{deb_arch}"] = dict(sorted(d.items()))
        if groups["rpm"]:
            d = base(arch_dir)
            d["ARANGODB_RPM_UPSTREAM"], d["ARANGODB_RPM_REVISION"] = rpmup, rpmrev
            for role, p in groups["rpm"].items():
                fill(d, "RPM", role, p)
            d.update(extras(list(groups["rpm"].values())))
            art[f"rpm-enterprise-{arch_dir}"] = dict(sorted(d.items()))
        if groups["tgz"]:
            if "SERVER" not in groups["tgz"]:
                die(f"no server TAR.GZ for {arch_dir}")
            d = base(arch_dir)
            for role, p in groups["tgz"].items():
                fill(d, "TARGZ", role, p)
            d.update(extras(list(groups["tgz"].values())))
            art[f"linux-enterprise-{arch_dir}"] = dict(sorted(d.items()))
        if groups["obj"]:
            d = base(arch_dir)
            p = groups["obj"]["TAR_GZ"]
            d["OBJECTFILES_TAR_GZ"] = p.rsplit("/", 1)[1]
            d["OBJECTFILES_SHA256_TAR_GZ"] = sha[p]
            d["OBJECTFILES_SIZE_TAR_GZ"] = mib(files[p])
            d.update(extras([p], sbom=False))
            art[f"objectfiles-enterprise-{arch_dir}"] = dict(sorted(d.items()))

    # images: one publish report per image in Docker/
    images = sorted(set(re.findall(rf"^Docker/arangodb_([a-z0-9-]+)_{v}\.txt$", "\n".join(files), re.M)))
    if images:
        d = {"ARANGODB_DOWNLOAD_WARNING": "", "ARANGODB_EDITION": "Enterprise", "ARANGODB_PACKAGES": pk,
             "ARANGODB_PKG_NAME": pkg, "ARANGODB_REPO": f"nightly/{pk}", "ARANGODB_VERSION": version,
             "ARANGODB_VERSION_RELEASE_NUMBER": ""}
        role = {"core-preview": "DOCKER_SERVER_IMAGE", "client-tools-preview": "DOCKER_CLIENT_IMAGE",
                "core-fips-preview": "DOCKER_FIPS_IMAGE", "enterprise-preview": "DOCKER_IMAGE"}
        for img in images:
            if img not in role:
                die(f"unknown image {img}")
            d[role[img]] = f"arangodb/{img}:{version}"
        # 3.x: the Debian based variant of the image has its own report <tag>-deb
        if major < 4 and f"Docker/arangodb_enterprise-preview_{version}-deb.txt" in files:
            d["DOCKER_DEB_IMAGE"] = f"arangodb/enterprise-preview:{version}-deb"
        if major >= 4 and "DOCKER_SERVER_IMAGE" not in d:
            die("no core-preview image published")
        d["DOCKER_REPORTS_URL"] = f"{web}/Docker/"
        art["docker-enterprise"] = dict(sorted(d.items()))
    elif major >= 4:
        die("no image reports in Docker/")

    extra = {"report": f"{web}/{report}"}
    return version, dict(sorted(art.items())), extra


# ---------------------------------------------------------------- main

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    m = sub.add_parser("migrate", help="old donwload-hub.json -> v2 layout")
    m.add_argument("--old", required=True)
    m.add_argument("--drop-branch", action="append", default=[])
    r = sub.add_parser("release", help="add a release/preview from its meta.json")
    r.add_argument("--meta", required=True, help="Enterprise snippets meta.json of the release")
    r.add_argument("--source-meta", help="meta.json with the source block (Community snippets), if not in --meta")
    r.add_argument("--fips", choices=["yes", "no"], required=True, help="whether the FIPS image was released (4.x)")
    r.add_argument("--deb-image", choices=["yes", "no"], default="no",
                   help="whether the Debian based image <DOCKER_IMAGE>-deb was released (3.x)")
    r.add_argument("--pkg-dir", help="the release's Enterprise/Linux directory (stage2): adds the debug "
                                     "symbols TAR.GZ, .asc/SBOM presence and the download URL")
    n = sub.add_parser("nightly", help="replace the branch's nightly from the published nightly tree")
    n.add_argument("--from", dest="root", required=True,
                   help="gs://download.arangodb.com/nightly/<X.Y> or https://download.arangodb.com/nightly/<X.Y>")
    for p in (m, r, n):
        p.add_argument("--hub", default=os.environ.get(HUB_ENV), help=f"feed to update (file or gs://); default: ${HUB_ENV}")
        p.add_argument("--out", help="where to write (default: --hub)")
        p.add_argument("--dry-run", action="store_true", help="print the result instead of writing")
    a = ap.parse_args()
    if not a.hub:
        die(f"no feed given: use --hub or set {HUB_ENV}")

    out = Store(a.out or a.hub)
    old_out = out.read()
    if a.cmd == "migrate":
        hub = cmd_migrate(load_json(Store(a.old).read() or die(f"{a.old} missing"), a.old), set(a.drop_branch))
        what = f"migrated {a.old}"
    else:
        cur = old_out if (a.out or a.hub) == a.hub else Store(a.hub).read()
        if cur is None:
            die(f"{a.hub} does not exist (create it with migrate)")
        hub = load_json(cur, a.hub)
        if a.cmd == "release":
            meta = load_json(Store(a.meta).read() or die(f"{a.meta} missing"), a.meta)
            smeta = load_json(Store(a.source_meta).read(), a.source_meta) if a.source_meta else None
            version, art = cmd_release(hub, meta, smeta, a.fips == "yes", a.pkg_dir, a.deb_image == "yes")
            extra = None
        else:
            version, art, extra = cmd_nightly(hub, a.root)
        b, ch = put_entry(hub, version, art, extra)
        what = f"{b}/{ch}/{version} ({', '.join(art)})"
    hub = validate(normalize(hub))
    data = dump(hub)
    print(what)
    if a.dry_run:
        sys.stdout.write(data.decode())
        return
    out.write(data, old_out)


if __name__ == "__main__":
    main()
