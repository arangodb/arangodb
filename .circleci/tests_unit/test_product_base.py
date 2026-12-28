"""
The product base pins flow of the infrastructure pipeline: what new pins
change (scripts/ci/product_base.py compare), why to take them (explain: the
Ubuntu changelogs and the CVEs fixed), their CHANGELOG record, the pull
request proposing them (milestone, template, one per update, its pipelines)
and the Trivy gate of its scans (scripts/ci/trivy-gate.sh).

Run from the .circleci directory: python -m pytest tests_unit/test_product_base.py
"""

import json
import os
import re
import subprocess
import sys
import urllib.parse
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
    "why": "WHY\n",
    "changes": "CHANGES\n",
    "changelogs": "CHANGELOGS\n",
    "diff": "-A\n+B\n",
    "ci": "- CI\n",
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
    assert body.index("### Why\n\nWHY") < body.index("### Updated\n\nCHANGES") < body.index("CHANGELOGS")
    assert "### CI\n\n- CI\n\nPipeline: https://ci/run" in body
    # nothing about other pull requests: each one stands alone
    assert "Supersedes" not in body and "<!--" not in body
    assert "{{" not in body


def test_template_needs_every_value():
    for missing in ("version", "changes", "why", "changelogs", "ci"):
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
    files = {"why": "WHY\n", "changes": "CHANGES\n", "changelogs": "CHANGELOGS\n", "diff": "-A\n+B\n",
             "ci": "- CI\n"}
    args = []
    for option, text in files.items():
        (tmp_path / option).write_text(text, encoding="utf-8")
        args += [f"--{option}", str(tmp_path / option)]
    (tmp_path / "ARANGO-VERSION").write_text("4.0.0-devel\n", encoding="utf-8")
    out = subprocess.run(
        [sys.executable, str(CI / "product_base.py"), "render", "--template", str(TEMPLATE), *args,
         "--base", "devel", "--run-url", "https://ci/run",
         "--version-file", str(tmp_path / "ARANGO-VERSION"), "--new-pins", NEW_SNAPSHOT],
        capture_output=True, text=True,
    )
    assert out.returncode == 0, out.stderr
    rendered = json.loads(out.stdout)
    assert rendered["title"] == "[4.0.0] Update the product image base pins to the 2026-12-15 snapshot"
    assert "CHANGELOGS" in rendered["body"]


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


def test_gate_secrets_counts_only_secrets(tmp_path):
    vulnerabilities = [("CVE-1", "linux-libc-dev", "HIGH"), ("CVE-2", "dbus", "CRITICAL")]
    data = report(vulnerabilities, secrets=[("aws-access-key-id", "CRITICAL"), ("generic-api-key", "LOW")])
    clean = report(vulnerabilities)
    for d in (data, clean):
        d["Results"][0]["Vulnerabilities"][1]["FixedVersion"] = "1.16.2-2ubuntu4.1"
    (tmp_path / "w.json").write_text('{"waivers": []}', encoding="utf-8")
    verdicts = tmp_path / "v.txt"

    def run(data, mode):
        path = tmp_path / "report.json"
        path.write_text(json.dumps(data), encoding="utf-8")
        return subprocess.run(
            ["bash", str(GATE), str(path), "HIGH", str(tmp_path / "w.json"), mode, str(verdicts), mode],
            capture_output=True, text=True,
        )

    for mode, count in (("all", 3), ("secrets", 1)):
        out = run(data, mode)
        assert out.returncode == 0, out.stderr
        assert verdicts.read_text(encoding="utf-8").splitlines()[-1] == f"FAIL {mode} {count}"
    out = run(clean, "secrets")
    assert out.returncode == 0, out.stderr
    assert verdicts.read_text(encoding="utf-8").splitlines()[-1] == "PASS secrets 0"
    for unknown in ("fixable", "some"):
        out = run(data, unknown)
        assert out.returncode == 2
        assert verdicts.read_text(encoding="utf-8").splitlines()[-1] == "PASS secrets 0"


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
        assert params["counted"] == "secrets" and params["image-src"] == "remote"
        assert params["waivers"] == ".circleci/trivy-gate-waivers-ci.json"
        assert params["secret-config"] == "/home/circleci/project/.circleci/trivy-secret-ci.yaml"


