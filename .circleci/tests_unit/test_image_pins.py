"""
All pipelines must pin the same build image and the same test image tag, as
written by the infrastructure pipeline's commit-image-tags job. A partly
resolved merge or rebase of that commit otherwise leaves some pipelines on an
older image.

The digests of these images live in VERSIONS only (<KEY>_SHA256, see
scripts/ci/image-pins.sh); the pipelines check their tags against them.

The images are built from pinned sources too: each family (product, build,
test) on one ubuntu base at <FAMILY>_BASE_SHA256 with the packages of the
archive snapshot <FAMILY>_BASE_SNAPSHOT, every other base by digest, and
downloads at fixed versions with checksums.

Run from the .circleci directory: python -m pytest tests_unit/test_image_pins.py
"""

import os
import re
import shutil
import subprocess
from pathlib import Path

import pytest
import yaml

CIRCLECI = Path(__file__).parent.parent
ROOT = CIRCLECI.parent
VERSIONS = ROOT / "VERSIONS"
PINS = ROOT / "scripts" / "ci" / "image-pins.sh"
DOCKER = ROOT / "scripts" / "docker"
IMAGES = {
    "build": re.compile(r'public\.ecr\.aws/b0b8h2r4/arangodb/ubuntubuildarangodb-\d+:[^ "]+'),
    "test": re.compile(r'public\.ecr\.aws/b0b8h2r4/test-ubuntu:[^ "]+'),
}
DIGEST_KEYS = (
    ["BUILD_IMAGE_SHA256", "TEST_IMAGE_SHA256", "RTA_IMAGE_SHA256", "PRODUCT_BASE_SHA256"]
    + [
        f"TEST_IMAGE_{s}_SHA256"
        for s in (
            "GO", "JS", "PYTHON", "JAVA", "SPARK", "TINKERPOP", "SPRING",
            "CP_SCHEMA_REGISTRY",
        )
    ]
)
# The Dockerfiles of each family with a pinned ubuntu base
FAMILIES = {
    "product": sorted((DOCKER / "deploy").glob("*.dockerfile")),
    "build": sorted((DOCKER / "build" / "linux").glob("Dockerfile.*")),
    "test": [DOCKER / "test" / "Dockerfile"],
}
SUITES = ["go", "js", "python", "java", "spark", "spring", "tinkerpop"]
CI_DOCKERFILES = (
    [f for files in FAMILIES.values() for f in files]
    + [DOCKER / f"{s}-test" / "Dockerfile" for s in SUITES]
    + [DOCKER / "cp-schema-registry" / "Dockerfile"]
)
# the suite images are built FROM the test image built just before them (split
# so that the tag updates of commit-image-tags never match it)
LOCAL_TEST_IMAGE = "public.ecr.aws/b0b8h2r4/test-ubuntu" + ":latest"
# scratch is empty; the FIPS stage of the product image is built FROM the
# build image the pipelines pass by digest
PINNED_ELSEWHERE = {"scratch", "${ARANGO_BUILD_IMAGE:-scratch}"}
LLVM_VERSION = re.compile(r'^ARG LLVM_VERSION="([^"]+)"$', re.M)


def pins_script(*args, versions=None):
    env = dict(os.environ)
    if versions is not None:
        env["VERSIONS_FILE"] = str(versions)
    return subprocess.run(
        ["bash", str(PINS), *args], capture_output=True, text=True, env=env
    )


@pytest.mark.parametrize("key", sorted(DIGEST_KEYS))
def test_versions_has_image_digest(key):
    text = VERSIONS.read_text(encoding="utf-8")
    assert re.search(rf'^{key} "[0-9a-f]{{64}}"$', text, re.M), (
        f"VERSIONS has no sha256 digest {key}"
    )


def test_pipelines_keep_tags_only():
    for path in sorted(CIRCLECI.glob("*.yml")):
        text = path.read_text(encoding="utf-8")
        assert not re.search(r"b0b8h2r4/[^\s\"]+@sha256:", text), (
            f"{path.name} pins an image by digest; digests belong in VERSIONS"
        )


def pins(pattern):
    found = {}
    for path in sorted(CIRCLECI.glob("*.yml")):
        if path.name in ("infrastructure.yml", "base_infrastructure.yml"):
            continue
        for ref in pattern.findall(path.read_text(encoding="utf-8")):
            found.setdefault(ref, []).append(path.name)
    return found


@pytest.mark.parametrize("kind", sorted(IMAGES))
def test_single_image_pin(kind):
    found = pins(IMAGES[kind])
    assert found, f"no pipeline pins a {kind} image"
    assert len(found) == 1, f"pipelines pin different {kind} images: {found}"


