#!/bin/sh
set -e
image=$1
arch=$2
dockerdir=$3
# No layer cache, so every RUN step runs. The base test image is built on the
# Ubuntu base and package snapshot VERSIONS pins (TEST_BASE_*); the suite
# images are built FROM the test image built just before them and use its
# snapshot.
base=""
if [ "${dockerdir}" = "test" ]; then
  base="$(bash "$(dirname "$0")/../ci/image-pins.sh" base-args test)"
fi
docker build ${base} --no-cache --platform linux/${arch} --build-arg arch=${arch} -t ${image}:latest-${arch} ${dockerdir}
echo "Built docker image ${image}:latest-${arch}"
