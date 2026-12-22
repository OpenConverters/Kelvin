#!/usr/bin/env bash
# Pre-warm the two Kelvin MCPs after a data deploy, ONE FAMILY AT A TIME, over the box's loopback.
#
#   web/scripts/prewarm-mcp.sh [families...]       # default: all twelve
#
# A new shard has no verification receipt yet (KelvinApi.cpp, <shard>.verified), so the first load
# of each family streams its whole NDJSON through a hash (~90 s for capacitor/resistor). Doing it
# here, serially, keeps the services under their MemoryMax and puts the cost on this script, not
# on the first visitor. kelvin-mcp-public answers on 8412, moebius-kelvin on 8402.
# Exits non-zero if any describe_family fails or a service is not active at the end.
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
for fam in "${FAMILIES[@]}"; do
  t0=$(date +%s)
  for port in 8412 8402; do
    $SSH "$HOST" "timeout 600 python3 - http://127.0.0.1:$port/mcp describe_family '{\"family\":\"$fam\"}'" \
      < "$HERE/mcpcall.py" > /dev/null || { echo "pre-warm FAILED: $fam on port $port" >&2; exit 1; }
  done
  echo "  warm $fam $(( $(date +%s) - t0 )) s"
done
require_active kelvin-mcp-public moebius-kelvin \
  || { echo "an MCP is not active after the pre-warm" >&2; exit 1; }
echo "pre-warm done: ${FAMILIES[*]}"
