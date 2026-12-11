#!/usr/bin/env python3
"""Generate the infrastructure continuation config.

Reads base_infrastructure.yml, keeps the workflow jobs the pipeline
parameters select (dropping the others together with their entries in
requires lists) and names the workflow after the selection, so the CircleCI
UI and the GitHub checks show what a run does; pr-run=true runs end in -pr. Invoked by the generate-infrastructure-config job
of infrastructure.yml (the setup config) with the pipeline parameters.

  rebuild-images test|build|all   the image set to rebuild and commit; none
  pin-product-base                re-pin the product images' Ubuntu base
  pr-run                          true: commit to the pipeline's branch;
                                  false: open a pull request (product base
                                  pins only, so rebuild-images none)
  security-check                  scan what the run builds or pins, or with
                                  nothing else selected all current images
"""

import argparse
import sys
from typing import Any, Dict, List, Optional, Set, Tuple, Union

import yaml

WORKFLOW = "infrastructure"
REBUILDS = ("test", "build", "all", "none")
TEST_JOBS = ("aarch64-test-docker-image", "x64-test-docker-image", "build-test-docker-image-manifest")
BUILD_JOBS = (
    "aarch64-build-image",
    "x64-build-image",
    "build-ubuntu-build-image-manifest",
    "mirror-ubuntu-build-image",
)
PRODUCT_JOBS = ("product-base-amd64", "product-base-arm64")
CI_SCAN = "security-check-ci-images"
PRODUCT_SCAN = "security-check-product-base"
# The jobs that commit: the rebuilt images' tags (with the product base pins
# when they change), the product base pins alone, or a pull request of them.
COMMIT_IMAGES = "commit-image-tags"
COMMIT_PRODUCT = "pin-product-base"
PR_PRODUCT = "product-base-pr"
COMMITTERS = (COMMIT_IMAGES, COMMIT_PRODUCT, PR_PRODUCT)
PUSH_CONTEXT = "coredb-automated-push"

JobEntry = Union[str, Dict[str, Any]]


def parse_bool(value: str) -> bool:
    if value not in ("true", "false"):
        raise argparse.ArgumentTypeError(f"expected 'true' or 'false', got {value!r}")
    return value == "true"


def selection_error(rebuild: str, product: bool, pr_run: bool, security: bool) -> Optional[str]:
    if rebuild not in REBUILDS:
        return f"rebuild-images must be one of {', '.join(REBUILDS)}, got {rebuild!r}"
    if rebuild == "none" and not product and not security:
        return (
            "nothing selected: rebuild-images is 'none', pin-product-base and "
            "security-check are false"
        )
    if not pr_run and rebuild != "none":
        return (
            "pr-run=false opens a pull request for the product base pins only; "
            "rebuilt images are committed to the branch the pipeline runs on "
            "(pr-run=true), so rebuild-images must be 'none'"
        )
    return None


def audit(rebuild: str, product: bool) -> bool:
    """Nothing to rebuild or pin: only security-check, of all current images."""
    return rebuild == "none" and not product


def kept_jobs(rebuild: str, product: bool, pr_run: bool, security: bool) -> Set[str]:
    test = rebuild in ("test", "all")
    build = rebuild in ("build", "all")
    keep: Set[str] = set()
    if not audit(rebuild, product):
        keep.update(("verify-push-access", "pin-ubuntu-bases"))
    if test or build:
        keep.update(("cancel-redundant-pipelines", COMMIT_IMAGES))
    if test:
        keep.update(TEST_JOBS)
    if build:
        keep.update(BUILD_JOBS)
    product_scope = product or (security and audit(rebuild, product))
    if product_scope:
        keep.update(PRODUCT_JOBS)
    if security:
        if test or build or audit(rebuild, product):
            keep.add(CI_SCAN)
        if product_scope:
            keep.add(PRODUCT_SCAN)
    if rebuild == "none" and product:
        keep.add(COMMIT_PRODUCT if pr_run else PR_PRODUCT)
    return keep


def workflow_name(rebuild: str, product: bool, pr_run: bool) -> str:
    """Named after the selection; a pr-run=true run (for a pull request
    branch) ends in -pr, as in the nightly and benchmarks pipelines."""
    if rebuild == "test":
        name = "build-test-docker-images"
    elif rebuild == "build":
        name = "build-ubuntu-build-images"
    elif rebuild == "all":
        name = "build-all-docker-images"
    elif product:
        name = "pin-product-base-image"
    else:
        name = "security-check-images"
    return f"{name}-pr" if pr_run else name


def entry_name(entry: JobEntry) -> str:
    if isinstance(entry, str):
        return entry
    [(job_type, job_config)] = entry.items()
    if job_config and "name" in job_config:
        return str(job_config["name"])
    return str(job_type)


def entry_config(entry: JobEntry) -> Dict[str, Any]:
    if isinstance(entry, str):
        return {}
    [(_, job_config)] = entry.items()
    return job_config or {}


def dep_name(dep: JobEntry) -> str:
    """Job name of one requires entry: "job" or {"job": <status list>}."""
    if isinstance(dep, str):
        return dep
    [(name, _)] = dep.items()
    return str(name)


