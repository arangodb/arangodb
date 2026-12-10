"""
The product base pins flow of the infrastructure pipeline: what new pins
change (scripts/ci/product_base.py compare), the pull request proposing them
(milestone, template), the Trivy gate of its scans (scripts/ci/trivy-gate.sh)
and the Trivy pins.

Run from the .circleci directory: python -m pytest tests_unit/test_product_base.py
"""

import json
import os
import re
import subprocess
import sys
from pathlib import Path

import pytest
import yaml

CIRCLECI = Path(__file__).parent.parent
ROOT = CIRCLECI.parent
CI = ROOT / "scripts" / "ci"
sys.path.insert(0, str(CI))

import product_base as pb  # noqa: E402

TEMPLATE = CIRCLECI / "templates" / "product-base-pins-pr.md"
GATE = CI / "trivy-gate.sh"
OLD = "sha256:" + "a" * 64 + " 20261208T180000Z"
NEW_SNAPSHOT = "sha256:" + "a" * 64 + " 20261215T220000Z"
NEW_BASE = "sha256:" + "b" * 64 + " 20261215T220000Z"


def write_lists(root, old, new, arm_new=None):
    for arch in pb.ARCHES:
        for image in pb.IMAGES:
            for kind, packages in (("old", old), ("new", arm_new if arch == "arm64" and arm_new else new)):
                path = root / arch / kind / f"{image}.txt"
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text("".join(f"{n}\t{v}\n" for n, v in sorted(packages.items())), encoding="utf-8")


BASE_PACKAGES = {"libc6": "2.43-2ubuntu1", "openssl": "3.5.3-1ubuntu2", "zlib1g": "1:1.3.dfsg-3.1"}


def test_newer_snapshot_alone_changes_nothing(tmp_path):
    write_lists(tmp_path, BASE_PACKAGES, BASE_PACKAGES)
    changed, markdown = pb.compare(tmp_path, "ubuntu:26.04", OLD, NEW_SNAPSHOT)
    assert not changed
    assert "**core** (amd64, arm64): no package changes." in markdown


def test_package_update_changes(tmp_path):
    new = dict(BASE_PACKAGES, openssl="3.5.3-1ubuntu2.1", libnew="1.0")
    del new["zlib1g"]
    write_lists(tmp_path, BASE_PACKAGES, new)
    changed, markdown = pb.compare(tmp_path, "ubuntu:26.04", OLD, NEW_SNAPSHOT)
    assert changed
    assert "| openssl | 3.5.3-1ubuntu2 | 3.5.3-1ubuntu2.1 |" in markdown
    assert "| libnew |  | 1.0 |" in markdown
    assert "| zlib1g | 1:1.3.dfsg-3.1 |  |" in markdown
    assert "| libc6 |" not in markdown
    assert "`20261208T180000Z` | `20261215T220000Z`" in markdown


def test_new_base_digest_changes(tmp_path):
    write_lists(tmp_path, BASE_PACKAGES, BASE_PACKAGES)
    changed, _ = pb.compare(tmp_path, "ubuntu:26.04", OLD, NEW_BASE)
    assert changed


def test_architectures_differ(tmp_path):
    write_lists(tmp_path, BASE_PACKAGES, BASE_PACKAGES, arm_new=dict(BASE_PACKAGES, openssl="9"))
    changed, markdown = pb.compare(tmp_path, "ubuntu:26.04", OLD, NEW_SNAPSHOT)
    assert changed
    assert "**core** (amd64): no package changes." in markdown
    assert "**core** (arm64):" in markdown and "| openssl | 3.5.3-1ubuntu2 | 9 |" in markdown


@pytest.mark.parametrize("bad", ["", "libc6 2.43\n", "\t1.0\n"])
def test_malformed_lists_fail(tmp_path, bad):
    write_lists(tmp_path, BASE_PACKAGES, BASE_PACKAGES)
    (tmp_path / "arm64" / "new" / "core.txt").write_text(bad, encoding="utf-8")
    with pytest.raises(ValueError):
        pb.compare(tmp_path, "ubuntu:26.04", OLD, NEW_SNAPSHOT)


