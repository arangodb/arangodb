"""
Tests for generate_infrastructure_config.py: the infrastructure pipeline keeps
exactly the jobs its parameters select, and every generated graph holds the
invariants the commits rely on (one committing job, the product base pins
committed only after the product-base jobs and the product base scan).

Run from the .circleci directory:
    python -m pytest tests_unit/test_generate_infrastructure_config.py
"""

import argparse
import copy
import itertools
import re
from pathlib import Path

import pytest
import yaml

import generate_infrastructure_config as gen

CIRCLECI = Path(__file__).parent.parent
BASE = yaml.safe_load((CIRCLECI / "base_infrastructure.yml").read_text(encoding="utf-8"))
SETUP = yaml.safe_load((CIRCLECI / "infrastructure.yml").read_text(encoding="utf-8"))

ALWAYS = {"verify-push-access", "pin-ubuntu-bases"}
REBUILD = {"cancel-redundant-pipelines", "commit-image-tags"}
TEST = set(gen.TEST_JOBS)
BUILD = set(gen.BUILD_JOBS)
PRODUCT = set(gen.PRODUCT_JOBS)


def args(rebuild, product, pr_run, security):
    return argparse.Namespace(
        rebuild_images=rebuild, pin_product_base=product, pr_run=pr_run, security_check=security
    )


def generate(rebuild, product, pr_run=True, security=False):
    return gen.generate(copy.deepcopy(BASE), args(rebuild, product, pr_run, security))


def jobs(config, name):
    return {gen.entry_name(entry): entry for entry in config["workflows"][name]["jobs"]}


def requires(entry):
    return {gen.dep_name(dep): gen.dep_statuses(dep) for dep in gen.entry_config(entry).get("requires", [])}


VALID = [
    combo
    for combo in itertools.product(gen.REBUILDS, (False, True), (False, True), (False, True))
    if gen.selection_error(*combo) is None
]


@pytest.mark.parametrize(
    "combo, expected, name",
    [
        (("test", False, True, False), ALWAYS | REBUILD | TEST, "build-test-docker-images-pr"),
        (("build", False, True, False), ALWAYS | REBUILD | BUILD, "build-ubuntu-build-images-pr"),
        (("all", False, True, False), ALWAYS | REBUILD | TEST | BUILD, "build-all-docker-images-pr"),
        (("all", True, True, False), ALWAYS | REBUILD | TEST | BUILD | PRODUCT, "build-all-docker-images-pr"),
        (
            ("all", True, True, True),
            ALWAYS | REBUILD | TEST | BUILD | PRODUCT | {gen.CI_SCAN, gen.PRODUCT_SCAN},
            "build-all-docker-images-pr",
        ),
        (("test", False, True, True), ALWAYS | REBUILD | TEST | {gen.CI_SCAN}, "build-test-docker-images-pr"),
        (("none", True, True, False), ALWAYS | PRODUCT | {"pin-product-base"}, "pin-product-base-image-pr"),
        (("none", True, False, False), ALWAYS | PRODUCT | {"product-base-pr"}, "pin-product-base-image"),
        (
            ("none", True, False, True),
            ALWAYS | PRODUCT | {gen.PRODUCT_SCAN, "product-base-pr"},
            "pin-product-base-image",
        ),
        (("none", False, True, True), PRODUCT | {gen.CI_SCAN, gen.PRODUCT_SCAN}, "security-check-images-pr"),
        (("none", False, False, True), PRODUCT | {gen.CI_SCAN, gen.PRODUCT_SCAN}, "security-check-images"),
    ],
)
def test_selection(combo, expected, name):
    config, workflow = generate(*combo)
    assert workflow == name
    assert list(config["workflows"]) == [name]
    assert set(jobs(config, name)) == expected


@pytest.mark.parametrize(
    "combo, message",
    [
        (("none", False, True, False), "nothing selected"),
        (("none", False, False, False), "nothing selected"),
        (("test", False, False, False), "rebuild-images must be 'none'"),
        (("all", True, False, True), "rebuild-images must be 'none'"),
    ],
)
def test_rejected_selection(combo, message):
    with pytest.raises(ValueError, match=message):
        generate(*combo)


@pytest.mark.parametrize("combo", VALID, ids=lambda c: "-".join(map(str, c)))
def test_every_selection_is_consistent(combo):
    config, name = generate(*combo)
    entries = jobs(config, name)
    defined = set(config["jobs"])
    for job, entry in entries.items():
        job_type = entry if isinstance(entry, str) else next(iter(entry))
        assert job_type in defined, f"{job}: no job {job_type}"
        for dep in requires(entry):
            assert dep in entries, f"{job} requires {dep}, which is not in the workflow"
    rebuild, product, pr_run, security = combo
    committers = [job for job in gen.COMMITTERS if job in entries]
    if rebuild != "none":
        assert committers == ["commit-image-tags"]
    elif product:
        assert committers == (["pin-product-base"] if pr_run else ["product-base-pr"])
    else:
        assert committers == []
    for job in committers:
        deps = requires(entries[job])
        if product:
            assert set(gen.PRODUCT_JOBS) <= set(deps), job
        if security and product:
            assert deps[gen.PRODUCT_SCAN] == ["success", "failed"], job
        assert gen.PUSH_CONTEXT in gen.entry_config(entries[job])["context"], job


