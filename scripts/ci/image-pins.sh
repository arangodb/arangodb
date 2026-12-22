#!/bin/bash
# Digest pins of the CI Docker images. VERSIONS keeps only the digests
# (<KEY>_SHA256 "<hex>" of the multi-arch manifest list); the pipelines keep
# the image names and tags. The infrastructure pipeline (commit-image-tags)
# writes the digests, every other consumer checks the tag it uses against them.
#
# Ubuntu bases: each image family is built FROM ubuntu:<version> at the digest
# <FAMILY>_BASE_SHA256 with the packages of the Ubuntu archive snapshot
# <FAMILY>_BASE_SNAPSHOT; docker build gets both from base-args <family>.
#   product  scripts/docker/deploy, built by the nightly and release pipelines,
#            re-pinned by the infrastructure pipeline (pin-product-base)
#   build    scripts/docker/build/linux, the build image
#   test     scripts/docker/test, the test image and the images built on it
# The infrastructure pipeline rebuilds build and test on these pins (with
# pin-images-base on the current base and snapshot) and commits the pins with
# the image digests. The images carry their pins as the labels
# com.arangodb.ubuntu.digest and .snapshot.
#
# The build image compiles the OpenSSL FIPS provider from the source VERSIONS
# pins: OPENSSL_FIPS_VERSION and the SHA-256 of its tarball,
# OPENSSL_FIPS_SHA256; docker build gets both from fips-args.
#
#   image-pins.sh key <ref>                  VERSIONS key of an image
#   image-pins.sh get <KEY>                  pinned digest (sha256:<hex>)
#   image-pins.sh set <KEY> <digest>         write a pin (adds the key if missing)
#   image-pins.sh digest <ref>               digest the registry has for <ref>
#   image-pins.sh check <ref>...             fail unless each tag resolves to its pin
#   image-pins.sh check-ci <build> <test>    check the build image, the test
#                                            image and the images derived from it
#   image-pins.sh pin-base <family> [<ref>...]
#                                            pin a family's base: the pins of the
#                                            first image <ref> that exists, else
#                                            the current digest of its
#                                            ubuntu:<version> and the snapshot of
#                                            the hour before the current one
#   image-pins.sh keep-base <family> [<ref>...]
#                                            the same, but else the pins VERSIONS
#                                            has
#   image-pins.sh set-base <family> <digest> <snapshot>
#   image-pins.sh base <family>              "<digest> <snapshot>" pinned for it
#   image-pins.sh base-ref <family>          its ubuntu:<version>
#   image-pins.sh base-args <family>         docker build-args of its base
#   image-pins.sh base-of <ref>              "<digest> <snapshot>" from the labels
#                                            of an image (all platforms agree)
#   image-pins.sh fips-args                  docker build-args of the FIPS
#                                            provider source
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
VERSIONS="${VERSIONS_FILE:-${ROOT}/VERSIONS}"
ECR=public.ecr.aws/b0b8h2r4
# images derived from the test image (same registry and tag)
TEST_DERIVED="test-ubuntu-go test-ubuntu-js test-ubuntu-python test-ubuntu-java
  test-ubuntu-spark test-ubuntu-tinkerpop test-ubuntu-spring
  test-ubuntu-cp-schema-registry release-test-automation-tar-oskarnew"
INDEX="application/vnd.oci.image.index.v1+json, application/vnd.docker.distribution.manifest.list.v2+json"
MANIFEST="application/vnd.oci.image.manifest.v1+json, application/vnd.docker.distribution.manifest.v2+json"
LABEL_DIGEST=com.arangodb.ubuntu.digest
LABEL_SNAPSHOT=com.arangodb.ubuntu.snapshot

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

# write KEY "value" (adds the key if missing)
put() {
  if grep -q "^$1 " "${VERSIONS}"; then
    sed -i "s|^$1 .*|$1 \"$2\"|" "${VERSIONS}"
  else
    printf '%s "%s"\n' "$1" "$2" >> "${VERSIONS}"
  fi
}

set_pin() {
  local hex="${2#sha256:}"
  [[ "${hex}" =~ ^[0-9a-f]{64}$ ]] || { echo "ERROR: $1: not a sha256 digest: $2" >&2; return 1; }
  put "$1" "${hex}"
}

is_digest() { [[ "$1" =~ ^sha256:[0-9a-f]{64}$ ]]; }
is_snapshot() { [[ "$1" =~ ^[0-9]{8}T[0-9]{6}Z$ ]]; }

# VERSIONS key prefix of an image family
family_prefix() {
  case "$1" in
    product) echo PRODUCT ;;
    build) echo BUILD ;;
    test) echo TEST ;;
    *) echo "ERROR: unknown image family '$1' (product, build or test)" >&2; return 1 ;;
  esac
}