@pytest.mark.parametrize("pins", ["sha256:abc 20261208T180000Z", "sha256:" + "a" * 64, "x y"])
def test_malformed_pins_fail(tmp_path, pins):
    write_lists(tmp_path, BASE_PACKAGES, BASE_PACKAGES)
    with pytest.raises(ValueError):
        pb.compare(tmp_path, "ubuntu:26.04", OLD, pins)


@pytest.mark.parametrize(
    "version, milestone",
    [
        ("4.0.0-devel\n", "devel"),
        ("4.1.0-devel", "devel"),
        ("4.0.1", "4.0.1"),
        ("4.0.0-rc.1", "4.0.0"),
        ("4.0.0-beta.1", "4.0.0"),
        ("3.12.10.1", "3.12.10"),
    ],
)
def test_milestone(version, milestone):
    assert pb.milestone(version) == milestone


def test_milestone_rejects_garbage():
    with pytest.raises(ValueError):
        pb.milestone("devel")


VALUES = {
    "changes": "CHANGES\n",
    "diff": "-A\n+B\n",
    "run_url": "https://ci/run",
    "branch": "devel",
    "version": "4.0.0",
    "snapshot_date": "2026-12-13",
}


def test_template():
    title, labels, body = pb.render(TEMPLATE.read_text(encoding="utf-8"), VALUES)
    assert title == "[4.0.0] Update the product image base pins to the 2026-12-13 snapshot"
    assert labels == ["3 Build"]
    assert "CHANGES" in body and "-A\n+B\n```" in body and "https://ci/run" in body
    assert "`devel`" in body
    assert "{{" not in body


def test_template_needs_every_value():
    for missing in ("version", "changes"):
        values = {k: v for k, v in VALUES.items() if k != missing}
        with pytest.raises(ValueError, match=f"no value for .*{missing}"):
            pb.render(TEMPLATE.read_text(encoding="utf-8"), values)


@pytest.mark.parametrize(
    "version, plain",
    [("4.0.0-devel\n", "4.0.0"), ("4.0.1", "4.0.1"), ("4.0.0-rc.1", "4.0.0"), ("3.12.10.1", "3.12.10")],
)
def test_title_version(version, plain):
    assert pb.parse_version(version)[0] == plain


def test_snapshot_date():
    assert pb.snapshot_date(NEW_SNAPSHOT) == "2026-12-15"
    with pytest.raises(ValueError):
        pb.snapshot_date("sha256:abc 20261215T220000Z")


def test_render_command(tmp_path):
    (tmp_path / "changes.md").write_text("CHANGES\n", encoding="utf-8")
    (tmp_path / "diff").write_text("-A\n+B\n", encoding="utf-8")
    (tmp_path / "ARANGO-VERSION").write_text("4.0.0-devel\n", encoding="utf-8")
    out = subprocess.run(
        [sys.executable, str(CI / "product_base.py"), "render", "--template", str(TEMPLATE),
         "--changes", str(tmp_path / "changes.md"), "--diff", str(tmp_path / "diff"),
         "--base", "devel", "--run-url", "https://ci/run",
         "--version-file", str(tmp_path / "ARANGO-VERSION"), "--new-pins", NEW_SNAPSHOT],
        capture_output=True, text=True,
    )
    assert out.returncode == 0, out.stderr
    rendered = json.loads(out.stdout)
    assert rendered["title"] == "[4.0.0] Update the product image base pins to the 2026-12-15 snapshot"


@pytest.mark.parametrize(
    "template",
    ["no front matter\n", "---\nlabels: x\n---\nbody\n", "---\ntitle: t\nreviewers: x\n---\nbody\n"],
)
def test_template_front_matter(template):
    with pytest.raises(ValueError):
        pb.render(template, {})


