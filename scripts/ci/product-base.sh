#!/bin/bash
# The Ubuntu part of the product images: the "os" stage of the
# scripts/docker/deploy Dockerfiles (base and packages, no ArangoDB), built
# for the architecture of the Docker daemon, and the package lists recorded
# for the product base pins in VERSIONS.
#
#   product-base.sh lists <dir> [--save] [--pins "<digest> <snapshot>"]
#       builds the os stage of both product images in parallel, with the
#       given pins or else the ones in VERSIONS, and writes <dir>/<image>.txt:
#       one "<package><TAB><version>" line per installed package, sorted,
#       and <dir>/<image>.sources.txt: the same lines, each followed by
#       "<TAB><source package><TAB><source version>" (to find changelogs);
#       --save also exports the stage to <dir>/<image>.tar for a scan
#   product-base.sh recorded <dir> <arch>
#       copies the package lists recorded for the pins in VERSIONS to
#       <dir>/<image>.txt; fails if one is missing or was recorded for other
#       pins or another version of its Dockerfile
#   product-base.sh record <dir>
#       records <dir>/<arch>/new/<image>.txt of both architectures as the
#       package lists of the pins in VERSIONS and the current Dockerfiles
#
# Images: core (deploy-ubuntu.dockerfile) and client-tools
# (deploy-ubuntu-client.dockerfile). The recorded lists are
# scripts/docker/deploy/packages/<image>-<arch>.txt; each starts with
# "# pins <digest> <snapshot> dockerfile <git blob id of the Dockerfile>".
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
DEPLOY="${ROOT}/scripts/docker/deploy"
RECORDED="${PRODUCT_BASE_PACKAGES:-${DEPLOY}/packages}"
IMAGES="core:deploy-ubuntu.dockerfile client-tools:deploy-ubuntu-client.dockerfile"
ARCHES="amd64 arm64"

usage() { sed -n '2,/^set -euo pipefail/p' "$0" | sed '$d' >&2; exit 2; }

# "<digest> <snapshot>" -> docker build args
pins_args() {
  local digest="${1% *}" snapshot="${1#* }"
  if ! [[ "${digest}" =~ ^sha256:[0-9a-f]{64}$ && "${snapshot}" =~ ^[0-9]{8}T[0-9]{6}Z$ ]]; then
    echo "ERROR: not '<digest> <snapshot>': '$1'" >&2
    return 1
  fi
  echo "--build-arg UBUNTU_DIGEST=${digest} --build-arg UBUNTU_SNAPSHOT=${snapshot}"
}

# the header a recorded list carries for the pins in VERSIONS
header() {
  echo "# pins $(bash "${ROOT}/scripts/ci/image-pins.sh" base product) dockerfile $(git hash-object "${DEPLOY}/$1")"
}

# build_one <dir> <image> <dockerfile> <build args> <save>: its output is
# prefixed with "[<image> <dir name>]", the builds run side by side
build_one() {
  local dir="$1" name="$2" file="$3" args="$4" save="$5" tag ctx
  tag="product-base-os:${name}-$(basename "${dir}")"
  # the os stage copies nothing from the build context
  ctx="$(mktemp -d)"
  # shellcheck disable=SC2086 # args is a list of arguments
  DOCKER_BUILDKIT=1 docker build --progress=plain --target os ${args} -f "${DEPLOY}/${file}" -t "${tag}" "${ctx}" 2>&1 \
    | sed -u "s/^/[${name} $(basename "${dir}")] /"
  rmdir "${ctx}"
  docker run --rm --entrypoint dpkg-query "${tag}" -W \
    -f '${Package}\t${Version}\t${source:Package}\t${source:Version}\n' \
    | LC_ALL=C sort > "${dir}/${name}.sources.txt"
  cut -f 1,2 "${dir}/${name}.sources.txt" > "${dir}/${name}.txt"
  if ! [ -s "${dir}/${name}.txt" ]; then
    echo "ERROR: no packages listed for ${name}" >&2
    return 1
  fi
  if [ "${save}" = true ]; then
    docker save -o "${dir}/${name}.tar" "${tag}"
  fi
  echo "${name} ($(basename "${dir}")): $(wc -l < "${dir}/${name}.txt") packages"
}

lists() {
  local dir="${1:?lists needs a directory}" save=false pins="" args entry pids=() rc=0 pid
  shift
  while [ "$#" -gt 0 ]; do
    case "$1" in
      --save) save=true; shift ;;
      --pins) pins="${2:?--pins needs '<digest> <snapshot>'}"; shift 2 ;;
      *) usage ;;
    esac
  done
  mkdir -p "${dir}"
  if [ -n "${pins}" ]; then
    args="$(pins_args "${pins}")"
  else
    args="$(bash "${ROOT}/scripts/ci/image-pins.sh" base-args product)"
  fi
  for entry in ${IMAGES}; do
    build_one "${dir}" "${entry%%:*}" "${entry#*:}" "${args}" "${save}" &
    pids+=("$!")
  done
  for pid in "${pids[@]}"; do
    wait "${pid}" || rc=1
  done
  return "${rc}"
}

recorded() {
  local dir="${1:?recorded needs a directory}" arch="${2:?recorded needs an architecture}" entry name file list
  mkdir -p "${dir}"
  for entry in ${IMAGES}; do
    name="${entry%%:*}" file="${entry#*:}"
    list="${RECORDED}/${name}-${arch}.txt"
    if ! [ -f "${list}" ]; then
      echo "No recorded package list ${list}"
      return 1
    fi
    if [ "$(head -1 "${list}")" != "$(header "${file}")" ]; then
      echo "${list} was recorded for other pins or another version of ${file}"
      return 1
    fi
    tail -n +2 "${list}" > "${dir}/${name}.txt"
    if ! [ -s "${dir}/${name}.txt" ]; then
      echo "${list} lists no packages"
      return 1
    fi
  done
  echo "Package lists of the pins in VERSIONS for ${arch}: recorded in ${RECORDED}"
}

record() {
  local src="${1:?record needs a directory}" arch entry name file
  mkdir -p "${RECORDED}"
  for arch in ${ARCHES}; do
    for entry in ${IMAGES}; do
      name="${entry%%:*}" file="${entry#*:}"
      if ! [ -s "${src}/${arch}/new/${name}.txt" ]; then
        echo "ERROR: no package list ${src}/${arch}/new/${name}.txt" >&2
        return 1
      fi
      { header "${file}"; cat "${src}/${arch}/new/${name}.txt"; } > "${RECORDED}/${name}-${arch}.txt"
    done
  done
  echo "Recorded the package lists of $(bash "${ROOT}/scripts/ci/image-pins.sh" base product) in ${RECORDED}"
}

case "${1-}" in
  lists) shift; lists "$@" ;;
  recorded) shift; recorded "$@" ;;
  record) shift; record "$@" ;;
  *) usage ;;
esac
