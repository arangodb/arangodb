#!/bin/bash
# Checks that js/common/bootstrap/errors.js is up to date with
# lib/Basics/errors.dat. The file is generated but committed, because the
# JavaScript files are used from the source tree, which the build never writes.
# The driver error files are checked by the builds that make them.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
python3 "${root}/utils/checkErrorFiles.py" "${root}/lib/Basics/errors.dat" --js "${root}/js/common/bootstrap/errors.js"
echo "js/common/bootstrap/errors.js is up to date"
