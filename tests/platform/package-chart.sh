#!/bin/bash
# Packages the arangodb-core-tests chart for one build of ArangoDB.
#
#   tests/platform/package-chart.sh <dest dir> <chart version> <image tag>
#
# <chart version>  SemVer version of the packaged chart.
# <image tag>      tag of the arangodb/client-tools-test image the test pods
#                  run, <community sha7>_<enterprise sha7> for CI builds.
#
# Prints the path of the packaged chart on stdout and nothing else.
set -eu -o pipefail

if [ $# -ne 3 ]; then
  sed -n '2,10p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//' >&2
  exit 64
fi

CHART="$(cd "$(dirname "${BASH_SOURCE[0]}")/charts/arangodb-core-tests" && pwd)"
mkdir -p "$1"
DEST="$(cd "$1" && pwd)"
VERSION="$2"
TAG="$3"

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
cp -R "$CHART" "$WORK/arangodb-core-tests"

sed -i "s|^    tag: PLACEHOLDER\$|    tag: \"${TAG}\"|" "$WORK/arangodb-core-tests/values.yaml"
if grep -q PLACEHOLDER "$WORK/arangodb-core-tests/values.yaml"; then
  echo "values.yaml still contains a PLACEHOLDER after setting the image tag" >&2
  exit 1
fi

helm package --version "$VERSION" --destination "$DEST" "$WORK/arangodb-core-tests" >&2
echo "$DEST/arangodb-core-tests-$VERSION.tgz"
