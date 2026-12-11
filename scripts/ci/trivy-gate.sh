#!/bin/bash
# The Trivy gate of the infrastructure pipeline, with the semantics of the
# nightly's gate-trivy-findings (.circleci/base_nightly_packages.yml): it
# counts the findings of one report (vulnerabilities and secrets) at or above
# <level>, minus the vulnerabilities an unexpired entry of <waivers> covers
# (matched on id, package when the entry names one, and severity; an entry
# of class design-acceptance may omit the severity). Secrets are never
# waived. Waivers change the verdict only, never the report.
#
#   trivy-gate.sh <report.json> <level> <waivers.json> <item> <verdicts> [all|fixable]
#
# <level>: NONE (report only), LOW, MEDIUM, HIGH, CRITICAL or ALL (any
# finding, UNKNOWN severity included). "fixable" counts only the
# vulnerabilities with a fixed version (secrets always count): for images
# whose unfixed findings nobody here can act on, such as the kernel headers
# in the CI images. Appends "<PASS|FAIL|SKIP> <item> <count>" to <verdicts>
# and exits 0 whatever the verdict; a report or waiver file it cannot
# evaluate exits non-zero without a verdict, since an unevaluated gate is
# not a pass.
set -euo pipefail

if [ "$#" -lt 5 ] || [ "$#" -gt 6 ]; then
  sed -n '2,/^set -euo pipefail/p' "$0" | sed '$d' >&2
  exit 2
fi
REPORT="$1" LEVEL="$2" WAIVERS="$3" ITEM="$4" VERDICTS="$5" COUNTED="${6:-all}"
case "${COUNTED}" in
  all) FIXABLE=false ;;
  fixable) FIXABLE=true ;;
  *) echo "ERROR: unknown mode '${COUNTED}' (all, fixable)" >&2; exit 2 ;;
esac

case "${LEVEL}" in
  NONE)     GATE="" ;;
  LOW)      GATE="LOW,MEDIUM,HIGH,CRITICAL" ;;
  MEDIUM)   GATE="MEDIUM,HIGH,CRITICAL" ;;
  HIGH)     GATE="HIGH,CRITICAL" ;;
  CRITICAL) GATE="CRITICAL" ;;
  ALL)      GATE="UNKNOWN,LOW,MEDIUM,HIGH,CRITICAL" ;;
  *)        echo "ERROR: unknown level '${LEVEL}'" >&2; exit 2 ;;
esac
case "${ITEM}" in
  ''|*[[:space:]]*) echo "ERROR: the item must be one word, got '${ITEM}'" >&2; exit 2 ;;
esac

if [ -z "${GATE}" ]; then
  echo "${ITEM}: level NONE, report only"
  echo "SKIP ${ITEM} 0" >> "${VERDICTS}"
  exit 0
fi
# A missing or malformed report must never gate as zero findings.
if ! jq -e '(.SchemaVersion == 2) and ((.Results // []) | type == "array")' "${REPORT}" > /dev/null; then
  echo "ERROR: ${REPORT} is not a Trivy schema-2 report" >&2
  exit 1
fi
if ! jq -e '.waivers | type == "array"' "${WAIVERS}" > /dev/null; then
  echo "ERROR: ${WAIVERS} is not a waiver file ({\"waivers\": [...]})" >&2
  exit 1
fi

TODAY="$(date -u +%F)"
jq -r --arg gate "${GATE}" --arg today "${TODAY}" --slurpfile w "${WAIVERS}" '
  ([$w[0].waivers[]? | select(.expires >= $today)]) as $active
  | [.Results[]? | .Vulnerabilities[]?
      | select(.Severity as $s | ($gate | split(",")) | index($s))
      | . as $v
      | ($active[] | select(.id == $v.VulnerabilityID
          and ((.package // $v.PkgName) == $v.PkgName))) as $m
      | if (($m.severity // $v.Severity) == $v.Severity)
        then "WAIVED: \($v.VulnerabilityID) (\($v.PkgName), \($v.Severity)) until \($m.expires): \($m.reason) [approved by \($m."approved-by")]"
        else "WARNING: waiver \($m.id) declares severity \($m.severity) but the finding is \($v.Severity); not applied" end
    ] | unique | .[]' "${REPORT}"
COUNT="$(jq --arg gate "${GATE}" --arg today "${TODAY}" --argjson fixable "${FIXABLE}" --slurpfile w "${WAIVERS}" '
  ([$w[0].waivers[]? | select(.expires >= $today)]) as $active
  | [.Results[]?
      | (.Vulnerabilities[]?
          | select(($fixable | not) or ((.FixedVersion // "") != ""))
          | select(. as $v
              | [$active[] | select(.id == $v.VulnerabilityID
                  and ((.package // $v.PkgName) == $v.PkgName)
                  and ((.severity // $v.Severity) == $v.Severity))]
              | length == 0)),
        .Secrets[]?
    ]
  | [.[] | select(.Severity as $s | ($gate | split(",")) | index($s))]
  | length' "${REPORT}")"
# One plain integer, or the comparison below could not be trusted.
case "${COUNT}" in
  ''|*[!0-9]*) echo "ERROR: unexpected findings count '${COUNT}' for ${REPORT}" >&2; exit 1 ;;
esac
if [ "${FIXABLE}" = "true" ]; then
  echo "${ITEM}: ${COUNT} unwaived fixable findings at or above ${LEVEL}"
else
  echo "${ITEM}: ${COUNT} unwaived findings at or above ${LEVEL}"
fi
if [ "${COUNT}" -gt 0 ]; then
  echo "FAIL ${ITEM} ${COUNT}" >> "${VERDICTS}"
else
  echo "PASS ${ITEM} 0" >> "${VERDICTS}"
fi