# the ubuntu:<version> all Dockerfiles of a family are built FROM
base_ref() {
  local files refs
  family_prefix "$1" > /dev/null || return 1
  case "$1" in
    product) files=("${ROOT}"/scripts/docker/deploy/*.dockerfile) ;;
    build) files=("${ROOT}"/scripts/docker/build/linux/Dockerfile.*) ;;
    test) files=("${ROOT}/scripts/docker/test/Dockerfile") ;;
  esac
  refs="$(sed -n 's/^FROM \(ubuntu:[0-9.]*\)@.*/\1/p' "${files[@]}" | sort -u)"
  if [ -z "${refs}" ] || [ "$(printf '%s\n' "${refs}" | wc -l)" -ne 1 ]; then
    echo "ERROR: the $1 Dockerfiles must share one ubuntu:<version> base, found: ${refs:-none}" >&2
    return 1
  fi
  echo "${refs}"
}

get_base() {
  local p d s
  p="$(family_prefix "$1")" || return 1
  d="$(get_pin "${p}_BASE_SHA256")" || return 1
  s="$(sed -n "s/^${p}_BASE_SNAPSHOT \"\([0-9]\{8\}T[0-9]\{6\}Z\)\"\$/\1/p" "${VERSIONS}")"
  test -n "${s}" || { echo "ERROR: ${VERSIONS} has no ${p}_BASE_SNAPSHOT" >&2; return 1; }
  echo "${d} ${s}"
}

set_base() {
  local p
  p="$(family_prefix "$1")" || return 1
  is_digest "$2" || { echo "ERROR: $1: not a sha256 digest: '$2'" >&2; return 1; }
  is_snapshot "$3" || { echo "ERROR: $1: not a snapshot id (YYYYMMDDTHHMMSSZ): '$3'" >&2; return 1; }
  set_pin "${p}_BASE_SHA256" "$2"
  put "${p}_BASE_SNAPSHOT" "$3"
}

base_args() {
  local b
  b="$(get_base "$1")" || return 1
  echo "--build-arg UBUNTU_DIGEST=${b% *} --build-arg UBUNTU_SNAPSHOT=${b#* }"
}

fips_args() {
  local v s
  v="$(sed -n 's/^OPENSSL_FIPS_VERSION "\([0-9]\{1,\}\.[0-9]\{1,\}\.[0-9]\{1,\}\)"$/\1/p' "${VERSIONS}")"
  s="$(sed -n 's/^OPENSSL_FIPS_SHA256 "\([0-9a-f]\{64\}\)"$/\1/p' "${VERSIONS}")"
  test -n "${v}" || { echo "ERROR: ${VERSIONS} has no OPENSSL_FIPS_VERSION X.Y.Z" >&2; return 1; }
  test -n "${s}" || { echo "ERROR: ${VERSIONS} has no OPENSSL_FIPS_SHA256" >&2; return 1; }
  echo "--build-arg OPENSSL_FIPS_VERSION=${v} --build-arg OPENSSL_FIPS_SHA256=${s}"
}

curl_retry() { curl -fsS --retry 8 --retry-all-errors --retry-delay 15 "$@"; }

# REG_URL (registry API of an image name) and REG_TOKEN (its pull token)
registry() {
  local repo="$1"
  case "${repo}" in
    public.ecr.aws/*)
      repo="${repo#public.ecr.aws/}"
      REG_TOKEN="$(curl_retry "https://public.ecr.aws/token/?scope=repository:${repo}:pull" | sed -n 's/.*"token":"\([^"]*\)".*/\1/p')"
      REG_URL="https://public.ecr.aws/v2/${repo}" ;;
    *)
      repo="${repo#docker.io/}"
      case "${repo}" in */*) ;; *) repo="library/${repo}" ;; esac
      REG_TOKEN="$(curl_retry "https://auth.docker.io/token?service=registry.docker.io&scope=repository:${repo}:pull" | sed -n 's/.*"token":"\([^"]*\)".*/\1/p')"
      REG_URL="https://registry-1.docker.io/v2/${repo}" ;;
  esac
}

# the manifest (list) a tag points to, written to <file>
fetch_index() {
  registry "${1%:*}"
  curl_retry -H "Authorization: Bearer ${REG_TOKEN}" -H "Accept: ${INDEX}" "${REG_URL}/manifests/${1##*:}" -o "$2"
}

# digest of the manifest (list) a tag points to: sha256 of the manifest bytes
digest_of() {
  local body d
  body="$(mktemp)"
  fetch_index "$1" "${body}" || { rm -f "${body}"; return 1; }
  d="sha256:$(sha256sum "${body}" | cut -d' ' -f1)"
  rm -f "${body}"
  echo "${d}"
}

