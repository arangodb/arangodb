#!/bin/bash
# The Ubuntu part of the product images: the "os" stage of the
# scripts/docker/deploy Dockerfiles (base and packages, no ArangoDB), built
# with the product base pins in VERSIONS (image-pins.sh base-args product)
# for the architecture of the Docker daemon.
#
#   product-base.sh lists <dir> [--save]
#       builds the os stage of each product image and writes <dir>/<image>.txt,
#       one "<package><TAB><version>" line per installed package, sorted;
#       --save also exports the stage to <dir>/<image>.tar for a scan
#
# Images: core (deploy-ubuntu.dockerfile) and client-tools
# (deploy-ubuntu-client.dockerfile).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
DEPLOY="${ROOT}/scripts/docker/deploy"
IMAGES="core:deploy-ubuntu.dockerfile client-tools:deploy-ubuntu-client.dockerfile"

lists() {
  local dir="$1" save="${2-}" args ctx entry name tag
  case "${save}" in ''|--save) ;; *) echo "ERROR: unknown option ${save}" >&2; return 2 ;; esac
  mkdir -p "${dir}"
  args="$(bash "${ROOT}/scripts/ci/image-pins.sh" base-args product)"
  # the os stage copies nothing from the build context
  ctx="$(mktemp -d)"
  for entry in ${IMAGES}; do
    name="${entry%%:*}"
    tag="product-base-os:${name}"
    # shellcheck disable=SC2086 # base-args is a list of arguments
    DOCKER_BUILDKIT=1 docker build --target os ${args} -f "${DEPLOY}/${entry#*:}" -t "${tag}" "${ctx}"
    docker run --rm --entrypoint dpkg-query "${tag}" -W -f '${Package}\t${Version}\n' \
      | LC_ALL=C sort > "${dir}/${name}.txt"
    if ! [ -s "${dir}/${name}.txt" ]; then
      echo "ERROR: no packages listed for ${name}" >&2
      return 1
    fi
    if [ "${save}" = --save ]; then
      docker save -o "${dir}/${name}.tar" "${tag}"
    fi
    echo "${name}: $(wc -l < "${dir}/${name}.txt") packages"
  done
  rmdir "${ctx}"
}

case "${1-}" in
  lists) lists "${2:?lists needs a directory}" "${3-}" ;;
  *) sed -n '2,/^set -euo pipefail/p' "$0" | sed '$d' >&2; exit 2 ;;
esac
