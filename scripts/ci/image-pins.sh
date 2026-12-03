#!/bin/bash
# Digest pins of the CI Docker images. VERSIONS keeps only the digests
# (<KEY>_SHA256 "<hex>" of the multi-arch manifest list); the pipelines keep
# the image names and tags. The infrastructure pipeline (commit-image-tags)
# writes the digests, every other consumer checks the tag it uses against them.
#
#   image-pins.sh key <ref>                 VERSIONS key of an image
#   image-pins.sh get <KEY>                 pinned digest (sha256:<hex>)
#   image-pins.sh set <KEY> <digest>        write a pin (adds the key if missing)
#   image-pins.sh digest <ref>              digest the registry has for <ref>
#   image-pins.sh check <ref>...            fail unless each tag resolves to its pin
#   image-pins.sh check-ci <build> <test>   check the build image, the test
#                                           image and the images derived from it
set -euo pipefail

VERSIONS="${VERSIONS_FILE:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)/VERSIONS}"
ECR=public.ecr.aws/b0b8h2r4
# images derived from the test image (same registry and tag)
TEST_DERIVED="test-ubuntu-go test-ubuntu-js test-ubuntu-python test-ubuntu-java
  test-ubuntu-spark test-ubuntu-tinkerpop test-ubuntu-spring
  test-ubuntu-cp-schema-registry release-test-automation-tar-oskarnew"
ACCEPT="application/vnd.oci.image.index.v1+json, application/vnd.docker.distribution.manifest.list.v2+json"

key_of() {
  local name="${1%@*}"
  name="${name##*/}"; name="${name%%:*}"
  case "${name}" in
    ubuntubuildarangodb-*) echo BUILD_IMAGE_SHA256 ;;
    test-ubuntu) echo TEST_IMAGE_SHA256 ;;
    test-ubuntu-*) name="${name#test-ubuntu-}"; echo "TEST_IMAGE_$(printf '%s' "${name}" | tr 'a-z-' 'A-Z_')_SHA256" ;;
    release-test-automation-tar-oskarnew) echo RTA_IMAGE_SHA256 ;;
    *) echo "ERROR: no VERSIONS key for image ${1}" >&2; return 1 ;;
  esac
}

get_pin() {
  local v
  v="$(sed -n "s/^$1 \"\([0-9a-f]\{64\}\)\"\$/\1/p" "${VERSIONS}")"
  test -n "${v}" || { echo "ERROR: ${VERSIONS} has no digest $1" >&2; return 1; }
  echo "sha256:${v}"
}

set_pin() {
  local hex="${2#sha256:}"
  [[ "${hex}" =~ ^[0-9a-f]{64}$ ]] || { echo "ERROR: $1: not a sha256 digest: $2" >&2; return 1; }
  if grep -q "^$1 " "${VERSIONS}"; then
    sed -i "s|^$1 .*|$1 \"${hex}\"|" "${VERSIONS}"
  else
    printf '%s "%s"\n' "$1" "${hex}" >> "${VERSIONS}"
  fi
}

curl_retry() { curl -fsS --retry 8 --retry-all-errors --retry-delay 15 "$@"; }

# digest of the manifest (list) a tag points to: sha256 of the manifest bytes
digest_of() {
  local ref="$1" repo tag token body d
  tag="${ref##*:}"; repo="${ref%:*}"
  case "${repo}" in
    public.ecr.aws/*)
      repo="${repo#public.ecr.aws/}"
      token="$(curl_retry "https://public.ecr.aws/token/?scope=repository:${repo}:pull" | sed -n 's/.*"token":"\([^"]*\)".*/\1/p')"
      url="https://public.ecr.aws/v2/${repo}/manifests/${tag}" ;;
    */*)
      token="$(curl_retry "https://auth.docker.io/token?service=registry.docker.io&scope=repository:${repo}:pull" | sed -n 's/.*"token":"\([^"]*\)".*/\1/p')"
      url="https://registry-1.docker.io/v2/${repo}/manifests/${tag}" ;;
    *) echo "ERROR: unsupported image ${ref}" >&2; return 1 ;;
  esac
  body="$(mktemp)"
  curl_retry -H "Authorization: Bearer ${token}" -H "Accept: ${ACCEPT}" "${url}" -o "${body}"
  d="sha256:$(sha256sum "${body}" | cut -d' ' -f1)"
  rm -f "${body}"
  echo "${d}"
}

check() {
  local ref key pin got rc=0
  for ref in "$@"; do
    case "${ref}" in *@*) echo "ERROR: ${ref}: pipelines keep tags, the digest belongs in VERSIONS" >&2; rc=1; continue ;; esac
    key="$(key_of "${ref}")" && pin="$(get_pin "${key}")" && got="$(digest_of "${ref}")" || { rc=1; continue; }
    if [ "${got}" != "${pin}" ]; then
      echo "ERROR: ${ref} is ${got}, but ${key} in VERSIONS pins ${pin}" >&2; rc=1; continue
    fi
    echo "OK ${ref} ${got}"
  done
  return ${rc}
}

check_ci() {
  local build="$1" test="$2" tag="${2##*:}" refs=() r
  refs=("${build}" "${test}")
  for r in ${TEST_DERIVED}; do refs+=("${ECR}/${r}:${tag}"); done
  check "${refs[@]}"
}

cmd="${1:-}"; shift || true
case "${cmd}" in
  key) key_of "$1" ;;
  get) get_pin "$1" ;;
  set) set_pin "$1" "$2" ;;
  digest) digest_of "$1" ;;
  check) check "$@" ;;
  check-ci) check_ci "$1" "$2" ;;
  *) sed -n '2,14p' "$0" >&2; exit 2 ;;
esac