# "<digest> <snapshot>" from the base labels of an image (every linux platform
# of a manifest list must carry the same); fails if the image does not exist
base_of() {
  local ref="$1" body manifests m cfg found=""
  command -v jq > /dev/null || { echo "ERROR: base-of needs jq" >&2; return 1; }
  registry "${ref%:*}"
  body="$(mktemp)"
  # no retries on 404: an image that does not exist is an answer
  if ! curl -fsS --retry 5 -H "Authorization: Bearer ${REG_TOKEN}" -H "Accept: ${INDEX}, ${MANIFEST}" \
       "${REG_URL}/manifests/${ref##*:}" -o "${body}" 2> /dev/null; then
    rm -f "${body}"; echo "ERROR: no image ${ref}" >&2; return 1
  fi
  if jq -e '.manifests' "${body}" > /dev/null; then
    manifests="$(jq -r '.manifests[] | select(.platform.os == "linux" and .platform.architecture != "unknown") | .digest' "${body}")"
  else
    manifests=self
  fi
  for m in ${manifests}; do
    if [ "${m}" != self ]; then
      curl_retry -H "Authorization: Bearer ${REG_TOKEN}" -H "Accept: ${MANIFEST}" "${REG_URL}/manifests/${m}" -o "${body}"
    fi
    cfg="$(jq -r '.config.digest' "${body}")"
    found+="$(curl_retry -L -H "Authorization: Bearer ${REG_TOKEN}" "${REG_URL}/blobs/${cfg}" \
      | jq -r --arg d "${LABEL_DIGEST}" --arg s "${LABEL_SNAPSHOT}" \
          '.config.Labels // {} | "\(.[$d] // "") \(.[$s] // "")"')"$'\n'
  done
  rm -f "${body}"
  found="$(printf '%s' "${found}" | sort -u)"
  if [ "$(printf '%s\n' "${found}" | wc -l)" -ne 1 ]; then
    echo "ERROR: the platforms of ${ref} have different bases:" ${found} >&2; return 1
  fi
  if ! is_digest "${found% *}" || ! is_snapshot "${found#* }"; then
    echo "ERROR: ${ref} has no base labels (${LABEL_DIGEST}, ${LABEL_SNAPSHOT})" >&2; return 1
  fi
  echo "${found}"
}

# Pins the base of a family to the pins of the first given image that exists
# (so that a rerun for images built already keeps theirs), else to the current
# digest of its ubuntu:<version> (a manifest list with linux/amd64 and
# linux/arm64) and the archive snapshot of the start of the hour before the
# current one: the archive state of a past time no longer changes. With mode
# keep (keep-base), else to the pins VERSIONS has.
pin_base() {
  local mode="$1" family="$2" ref body b a; shift 2
  family_prefix "${family}" > /dev/null || return 1
  for ref in "$@"; do
    if b="$(base_of "${ref}" 2> /dev/null)"; then
      set_base "${family}" ${b}
      echo "${family}: the base of ${ref}: ${b}"
      return 0
    fi
  done
  if [ "${mode}" = keep ]; then
    b="$(get_base "${family}")" || return 1
    echo "${family}: keeps ${b% *}, Ubuntu archive snapshot ${b#* }"
    return 0
  fi
  ref="$(base_ref "${family}")" || return 1
  body="$(mktemp)"
  fetch_index "${ref}" "${body}" || { rm -f "${body}"; return 1; }
  for a in amd64 arm64; do
    if ! grep -Eq "\"architecture\": *\"${a}\"" "${body}"; then
      echo "ERROR: ${ref} has no linux/${a} image" >&2; rm -f "${body}"; return 1
    fi
  done
  set_base "${family}" "sha256:$(sha256sum "${body}" | cut -d' ' -f1)" "$(date -u -d '1 hour ago' +%Y%m%dT%H0000Z)"
  rm -f "${body}"
  b="$(get_base "${family}")"
  echo "${family}: ${ref}@${b% *}, Ubuntu archive snapshot ${b#* }"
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
  pin-base) pin_base new "${1-}" "${@:2}" ;;
  keep-base) pin_base keep "${1-}" "${@:2}" ;;
  set-base) set_base "${1-}" "${2-}" "${3-}" ;;
  base) get_base "${1-}" ;;
  base-ref) base_ref "${1-}" ;;
  base-args) base_args "${1-}" ;;
  fips-args) fips_args ;;
  base-of) base_of "$1" ;;
  *) sed -n '/^set -euo pipefail/q;2,$p' "$0" >&2; exit 2 ;;
esac