def test_commit_waits_only_for_what_runs():
    config, name = generate("test", False)
    assert requires(jobs(config, name)["commit-image-tags"]) == {
        "build-test-docker-image-manifest": ["success"]
    }
    config, name = generate("build", True, security=True)
    assert requires(jobs(config, name)["commit-image-tags"]) == {
        "mirror-ubuntu-build-image": ["success"],
        "product-base-amd64": ["success"],
        "product-base-arm64": ["success"],
        gen.PRODUCT_SCAN: ["success", "failed"],
    }


def test_audit_scans_without_upstream_jobs():
    config, name = generate("none", False, security=True)
    entries = jobs(config, name)
    for job in (gen.CI_SCAN, *gen.PRODUCT_JOBS):
        assert requires(entries[job]) == {}, job
    assert requires(entries[gen.PRODUCT_SCAN]) == {p: ["success"] for p in gen.PRODUCT_JOBS}


def test_check_rejects_a_commit_without_the_scan():
    config, name = generate("none", True, pr_run=False, security=True)
    entry = jobs(config, name)["product-base-pr"]
    gen.entry_config(entry)["requires"] = [
        dep for dep in gen.entry_config(entry)["requires"] if gen.dep_name(dep) != gen.PRODUCT_SCAN
    ]
    with pytest.raises(ValueError, match="must require security-check-product-base"):
        gen.check_workflow(config, name, True)


def test_check_rejects_tolerated_failures_elsewhere():
    config, name = generate("test", False)
    entry = jobs(config, name)["commit-image-tags"]
    gen.entry_config(entry)["requires"] = [{"build-test-docker-image-manifest": ["success", "failed"]}]
    with pytest.raises(ValueError, match="only the committing jobs may tolerate"):
        gen.check_workflow(config, name, False)


def test_setup_and_base_declare_the_same_parameters():
    assert SETUP["parameters"] == BASE["parameters"]
    params = BASE["parameters"]
    assert params["rebuild-images"]["enum"] == list(gen.REBUILDS)
    assert params["pr-run"]["default"] is True
    assert params["security-check"]["default"] is False
    assert params["pin-product-base"]["default"] is False
    assert params["pin-images-base"]["default"] is False


def test_setup_workflow_is_named_after_pr_run():
    """Like the generated workflow, the setup workflow ends in -pr for a
    pr-run=true run, from the first job on."""
    workflows = SETUP["workflows"]
    assert set(workflows) == {"setup-infrastructure", "setup-infrastructure-pr"}
    assert workflows["setup-infrastructure"]["when"] == {"not": "<< pipeline.parameters.pr-run >>"}
    assert workflows["setup-infrastructure-pr"]["when"] == "<< pipeline.parameters.pr-run >>"
    assert workflows["setup-infrastructure"]["jobs"] == workflows["setup-infrastructure-pr"]["jobs"]


def test_stale_rebuilds_are_still_cancelled():
    """The testing pipeline cancels the rebuild workflows of a branch that got
    a new push; it has to know their names, with and without -pr."""
    config = (CIRCLECI / "config.yml").read_text(encoding="utf-8")
    pattern = re.search(r'select\(\.name \| test\("([^"]+)"\)\)', config)[1]
    for rebuild in ("test", "build", "all"):
        for pr_run in (True, False):
            name = gen.workflow_name(rebuild, False, pr_run)
            assert re.fullmatch(pattern, name), name
    for other in ("pin-product-base-image-pr", "security-check-images"):
        assert not re.fullmatch(pattern, other), other


def test_setup_passes_every_selector_to_the_generator():
    steps = SETUP["jobs"]["generate-infrastructure-config"]["steps"]
    command = next(
        s["run"]["command"] for s in steps if isinstance(s, dict) and "--base .circleci/base_infrastructure.yml" in str(s)
    )
    for option in ("rebuild-images", "pin-product-base", "pr-run", "security-check"):
        assert f'--{option} "<< pipeline.parameters.{option} >>"' in command, option


def test_main_writes_the_config(tmp_path, capsys):
    out = tmp_path / "continuation.yml"
    assert gen.main([
        "--base", str(CIRCLECI / "base_infrastructure.yml"), "-o", str(out),
        "--rebuild-images", "none", "--pin-product-base", "true",
        "--pr-run", "false", "--security-check", "false",
    ]) == 0
    written = yaml.safe_load(out.read_text(encoding="utf-8"))
    assert list(written["workflows"]) == ["pin-product-base-image"]
    assert "product-base-pr" in capsys.readouterr().out