def report(vulnerabilities=(), secrets=()):
    return {
        "SchemaVersion": 2,
        "Results": [
            {
                "Target": "image",
                "Vulnerabilities": [
                    {"VulnerabilityID": v, "PkgName": p, "Severity": s} for v, p, s in vulnerabilities
                ],
                "Secrets": [{"RuleID": r, "Severity": s} for r, s in secrets],
            }
        ],
    }


def gate(tmp_path, data, level="HIGH", waivers=None):
    path = tmp_path / "report.json"
    path.write_text(json.dumps(data), encoding="utf-8")
    waiver_file = tmp_path / "waivers.json"
    waiver_file.write_text(json.dumps({"waivers": waivers or []}), encoding="utf-8")
    verdicts = tmp_path / "verdicts.txt"
    out = subprocess.run(
        ["bash", str(GATE), str(path), level, str(waiver_file), "core-amd64", str(verdicts)],
        capture_output=True, text=True,
    )
    return out, verdicts.read_text(encoding="utf-8") if verdicts.exists() else ""


def test_gate_passes_below_the_level(tmp_path):
    out, verdict = gate(tmp_path, report([("CVE-1", "libc6", "MEDIUM")]))
    assert out.returncode == 0, out.stderr
    assert verdict == "PASS core-amd64 0\n"


def test_gate_fails_at_the_level(tmp_path):
    out, verdict = gate(tmp_path, report([("CVE-1", "libc6", "HIGH"), ("CVE-2", "zlib1g", "CRITICAL")]))
    assert out.returncode == 0, out.stderr
    assert verdict == "FAIL core-amd64 2\n"


def test_gate_applies_unexpired_waivers_only(tmp_path):
    waivers = [
        {"id": "CVE-1", "package": "libc6", "severity": "HIGH", "expires": "2999-01-01",
         "reason": "r", "approved-by": "a"},
        {"id": "CVE-2", "severity": "CRITICAL", "expires": "2000-01-01", "reason": "r", "approved-by": "a"},
    ]
    out, verdict = gate(tmp_path, report([("CVE-1", "libc6", "HIGH"), ("CVE-2", "zlib1g", "CRITICAL")]),
                        waivers=waivers)
    assert out.returncode == 0, out.stderr
    assert verdict == "FAIL core-amd64 1\n"
    assert "WAIVED: CVE-1" in out.stdout


def test_gate_never_waives_secrets(tmp_path):
    waivers = [{"id": "aws-access-key-id", "expires": "2999-01-01", "reason": "r", "approved-by": "a"}]
    out, verdict = gate(tmp_path, report(secrets=[("aws-access-key-id", "CRITICAL")]), waivers=waivers)
    assert verdict == "FAIL core-amd64 1\n"


def test_gate_level_none_reports_only(tmp_path):
    out, verdict = gate(tmp_path, report([("CVE-1", "libc6", "CRITICAL")]), level="NONE")
    assert verdict == "SKIP core-amd64 0\n"


def test_gate_level_all_counts_unknown(tmp_path):
    out, verdict = gate(tmp_path, report([("CVE-1", "libc6", "UNKNOWN")]), level="ALL")
    assert verdict == "FAIL core-amd64 1\n"


@pytest.mark.parametrize("data", [{"SchemaVersion": 1, "Results": []}, {"Results": "x"}, []])
def test_gate_refuses_a_malformed_report(tmp_path, data):
    out, verdict = gate(tmp_path, data)
    assert out.returncode != 0
    assert verdict == ""


def test_gate_fixable_counts_only_findings_with_a_fix(tmp_path):
    data = report([("CVE-1", "linux-libc-dev", "HIGH"), ("CVE-2", "dbus", "HIGH")],
                  secrets=[("aws-access-key-id", "CRITICAL")])
    data["Results"][0]["Vulnerabilities"][1]["FixedVersion"] = "1.16.2-2ubuntu2"
    path = tmp_path / "report.json"
    path.write_text(json.dumps(data), encoding="utf-8")
    (tmp_path / "w.json").write_text('{"waivers": []}', encoding="utf-8")
    verdicts = tmp_path / "v.txt"
    for mode, count in (("all", 3), ("fixable", 2)):
        out = subprocess.run(
            ["bash", str(GATE), str(path), "HIGH", str(tmp_path / "w.json"), mode, str(verdicts), mode],
            capture_output=True, text=True,
        )
        assert out.returncode == 0, out.stderr
        assert verdicts.read_text(encoding="utf-8").splitlines()[-1] == f"FAIL {mode} {count}"
    out = subprocess.run(
        ["bash", str(GATE), str(path), "HIGH", str(tmp_path / "w.json"), "x", str(verdicts), "some"],
        capture_output=True, text=True,
    )
    assert out.returncode != 0


