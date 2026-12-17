"""
Base class for output generators.

Output generators take parsed test definitions and build-specific configuration,
then produce output in a specific format (CircleCI YAML, Jenkins launcher format, etc.).
"""

from abc import ABC, abstractmethod
from typing import Any, List
from dataclasses import dataclass, field

from ..config_lib import TestJob, TestDefinitionFile, BuildVariant
from ..filters import FilterCriteria, filter_jobs


@dataclass
class TestExecutionConfig:
    """Configuration for test execution."""

    arangosh_args: List[str] = field(default_factory=list)
    extra_args: List[str] = field(default_factory=list)
    replication_two: bool = False


@dataclass
class CircleCIConfig:
    """CircleCI-specific configuration."""

    # Test Docker images (maintainer mode) to build and publish: "none" or
    # "ubuntu"
    create_test_docker_images: str = "none"
    # Preview Docker images (non-maintainer, release-like) to build and
    # publish: "none" or "ubuntu"
    create_preview_docker_images: str = "none"
    test_image: str = ""


@dataclass
class GeneratorConfig:
    """
    Configuration for output generators.

    This consolidates all configuration that generators need, organized
    by concern.
    """

    filter_criteria: FilterCriteria
    test_execution: TestExecutionConfig = field(default_factory=TestExecutionConfig)
    circleci: CircleCIConfig = field(default_factory=CircleCIConfig)
    validate_only: bool = False
    build_variants: List[BuildVariant] = field(default_factory=list)
    # Only compile (and cppcheck); no test jobs in the variant workflows.
    build_only: bool = False

    @property
    def fips(self) -> bool:
        """FIPS mode for every generated workflow (use-fips): USE_FIPS
        compiles, tests run with --server.fips-enable, -fips in the workflow
        names, and FIPS server images (core-fips-<flavor>) next to regular
        client tools.

        Derived from the filter criteria so that suite selection
        (requires.fips) and workflow generation cannot disagree."""
        return self.filter_criteria.fips


class OutputGenerator(ABC):
    """
    Abstract base class for output generators.

    Subclasses implement specific output formats (CircleCI, Jenkins, etc.)
    """

    def __init__(self, config: GeneratorConfig):
        """
        Initialize the generator with configuration.

        Args:
            config: Generator configuration
        """
        self.config = config

    @abstractmethod
    def generate(self, test_defs: List[TestDefinitionFile], **kwargs) -> Any:
        """
        Generate output from test definitions.

        Args:
            test_defs: List of TestDefinitionFile objects to process
            **kwargs: Additional generator-specific arguments

        Returns:
            Generated output in the appropriate format
        """

    @abstractmethod
    def write_output(self, output: Any, destination: str) -> None:
        """
        Write generated output to a file or stdout.

        Args:
            output: Output from generate()
            destination: Where to write (filename or special value like '-' for stdout)
        """

    def filter_jobs(self, test_def: TestDefinitionFile) -> List[TestJob]:
        """
        Apply filtering to jobs based on configuration.

        This is a convenience method that subclasses can override or use.

        Args:
            test_def: Test definition file

        Returns:
            Filtered list of jobs
        """
        return filter_jobs(test_def, self.config.filter_criteria)
