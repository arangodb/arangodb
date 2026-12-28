#!/bin/bash
# Checks the content of a built Docker image. Everything is checked from the
# outside (the files via "docker export", the programs with --entrypoint),
# so the image needs no shell or other tools.
#
# Usage: test-docker-image.sh <image> <core|core-fips|client-tools> <version>
#   <version>  the version the binaries must report, e.g. 4.0.0-nightly.20261227

set -euo pipefail
source "$(dirname "$0")/lib.sh"

if [ $# -ne 3 ]; then
  echo "usage: $0 <image> <core|core-fips|client-tools> <version>" >&2
  exit 2
fi
IMAGE="$1"
KIND="$2"
VERSION="$3"

ROOT="$(mktemp -d)"
trap 'chmod -R u+rwX "${ROOT}"; rm -rf "${ROOT}"' EXIT
CID="$(docker create "${IMAGE}")"
docker export "${CID}" | tar -x -C "${ROOT}" --exclude 'dev/*' --exclude 'proc/*' --exclude 'sys/*'
docker rm "${CID}" > /dev/null
cd "${ROOT}"

# runs a program of the image: run <program> <args>...
run() {
  local program="$1"
  shift
  docker run --rm --entrypoint "${program}" "${IMAGE}" "$@"
}

echo "== ${IMAGE} (${KIND})"
case "${KIND}" in
  core|core-fips)
    # Only arangod and the starter keep their symbols, and the FIPS provider,
    # which must stay as it was validated.
    EXPECTED="usr/bin/arangodb usr/sbin/arangod"
    if [ "${KIND}" = "core-fips" ]; then
      EXPECTED="opt/lib/ossl-modules/fips.so ${EXPECTED}"
    fi
    expect_eq "binaries with symbols" "${EXPECTED}" "$(unstripped bin root usr opt)"

    INFO="$(run /usr/sbin/arangod --version)"
    expect_eq "arangod version" "${VERSION}" "$(head -1 <<< "${INFO}")"

    # The server has no JavaScript: no V8, no JS options, no JS files.
    expect_eq "V8 in the full version string" 0 "$(grep '^full-version-string:' <<< "${INFO}" | grep -ci v8 || true)"
    expect_eq "v8-version" "none" "$(sed -n 's/^v8-version: //p' <<< "${INFO}")"
    expect_eq "--javascript.* options" 0 "$(run /usr/sbin/arangod --help-all | grep -c -- '--javascript\.' || true)"
    expect_no_file usr/share/arangodb4/js
    expect_eq "*.js files" 0 "$(js_files .)"

    # The client tools are in the client-tools image.
    expect_no_file usr/bin/arangosh

    if [ "${KIND}" = "core" ]; then
      expect_contains "arangod is linked statically" "$(file -b usr/sbin/arangod)" 'statically linked|static-pie linked'
    else
      # USE_FIPS links glibc dynamically, OpenSSL loads the provider at runtime.
      expect_contains "arangod is linked dynamically" "$(file -b usr/sbin/arangod)" 'dynamically linked'
      expect_file opt/ssl/fips-only.cnf
      expect_file opt/ssl/fipsmodule.cnf
      # FIPS is on in arangod.conf: arangod started directly and as another
      # user, like the Kubernetes operator does it, loads the FIPS provider.
      if LOG="$(docker run --rm --user 1000:0 --entrypoint /usr/sbin/arangod "${IMAGE}" \
                  --log.level ssl=info --database.check-version true 2>&1)"; then
        expect_contains "arangod loads the FIPS provider by default" "${LOG}" 'FIPS module was loaded successfully'
      else
        fail "arangod failed: $(grep -E 'FATAL|ERROR' <<< "${LOG}" || tail -5 <<< "${LOG}")"
      fi
    fi
    ;;
  client-tools)
    expect_eq "binaries with symbols" "" "$(unstripped bin root usr opt)"
    expect_eq "arangosh version" "${VERSION}" "$(run /usr/bin/arangosh --version | head -1)"
    expect_no_file usr/sbin/arangod
    expect_no_file usr/bin/arangodb
    ;;
  *)
    echo "unknown image kind '${KIND}'" >&2
    exit 2
    ;;
esac

finish