INFRA = yaml.safe_load((CIRCLECI / "base_infrastructure.yml").read_text(encoding="utf-8"))


def steps_of(steps):
    """Every step of a list, with the steps of when/unless blocks."""
    for step in steps:
        if isinstance(step, dict) and next(iter(step)) in ("when", "unless"):
            yield from steps_of(next(iter(step.values()))["steps"])
        else:
            yield step


def invocations(job, command):
    return [
        next(iter(step.values()))
        for step in steps_of(INFRA["jobs"][job]["steps"])
        if isinstance(step, dict) and next(iter(step)) == command
    ]


def test_scans_use_the_trivy_orb():
    """Every scan goes through the trivy-scan orb (as in the nightly), and
    every one is gated."""
    assert INFRA["orbs"]["trivy-scan"].startswith("arangodb/trivy-scan@")
    scan = INFRA["commands"]["scan-image"]["steps"]
    assert next(iter(scan[0])) == "trivy-scan/scan"
    assert scan[0]["trivy-scan/scan"]["ignore-unfixed"] is False
    assert "trivy-gate.sh" in scan[1]["run"]["command"]
    text = (CIRCLECI / "base_infrastructure.yml").read_text(encoding="utf-8")
    assert not re.search(r"^\s+trivy image ", text, re.M), "a scan bypasses the orb"


def test_ci_image_scan_covers_every_ci_image():
    pins = (CI / "image-pins.sh").read_text(encoding="utf-8")
    derived = re.search(r'TEST_DERIVED="([^"]*)"', pins)[1].split()
    expected = {"ubuntubuildarangodb", "test-ubuntu", *derived}
    items = {i["item"] for i in invocations("security-check-ci-images", "scan-ci-image")}
    assert items == expected
    resolve = next(
        s["run"]["command"] for s in steps_of(INFRA["jobs"]["security-check-ci-images"]["steps"])
        if isinstance(s, dict) and "run" in s and s["run"].get("name") == "Resolve the images to scan"
    )
    for i in invocations("security-check-ci-images", "scan-ci-image"):
        assert i["variable"] in resolve or i["variable"].startswith("SCAN_REF_TEST_"), i
    for arch_scan in INFRA["commands"]["scan-ci-image"]["steps"]:
        params = arch_scan["scan-image"]
        assert params["counted"] == "fixable" and params["image-src"] == "remote"
        assert params["waivers"] == ".circleci/trivy-gate-waivers-ci.json"


def test_product_base_scan_covers_both_images_and_architectures():
    items = {i["item"] for i in invocations("security-check-product-base", "scan-product-base")}
    assert items == {f"{image}-{arch}" for image in pb.IMAGES for arch in pb.ARCHES}
    scan = INFRA["commands"]["scan-product-base"]["steps"][0]["scan-image"]
    assert scan["counted"] == "all" and scan["waivers"] == ".circleci/trivy-gate-waivers.json"
    staging = INFRA["commands"]["stage-product-base"]["steps"][0]["run"]["command"]
    for item in items:
        assert item in staging, f"the commit does not wait for the verdict of {item}"


PB_SCRIPT = CI / "product-base.sh"
VERSIONS = ROOT / "VERSIONS"


def product_base_sh(*args, versions, recorded):
    env = dict(os.environ, VERSIONS_FILE=str(versions), PRODUCT_BASE_PACKAGES=str(recorded))
    return subprocess.run(["bash", str(PB_SCRIPT), *args], capture_output=True, text=True, env=env)


