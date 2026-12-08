#!/bin/sh
set -e
image=$1
arch=$2
dockerdir=$3
# No layer cache, so every RUN step runs. The base test image is built on the
# Ubuntu base and package snapshot VERSIONS pins (TEST_BASE_*), with the
# OpenSSL FIPS provider source it pins (OPENSSL_FIPS_*); the suite images are
# built FROM the test image built just before them and use its snapshot.
args=""
if [ "${dockerdir}" = "test" ]; then
  pins="$(dirname "$0")/../ci/image-pins.sh"
  base="$(bash "${pins}" base-args test)"
  fips="$(bash "${pins}" fips-args)"
  args="${base} ${fips}"
fi
docker build ${args} --no-cache --platform linux/${arch} --build-arg arch=${arch} -t ${image}:latest-${arch} ${dockerdir}
echo "Built docker image ${image}:latest-${arch}"
