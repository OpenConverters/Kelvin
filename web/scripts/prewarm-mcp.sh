#!/usr/bin/env bash
# Pre-warm the two Kelvin MCPs after a data deploy, ONE FAMILY AT A TIME, over the box's loopback.
#
#   web/scripts/prewarm-mcp.sh [families...]       # default: all twelve
#
# A new shard has no verification receipt yet (KelvinApi.cpp, <shard>.verified), so the first load
# of each family streams its whole NDJSON through a hash (~90 s for capacitor/resistor). Doing it
# here, serially, keeps the services under their MemoryMax and puts the cost on this script, not
# on the first visitor. kelvin-mcp-public answers on 8412, moebius-kelvin on 8402.
# The public server can answer "busy, retry" (503 with Retry-After: crawlers hold another family, ABT
# #4094). It is then asked again every BUSY_PAUSE seconds, at most BUSY_TRIES times per family.
# moebius-kelvin has no such callers and is asked once, over MCP.
# Exits non-zero if a family cannot be opened (any other failure at once, busy after the last try)
# or a service is not active at the end.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
HOST=root@51.15.253.66
SSH="ssh -i $HOME/.ssh/om_scaleway -o StrictHostKeyChecking=no"
# shellcheck source=web/scripts/services-active.sh
source "$HERE/services-active.sh"
FAMILIES=("$@")
if [[ ${#FAMILIES[@]} -eq 0 ]]; then
  FAMILIES=(mosfet diode capacitor resistor controller igbt bjt varistor analog timing connector magnetic)
fi
BUSY_TRIES="${BUSY_TRIES:-10}"
BUSY_PAUSE="${BUSY_PAUSE:-15}"
warm_public() {   # URL
  local try rc
  for ((try = 1; ; try++)); do
    rc=0
    $SSH "$HOST" "timeout 600 python3 - '$1'" < "$HERE/warmcall.py" || rc=$?
    [[ $rc == 75 ]] || return $rc
    if (( try >= BUSY_TRIES )); then echo "still busy after $BUSY_TRIES tries: $1" >&2; return 1; fi
    sleep "$BUSY_PAUSE"
  done
}
for fam in "${FAMILIES[@]}"; do
  t0=$(date +%s)
  warm_public "http://127.0.0.1:8412/api/v1/search/$fam?limit=1" \
    || { echo "pre-warm FAILED: $fam on port 8412" >&2; exit 1; }
  $SSH "$HOST" "timeout 600 python3 - http://127.0.0.1:8402/mcp describe_family '{\"family\":\"$fam\"}'" \
    < "$HERE/mcpcall.py" > /dev/null || { echo "pre-warm FAILED: $fam on port 8402" >&2; exit 1; }
  echo "  warm $fam $(( $(date +%s) - t0 )) s"
done
require_active kelvin-mcp-public moebius-kelvin \
  || { echo "an MCP is not active after the pre-warm" >&2; exit 1; }
echo "pre-warm done: ${FAMILIES[*]}"