def test_read_list_skips_the_recorded_header(tmp_path):
    path = tmp_path / "core.txt"
    path.write_text("# pins sha256:x 20261210T120000Z dockerfile abc\nlibc6\t2.43\n", encoding="utf-8")
    assert pb.read_list(path) == {"libc6": "2.43"}


def test_recorded_lists_round_trip(tmp_path):
    """record stores the new lists for the pins in VERSIONS; recorded hands
    them out only for exactly those pins and Dockerfiles."""
    versions = tmp_path / "VERSIONS"
    versions.write_text(VERSIONS.read_text(encoding="utf-8"), encoding="utf-8")
    store = tmp_path / "packages"
    work = tmp_path / "work"
    write_lists(work, BASE_PACKAGES, dict(BASE_PACKAGES, openssl="9"))
    out = product_base_sh("record", str(work), versions=versions, recorded=store)
    assert out.returncode == 0, out.stderr
    assert sorted(p.name for p in store.iterdir()) == [
        f"{image}-{arch}.txt" for image in sorted(pb.IMAGES) for arch in pb.ARCHES
    ]
    pins = subprocess.run(
        ["bash", str(CI / "image-pins.sh"), "base", "product"], capture_output=True, text=True,
        env=dict(os.environ, VERSIONS_FILE=str(versions)),
    ).stdout.strip()
    assert pb.parse_pins(pins)
    header = (store / "core-amd64.txt").read_text(encoding="utf-8").splitlines()[0]
    assert re.fullmatch(rf"# pins {re.escape(pins)} dockerfile [0-9a-f]{{40}}", header), header
    old = tmp_path / "old"
    out = product_base_sh("recorded", str(old), "arm64", versions=versions, recorded=store)
    assert out.returncode == 0, out.stdout + out.stderr
    assert pb.read_list(old / "core.txt") == dict(BASE_PACKAGES, openssl="9")
    # other pins: the recorded lists do not apply
    text = versions.read_text(encoding="utf-8")
    versions.write_text(re.sub(r'^PRODUCT_BASE_SNAPSHOT "\S+"', 'PRODUCT_BASE_SNAPSHOT "20990101T000000Z"',
                               text, flags=re.M), encoding="utf-8")
    out = product_base_sh("recorded", str(tmp_path / "old2"), "arm64", versions=versions, recorded=store)
    assert out.returncode != 0 and "other pins" in out.stdout
    # missing list
    versions.write_text(text, encoding="utf-8")
    (store / "client-tools-amd64.txt").unlink()
    out = product_base_sh("recorded", str(tmp_path / "old3"), "amd64", versions=versions, recorded=store)
    assert out.returncode != 0 and "No recorded package list" in out.stdout


def test_recorded_lists_in_the_repository_are_well_formed():
    store = ROOT / "scripts" / "docker" / "deploy" / "packages"
    for path in sorted(store.glob("*.txt")) if store.is_dir() else []:
        lines = path.read_text(encoding="utf-8").splitlines()
        assert re.fullmatch(r"# pins sha256:[0-9a-f]{64} \d{8}T\d{6}Z dockerfile [0-9a-f]{40}", lines[0]), path.name
        assert pb.read_list(path), path.name


def test_product_base_jobs_use_the_recorded_lists():
    job = INFRA["jobs"]["product-base"]["steps"]
    command = next(s["run"]["command"] for s in job if isinstance(s, dict) and "run" in s
                   and s["run"]["name"].startswith("List the packages"))
    assert "product-base.sh recorded" in command
    assert re.search(r'lists "\$\{OUT\}/old" --pins "\$\{OLD\}" &', command)
    assert re.search(r'lists "\$\{OUT\}/new" --pins "\$\{NEW\}" \$\{SAVE\} &', command)
    staging = INFRA["commands"]["stage-product-base"]["steps"][0]["run"]["command"]
    assert "product-base.sh record /tmp/workspace/product-base" in staging
    assert "git add VERSIONS scripts/docker/deploy/packages" in staging