def test_ci_secret_allow_rules_match_only_the_known_fixtures():
    text = (CIRCLECI / "trivy-secret-ci.yaml").read_text(encoding="utf-8")
    assert re.search(r"review-by: \d{4}-\d{2}-\d{2}", text)
    rules = {r["id"]: r for r in yaml.safe_load(text)["allow-rules"]}
    maven = re.compile(rules["maven-stock-settings-examples"]["regex"])
    for stock in ("<password>proxypass</password>", "<password>repopwd</password>",
                  "<passphrase>optional; leave empty if not used.</passphrase>"):
        assert maven.search(stock), stock
    assert not maven.search("<password>s3cr3t-repopwd2</password>")
    key = re.compile(rules["driver-test-server-key"]["path"])
    for path in ("/spring-data/docker/server.pem", "arangodb-spark-datasource/docker/server.pem",
                 "/arangodb-spark-datasource/demo/docker/server.pem"):
        assert key.search(path), path
    for path in ("/spring-data/docker/client.pem", "/x-spring-data/docker/server.pem",
                 "/root/.ssh/server.pem"):
        assert not key.search(path), path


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
    of the image: the stages after it build on it and install no packages."""
    text = (ROOT / "scripts" / "docker" / "deploy" / name).read_text(encoding="utf-8")
    stages = re.split(r"^FROM ", text, flags=re.M)
    bases = [stage.split()[0] for stage in stages]
    first = bases.index("os")
    assert re.match(r"ubuntu:[0-9.]+@\$\{UBUNTU_DIGEST\} AS os$", stages[first - 1], re.M), name
    # the FIPS image is built from scratch with files of server-0
    assert set(bases[first:]) <= {"os", "server-0", "scratch", "server-${USE_FIPS}"}, name
    final = "".join(stages[first:])
    assert "apt-get" not in final and "dpkg -" not in final, name


def test_lists_name_the_source_packages(tmp_path):
    """lists writes the packages of each image, and with their source
    packages, which explain looks the changelogs up by."""
    bin_dir = tmp_path / "bin"
    bin_dir.mkdir()
    docker = bin_dir / "docker"
    docker.write_text(
        "#!/bin/bash\n"
        'case "$1" in\n'
        "  build) echo building ;;\n"
        "  run) printf 'libc6\\t2.43-2ubuntu2.8\\tglibc\\t2.43-2ubuntu2.8\\n"
        "gpgv\\t2.4.8-4ubuntu3.2\\tgnupg2\\t2.4.8-4ubuntu3.2\\n' ;;\n"
        "  *) exit 1 ;;\n"
        "esac\n",
        encoding="utf-8",
    )
    docker.chmod(0o755)
    out = subprocess.run(
        ["bash", str(PB_SCRIPT), "lists", str(tmp_path / "new"), "--pins", NEW_SNAPSHOT],
        capture_output=True, text=True, env=dict(os.environ, PATH=f"{bin_dir}:{os.environ['PATH']}"),
    )
    assert out.returncode == 0, out.stdout + out.stderr
    for image in pb.IMAGES:
        assert pb.read_list(tmp_path / "new" / f"{image}.txt") == {
            "gpgv": "2.4.8-4ubuntu3.2", "libc6": "2.43-2ubuntu2.8"}
        assert pb.read_sources(tmp_path / "new" / f"{image}.sources.txt") == {
            "gpgv": ("gnupg2", "2.4.8-4ubuntu3.2"), "libc6": ("glibc", "2.43-2ubuntu2.8")}


# ── Why to take new pins ─────────────────────────────────────────────────────


@pytest.mark.parametrize(
    "a, b, sign",
    [
        ("2.4.8-4ubuntu3.2", "2.4.8-4ubuntu3.1", 1),
        ("2.43-2ubuntu2.8", "2.43-2ubuntu2.10", -1),
        ("1.0~rc1-1", "1.0-1", -1),
        ("1:1.0-1", "2.0-1", 1),
        ("1.0-1", "1.0-1", 0),
        ("1.0", "1.0-0", 0),
        ("1.0+dfsg-1", "1.0-1", 1),
        ("1.0a", "1.0+", -1),
        ("3.5.3-1ubuntu2.1", "3.5.3-1ubuntu2", 1),
    ],
)
def test_debian_version_order(a, b, sign):
    def signum(value):
        return (value > 0) - (value < 0)

    assert signum(pb.compare_versions(a, b)) == sign
    assert signum(pb.compare_versions(b, a)) == -sign


GLIBC = """glibc (2.43-2ubuntu2.8) resolute-security; urgency=medium

  * SECURITY UPDATE: buffer overflow in the resolver
    - debian/patches/CVE-2026-1111.patch: check the length in
      resolv/res_query.c.
    - CVE-2026-1111
  * SECURITY UPDATE: integer overflow in iconv (CVE-2026-2222)
    - debian/patches/CVE-2026-2222.patch: fix it.

 -- Jane Doe <jane@example.com>  Mon, 07 Dec 2026 10:00:00 +0000