@pytest.mark.parametrize("family", sorted(FAMILIES))
def test_family_shares_pinned_ubuntu_base(family):
    bases = set()
    for path in FAMILIES[family]:
        refs = re.findall(r"^FROM (ubuntu\S*)", path.read_text(encoding="utf-8"), re.M)
        assert refs, f"{path.name} has no ubuntu base"
        for ref in refs:
            assert re.fullmatch(r"ubuntu:[0-9.]+@\$\{UBUNTU_DIGEST\}", ref), (
                f"{path.name}: FROM {ref} is not pinned by UBUNTU_DIGEST"
            )
            bases.add(ref)
    assert len(bases) == 1, f"{family} Dockerfiles use different bases: {sorted(bases)}"
    out = pins_script("base-ref", family)
    assert out.returncode == 0, out.stderr
    assert f"FROM {out.stdout.strip()}@" in FAMILIES[family][0].read_text(encoding="utf-8")


@pytest.mark.parametrize("path", CI_DOCKERFILES, ids=lambda p: str(p.relative_to(DOCKER)))
def test_every_base_is_pinned(path):
    text = path.read_text(encoding="utf-8")
    stages = set()
    for ref, stage in re.findall(r"^FROM (\S+)(?: AS (\S+))?$", text, re.M):
        assert (
            ref in stages
            # a stage chosen by USE_FIPS
            or all(ref.replace("${USE_FIPS}", v) in stages for v in "01") and "${USE_FIPS}" in ref
            or re.fullmatch(r"ubuntu:[0-9.]+@\$\{UBUNTU_DIGEST\}", ref)
            or re.fullmatch(r"\S+@sha256:[0-9a-f]{64}", ref)
            or ref in PINNED_ELSEWHERE
            or ref == LOCAL_TEST_IMAGE
        ), f"{path.relative_to(DOCKER)}: FROM {ref} is not pinned"
        if stage:
            stages.add(stage)


@pytest.mark.parametrize(
    "path", [f for files in FAMILIES.values() for f in files], ids=lambda p: str(p.relative_to(DOCKER))
)
def test_apt_retries_and_fails_on_a_missing_index(path):
    """apt retries failed downloads, and an update fails when an index could not
    be fetched: by default it only warns, and upgrade and install then work from
    an incomplete index (seen while snapshot.ubuntu.com answered 503)."""
    text = path.read_text(encoding="utf-8")
    snapshot_ca = re.search(r"AS snapshot-ca\n(.*?)\n\n", text, re.S)[1]
    assert "apt-get -o Acquire::Retries=10 update --error-on=any" in snapshot_ca
    if path in FAMILIES["product"]:
        assert re.search(r'APT="apt-get [^"]*-o Acquire::Retries=10 ', text)
        assert "$APT update --error-on=any" in text
        assert not re.search(r"\$APT update(?! --error-on=any)", text)
        # the whole sequence is retried: a download can fail after the update
        loop = re.search(r"for attempt in 1 2 3; do \\\n(.*?)done && \\\n", text, re.S)
        assert loop, "no retry loop"
        for step in ("$APT update", "$APT upgrade", "$APT install", "break;"):
            assert step in loop[1], step
    else:
        # kept in the image: later stages and the images built on it inherit it
        assert (
            "printf 'Acquire::Retries \"10\";\\nAPT::Update::Error-Mode \"any\";\\n' "
            "> /etc/apt/apt.conf.d/51retries" in text
        )


@pytest.mark.parametrize("path", CI_DOCKERFILES, ids=lambda p: str(p.relative_to(DOCKER)))
def test_no_floating_downloads(path):
    text = path.read_text(encoding="utf-8")
    for pattern in (r"@latest\b", r"releases/latest", r"refs/heads/", r"\bnvm install"):
        assert not re.search(pattern, text), (
            f"{path.relative_to(DOCKER)} fetches something unpinned ({pattern})"
        )


def test_llvm_is_one_exact_build():
    versions = {
        path.relative_to(DOCKER): LLVM_VERSION.findall(path.read_text(encoding="utf-8"))
        for path in FAMILIES["build"] + FAMILIES["test"]
    }
    assert all(len(v) == 1 for v in versions.values()), versions
    assert len({v[0] for v in versions.values()}) == 1, versions
    for name in ("llvm.sources", "apt.llvm.org.asc"):
        build = (DOCKER / "build" / "linux" / "static" / name).read_bytes()
        assert build == (DOCKER / "test" / name).read_bytes(), f"the two {name} differ"


