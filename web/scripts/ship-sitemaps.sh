#!/usr/bin/env bash
# Copy the sitemaps + part index built by build-sitemaps.sh to the box and prove they are served.
#
#   web/scripts/ship-sitemaps.sh [MODE] [SITEMAP_DIR]        # dir default web/.sitemaps
#
#   (no mode)   upload, activate and verify in one go, rolling back on a failed verify. Safe on
#               its own after a data deploy that left the service running.
#   --upload    rsync to <remote>.new only. The service keeps reading the live directory. Used
#               BEFORE the release window, so the multi-hundred-MB copy is not part of the downtime.
#   --activate  two renames on the box: live -> <remote>.old, <remote>.new -> live. Instant.
#               Used inside the window, while kelvin-mcp-public is stopped.
#   --verify    live checks only (sitemap.xml 200 and a spread of listed part URLs all 200). On
#               success deletes <remote>.old; on failure it exits 1 and leaves <remote>.old: the
#               release path never "rolls back" to an index of the OLD catalogue, which would be
#               just as out of step with the new data.
#
# The service refuses (503) a sitemap built from a different catalogue than the one it serves,
# so a bad ship is caught by the first request of the verify. A 503 WITH a Retry-After header is not
# that: the server sends it only for "busy, the same request works later" (mcp/errors.py
# RETRY_AFTER). Such a URL is asked again after BUSY_PAUSE seconds, at most BUSY_TRIES times, and at
# most BUSY_TOTAL such pauses in the whole run; still busy after that is a failure (ABT #4094).
# Called by deploy-kelvin-data.sh.
set -euo pipefail

HERE="$(cd "$(dirname "$0")/.." && pwd)"
MODE=all
case "${1:-}" in --upload) MODE=upload; shift;; --activate) MODE=activate; shift;; --verify) MODE=verify; shift;; esac
DIR="$(cd "${1:-$HERE/.sitemaps}" && pwd)"
HOST=root@51.15.253.66
SSH="ssh -i $HOME/.ssh/om_scaleway -o StrictHostKeyChecking=no"
REMOTE=/cache/kelvin-mcp-public/sitemaps
BASE=https://kelvin.openconverters.com
SAMPLE="${SAMPLE:-60}"
BUSY_TRIES="${BUSY_TRIES:-10}"
BUSY_PAUSE="${BUSY_PAUSE:-15}"
BUSY_TOTAL="${BUSY_TOTAL:-40}"

[[ -f "$DIR/build.json" && -f "$DIR/sitemap.xml" ]] || { echo "no finished sitemap build in $DIR" >&2; exit 1; }

upload() {
  echo "shipping $(ls "$DIR" | wc -l) sitemap files ($(du -sh "$DIR" | cut -f1)) -> $REMOTE.new"
  rsync -az --delete -e "$SSH" "$DIR/" "$HOST:$REMOTE.new/" --rsync-path="mkdir -p $REMOTE.new && rsync"
}
activate() {
  $SSH "$HOST" "set -e; [ -f $REMOTE.new/build.json ] || { echo 'no uploaded sitemap build at $REMOTE.new' >&2; exit 1; }
    rm -rf $REMOTE.old; [ -d $REMOTE ] && mv $REMOTE $REMOTE.old; mv $REMOTE.new $REMOTE"
}
restore() {
  if [[ "$MODE" == verify ]]; then
    echo "the sitemaps/part index are NOT serving; the previous directory is kept at $REMOTE.old" >&2
    exit 1
  fi
  echo "ROLLING BACK the sitemaps" >&2
  $SSH "$HOST" "set -e; if [ -d $REMOTE.old ]; then rm -rf $REMOTE; mv $REMOTE.old $REMOTE; else rm -rf $REMOTE; fi"
  exit 1
}

case "$MODE" in
  upload)   upload; echo "part index uploaded to $REMOTE.new (not active)"; exit 0;;
  activate) activate; echo "part index activated"; exit 0;;
  all)      upload; activate;;
esac

HEADERS="$(mktemp)"
trap 'rm -f "$HEADERS"' EXIT
paused=0
code=""
fetch() {   # URL -> $code; 000 = no answer. Waits out "busy", within the limits above.
  local try
  for ((try = 1; ; try++)); do
    code=$(curl -s -o /dev/null -D "$HEADERS" -w '%{http_code}' "$1") || code=000
    [[ "$code" == 503 ]] && grep -qi '^retry-after:' "$HEADERS" || return 0
    if (( try >= BUSY_TRIES || paused >= BUSY_TOTAL )); then code="503 (still busy)"; return 0; fi
    paused=$((paused + 1))
    sleep "$BUSY_PAUSE"
  done
}

fetch "$BASE/sitemap.xml"
if [[ "$code" != 200 ]]; then
  echo "live /sitemap.xml answered $code (503 = built from a different catalogue than the box serves)" >&2
  restore
fi

# An evenly spread sample of every child file, paced under nginx's 40 requests/minute.
bad=0; n=0
mapfile -t URLS < <(python3 - "$DIR" "$SAMPLE" <<'PY'
import glob, re, sys
files = sorted(glob.glob(f"{sys.argv[1]}/sitemap-*-*.xml"))
per = max(1, int(sys.argv[2]) // len(files))
for f in files:
    urls = [u.replace("&amp;", "&") for u in re.findall(r"<loc>([^<]+)</loc>", open(f).read())]
    step = max(1, len(urls) // per)
    print("\n".join(urls[::step][:per]))
PY
)
for url in "${URLS[@]}"; do
  n=$((n + 1))
  fetch "$url"
  [[ "$code" == 429 ]] && { sleep 5; fetch "$url"; }
  if [[ "$code" != 200 ]]; then echo "  $code  $url" >&2; bad=$((bad + 1)); fi
  sleep 1.6
done
if (( bad )); then echo "$bad of $n sampled sitemap URLs are not served" >&2; restore; fi
$SSH "$HOST" "rm -rf $REMOTE.old"
echo "sitemaps live and verified ($n sampled URLs all 200, $paused pause(s) for a busy server)"
