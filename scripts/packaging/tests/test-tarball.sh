#!/bin/bash
# Checks the content of a built TAR.GZ bundle. Runs its binaries, so it has
# to run on the architecture of the bundle.
#
# Usage: test-tarball.sh <bundle.tar.gz> <server|client> <version>
#   <version>  the version the binaries must report, e.g. 4.0.0-nightly.20261227

set -euo pipefail
source "$(dirname "$0")/lib.sh"

if [ $# -ne 3 ]; then
  echo "usage: $0 <bundle.tar.gz> <server|client> <version>" >&2
  exit 2
fi
TARBALL="$(realpath "$1")"
KIND="$2"
VERSION="$3"

WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT
tar -xzf "${TARBALL}" -C "${WORK}"
# one top-level directory, named like the bundle
cd "${WORK}/$(basename "${TARBALL}" .tar.gz)"

echo "== $(basename "${TARBALL}") (${KIND})"
case "${KIND}" in
  server)
    # Only arangod and the starter keep their symbols.
    expect_eq "binaries with symbols" "usr/bin/arangodb usr/sbin/arangod" "$(unstripped bin usr)"
    INFO="$(usr/sbin/arangod --version)"
    expect_eq "arangod version" "${VERSION}" "$(head -1 <<< "${INFO}")"
    expect_eq "v8-version" "none" "$(sed -n 's/^v8-version: //p' <<< "${INFO}")"
    expect_contains "arangod is linked statically" "$(file -b usr/sbin/arangod)" 'statically linked|static-pie linked'
    # The server has no JavaScript, the client tools are in the client bundle.
    expect_eq "--javascript.* options" 0 "$(usr/sbin/arangod --help-all | grep -c -- '--javascript\.' || true)"
    expect_no_file usr/share/arangodb4/js
    expect_no_file usr/bin/arangosh
    ;;
  client)
    expect_eq "binaries with symbols" "" "$(unstripped bin usr)"
    expect_eq "arangosh version" "${VERSION}" "$(usr/bin/arangosh --version | head -1)"
    expect_no_file usr/sbin/arangod
    expect_no_file usr/bin/arangodb
    ;;
  *)
    echo "unknown bundle kind '${KIND}'" >&2
    exit 2
    ;;
esac

finish