@pytest.mark.parametrize("folder", ["build/linux", "test", "python-test"])
def test_pip_packages_are_locked(folder):
    lock = (DOCKER / folder / "requirements.txt").read_text(encoding="utf-8")
    reqs = [r for r in re.split(r"(?<!\\)\n", lock) if r.strip() and not r.startswith("#")]
    assert reqs, f"{folder}/requirements.txt is empty"
    for req in reqs:
        assert re.match(r"[A-Za-z0-9._-]+==[^ ]+ ", req), f"not pinned: {req!r}"
        assert "--hash=sha256:" in req, f"no hash: {req!r}"
    for path in [p for p in CI_DOCKERFILES if p.parent == DOCKER / folder]:
        text = path.read_text(encoding="utf-8")
        assert "--require-hashes" in text and "requirements.txt" in text, path.name
        assert not re.search(r"pip3? install(?![^\n]*--require-hashes)", text), path.name


def test_product_base_args():
    out = pins_script("base-args", "product")
    assert out.returncode == 0, out.stderr
    args = out.stdout.split()
    assert len(args) == 4 and args[0::2] == ["--build-arg"] * 2, args
    assert re.fullmatch(r"UBUNTU_DIGEST=sha256:[0-9a-f]{64}", args[1]), args
    assert re.fullmatch(r"UBUNTU_SNAPSHOT=\d{8}T\d{6}Z", args[3]), args


@pytest.mark.parametrize("family", ["build", "test"])
def test_set_base_round_trip(family, tmp_path):
    versions = tmp_path / "VERSIONS"
    shutil.copyfile(VERSIONS, versions)
    digest = "sha256:" + "ab" * 32
    out = pins_script("set-base", family, digest, "20261208T100000Z", versions=versions)
    assert out.returncode == 0, out.stderr
    assert pins_script("base", family, versions=versions).stdout.split() == [
        digest, "20261208T100000Z"
    ]
    args = pins_script("base-args", family, versions=versions).stdout.split()
    assert args == [
        "--build-arg", f"UBUNTU_DIGEST={digest}",
        "--build-arg", "UBUNTU_SNAPSHOT=20261208T100000Z",
    ]
    for bad in (["nope", digest, "20261208T100000Z"], [family, "sha256:x", "20261208T100000Z"],
                [family, digest, "2026-12-08"]):
        assert pins_script("set-base", *bad, versions=versions).returncode != 0, bad


@pytest.mark.parametrize("family", ["build", "test"])
def test_keep_base_keeps_the_pins(family, tmp_path):
    """keep-base, with no image built for the commit yet, leaves VERSIONS as it is."""
    versions = tmp_path / "VERSIONS"
    shutil.copyfile(VERSIONS, versions)
    before = versions.read_text(encoding="utf-8")
    out = pins_script("keep-base", family, versions=versions)
    assert out.returncode == 0, out.stderr
    assert versions.read_text(encoding="utf-8") == before
    digest, snapshot = pins_script("base", family, versions=versions).stdout.split()
    assert f"keeps {digest}, Ubuntu archive snapshot {snapshot}" in out.stdout
    assert pins_script("keep-base", "nope", versions=versions).returncode != 0


def fips_pins(text):
    version = re.search(r'^OPENSSL_FIPS_VERSION "(\d+\.\d+\.\d+)"$', text, re.M)
    sha256 = re.search(r'^OPENSSL_FIPS_SHA256 "([0-9a-f]{64})"$', text, re.M)
    return (version and version[1]), (sha256 and sha256[1])


def test_fips_args():
    version, sha256 = fips_pins(VERSIONS.read_text(encoding="utf-8"))
    assert version and sha256, "VERSIONS pins no OpenSSL FIPS provider source"
    out = pins_script("fips-args")
    assert out.returncode == 0, out.stderr
    assert out.stdout.split() == [
        "--build-arg", f"OPENSSL_FIPS_VERSION={version}",
        "--build-arg", f"OPENSSL_FIPS_SHA256={sha256}",
    ]


@pytest.mark.parametrize("key", ["OPENSSL_FIPS_VERSION", "OPENSSL_FIPS_SHA256"])
def test_fips_args_need_both_pins(key, tmp_path):
    versions = tmp_path / "VERSIONS"
    text = VERSIONS.read_text(encoding="utf-8")
    versions.write_text(re.sub(rf"^{key} .*\n", "", text, flags=re.M), encoding="utf-8")
    out = pins_script("fips-args", versions=versions)
    assert out.returncode != 0 and not out.stdout, out


