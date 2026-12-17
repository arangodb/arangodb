#!/usr/bin/env bash
# Start the RBAC authorization service (the kube-arangodb sidecar) next to a
# locally running arangod or cluster. `arangodb_operator` must be in PATH.
# 
# You can download it from here:
#   https://github.com/arangodb/kube-arangodb/releases
#
#   scripts/startRBACServices.sh          start, wait until healthy
#   scripts/startRBACServices.sh --stop   stop the sidecar started from $RBAC_WORK
#
# arangod must run with
#   --server.external-rbac-service http://127.0.0.1:<RBAC_PORT_BASE+1>
#   --server.jwt-secret-folder $RBAC_WORK/jwt
# The sidecar keeps its policies in that arangod, so start arangod first.
# scripts/startLocalCluster.sh --rbac true does all of this.
#
# Environment (all optional):
#   RBAC_WORK          work directory; the JWT secret is $RBAC_WORK/jwt/-,
#                      created if absent        (default: /tmp/arangodb-rbac)
#   ARANGODB_ENDPOINT  arangod (coordinator) holding the policies
#                                               (default: http://127.0.0.1:8530)
#   RBAC_SIDECAR_MODE  --sidecar.auth.mode      (default: central)
#                      central-permissive only logs denials and allows
#                      everything; the operator uses it unless RBAC is enforced
#   RBAC_PORT_BASE     health, gateway and gRPC ports are BASE, BASE+1, BASE+2
#                                               (default: 8107)
#   OPERATOR           sidecar binary           (default: arangodb_operator)
set -u -o pipefail

WORK="${RBAC_WORK:-/tmp/arangodb-rbac}"
JWT_DIR="$WORK/jwt"
LOG_FILE="$WORK/sidecar.log"
PIDFILE="$WORK/sidecar.pid"
ARANGODB_ENDPOINT="${ARANGODB_ENDPOINT:-http://127.0.0.1:8530}"
MODE="${RBAC_SIDECAR_MODE:-central}"
PORT_BASE="${RBAC_PORT_BASE:-8107}"
SIDECAR_HEALTH="127.0.0.1:$PORT_BASE"
SIDECAR_GATEWAY="127.0.0.1:$((PORT_BASE + 1))"
SIDECAR_GRPC="127.0.0.1:$((PORT_BASE + 2))"

die() { echo "**ERROR**: $*" >&2; exit 1; }

port_open() {
  local host="${1%:*}" port="${1##*:}"
  (exec 3<>"/dev/tcp/$host/$port") 2>/dev/null
}

# The pidfile holds the session leader started below; killing its process
# group also takes down the unshare wrapper, if one was used.
stop_sidecar() {
  [ -f "$PIDFILE" ] || return 0
  local pid
  pid="$(cat "$PIDFILE")"
  if [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null; then
    kill -TERM -- "-$pid" 2>/dev/null || kill -TERM "$pid"
    for _ in $(seq 1 20); do kill -0 "$pid" 2>/dev/null || break; sleep 0.25; done
    kill -KILL -- "-$pid" 2>/dev/null
  fi
  rm -f "$PIDFILE"
}

case "${1:-}" in
  --stop) stop_sidecar; echo "RBAC sidecar stopped ($WORK)"; exit 0 ;;
  "") ;;
  -h|--help) sed -n '2,/^set -u/p' "$0" | sed -e '/^set -u/d' -e 's/^# \{0,1\}//'; exit 0 ;;
  *) die "unknown argument: $1" ;;
esac

OPERATOR="$(command -v "${OPERATOR:-arangodb_operator}")" \
  || die "arangodb_operator not found in PATH (or set OPERATOR)"

mkdir -p "$JWT_DIR" || die "cannot create $JWT_DIR"
# The operator's active-key convention: the secret lives in a file named "-",
# without a trailing newline (that would become part of the key).
if [ ! -s "$JWT_DIR/-" ]; then
  python3 -c "import secrets; print(secrets.token_hex(32), end='')" > "$JWT_DIR/-"
  echo "== generated a JWT secret in $JWT_DIR/-"
fi

stop_sidecar
for endpoint in "$SIDECAR_HEALTH" "$SIDECAR_GATEWAY" "$SIDECAR_GRPC"; do
  port_open "$endpoint" && die "$endpoint is in use by a process not started from $WORK"
done

SIDECAR_ARGS=(
  sidecar
  --arangodb.endpoint="$ARANGODB_ENDPOINT"
  --sidecar.auth="$JWT_DIR"
  --sidecar.auth.mode="$MODE"
  --sidecar.address="$SIDECAR_GRPC"
  --sidecar.gateway.address="$SIDECAR_GATEWAY"
  --sidecar.health.address="$SIDECAR_HEALTH"
)

# Without these the authorization.v1 pool client finds no pool, or cannot
# authenticate to it, stays degraded and every decision becomes a denial.
# They mirror what the operator injects in a Pod.
export CENTRAL_INTEGRATION_SERVICE_ADDRESS="$SIDECAR_GRPC"
export INTEGRATION_ARANGO_JWT_FOLDER="$JWT_DIR"

# The sidecar insists on creating a unix socket under the hardcoded
# /run/sidecar. Use that directory if it is writable, else give the sidecar a
# private /run in a user+mount namespace.
if [ -d /run/sidecar ] && [ -w /run/sidecar ]; then
  # The socket path is shared by every sidecar on this host: a second one
  # would take over the first one's socket.
  SOCKET=/run/sidecar/socket/api.sock
  if [ -S "$SOCKET" ] && python3 -c 'import socket, sys
socket.socket(socket.AF_UNIX).connect(sys.argv[1])' "$SOCKET" 2>/dev/null; then
    die "another sidecar is serving $SOCKET; only one sidecar per host can use /run/sidecar"
  fi
  setsid "$OPERATOR" "${SIDECAR_ARGS[@]}" > "$LOG_FILE" 2>&1 &
elif unshare --map-root-user --mount true 2>/dev/null; then
  mkdir -p "$WORK/run/sidecar"
  setsid unshare --map-root-user --mount bash -c '
    mount --bind "$0" /run || { echo "bind mount over /run failed" >&2; exit 91; }
    exec "$@"
  ' "$WORK/run" "$OPERATOR" "${SIDECAR_ARGS[@]}" > "$LOG_FILE" 2>&1 &
else
  die "the sidecar needs a writable /run/sidecar, and unprivileged user
 namespaces (the alternative) are not available here. Either run once per boot
   sudo install -d -m 1777 /run/sidecar
 or allow unprivileged user namespaces
   (e.g. sysctl kernel.apparmor_restrict_unprivileged_userns=0)."
fi
echo $! > "$PIDFILE"

echo "== Starting RBAC sidecar ($MODE), log: $LOG_FILE"
# A bound gateway is not enough: until authorization.v1 is healthy, every
# decision is a denial.
for _ in $(seq 1 120); do
  if ! kill -0 "$(cat "$PIDFILE")" 2>/dev/null; then
    tail -15 "$LOG_FILE" >&2
    die "the sidecar exited"
  fi
  if grep -q "authorization.v1=healthy" "$LOG_FILE" 2>/dev/null; then
    echo "== RBAC sidecar ready: gateway http://$SIDECAR_GATEWAY, gRPC $SIDECAR_GRPC"
    exit 0
  fi
  sleep 0.5
done
grep -E "pool client error|degraded|error" "$LOG_FILE" | tail -5 >&2
die "the sidecar did not become healthy within 60s, see $LOG_FILE"
