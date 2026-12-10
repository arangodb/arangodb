#!/bin/bash
# Installs the Trivy release VERSIONS pins: TRIVY_VERSION, its tarball
# verified against TRIVY_SHA256_AMD64 or TRIVY_SHA256_ARM64 (the checksums
# of the release's trivy_<version>_checksums.txt).
#   install-trivy.sh [<dir>]    into <dir>, default /usr/local/bin
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
VERSIONS="${VERSIONS_FILE:-${ROOT}/VERSIONS}"
DEST="${1:-/usr/local/bin}"

pin() { sed -n "s/^$1 \"\([^\"]*\)\"\$/\1/p" "${VERSIONS}"; }

case "$(uname -m)" in
  x86_64) ASSET=Linux-64bit; KEY=TRIVY_SHA256_AMD64 ;;
  aarch64) ASSET=Linux-ARM64; KEY=TRIVY_SHA256_ARM64 ;;
  *) echo "ERROR: no Trivy pin for $(uname -m)" >&2; exit 1 ;;
esac
VERSION="$(pin TRIVY_VERSION)"
SHA256="$(pin "${KEY}")"
[[ "${VERSION}" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || { echo "ERROR: ${VERSIONS} has no TRIVY_VERSION" >&2; exit 1; }
[[ "${SHA256}" =~ ^[0-9a-f]{64}$ ]] || { echo "ERROR: ${VERSIONS} has no ${KEY}" >&2; exit 1; }

TMP="$(mktemp -d)"
trap 'rm -rf "${TMP}"' EXIT
TARBALL="trivy_${VERSION}_${ASSET}.tar.gz"
curl -fsSL --retry 5 --retry-all-errors -o "${TMP}/${TARBALL}" \
  "https://github.com/aquasecurity/trivy/releases/download/v${VERSION}/${TARBALL}"
if ! echo "${SHA256}  ${TMP}/${TARBALL}" | sha256sum -c --quiet -; then
  echo "ERROR: ${TARBALL} does not match ${KEY} in ${VERSIONS}" >&2
  exit 1
fi
tar -xzf "${TMP}/${TARBALL}" -C "${TMP}" trivy
if [ -w "${DEST}" ]; then
  install -m 755 "${TMP}/trivy" "${DEST}/trivy"
else
  sudo install -m 755 "${TMP}/trivy" "${DEST}/trivy"
fi
"${DEST}/trivy" --version | head -1
