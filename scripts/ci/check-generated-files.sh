#!/bin/bash
# Checks that js/common/bootstrap/errors.js is up to date with
# lib/Basics/errors.dat. The file is generated but committed, because the
# JavaScript files are used from the source tree, which the build never writes.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
tmp="$(mktemp -d)"
trap 'rm -rf "${tmp}"' EXIT

python3 "${root}/utils/generateErrorfile.py" "${root}/lib/Basics/errors.dat" "${tmp}/errors.js"
if ! cmp -s "${tmp}/errors.js" "${root}/js/common/bootstrap/errors.js"; then
  echo "js/common/bootstrap/errors.js is out of date with lib/Basics/errors.dat, regenerate it with:" >&2
  echo "  python3 utils/generateErrorfile.py lib/Basics/errors.dat js/common/bootstrap/errors.js" >&2
  exit 1
fi
echo "js/common/bootstrap/errors.js is up to date"
