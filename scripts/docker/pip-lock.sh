#!/bin/bash
# Locks the pip packages of a CI image. <dir>/requirements.in names what to
# install; <dir>/requirements.txt gets what pip installs for it on top of the
# image's own packages, at exact versions, with the sha256 of every file PyPI
# has for these versions (all platforms). The Dockerfile installs it with
# --require-hashes, so a rebuild gets the same packages or fails.
#
#   scripts/docker/pip-lock.sh <dir> [<Dockerfile>]
#
# It resolves in the Dockerfile's pip-env stage: the build and test images use
# the base pinned in VERSIONS (scripts/ci/image-pins.sh), the suite images need
# the test image as public.ecr.aws/b0b8h2r4/test-ubuntu:latest.
set -euo pipefail

dir="$(cd "$1" && pwd)"
file="${2:-${dir}/Dockerfile}"
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
case "${dir}" in
  "${here}/build/linux") base="$(bash "${here}/../ci/image-pins.sh" base-args build)" ;;
  "${here}/test") base="$(bash "${here}/../ci/image-pins.sh" base-args test)" ;;
  *) base="" ;;
esac
command -v jq > /dev/null || { echo "pip-lock.sh needs jq" >&2; exit 1; }

image="pip-lock-env-$$"
trap 'docker image rm -f "${image}" > /dev/null 2>&1 || true' EXIT
docker build ${base} --target pip-env -t "${image}" -f "${file}" "${dir}"
report="$(docker run --rm -i "${image}" sh -c \
  'cat > /tmp/requirements.in && pip3 install --quiet --dry-run --break-system-packages --no-cache-dir --report - -r /tmp/requirements.in' \
  < "${dir}/requirements.in")"

sdists="$(jq -r '.install[] | select(.download_info.url | test("[.]whl$") | not) | .metadata.name' <<< "${report}")"
if [ -n "${sdists}" ]; then
  echo "note: built from source (no wheel):" ${sdists} >&2
fi

{
  echo "# Made by scripts/docker/pip-lock.sh from requirements.in: what pip installs"
  echo "# on top of the image's packages. Do not edit; rerun the script instead."
  jq -r '.install[] | "\(.metadata.name) \(.metadata.version)"' <<< "${report}" | sort -f |
  while read -r name version; do
    printf '%s==%s' "${name}" "${version}"
    curl -fsSL "https://pypi.org/pypi/${name}/${version}/json" | jq -r '.urls[].digests.sha256' | sort |
      while read -r sha; do printf ' \\\n    --hash=sha256:%s' "${sha}"; done
    echo
  done
} > "${dir}/requirements.txt"
echo "wrote ${dir}/requirements.txt"
