#!/bin/bash
# Prints a one-hour installation token of the GitHub App in
# COREDB_INFRA_APP_ID and COREDB_INFRA_APP_PRIVATE_KEY_B64 (its PEM private
# key, base64-encoded: "base64 -w0 key.pem"; line breaks and spaces in it are
# ignored, and the PEM itself is accepted too), limited to one repository.
# Fails unless a token is obtained.
#   github-app-token.sh [<owner>/<repo>]    default arangodb/arangodb
#   github-app-token.sh --check              only check that the key is a
#                                            private key (no network)
set -euo pipefail
set +x

REPO="${1:-arangodb/arangodb}"
: "${COREDB_INFRA_APP_ID:?is not set}"
: "${COREDB_INFRA_APP_PRIVATE_KEY_B64:?is not set}"

KEY="$(mktemp)"
trap 'rm -f "${KEY}"' EXIT
case "${COREDB_INFRA_APP_PRIVATE_KEY_B64}" in
  *"-----BEGIN"*)
    printf '%s\n' "${COREDB_INFRA_APP_PRIVATE_KEY_B64}" | tr -d '\r' > "${KEY}" ;;
  *)
    if ! printf '%s' "${COREDB_INFRA_APP_PRIVATE_KEY_B64}" | tr -d '[:space:]' | base64 -d > "${KEY}" 2> /dev/null; then
      echo "ERROR: COREDB_INFRA_APP_PRIVATE_KEY_B64 is neither base64 nor a PEM key" >&2
      exit 1
    fi ;;
esac
if ! openssl pkey -in "${KEY}" -noout 2> /dev/null; then
  echo "ERROR: COREDB_INFRA_APP_PRIVATE_KEY_B64 does not hold a PEM private key" >&2
  exit 1
fi
if [ "${REPO}" = "--check" ]; then
  echo "COREDB_INFRA_APP_PRIVATE_KEY_B64 holds a private key."
  exit 0
fi
b64url() { openssl base64 -A | tr '+/' '-_' | tr -d '='; }
NOW="$(date +%s)"
JWT="$(printf '{"alg":"RS256","typ":"JWT"}' | b64url).$(printf '{"iat":%d,"exp":%d,"iss":"%s"}' \
  "$((NOW - 60))" "$((NOW + 540))" "${COREDB_INFRA_APP_ID}" | b64url)"
JWT="${JWT}.$(printf '%s' "${JWT}" | openssl dgst -sha256 -sign "${KEY}" -binary | b64url)"

api() {
  curl -fsS --retry 3 -H "Authorization: Bearer ${JWT}" -H "Accept: application/vnd.github+json" \
    -H "X-GitHub-Api-Version: 2022-11-28" "$@"
}
INSTALLATION="$(api "https://api.github.com/repos/${REPO}/installation" | jq -r '.id // empty')"
if [ -z "${INSTALLATION}" ]; then
  echo "ERROR: the GitHub App ${COREDB_INFRA_APP_ID} is not installed on ${REPO}" >&2
  exit 1
fi
TOKEN="$(api -X POST -d "{\"repositories\":[\"${REPO#*/}\"]}" \
  "https://api.github.com/app/installations/${INSTALLATION}/access_tokens" | jq -r '.token // empty')"
if [ -z "${TOKEN}" ]; then
  echo "ERROR: no installation token of the GitHub App ${COREDB_INFRA_APP_ID} for ${REPO}" >&2
  exit 1
fi
printf '%s\n' "${TOKEN}"
