# Helpers for the delivery content tests (sourced, not run).

FAILURES=0

pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*" >&2; FAILURES=$((FAILURES + 1)); }

# expect_eq <what> <expected> <actual>
expect_eq() {
  if [ "$2" = "$3" ]; then pass "$1: $3"; else fail "$1: expected '$2', got '$3'"; fi
}

# expect_file <path>: must exist
expect_file() {
  if [ -e "$1" ]; then pass "$1 exists"; else fail "$1 is missing"; fi
}

# expect_no_file <path>: must not exist
expect_no_file() {
  if [ -e "$1" ]; then fail "$1 must not exist"; else pass "no $1"; fi
}

# expect_contains <what> <text> <pattern>: grep -E pattern in text
expect_contains() {
  if grep -qE -- "$3" <<< "$2"; then pass "$1"; else fail "$1: no '$3' in: $2"; fi
}

# unstripped <dir>...: ELF files that still have symbols, space-separated
# and sorted; run from the root of the delivery
unstripped() {
  find "$@" -type f 2>/dev/null | sort | xargs -r file | grep 'ELF.*not stripped' |
    cut -d: -f1 | sed 's#^\./##' | xargs echo
}

# js_files <dir>: number of *.js files
js_files() {
  find "$1" -name '*.js' -type f | wc -l | tr -d ' '
}

finish() {
  if [ "${FAILURES}" -gt 0 ]; then
    echo "${FAILURES} check(s) failed" >&2
    exit 1
  fi
  echo "All checks passed"
}
