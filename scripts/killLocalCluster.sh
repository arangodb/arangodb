#!/usr/bin/env bash

if [ -f cluster/rbac/sidecar.pid ]; then
  RBAC_WORK="$PWD/cluster/rbac" \
    "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/startRBACServices.sh" --stop
fi
killall arangod
sleep 2
killall -9 arangod
killall arangosh