@pytest.fixture(scope="module", params=["pkcs8", "traditional"])
def app_key(request, tmp_path_factory):
    """A throwaway RSA key in both PEM forms (GitHub hands out the traditional
    "BEGIN RSA PRIVATE KEY" one)."""
    path = tmp_path_factory.mktemp("app") / "key.pem"
    command = ["openssl", "genrsa", "-out", str(path), "2048"]
    if request.param == "traditional":
        command.insert(2, "-traditional")
    subprocess.run(command, check=True, capture_output=True)
    return path.read_bytes()


@pytest.mark.parametrize(
    "encoding",
    ["base64", "base64 with CRLF", "base64 wrapped", "pem", "pem with CRLF",
     "pem flattened with spaces", "pem flattened"],
)
def test_github_app_key_encodings(app_key, encoding):
    """The context variable may hold the key base64-encoded (clipboard line
    endings and wrapping included) or as the PEM itself, also flattened to one
    line by a single-line input field."""
    import base64
    b64 = base64.b64encode(app_key).decode()
    value = {
        "base64": b64,
        "base64 with CRLF": b64 + "\r\n",
        "base64 wrapped": "\n".join(b64[i:i + 76] for i in range(0, len(b64), 76)),
        "pem": app_key.decode(),
        "pem with CRLF": app_key.decode().replace("\n", "\r\n"),
        "pem flattened with spaces": app_key.decode().strip().replace("\n", " "),
        "pem flattened": app_key.decode().replace("\n", ""),
    }[encoding]
    env = dict(os.environ, COREDB_INFRA_APP_ID="1", COREDB_INFRA_APP_PRIVATE_KEY_B64=value)
    out = subprocess.run(["bash", str(CI / "github-app-token.sh"), "--check"], capture_output=True, text=True, env=env)
    assert out.returncode == 0, out.stderr
    assert "-----" not in out.stdout + out.stderr


@pytest.mark.parametrize(
    "value", ["not a key", "bm90IGEga2V5", "-----BEGIN PRIVATE KEY----- abc", "-----BEGIN PRIVATE KEY----- abc -----END PRIVATE KEY-----"]
)
def test_github_app_key_rejected(value):
    env = dict(os.environ, COREDB_INFRA_APP_ID="1", COREDB_INFRA_APP_PRIVATE_KEY_B64=value)
    out = subprocess.run(["bash", str(CI / "github-app-token.sh"), "--check"], capture_output=True, text=True, env=env)
    assert out.returncode != 0
    assert "COREDB_INFRA_APP_PRIVATE_KEY_B64" in out.stderr


def test_scripts_are_in_the_unit_test_checkout():
    """The testing pipeline runs these tests in a sparse checkout (its
    generate-config job): every script they run must be checked out."""
    config = (CIRCLECI / "config.yml").read_text(encoding="utf-8")
    sparse = re.search(r"git sparse-checkout set --no-cone ([^\n]*)", config)[1].split()
    for script in ("product_base.py", "trivy-gate.sh", "image-pins.sh", "product-base.sh", "github-app-token.sh"):
        assert f"/scripts/ci/{script}" in sparse, script
        assert re.search(rf"mv [^\n]*scripts/ci/{re.escape(script)}[^\n]* \.\./scripts/ci/", config), script


@pytest.mark.parametrize("name", ["deploy-ubuntu.dockerfile", "deploy-ubuntu-client.dockerfile"])
def test_product_images_build_on_their_os_stage(name):
    """The os stage the pipeline compares and scans is the whole Ubuntu part
    of the image: the final stage builds on it and installs no packages."""
    text = (ROOT / "scripts" / "docker" / "deploy" / name).read_text(encoding="utf-8")
    stages = re.split(r"^FROM ", text, flags=re.M)
    assert re.match(r"ubuntu:[0-9.]+@\$\{UBUNTU_DIGEST\} AS os$", stages[-2], re.M), name
    final = stages[-1]
    assert final.startswith("os\n"), name
    assert "apt-get" not in final and "dpkg" not in final, name
