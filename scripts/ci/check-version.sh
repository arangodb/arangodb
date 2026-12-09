#!/bin/bash
# Checks that ARANGO-VERSION holds a supported version, that CHANGELOG starts
# with the section for exactly that version, and that info.version of every
# OpenAPI/openapi-<api>.json is "<internal version> (API <api>)". The internal
# version is X.Y.Z-N for hot fix X.Y.Z.N and ARANGO-VERSION as is otherwise.
set -euo pipefail
shopt -s nullglob

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
source "${root}/scripts/ci/helpers.bash"

version="$(head -n 1 "${root}/ARANGO-VERSION" | tr -d '[:space:]')"
# validates ARANGO-VERSION and sets ARANGODB_VERSION to the internal version
find_arangodb_version "${root}/CMakeLists.txt" > /dev/null

status=0
header="$(head -n 1 "${root}/CHANGELOG")"
if [ "${header%% *}" != "${version}" ]; then
  echo "CHANGELOG starts with '${header}', expected a section for ${version} (ARANGO-VERSION)" >&2
  status=1
fi

for spec in "${root}"/OpenAPI/openapi-*.json; do
  api="$(basename "${spec}" .json)"
  api="${api#openapi-}"
  expected="${ARANGODB_VERSION} (API ${api})"
  actual="$(python3 -c 'import json, sys; print(json.load(open(sys.argv[1], encoding="utf-8"))["info"]["version"])' "${spec}")"
  if [ "${actual}" != "${expected}" ]; then
    echo "${spec#"${root}"/}: info.version is '${actual}', expected '${expected}'" >&2
    status=1
  fi
done

[ "${status}" -eq 0 ] && echo "ARANGO-VERSION, CHANGELOG and OpenAPI agree: ${version} (internal ${ARANGODB_VERSION})"
exit "${status}"