def test_fips_provider_built_once():
    """Only the build image compiles the FIPS provider, from the source VERSIONS
    pins fetched from the OpenSSL GitHub release; the FIPS server images copy
    it from there and the compile job hands it to the use-fips test jobs."""
    _, sha256 = fips_pins(VERSIONS.read_text(encoding="utf-8"))
    install = (DOCKER / "build" / "linux" / "tools" / "install.sh").read_text(encoding="utf-8")
    build_fips = re.search(r"^build_fips\(\) \(\n(.*?)^\)", install, re.M | re.S)[1]
    assert "OPENSSL_FIPS_VERSION" in build_fips and "OPENSSL_FIPS_SHA256" in build_fips
    assert "https://github.com/openssl/openssl/releases/download/openssl-${version}/" in build_fips
    assert "curl -f" in build_fips, "build_fips fetches without curl -f"
    args = re.compile(r"^ARG OPENSSL_FIPS_VERSION\nARG OPENSSL_FIPS_SHA256$", re.M)
    for path in FAMILIES["build"]:
        assert args.search(path.read_text(encoding="utf-8")), f"{path.name} has no FIPS ARGs"
    makefile = (DOCKER / "build" / "linux" / "Makefile").read_text(encoding="utf-8")
    assert 'image-pins.sh" fips-args' in makefile
    builds = re.findall(r"docker build [^\n]*", makefile)
    assert builds and all("$(FIPS_ARGS)" in b for b in builds), builds
    for path in CI_DOCKERFILES:
        if path not in FAMILIES["build"] + FAMILIES["product"]:
            text = path.read_text(encoding="utf-8")
            assert "enable-fips" not in text and "fips.so" not in text, (
                f"{path.relative_to(DOCKER)} builds or ships a FIPS provider of its own"
            )
    for path in DOCKER.rglob("*"):
        # copies of VERSIONS (the infrastructure pipeline puts one into test/)
        if path.is_file() and path.name != "VERSIONS":
            assert sha256 not in path.read_text(encoding="utf-8", errors="ignore"), (
                f"{path.relative_to(DOCKER)} repeats the FIPS provider checksum"
            )
    base_config = (CIRCLECI / "base_config.yml").read_text(encoding="utf-8")
    assert "cp /opt/lib/ossl-modules/fips.so" in base_config, "no FIPS provider for the tests"
    assert re.search(r"^ +- build/fips$", base_config, re.M), "build/fips not in the workspace"
    assert re.search(r"^ +build/fips$", base_config, re.M), "build/fips not in the S3 workspace"
    assert "openssl fipsinstall -pedantic -module /opt/lib/ossl-modules/fips.so" in base_config


def test_pin_product_base_switch():
    """pin-product-base re-pins the product base alone (rebuild-images none) or
    in the one commit of the rebuilt images, in both cases only through
    stage-product-base, which commits new pins only if they change something.
    The workflows per selection are checked in test_generate_infrastructure_config.py."""
    infra = yaml.safe_load((CIRCLECI / "base_infrastructure.yml").read_text(encoding="utf-8"))
    params = infra["parameters"]
    assert params["rebuild-images"]["enum"] == ["test", "build", "all", "none"]
    assert params["pin-product-base"]["type"] == "boolean"
    assert params["pin-product-base"]["default"] is False
    switch = "<< pipeline.parameters.pin-product-base >>"
    pin = infra["jobs"]["pin-ubuntu-bases"]["steps"]
    assert any(isinstance(s, dict) and s.get("when", {}).get("condition") == switch for s in pin)
    commit = infra["jobs"]["commit-image-tags"]["steps"]
    assert {"when": {"condition": switch, "steps": ["stage-product-base"]}} in commit
    for job in ("pin-product-base", "product-base-pr"):
        assert "stage-product-base" in infra["jobs"][job]["steps"], job
    staging = infra["commands"]["stage-product-base"]["steps"][0]["run"]["command"]
    assert "image-pins.sh set-base product" in staging
    assert "pin-base product" not in staging


def test_pin_images_base_switch():
    """A rebuild keeps the build and test bases VERSIONS pins (keep-base), so
    GCC, glibc and the other Ubuntu packages stay; pin-images-base re-pins them
    (pin-base). Either way images built for the commit already keep theirs."""
    infra = yaml.safe_load((CIRCLECI / "base_infrastructure.yml").read_text(encoding="utf-8"))
    param = infra["parameters"]["pin-images-base"]
    assert param["type"] == "boolean" and param["default"] is False
    step = next(
        s["run"]["command"] for s in infra["jobs"]["pin-ubuntu-bases"]["steps"]
        if isinstance(s, dict) and isinstance(s.get("run"), dict) and s["run"]["name"] == "Pin the Ubuntu bases"
    )
    assert "PIN=keep-base\n" in step
    assert 'if [ "<< pipeline.parameters.pin-images-base >>" = "true" ]; then PIN=pin-base; fi' in step
    assert 'image-pins.sh "${PIN}" "${family}" "${REPO}:${TAG}"' in step
    assert "image-pins.sh pin-base" not in step