glibc (2.43-2ubuntu2.7) resolute; urgency=medium

  * Team upload.
  * Fix a crash of getaddrinfo with long host names, which broke clients
    that resolve them. (LP: #2100001)

 -- John Roe <john@example.com>  Mon, 02 Nov 2026 10:00:00 +0000

glibc (2.43-2ubuntu2.6) resolute-security; urgency=medium

  * SECURITY UPDATE: an older fix
    - CVE-2026-0001

 -- Jane Doe <jane@example.com>  Mon, 05 Oct 2026 10:00:00 +0000
"""

GNUPG = """gnupg2 (2.4.8-4ubuntu3.2) resolute; urgency=medium

  * Fix gpg --verify failing on armored signatures without a CRC24 checksum.
    (LP: #2173093)

 -- Jane Doe <jane@example.com>  Fri, 06 Nov 2026 09:42:21 +0500

gnupg2 (2.4.8-4ubuntu3.1) resolute-security; urgency=medium

  * SECURITY UPDATE: Improper Input Validation
    - CVE-2026-57062

 -- John Roe <john@example.com>  Wed, 02 Sep 2026 15:38:37 -0400
"""


def test_changelog_entries_between_versions():
    entries = pb.parse_changelog(GLIBC)
    assert [e.version for e in entries] == ["2.43-2ubuntu2.8", "2.43-2ubuntu2.7", "2.43-2ubuntu2.6"]
    chosen = pb.entries_between(entries, "2.43-2ubuntu2.6", "2.43-2ubuntu2.8")
    assert [e.version for e in chosen] == ["2.43-2ubuntu2.8", "2.43-2ubuntu2.7"]
    assert "jane@example.com" not in chosen[0].text and "Jane Doe" in chosen[0].text
    assert chosen[0].cves() == ["CVE-2026-1111", "CVE-2026-2222"]
    assert chosen[0].items() == [
        "SECURITY UPDATE: buffer overflow in the resolver (CVE-2026-1111)",
        "SECURITY UPDATE: integer overflow in iconv (CVE-2026-2222)",
    ]
    assert chosen[1].items() == [
        "Fix a crash of getaddrinfo with long host names, which broke clients that resolve them. (LP: #2100001)"
    ]
    # a new package: its own entry only
    assert [e.version for e in pb.entries_between(entries, None, "2.43-2ubuntu2.7")] == ["2.43-2ubuntu2.7"]


OLD_PACKAGES = {"libc6": "2.43-2ubuntu2.6", "libc-bin": "2.43-2ubuntu2.6", "gpgv": "2.4.8-4ubuntu3.1",
                "zlib1g": "1:1.3.dfsg-3.1"}
NEW_PACKAGES = dict(OLD_PACKAGES, **{"libc6": "2.43-2ubuntu2.8", "libc-bin": "2.43-2ubuntu2.8",
                                     "gpgv": "2.4.8-4ubuntu3.2"})
SOURCES = {"libc6": ("glibc", "2.43-2ubuntu2.8"), "libc-bin": ("glibc", "2.43-2ubuntu2.8"),
           "gpgv": ("gnupg2", "2.4.8-4ubuntu3.2"), "zlib1g": ("zlib", "1:1.3.dfsg-3.1")}


def write_sources(root, packages, sources):
    for arch in pb.ARCHES:
        for image in pb.IMAGES:
            (root / arch / "new" / f"{image}.sources.txt").write_text(
                "".join(f"{n}\t{v}\t{sources[n][0]}\t{sources[n][1]}\n" for n, v in sorted(packages.items())),
                encoding="utf-8",
            )


def launchpad(source, version, changelog):
    """What Launchpad answers for the changelog of a source package version."""
    query = urllib.parse.urlencode(
        {"ws.op": "getPublishedSources", "source_name": source, "version": version, "exact_match": "true"})
    publication = f"https://api.launchpad.net/devel/ubuntu/+archive/primary/+sourcepub/{source}"
    changelog_url = f"https://launchpad.net/ubuntu/+archive/primary/+sourcepub/{source}/+files/changelog"
    return {
        f"{pb.LAUNCHPAD_API}?{query}": json.dumps({"entries": [{"self_link": publication}]}),
        f"{publication}?ws.op=changelogUrl": json.dumps(changelog_url),
        changelog_url: changelog,
    }


def fetcher(pages):
    def fetch(url):
        if url not in pages:
            raise RuntimeError(f"GET {url}: HTTP Error 404: Not Found")
        return pages[url]
    return fetch


PAGES = {
    **launchpad("glibc", "2.43-2ubuntu2.8", GLIBC),
    **launchpad("gnupg2", "2.4.8-4ubuntu3.2", GNUPG),
    f"{pb.UBUNTU_SECURITY}/cves/CVE-2026-1111.json": json.dumps(
        {"priority": "high", "cvss3": 7.5, "notices_ids": ["USN-9000-1"]}),
    f"{pb.UBUNTU_SECURITY}/cves/CVE-2026-2222.json": json.dumps(
        {"priority": "medium", "cvss3": None, "notices_ids": []}),
}


def test_explain_names_the_cves_and_the_changes(tmp_path):
    write_lists(tmp_path, OLD_PACKAGES, NEW_PACKAGES)
    write_sources(tmp_path, NEW_PACKAGES, SOURCES)
    result = pb.explain(tmp_path, "ubuntu:26.04", OLD, NEW_SNAPSHOT, fetcher(PAGES))
    assert result.cves == ["CVE-2026-1111", "CVE-2026-2222"]
    why = result.why
    assert "- **Security:** fixes 2 CVEs (1 high, 1 medium)." in why
    assert ("| [CVE-2026-1111](https://ubuntu.com/security/CVE-2026-1111) | high | 7.5 | glibc | 2.43-2ubuntu2.8 | "
            "[USN-9000-1](https://ubuntu.com/security/notices/USN-9000-1) |") in why
    assert why.index("CVE-2026-1111) | high") < why.index("CVE-2026-2222) | medium")
    # fixed before the version in VERSIONS
    assert "CVE-2026-0001" not in why
    assert ("| [gnupg2](https://launchpad.net/ubuntu/+source/gnupg2/2.4.8-4ubuntu3.2) | 2.4.8-4ubuntu3.1 "
            "| 2.4.8-4ubuntu3.2 | Fix gpg --verify") in why
    assert "[#2173093](https://bugs.launchpad.net/bugs/2173093)" in why
    # two entries: each one's items headed by its version
    assert ("| 2.43-2ubuntu2.8: SECURITY UPDATE: buffer overflow in the resolver "
            "([CVE-2026-1111](https://ubuntu.com/security/CVE-2026-1111))<br>SECURITY UPDATE: integer overflow") in why
    assert "<br>2.43-2ubuntu2.7: Fix a crash of getaddrinfo" in why
    assert "zlib" not in why and "Base image" not in why
    assert "<summary>glibc 2.43-2ubuntu2.6 to 2.43-2ubuntu2.8 (libc-bin, libc6)</summary>" in result.changelogs
    assert "2.43-2ubuntu2.6) resolute-security" not in result.changelogs
    assert "@example.com" not in result.changelogs
    # what the CHANGELOG record names; zlib is unchanged
    assert result.packages == {"glibc": "2.43-2ubuntu2.8", "gnupg2": "2.4.8-4ubuntu3.2"}


def test_explain_without_lookups(tmp_path):
    """Launchpad or the CVE tracker failing is said, and fails nothing."""
    write_lists(tmp_path, OLD_PACKAGES, NEW_PACKAGES)
    write_sources(tmp_path, NEW_PACKAGES, SOURCES)
    result = pb.explain(tmp_path, "ubuntu:26.04", OLD, NEW_BASE, fetcher({}))
    assert result.cves == []
    assert "- **Not explained:** no changelog of glibc, gnupg2" in result.why
    assert "| Not available: GET " in result.why
    assert "- **Base image:** a new `ubuntu:26.04` image" in result.why
    assert "https://github.com/docker-library/repo-info/commits/master/repos/ubuntu/remote/26.04.md" in result.why


CHANGELOG ="""4.0.0-devel (2026-XX-XX)
------------------------

* Updated FAISS to v1.16.1.

* Updated the Ubuntu base of the Docker images to the 2026-12-10 package
  snapshot to resolve CVE-2026-0005.

* COR-1: Fix something.

4.0.0-beta.1 (2026-11-28)
-------------------------

* Updated the Ubuntu base of the Docker images to the 2026-11-01 package
  snapshot to resolve CVE-2025-0001.
"""


def test_changelog_record_replaces_the_earlier_one():
    """One product base record in the unreleased section, on top, naming the
    packages and CVEs of every update in it (the earlier record here names
    CVEs only, as the first ones did); released sections stay as they are."""
    text = pb.update_changelog(CHANGELOG, "2026-12-17", ["CVE-2026-1111"], {"glibc": "2.43-2ubuntu2.8"})
    first, header, rest = text.partition("4.0.0-beta.1 (2026-11-28)")
    assert first.startswith(
        "4.0.0-devel (2026-XX-XX)\n------------------------\n\n"
        "* Updated the Ubuntu base of the Docker images to the 2026-12-17 package\n"
        "  snapshot: glibc 2.43-2ubuntu2.8, to resolve CVE-2026-0005 and CVE-2026-1111.\n\n"
        "* Updated FAISS to v1.16.1.\n\n* COR-1: Fix something.\n"
    )
    assert first.count("Ubuntu base of the Docker images") == 1
    assert header + rest == header + CHANGELOG.partition(header)[2]
    assert all(len(line) <= 80 for line in text.splitlines())


def test_changelog_record_forms():
    record = "\n".join(pb.changelog_record("2026-12-11", {"gnupg2": "2.4.8-4ubuntu3.2"}, []))
    assert record == ("* Updated the Ubuntu base of the Docker images to the 2026-12-11 package\n"
                      "  snapshot: gnupg2 2.4.8-4ubuntu3.2.")
    record = "\n".join(pb.changelog_record("2026-12-11", {}, ["CVE-2026-1111"]))
    assert record.endswith("  snapshot to resolve CVE-2026-1111.")
    text = pb.update_changelog("devel\n-----\n\n* Something.\n", "2026-12-17", [])
    assert text == ("devel\n-----\n\n* Updated the Ubuntu base of the Docker images to the 2026-12-17 package\n"
                    "  snapshot.\n\n* Something.\n")
    with pytest.raises(ValueError):
        pb.update_changelog("* no section header\n", "2026-12-17", [])


def test_changelog_record_carries_the_earlier_packages_and_cves():
    """An earlier update's packages stay named in their newer version, its
    CVEs stay named."""
    earlier = ("devel\n-----\n\n"
               "* Updated the Ubuntu base of the Docker images to the 2026-12-10 package\n"
               "  snapshot: glibc 2.43-2ubuntu2.8 and tar 1.35+dfsg-4ubuntu0.5, to resolve\n"
               "  CVE-2026-0005.\n\n* Something.\n")
    text = pb.update_changelog(
        earlier, "2026-12-17", ["CVE-2026-1111"],
        {"glibc": "2.43-2ubuntu2.9", "tar": "1.35+dfsg-4ubuntu0.4", "gnupg2": "2.4.8-4ubuntu3.2"},
    )
    record = text.split("\n\n")[1]
    packages, cves = pb.record_contents(record)
    assert packages == {"glibc": "2.43-2ubuntu2.9", "gnupg2": "2.4.8-4ubuntu3.2", "tar": "1.35+dfsg-4ubuntu0.5"}
    assert cves == {"CVE-2026-0005", "CVE-2026-1111"}
    assert text.count("Ubuntu base of the Docker images") == 1 and text.endswith("\n\n* Something.\n")


def test_changelog_record_keeps_packages_with_their_versions():
    packages = {f"lib{name}": "1:2.43-2ubuntu2.8+dfsg-0ubuntu0.26.04.1" for name in "abcdefgh"}
    cves = [f"CVE-2026-{number}" for number in range(100000, 100012)]
    lines = pb.changelog_record("2026-12-17", packages, cves)
    assert all(len(line) <= 80 for line in lines)
    assert all(line.startswith("  ") for line in lines[1:])
    for name, version in packages.items():
        assert any(f"{name} {version}" in line for line in lines), name
    for cve in cves:
        assert any(cve in line for line in lines), cve
    assert pb.record_contents("\n".join(lines)) == (packages, set(cves))


def test_changelog_command(tmp_path):
    (tmp_path / "CHANGELOG").write_text(CHANGELOG, encoding="utf-8")
    (tmp_path / "cves.txt").write_text("CVE-2026-1111\n", encoding="utf-8")
    (tmp_path / "packages.txt").write_text("glibc 2.43-2ubuntu2.8\n", encoding="utf-8")
    command = [sys.executable, str(CI / "product_base.py"), "changelog", "--file", str(tmp_path / "CHANGELOG"),
               "--pins", NEW_SNAPSHOT, "--packages", str(tmp_path / "packages.txt"),
               "--cves", str(tmp_path / "cves.txt")]
    out = subprocess.run(command, capture_output=True, text=True)
    assert out.returncode == 0, out.stderr
    assert ("to the 2026-12-15 package\n  snapshot: glibc 2.43-2ubuntu2.8, to resolve CVE-2026-0005 and"
            " CVE-2026-1111.\n" in (tmp_path / "CHANGELOG").read_text(encoding="utf-8"))
    for packages, cves in (("glibc 2.43-2ubuntu2.8\n", "not a CVE\n"), ("glibc\n", "CVE-2026-1111\n")):
        (tmp_path / "packages.txt").write_text(packages, encoding="utf-8")
        (tmp_path / "cves.txt").write_text(cves, encoding="utf-8")
        assert subprocess.run(command, capture_output=True, text=True).returncode != 0


TESTING_RUN ='testing|851832b1-d9f3-4751-b668-1404a27579e0|{"without-instrumentation": false}'
NIGHTLY_RUN = 'nightly-packages|c43e432c-6408-4fb2-bb58-04cc506cf797|{"pr-run": true, "build-fips-image": true}'


def test_start_ci():
    calls = []

    def post(token, path, data):
        calls.append((token, path, data))
        if data["definition_id"].startswith("c43e"):
            raise RuntimeError("HTTP 403: Forbidden")
        return {"id": "x", "number": 62600}

    branch = "chore/product-base-pins-devel-20261215T220000Z"
    runs = [pb.parse_run(TESTING_RUN), pb.parse_run(NIGHTLY_RUN)]
    markdown, started = pb.start_ci("token", branch, runs, post)
    assert not started
    assert calls[0][1:] == ("/project/gh/arangodb/arangodb/pipeline/run", {
        "definition_id": "851832b1-d9f3-4751-b668-1404a27579e0", "config": {"branch": branch},
        "checkout": {"branch": branch}, "parameters": {"without-instrumentation": False}})
    assert ('- testing `{"without-instrumentation": false}`: '
            "[pipeline 62600](https://app.circleci.com/pipelines/gh/arangodb/arangodb/62600)") in markdown
    assert 'nightly-packages `{"build-fips-image": true, "pr-run": true}`: not started (HTTP 403: Forbidden)' in markdown
    markdown, started = pb.start_ci("", branch, runs[:1], post)
    assert not started and "CIRCLECI_TOKEN is not set" in markdown


@pytest.mark.parametrize(
    "spec",
    ["testing|nope|{}", "|851832b1-d9f3-4751-b668-1404a27579e0|{}",
     "t|851832b1-d9f3-4751-b668-1404a27579e0|[1]", "t|851832b1-d9f3-4751-b668-1404a27579e0|{"],
)
def test_start_ci_rejects_malformed_runs(spec):
    with pytest.raises(ValueError):
        pb.parse_run(spec)


def run_command(step):
    return step["run"]["command"] if isinstance(step, dict) and "run" in step else ""


def test_each_update_gets_a_pull_request_of_its_own():
    """A branch and a pull request for every run with changes, whatever
    other pull requests are open; its pipelines start before the pull
    request opens, which links them."""
    job = INFRA["jobs"]["product-base-pr"]
    steps = job["steps"]

    def index(predicate):
        return next(i for i, step in enumerate(steps) if predicate(step))

    stage = steps.index("stage-product-base")
    push = index(lambda s: isinstance(s, dict) and "commit-and-push" in s)
    ci = index(lambda s: "product_base.py start-ci" in run_command(s))
    pr = index(lambda s: "product_base.py open-pr" in run_command(s))
    assert stage < push < ci < pr
    assert not any("proposed" in run_command(s) for s in steps)
    assert steps[push]["commit-and-push"]["branch"] == "${PRODUCT_BASE_PR_BRANCH}"
    assert (f"PRODUCT_BASE_PR_BRANCH={pb.HEAD_PREFIX}${{CIRCLE_BRANCH}}-${{SNAPSHOT}}"
            in run_command(steps[stage + 1]))
    assert '--head "${PRODUCT_BASE_PR_BRANCH}"' in run_command(steps[pr])
    params = job["parameters"]
    assert json.loads(params["testing-parameters"]["default"]) == {"without-instrumentation": False}
    assert json.loads(params["nightly-packages-parameters"]["default"]) == {"pr-run": True, "build-fips-image": True}
    for run in ("testing", "nightly-packages"):
        assert pb.parse_run(f"{run}|{params[f'{run}-definition-id']['default']}|{{}}")
    # the pipelines start with COREDB_INFRA_CIRCLECI_TOKEN, as its owner, not
    # with a token of the shared circleci-token context
    entry = next(e["product-base-pr"] for e in INFRA["workflows"]["infrastructure"]["jobs"]
                 if isinstance(e, dict) and "product-base-pr" in e)
    assert entry["context"] == ["coredb-automated-push"]


def test_pr_runs_check_the_circleci_token_first():
    """A missing, expired or revoked token stops a pr-run=false run before
    anything is built or committed."""
    steps = INFRA["jobs"]["verify-push-access"]["steps"]
    unless = next(s["unless"] for s in steps if isinstance(s, dict) and "unless" in s)
    assert unless["condition"] == "<< pipeline.parameters.pr-run >>"
    commands = "\n".join(run_command(s) for s in unless["steps"])
    assert '[ -z "${COREDB_INFRA_CIRCLECI_TOKEN:-}" ]' in commands
    assert "https://circleci.com/api/v2/me" in commands


def test_staging_explains_the_updates_and_records_them_in_the_changelog():
    steps = INFRA["commands"]["stage-product-base"]["steps"]
    assert 'export PRODUCT_BASE_OLD="%s"' in run_command(steps[0])
    explain = next(run_command(s) for s in steps if "product_base.py explain" in run_command(s))
    assert "product_base.py changelog --file CHANGELOG" in explain
    assert "--packages /tmp/workspace/product-base/packages.txt" in explain
    assert "git add CHANGELOG" in explain


def test_no_push_pipeline_for_the_pull_request_branches():
    """The testing pipeline runs no setup for pushes to the pull request
    branches; the infrastructure pipeline starts their testing itself."""
    setup = yaml.safe_load((CIRCLECI / "config.yml").read_text(encoding="utf-8"))["workflows"]["setup"]
    equal, matches = setup["when"]["not"]["and"]
    assert equal == {"equal": ["github_app", "<< pipeline.trigger.type >>"]}
    assert matches["matches"]["value"] == "<< pipeline.git.branch >>"
    pattern = matches["matches"]["pattern"]
    assert re.search(pattern, f"{pb.HEAD_PREFIX}devel-20261211T100000Z")
    for other in ("devel", "chore/other", f"x{pb.HEAD_PREFIX}devel"):
        assert not re.search(pattern, other), other
