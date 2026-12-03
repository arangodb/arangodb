"""
All pipelines must pin the same build image and the same test image tag, as
written by the infrastructure pipeline's commit-image-tags job. A partly
resolved merge or rebase of that commit otherwise leaves some pipelines on an
older image.

The digests of these images live in VERSIONS only (<KEY>_SHA256, see
scripts/ci/image-pins.sh); the pipelines check their tags against them.

Run from the .circleci directory: python -m pytest tests_unit/test_image_pins.py
"""

import re
from pathlib import Path

import pytest

CIRCLECI = Path(__file__).parent.parent
VERSIONS = CIRCLECI.parent / "VERSIONS"
IMAGES = {
    "build": re.compile(r'public\.ecr\.aws/b0b8h2r4/arangodb/ubuntubuildarangodb-\d+:[^ "]+'),
    "test": re.compile(r'public\.ecr\.aws/b0b8h2r4/test-ubuntu:[^ "]+'),
}
DIGEST_KEYS = (
    ["BUILD_IMAGE_SHA256", "TEST_IMAGE_SHA256", "RTA_IMAGE_SHA256"]
    + [
        f"TEST_IMAGE_{s}_SHA256"
        for s in (
            "GO", "JS", "PYTHON", "JAVA", "SPARK", "TINKERPOP", "SPRING",
            "CP_SCHEMA_REGISTRY",
        )
    ]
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
        if path.name == "infrastructure.yml":
            continue
        for ref in pattern.findall(path.read_text(encoding="utf-8")):
            found.setdefault(ref, []).append(path.name)
    return found


@pytest.mark.parametrize("kind", sorted(IMAGES))
def test_single_image_pin(kind):
    found = pins(IMAGES[kind])
    assert found, f"no pipeline pins a {kind} image"
    assert len(found) == 1, f"pipelines pin different {kind} images: {found}"
