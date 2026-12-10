"""
The product base pins flow of the infrastructure pipeline: what new pins
change (scripts/ci/product_base.py compare), the pull request proposing them
(milestone, template), the Trivy gate of its scans (scripts/ci/trivy-gate.sh)
and the Trivy pins.

Run from the .circleci directory: python -m pytest tests_unit/test_product_base.py
"""

import json
import re
import subprocess
import sys
from pathlib import Path

import pytest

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


def test_template():
    title, labels, body = pb.render(
        TEMPLATE.read_text(encoding="utf-8"),
        {"changes": "CHANGES\n", "diff": "-A\n+B\n", "run_url": "https://ci/run", "branch": "devel"},
    )
    assert title == "chore: update product image base pins"
    assert labels == ["3 Build"]
    assert "CHANGES" in body and "-A\n+B\n```" in body and "https://ci/run" in body
    assert "`devel`" in body
    assert "{{" not in body


def test_template_needs_every_value():
    with pytest.raises(ValueError, match="no value"):
        pb.render(TEMPLATE.read_text(encoding="utf-8"), {"changes": "", "diff": ""})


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


def test_trivy_is_pinned():
    versions = (ROOT / "VERSIONS").read_text(encoding="utf-8")
    assert re.search(r'^TRIVY_VERSION "\d+\.\d+\.\d+"$', versions, re.M)
    for arch in ("AMD64", "ARM64"):
        assert re.search(rf'^TRIVY_SHA256_{arch} "[0-9a-f]{{64}}"$', versions, re.M), arch
    install = (CI / "install-trivy.sh").read_text(encoding="utf-8")
    assert "sha256sum -c" in install and "TRIVY_SHA256_AMD64" in install


def test_scripts_are_in_the_unit_test_checkout():
    """The testing pipeline runs these tests in a sparse checkout (its
    generate-config job): every script they run must be checked out."""
    config = (CIRCLECI / "config.yml").read_text(encoding="utf-8")
    sparse = re.search(r"git sparse-checkout set --no-cone ([^\n]*)", config)[1].split()
    for script in ("product_base.py", "trivy-gate.sh", "install-trivy.sh"):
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