def dep_statuses(dep: JobEntry) -> List[str]:
    if isinstance(dep, str):
        return ["success"]
    [(name, statuses)] = dep.items()
    if isinstance(statuses, str):
        statuses = [statuses]
    if not isinstance(statuses, list) or not all(isinstance(s, str) for s in statuses):
        raise ValueError(f"requires entry {name!r} has a malformed status list")
    return statuses


def prune_workflow(config: Dict[str, Any], keep: Set[str]) -> None:
    workflow = config["workflows"][WORKFLOW]
    kept: List[JobEntry] = []
    for entry in workflow["jobs"]:
        if entry_name(entry) not in keep:
            continue
        job_config = entry_config(entry)
        if "requires" in job_config:
            job_config["requires"] = [
                dep for dep in job_config["requires"] if dep_name(dep) in keep
            ]
            if not job_config["requires"]:
                del job_config["requires"]
        kept.append(entry)
    workflow["jobs"] = kept


def check_workflow(config: Dict[str, Any], name: str, product: bool) -> None:
    """The generated graph must hold the invariants the commits rely on, or
    a run could commit pins nobody checked."""
    workflow = config["workflows"][name]
    entries = {entry_name(entry): entry for entry in workflow["jobs"]}
    names = [entry_name(entry) for entry in workflow["jobs"]]
    duplicates = sorted({n for n in names if names.count(n) > 1})
    if duplicates:
        raise ValueError(f"duplicate workflow job names: {duplicates}")
    for job, entry in entries.items():
        for dep in entry_config(entry).get("requires", []):
            if dep_name(dep) not in entries:
                raise ValueError(f"{job} requires pruned or unknown job {dep_name(dep)!r}")
            statuses = dep_statuses(dep)
            if statuses == ["success"]:
                continue
            # A red product base scan must reach the committing job, which
            # decides from the verdicts whether it may commit; nothing else
            # may run after a failed job.
            if job not in COMMITTERS or dep_name(dep) != PRODUCT_SCAN:
                raise ValueError(f"only the committing jobs may tolerate a failed {PRODUCT_SCAN}; "
                                 f"{job} -> {dep_name(dep)} tolerates {statuses}")
            if statuses != ["success", "failed"]:
                raise ValueError(f"{job} must require {PRODUCT_SCAN} with exactly "
                                 f"['success', 'failed'], got {statuses}")
    committers = [job for job in COMMITTERS if job in entries]
    if len(committers) > 1:
        raise ValueError(f"more than one committing job: {committers}")
    for job in committers:
        entry = entries[job]
        if PUSH_CONTEXT not in entry_config(entry).get("context", []):
            raise ValueError(f"{job} must run in the {PUSH_CONTEXT} context")
        deps = {dep_name(dep): dep for dep in entry_config(entry).get("requires", [])}
        if product:
            missing = [p for p in PRODUCT_JOBS if p not in deps]
            if missing:
                raise ValueError(f"{job} commits the product base pins without {missing}")
        if PRODUCT_SCAN in entries and dep_statuses(deps.get(PRODUCT_SCAN, "")) != ["success", "failed"]:
            raise ValueError(f"{job} must require {PRODUCT_SCAN} with ['success', 'failed']")
    if product and not committers:
        raise ValueError("pin-product-base without a committing job")


def generate(base: Dict[str, Any], args: argparse.Namespace) -> Tuple[Dict[str, Any], str]:
    error = selection_error(args.rebuild_images, args.pin_product_base, args.pr_run, args.security_check)
    if error:
        raise ValueError(error)
    keep = kept_jobs(args.rebuild_images, args.pin_product_base, args.pr_run, args.security_check)
    known = {entry_name(entry) for entry in base["workflows"][WORKFLOW]["jobs"]}
    unknown = sorted(keep - known)
    if unknown:
        raise ValueError(f"{WORKFLOW} in the base config has no jobs {unknown}")
    prune_workflow(base, keep)
    name = workflow_name(args.rebuild_images, args.pin_product_base, args.pr_run)
    base["workflows"] = {name: base["workflows"].pop(WORKFLOW)}
    check_workflow(base, name, args.pin_product_base)
    return base, name


def parse_args(argv: List[str]) -> Tuple[argparse.ArgumentParser, argparse.Namespace]:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--base", required=True, help="path to base_infrastructure.yml")
    parser.add_argument("-o", "--output", required=True, help="continuation config to write")
    parser.add_argument("--rebuild-images", required=True, choices=REBUILDS)
    for option in ("pin-product-base", "pr-run", "security-check"):
        parser.add_argument(
            f"--{option}",
            type=parse_bool,
            required=True,
            metavar="true|false",
            help=f"value of the {option} pipeline parameter",
        )
    return parser, parser.parse_args(argv)


def main(argv: List[str]) -> int:
    parser, args = parse_args(argv)
    with open(args.base, encoding="utf-8") as base_file:
        base = yaml.safe_load(base_file)
    try:
        config, name = generate(base, args)
    except ValueError as err:
        parser.error(str(err))
    with open(args.output, "w", encoding="utf-8") as output_file:
        yaml.safe_dump(config, output_file, sort_keys=False, width=120)
    jobs = ", ".join(entry_name(entry) for entry in config["workflows"][name]["jobs"])
    print(f"Generated {args.output} with workflow {name} and jobs: {jobs}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
