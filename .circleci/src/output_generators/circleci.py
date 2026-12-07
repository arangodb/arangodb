"""
CircleCI configuration generator.

Generates CircleCI workflow YAML from test definitions and build configuration.
"""

import json
import os
from typing import List, Dict, Any, Optional, Callable
from datetime import date
import yaml

from ..config_lib import (
    TestJob,
    TestDefinitionFile,
    BuildConfig,
    BuildVariant,
    DeploymentType,
    ResourceSize,
    Architecture,
    SuiteConfig,
)
from ..filters import filter_suites
from .base import OutputGenerator, GeneratorConfig
from .sizing import ResourceSizer


class CircleCIGenerator(OutputGenerator):
    """Generate CircleCI workflow configuration from test definitions."""

    # ========================================================================
    # Special Case Overrides
    #
    # These jobs require CircleCI-specific overrides that differ from their
    # YAML definitions or need runtime-dependent adjustments.
    # ========================================================================

    # Job-specific size overrides (applied conditionally)
    # shell_client_aql: Nightly single-server runs need more memory due to
    # extended test coverage and data volume
    def _get_size_override(
        self, job_name: str, build_config: BuildConfig, is_cluster: bool
    ) -> Optional[ResourceSize]:
        """Get size override for specific jobs based on runtime conditions."""
        if job_name == "shell_client_aql" and build_config.nightly and not is_cluster:
            return ResourceSize.MEDIUM_PLUS
        return None

    # ========================================================================

    def __init__(
        self,
        config: GeneratorConfig,
        base_config_path: Optional[str] = None,
        base_config: Optional[Dict[str, Any]] = None,
        env_getter: Optional[Callable[[str, str], str]] = None,
        date_provider: Optional[Callable[[], date]] = None,
    ):
        """
        Initialize CircleCI generator.

        Args:
            config: Generator configuration
            base_config_path: Path to base CircleCI config YAML (optional if base_config provided)
            base_config: Pre-loaded base config dict (for testing)
            env_getter: Function to get environment variables (defaults to os.environ.get)
            date_provider: Function to get current date (defaults to date.today)
        """
        super().__init__(config)
        self.base_config_path = base_config_path
        self._base_config = base_config
        self.env_getter = env_getter or os.environ.get
        self.date_provider = date_provider or date.today
        self.sizer = ResourceSizer()

    def generate(self, test_defs: List[TestDefinitionFile], **kwargs) -> Dict[str, Any]:
        """
        Generate CircleCI configuration.

        Args:
            test_defs: List of test definition files
            **kwargs: Additional arguments (unused)

        Returns:
            Complete CircleCI configuration dict
        """
        # Load or use base configuration
        if self._base_config is not None:
            circleci_config = self._base_config.copy()
        elif self.base_config_path:
            with open(self.base_config_path, "r", encoding="utf-8") as f:
                circleci_config = yaml.safe_load(f)
        else:
            raise ValueError("Either base_config or base_config_path must be provided")

        # Collect all jobs from all test definition files (no architecture filtering yet)
        all_jobs: List[TestJob] = []
        for test_def in test_defs:
            all_jobs.extend(test_def.jobs.values())

        # Generate workflows for different build configurations
        if "workflows" not in circleci_config:
            circleci_config["workflows"] = {}

        # Generate workflows for each build variant and architecture
        build_variants = self.config.build_variants
        architectures = [Architecture.X64, Architecture.AARCH64]

        for build_variant in build_variants:
            for architecture in architectures:
                build_config = BuildConfig(
                    architecture=architecture,
                    build_variant=build_variant,
                    nightly=self.config.filter_criteria.is_full_run,
                )
                self._add_workflow(circleci_config["workflows"], all_jobs, build_config)

        if (
            self.config.circleci.create_test_docker_images != "none"
            or self.config.circleci.platform_tests
        ):
            self._add_docker_images_workflow(circleci_config["workflows"], "test")
        if self.config.circleci.create_preview_docker_images != "none":
            self._add_docker_images_workflow(circleci_config["workflows"], "preview")

        return circleci_config

    def write_output(self, output: Dict[str, Any], destination: str) -> None:
        """
        Write CircleCI configuration to file.

        Args:
            output: Generated config dict
            destination: Output file path
        """
        with open(destination, "w", encoding="utf-8") as f:
            yaml.dump(output, f)

    def _add_workflow(
        self, workflows: Dict[str, Any], jobs: List[TestJob], build_config: BuildConfig
    ) -> None:
        """
        Add a workflow for a specific build configuration.

        Args:
            workflows: Workflows dict to add to
            jobs: List of test jobs
            build_config: Build configuration
        """
        workflow_name = self._generate_workflow_name(build_config)
        workflow: Dict[str, Any] = {"jobs": []}
        workflows[workflow_name] = workflow

        # Add build jobs
        build_jobs = self._add_build_jobs(workflow, build_config)

        # Add optional jobs
        self._add_optional_jobs(workflow, build_config, build_jobs)

        # Add test jobs (none for a build-only pipeline)
        if not self.config.build_only:
            self._add_test_jobs(workflow, jobs, build_config, build_jobs)

    # testing.js option that makes every arangod a test starts load the
    # OpenSSL FIPS provider (use-fips pipelines).
    FIPS_TEST_ARGS = "--extraArgs:server.fips-enable true"

    def _generate_workflow_name(self, build_config: BuildConfig) -> str:
        """Generate workflow name from build configuration, e.g. x64-pr-tsan,
        or x64-fips-pr-tsan in FIPS mode."""
        suffix = "nightly" if build_config.nightly else "pr"

        suffix += build_config.build_variant.get_suffix()

        if self.config.test_execution.replication_two:
            suffix += "-repl2"

        prefix = build_config.architecture.value
        if self.config.fips:
            prefix += "-fips"

        return f"{prefix}-{suffix}"

    def _add_build_jobs(
        self, workflow: Dict[str, Any], build_config: BuildConfig
    ) -> List[str]:
        """
        Add compilation build jobs.

        Returns:
            List of build job names that tests depend on
        """
        build_job = self._create_build_job(build_config)

        workflow["jobs"].append(build_job)

        # Add non-maintainer smoke build (non-instrumented builds only)
        if not build_config.build_variant.is_instrumented:
            non_maintainer_job = self._create_non_maintainer_build_job(build_config)
            workflow["jobs"].append(non_maintainer_job)

        # Extract job names from the dicts
        build_job_name = build_job["compile-linux"]["name"]

        return [build_job_name]

    def _create_build_job(self, build_config: BuildConfig) -> Dict[str, Any]:
        """Create compilation job definition."""
        preset = "pr"

        if build_config.architecture == Architecture.AARCH64:
            preset += "-arm64"
        else:
            preset += "-x64"

        preset += build_config.build_variant.get_suffix()

        suffix = build_config.build_variant.get_suffix()
        name = f"build-{build_config.architecture.value}{suffix}"

        params = {
            "context": ["sccache-aws-bucket"],
            "resource-class": self.sizer.get_resource_class(
                ResourceSize.XXLARGE, build_config.architecture
            ),
            "name": name,
            "preset": preset,
            "enterprise": True,
            "arch": build_config.architecture.value,
        }

        if self.config.fips:
            params["fips"] = True

        if build_config.architecture == Architecture.AARCH64:
            params["s3-prefix"] = "aarch64"

        return {"compile-linux": params}

    def _create_non_maintainer_build_job(
        self, build_config: BuildConfig
    ) -> Dict[str, Any]:
        """Create non-maintainer build job for faster CI feedback."""
        preset = (
            "pr-non-maintainer-arm64"
            if build_config.architecture == Architecture.AARCH64
            else "pr-non-maintainer-x64"
        )
        params = {
            "context": ["sccache-aws-bucket"],
            "resource-class": self.sizer.get_resource_class(
                ResourceSize.XXLARGE, build_config.architecture
            ),
            "name": f"build-non-maintainer-{build_config.architecture.value}",
            "preset": preset,
            "enterprise": True,
            "arch": build_config.architecture.value,
            "publish-artifacts": False,
            "build-tests": False,
        }

        if self.config.fips:
            params["fips"] = True

        if build_config.architecture == Architecture.AARCH64:
            params["s3-prefix"] = "aarch64"

        return {"compile-linux": params}

    def _add_optional_jobs(
        self, workflow: Dict[str, Any], build_config: BuildConfig, build_jobs: List[str]
    ) -> None:
        """Add optional jobs (cppcheck)."""
        # Cppcheck for x64 (non-instrumented builds only)
        if (
            build_config.architecture == Architecture.X64
            and not build_config.build_variant.is_instrumented
        ):
            workflow["jobs"].append(
                {"run-cppcheck": {"name": "cppcheck", "requires": [build_jobs[0]]}}
            )
        # clang-tidy, opt-in per pipeline (non-instrumented x64 builds only)
        if (
            self.config.filter_criteria.clang_tidy
            and build_config.architecture == Architecture.X64
            and not build_config.build_variant.is_instrumented
        ):
            workflow["jobs"].append(
                {"run-clang-tidy": {"name": "clang-tidy", "requires": [build_jobs[0]]}}
            )

    # Architecture -> docker --platform arch
    _DOCKER_IMAGE_ARCHES = (
        (Architecture.X64, "amd64"),
        (Architecture.AARCH64, "arm64"),
    )

    def _add_docker_images_workflow(
        self, workflows: Dict[str, Any], flavor: str
    ) -> None:
        """
        Add a dedicated workflow that builds and publishes the multi-arch
        arangodb/core-<flavor> and arangodb/client-tools-<flavor> Docker
        images (Ubuntu 26.04 based) to public ECR. Flavor "test" is the
        maintainer-mode pair (create-test-docker-images), "preview" the
        non-maintainer, release-like pair (create-preview-docker-images);
        both may run in the same pipeline as independent workflows, and one
        workflow name (test-docker-images / preview-docker-images) maps to
        exactly one image pair.

        Tagging follows the nightly-packages convention: the manifest tag is
        <community sha7>_<enterprise sha7>, per-arch tags append
        -amd64/-arm64v8; both image names share the same tags.

        This has to be a separate workflow rather than a job tacked onto the
        per-architecture pr workflows: creating a multi-arch manifest needs
        both architectures' built images in the same job graph, and CircleCI
        workflows cannot depend on jobs in another workflow. Both
        architectures are therefore compiled again here and handed off
        through this workflow's own workspace.

        In FIPS mode the workflow is <flavor>-fips-docker-images and the
        server image is arangodb/core-fips-<flavor>, from a USE_FIPS compile
        (<flavor>-docker-image-<arch>-fips presets). The client-tools image
        stays fully static, so each architecture gets a second, regular
        compile feeding only that image.
        """
        fips = self.config.fips
        workflow: Dict[str, Any] = {"jobs": []}
        workflows[f"{flavor}{'-fips' if fips else ''}-docker-images"] = workflow

        # ENTERPRISE_COMMIT is exported by the setup pipeline's "Determine
        # enterprise branch" step (config.yml).
        community = (self.env_getter("CIRCLE_SHA1", "") or "unknown-sha1")[:7]
        enterprise = (self.env_getter("ENTERPRISE_COMMIT", "") or "unknown-sha1")[:7]
        tag = f"{community}_{enterprise}"

        image_job_names = []
        for architecture, docker_arch in self._DOCKER_IMAGE_ARCHES:
            build_config = BuildConfig(
                architecture=architecture, build_variant=BuildVariant.NORMAL
            )

            compile_job = self._create_docker_compile_job(build_config, flavor, fips)
            workflow["jobs"].append(compile_job)
            compile_job_names = [compile_job["compile-linux"]["name"]]

            if fips:
                client_job = self._create_docker_compile_job(
                    build_config, flavor, fips=False, client_tools_only=True
                )
                workflow["jobs"].append(client_job)
                compile_job_names.append(client_job["compile-linux"]["name"])

            image_job = self._create_docker_build_job(
                build_config, flavor, docker_arch, compile_job_names
            )
            workflow["jobs"].append(image_job)
            image_job_names.append(image_job["build-docker-image"]["name"])

        platform_tests = flavor == "test" and self.config.circleci.platform_tests
        # Temporary workaround: the Platform IT test runner only runs its
        # case if the server image reference contains "enterprise"
        # (FilterEnterprise in kube-arangodb-test), which neither core-test
        # nor the tag does:
        # https://github.com/arangodb/kube-arangodb-test/blob/23ba3fc66daa84fa9c024d82da4450c49d1b2777/pkg/testing/fixtures/filter_enterprise.go#L18-L27
        # So the platform tests get the server image under a second tag that
        # does. According to the runner's maintainer the edition should be
        # discovered from /_api/version instead of the image name; drop the
        # second tag once that is the case.
        server_alias_tag = f"{tag}-enterprise" if platform_tests else None
        manifest_job = self._create_docker_manifest_job(
            flavor, tag, image_job_names, server_alias_tag
        )
        workflow["jobs"].append(manifest_job)

        if server_alias_tag is not None:
            workflow["jobs"].extend(
                self._create_platform_test_jobs(
                    community,
                    enterprise,
                    tag,
                    server_alias_tag,
                    manifest_job["push-docker-manifest"]["name"],
                )
            )

    def _create_platform_test_jobs(
        self,
        community: str,
        enterprise: str,
        tag: str,
        server_tag: str,
        manifest_job_name: str,
    ) -> List[Dict[str, Any]]:
        """Create the jobs that run the platform tests (tests/platform)
        against the test images of this pipeline: one publishes the
        arangodb-core-tests chart, whose test pods run this commit's
        client-tools-test image, the other has the Platform IT Jenkins job
        install it into a platform running this commit's server image.

        The chart version only has to identify the commit pair. It cannot be
        the image tag: an underscore is not valid SemVer, and neither is a
        numeric pre-release identifier with a leading zero, which an all-digit
        short sha can be - hence the g prefixes."""
        chart_version = f"0.0.0-g{community}-g{enterprise}"
        server_image = "core-fips-test" if self.config.fips else "core-test"
        publish_name = "publish-platform-test-chart"
        return [
            {
                "publish-platform-test-chart": {
                    "name": publish_name,
                    "context": ["aws"],
                    "chart-version": chart_version,
                    "image-tag": tag,
                    "requires": [manifest_job_name],
                }
            },
            {
                "run-platform-tests": {
                    "name": "platform-tests",
                    "context": ["ArangoML-CI-Jenkins"],
                    "chart-version": chart_version,
                    "arangodb-image": (
                        f"public.ecr.aws/b0b8h2r4/arangodb/{server_image}:{server_tag}"
                    ),
                    "requires": [publish_name],
                }
            },
        ]

    def _create_docker_compile_job(
        self,
        build_config: BuildConfig,
        flavor: str,
        fips: bool = False,
        client_tools_only: bool = False,
    ) -> Dict[str, Any]:
        """Create the compile job producing the install package for a Docker
        image. Uses the dedicated <flavor>-docker-image presets: "test" is a
        maintainer build with IPO off, matching the binaries the pr test
        workflows run against; "preview" is a non-maintainer build that keeps
        IPO on x64 like the nightly packages. Both carry the nightly-aligned
        linkage (static LAPACK/BLAS, OpenMP, lld).

        fips selects the -fips preset (USE_FIPS, glibc linked dynamically).
        client_tools_only is the regular compile a FIPS workflow adds for the
        client-tools image: it persists install-client-<arch>.tar.gz and
        leaves the docker build context to the server compile."""
        preset_arch = (
            "arm64"
            if build_config.architecture == Architecture.AARCH64
            else "x64"
        )
        preset = f"{flavor}-docker-image-{preset_arch}{'-fips' if fips else ''}"
        name = f"build-{build_config.architecture.value}-for-{flavor}-image"
        if client_tools_only:
            name = f"build-{build_config.architecture.value}-for-{flavor}-client-tools-image"

        params: Dict[str, Any] = {
            "context": ["sccache-aws-bucket"],
            "resource-class": self.sizer.get_resource_class(
                ResourceSize.XXLARGE, build_config.architecture
            ),
            "name": name,
            "preset": preset,
            "enterprise": True,
            "arch": build_config.architecture.value,
            "publish-artifacts": False,
            "build-tests": False,
            "create-install-package": True,
        }
        if client_tools_only:
            params["install-package-name"] = "install-client"
            params["persist-docker-context"] = False

        if build_config.architecture == Architecture.AARCH64:
            params["s3-prefix"] = "aarch64"

        return {"compile-linux": params}

    def _create_docker_build_job(
        self,
        build_config: BuildConfig,
        flavor: str,
        docker_arch: str,
        requires: List[str],
    ) -> Dict[str, Any]:
        """Create the job that builds and locally saves one architecture's
        pair of Docker images (core-<flavor> or, in FIPS mode,
        core-fips-<flavor>, and client-tools-<flavor>)."""
        params: Dict[str, Any] = {
            "name": f"build-{build_config.architecture.value}-{flavor}-image",
            "resource-class": self.sizer.get_resource_class(
                ResourceSize.CIRCLECI_LARGE, build_config.architecture
            ),
            "name-suffix": flavor,
            "arch": docker_arch,
            "build-arch": build_config.architecture.value,
            "requires": requires,
        }
        if self.config.fips:
            params["fips"] = True
        return {"build-docker-image": params}

    def _create_docker_manifest_job(
        self,
        flavor: str,
        tag: str,
        requires: List[str],
        server_alias_tag: Optional[str] = None,
    ) -> Dict[str, Any]:
        """Create the job that pushes the multi-arch core-<flavor> (or
        core-fips-<flavor>) and client-tools-<flavor> manifests to ECR,
        the server image optionally under a second tag as well."""
        params: Dict[str, Any] = {
            "name": f"push-{flavor}-manifest",
            "resource-class": self.sizer.get_resource_class(
                ResourceSize.CIRCLECI_LARGE, Architecture.X64
            ),
            "name-suffix": flavor,
            "tag": tag,
            "requires": requires,
        }
        if self.config.fips:
            params["fips"] = True
        if server_alias_tag:
            params["server-alias-tag"] = server_alias_tag
        return {"push-docker-manifest": params}

    def _add_test_jobs(
        self,
        workflow: Dict[str, Any],
        jobs: List[TestJob],
        build_config: BuildConfig,
        build_jobs: List[str],
    ) -> None:
        """Add all test jobs to workflow."""
        # Filter jobs based on workflow's architecture and build variant
        from dataclasses import replace
        from ..filters import should_include_job

        criteria = replace(
            self.config.filter_criteria,
            architecture=build_config.architecture,
            build_variant=build_config.build_variant,
        )

        for job in jobs:
            # Skip jobs that don't match this workflow's architecture
            if not should_include_job(job, criteria):
                continue

            test_jobs = self._create_test_jobs_for_deployment(
                job, build_config, build_jobs
            )
            workflow["jobs"].extend(test_jobs)

    def _create_test_jobs_for_deployment(
        self, job: TestJob, build_config: BuildConfig, build_jobs: List[str]
    ) -> List[Dict[str, Any]]:
        """
        Create test job(s) based on deployment type.

        A single TestJob may result in multiple CircleCI jobs if:
        - Deployment type is None (both single and cluster)
        - Replication version 2 is enabled (additional cluster job)

        Returns:
            List of job definitions (excludes jobs with no suites after filtering)
        """
        result = []
        deployment_type = job.options.deployment_type
        add_job_to_result = lambda job_def: result.append(job_def) if job_def else None

        if deployment_type is None or deployment_type == DeploymentType.CLUSTER:
            add_job_to_result(
                self._create_test_job(
                    job, DeploymentType.CLUSTER, build_config, build_jobs
                )
            )

            if self.config.test_execution.replication_two:
                add_job_to_result(
                    self._create_test_job(
                        job,
                        DeploymentType.CLUSTER,
                        build_config,
                        build_jobs,
                        replication_version=2,
                    )
                )

        if deployment_type is None or deployment_type == DeploymentType.SINGLE:
            add_job_to_result(
                self._create_test_job(
                    job, DeploymentType.SINGLE, build_config, build_jobs
                )
            )

        if deployment_type == DeploymentType.MIXED:
            add_job_to_result(
                self._create_test_job(
                    job, DeploymentType.MIXED, build_config, build_jobs
                )
            )

        return result

    def _generate_test_job_names(
        self,
        job: TestJob,
        deployment_type: DeploymentType,
        build_config: BuildConfig,
        replication_version: int,
    ) -> tuple[str, str]:
        """Generate TEST job and suite names (applying suffix if present)."""
        deployment_str = self._get_deployment_string(
            deployment_type, replication_version
        )

        suite_name = job.name
        if job.options.suffix:
            suite_name = f"{job.name}-{job.options.suffix}"

        # Build job name with architecture and sanitizer suffix for global uniqueness
        sanitizer_suffix = build_config.build_variant.get_suffix()
        job_name = f"test-{deployment_str}-{suite_name}-{build_config.architecture.value}{sanitizer_suffix}"

        return job_name, suite_name

    @staticmethod
    def _dict_to_args_string(args_dict: Dict[str, Any]) -> str:
        """Convert args dict directly to space-separated command-line string."""
        parts = []
        for key, value in args_dict.items():
            if key == "moreArgv":
                # Special case: moreArgv value is appended directly
                parts.append(str(value))
            else:
                parts.append(f"--{key}")
                # Always append value (boolean values become "true"/"false" strings)
                if isinstance(value, bool):
                    parts.append("true" if value else "false")
                else:
                    parts.append(str(value))
        return " ".join(parts)

    @staticmethod
    def _dict_to_options_json(args_dict: Dict[str, Any]) -> Dict[str, Any]:
        """
        Convert args dict to optionsJson format.

        Handles colon-separated keys by creating nested structures:
        - "extraArgs:key" -> {"extraArgs": {"key": value}}
        - "regular" -> {"regular": value}
        """
        result: Dict[str, Any] = {}
        for key, value in args_dict.items():
            if key == "moreArgv":
                # moreArgv is not included in optionsJson
                continue

            # Handle colon-separated keys (create nested structure)
            if ":" in key:
                key_parts = key.split(":", 1)  # Split only on first colon
                parent_key = key_parts[0]
                child_key = key_parts[1]

                # Create nested dict if parent doesn't exist
                if parent_key not in result:
                    result[parent_key] = {}

                result[parent_key][child_key] = value
            else:
                result[key] = value

        return result

    def _build_options_json(self, suites: List[SuiteConfig]) -> List[Dict[str, Any]]:
        """Convert suite arguments to optionsJson format."""
        return [
            (
                self._dict_to_options_json(suite.arguments.extra_args)
                if suite.arguments and suite.arguments.extra_args
                else {}
            )
            for suite in suites
        ]

    def _build_extra_args_string(
        self,
        job: TestJob,
        filtered_suites: List[SuiteConfig],
        build_config: BuildConfig,
        is_cluster: bool,
        replication_version: int,
    ) -> str:
        """
        Build extra args string in correct order: job args, optionsJson, replicationVersion, skipNightly.

        Order matters for compatibility with old generator.
        """
        parts = []

        # Add job-level args
        if job.arguments.extra_args:
            parts.append(self._dict_to_args_string(job.arguments.extra_args))

        # Add optionsJson for multi-suite jobs
        if len(filtered_suites) > 1:
            options_json = self._build_options_json(filtered_suites)
            parts.append(
                f"--optionsJson {json.dumps(options_json, separators=(',', ':'))}"
            )

        # Add replicationVersion for cluster tests
        if is_cluster:
            parts.append(f"--replicationVersion {replication_version}")

        # Add skipNightly for nightly builds
        if build_config.nightly:
            parts.append("--skipNightly false")

        return " ".join(parts)

    def _apply_job_overrides(
        self, job: TestJob, job_dict: Dict[str, Any], filtered_suites: List[SuiteConfig]
    ) -> None:
        """Apply CircleCI bucket/time overrides (modifies job_dict in place)."""
        bucket_count = self._get_bucket_count(job)

        if job.options.buckets == "auto" and len(filtered_suites) != len(job.suites):
            bucket_count = len(filtered_suites)
        elif bucket_count and job.is_multi_suite():
            # suites are distributed over the buckets, never leave one empty
            bucket_count = min(bucket_count, len(filtered_suites))

        if bucket_count and bucket_count != 1:
            job_dict["buckets"] = bucket_count

        if job.options.time_limit:
            job_dict["timeLimit"] = job.options.time_limit

    def _create_test_job(
        self,
        job: TestJob,
        deployment_type: DeploymentType,
        build_config: BuildConfig,
        build_jobs: List[str],
        replication_version: int = 1,
    ) -> Optional[Dict[str, Any]]:
        """
        Create CircleCI test job definition.

        Returns:
            Job definition dict, or None if all suites were filtered out.
        """
        is_cluster = deployment_type == DeploymentType.CLUSTER

        job_name, suite_name = self._generate_test_job_names(
            job, deployment_type, build_config, replication_version
        )

        # Create filter criteria with current workflow's architecture and build variant
        from dataclasses import replace

        criteria = replace(
            self.config.filter_criteria,
            architecture=build_config.architecture,
            build_variant=build_config.build_variant,
        )

        filtered_suites = filter_suites(job, criteria)

        # Skip job creation if no suites remain after filtering
        if not filtered_suites:
            return None

        suite_str = ",".join(suite.name for suite in filtered_suites)

        size_override = self._get_size_override(job.name, build_config, is_cluster)
        size = size_override or job.options.size or ResourceSize.SMALL
        resource_class = self.sizer.get_test_size(size, build_config, is_cluster)

        job_dict = {
            "name": job_name,
            "suiteName": suite_name,
            "suites": suite_str,
            "size": resource_class,
            "cluster": is_cluster,
            "requires": build_jobs,
            "sanitizer": self._get_sanitizer_param(build_config),
            "arangosh_args": "A "
            + json.dumps(
                job.arguments.arangosh_args + self.config.test_execution.arangosh_args
            ),
        }

        extra_args_str = self._build_extra_args_string(
            job, filtered_suites, build_config, is_cluster, replication_version
        )

        # Combine job args with command-line extra args
        all_args = []
        if extra_args_str:
            all_args.append(extra_args_str)
        if self.config.test_execution.extra_args:
            all_args.append(" ".join(self.config.test_execution.extra_args))
        if self.config.fips:
            all_args.append(self.FIPS_TEST_ARGS)
        if all_args:
            job_dict["extraArgs"] = " ".join(all_args)

        self._apply_job_overrides(job, job_dict, filtered_suites)
        self._add_repository_config(job_dict, job)

        return {job.job_type: job_dict}

    def _get_deployment_string(
        self, deployment_type: DeploymentType, replication_version: int
    ) -> str:
        """Get deployment string for job name."""
        if deployment_type == DeploymentType.CLUSTER:
            return f"cluster{'-repl2' if replication_version == 2 else ''}"
        if deployment_type == DeploymentType.SINGLE:
            return "single"
        return "mixed"

    def _get_bucket_count(self, job: TestJob) -> Optional[int]:
        """Get bucket count from job definition (before applying overrides)."""
        return job.get_bucket_count()

    def _get_sanitizer_param(self, build_config: BuildConfig) -> str:
        """Get sanitizer parameter string based on build variant."""
        if build_config.build_variant.is_tsan:
            return "tsan"
        elif build_config.build_variant.is_alubsan:
            return "alubsan"
        return ""

    def _add_repository_config(self, job_dict: Dict[str, Any], job: TestJob) -> None:
        """Add repository configuration to job dict if job has external repo."""
        if job.repository:
            # Build docker image name with container_suffix if present
            container = self.config.circleci.test_image
            if ":" in container:
                base, tag = container.rsplit(":", 1)
                # Apply container_suffix if present (e.g., test-ubuntu -> test-ubuntu-js)
                if job.repository.container_suffix:
                    # Remove trailing colon from suffix if present
                    suffix = job.repository.container_suffix.rstrip(":")
                    base = base + suffix
                job_dict["docker_image"] = f"{base}:{tag}"
            else:
                job_dict["docker_image"] = container

            job_dict["driver-git-repo"] = job.repository.git_repo
            job_dict["driver-git-branch"] = job.repository.git_branch or "main"
            if job.repository.maven_cache:
                job_dict["maven-cache"] = True
            # Add init_command if the field exists (even if empty string)
            if job.repository.init_command is not None:
                job_dict["init_command"] = job.repository.init_command
        else:
            job_dict["docker_image"] = self.config.circleci.test_image
