#!/usr/bin/env bash
# Deploy the Kelvin site to kelvin.openconverters.com (Scaleway box, same host as
# kirchhoff.openconverters.com). Idempotent — safe to re-run for every release.
#
#   web/scripts/deploy-prod.sh            # build + rsync + sidecars + verify; installs the vhost
#                                         # only on a host that has no TLS vhost yet
#   SKIP_NGINX=1 web/scripts/deploy-prod.sh   # never look at the vhost at all
#
# It refuses, before anything is copied, when (ABT #3944):
#   - the C++ sources, CMakeLists.txt or web/ have uncommitted changes, or git cannot say;
#   - the shard format the built engine reads is not the format of the live shards. A format bump
#     therefore ships its data first (deploy-kelvin-data.sh) and this script right after it.
#
# Data note: the SPA reads /kelvin/{manifest.json,*.kidx,*.ndjson} from /cache/kelvin
# on the box — the SAME self-consistent set kirchhoff.openconverters.com serves. This
# script does NOT touch it; refresh it with the existing Kirchhoff data flow (shards +
# NDJSON + manifest together, then regenerate their .gz sidecars).
set -euo pipefail

HERE="$(cd "$(dirname "$0")/.." && pwd)"     # web/
REPO="$(cd "$HERE/.." && pwd)"
HOST=root@51.15.253.66
SSH="ssh -i $HOME/.ssh/om_scaleway -o StrictHostKeyChecking=no"
DOCROOT=/opt/kelvin/dist
LIVE_SHARDS=/cache/kelvin
BASE=https://kelvin.openconverters.com

# 0. Clean sources, checked BEFORE the engine is compiled: ninja builds the working tree, so an
# uncommitted src/*.cpp would ship inside kelvin.js, and the byte check at the end would compare the
# site with that same dirty build and pass. A git failure is not "clean".
if ! DIRTY="$(git -C "$REPO" status --porcelain -- src CMakeLists.txt deps web)"; then
  echo "REFUSING to deploy: git status failed in $REPO; cannot tell whether the sources are committed." >&2
  exit 1
fi
if [[ -n "$DIRTY" ]]; then
  echo "REFUSING to deploy: uncommitted changes (a build bundles the working tree):" >&2
  echo "$DIRTY" >&2
  exit 1
fi

# 0b. Guarantee the WASM engine is CURRENT. `sync-wasm` only COPIES
# build-wasm/kelvin.js into public/ — it does NOT rebuild it — so a stale local
# build would silently ship an out-of-date engine (e.g. one whose shard format no
# longer matches the deployed .kidx shards). Rebuild it incrementally here: a no-op
# when already fresh, a real rebuild when stale, and a LOUD failure if it is stale
# but the WASM toolchain is unavailable. Override with SKIP_WASM_BUILD=1 only if you
# just built it. (Kirchhoff embeds this same engine and was bitten by a stale copy
# on 2026-07-22 — "unsupported shard format version".)
WASM_DIR="$HERE/../build-wasm"
if [[ -z "${SKIP_WASM_BUILD:-}" ]]; then
  if [[ ! -f "$WASM_DIR/build.ninja" ]]; then
    echo "REFUSING to deploy: $WASM_DIR is not a configured emscripten build dir — the WASM" >&2
    echo "engine cannot be verified current. Configure + build it, or set SKIP_WASM_BUILD=1." >&2
    exit 1
  fi
  echo "Ensuring the WASM engine is up to date (ninja, incremental)…"
  ninja -C "$WASM_DIR" kelvin.js
fi

# 1. Build from the clean HEAD.
( cd "$HERE" && npm run build )

# 1b. SHARD FORMAT. The engine demands an exact match with the shards on /cache/kelvin and throws
# "unsupported shard format version" for every family otherwise. Ask the very kelvin.js that is about
# to ship, and check it against the source too: with SKIP_WASM_BUILD it may be an older build.
ENGINE_FMT="$(node --input-type=module -e '
  import { pathToFileURL } from "node:url"
  const M = await (await import(pathToFileURL(process.argv[1]).href)).default()
  process.stdout.write(String(M.shard_format_version()))' "$HERE/dist/kelvin.js")" \
  || { echo "REFUSING to deploy: the built engine does not start, or cannot say its shard format." >&2; exit 1; }
SOURCE_FMT="$(sed -n 's/.*kFormatVersion *= *\([0-9][0-9]*\).*/\1/p' "$REPO/src/Index.cpp")"
# The live format is read from the header of every live shard, as deploy-kelvin-data.sh does. The
# manifest's "formatVersion" is the layout of the manifest itself (always 1), not the shard format.
LIVE_FMT="$($SSH "$HOST" "set -e; for f in $LIVE_SHARDS/*.kidx; do od -An -tu4 -j8 -N4 \"\$f\"; done" \
  | tr -d ' ' | sort -u)" \
  || { echo "REFUSING to deploy: could not read the live shards in $LIVE_SHARDS on $HOST" >&2; exit 1; }
if ! [[ "$LIVE_FMT" =~ ^[0-9]+$ ]]; then
  echo "REFUSING to deploy: the live shards are not all one format:" ${LIVE_FMT:-none read} >&2
  exit 1
fi
if [[ "$ENGINE_FMT" != "$SOURCE_FMT" ]]; then
  echo "REFUSING to deploy: kelvin.js reads shard format v$ENGINE_FMT but src/Index.cpp declares" \
       "v${SOURCE_FMT:-?}. The WASM build is stale; rebuild it (drop SKIP_WASM_BUILD)." >&2
  exit 1
fi
if [[ "$ENGINE_FMT" != "$LIVE_FMT" ]]; then
  echo "REFUSING to deploy: this engine reads shard format v$ENGINE_FMT, the live shards are" \
       "v$LIVE_FMT. Every family would fail. Deploy the matching data first" \
       "(web/scripts/deploy-kelvin-data.sh), then this script." >&2
  exit 1
fi
echo "shard format ok: engine and live shards are both v$ENGINE_FMT"

# 2. SPA rsync (the /kelvin data path is served off /cache, never from the docroot).
$SSH "$HOST" "mkdir -p $DOCROOT"
rsync -az --delete --exclude 'kelvin/' -e "$SSH" "$HERE/dist/" "$HOST:$DOCROOT/"

# 3. gzip sidecars (gzip_static on — a stale .gz silently serves old bytes to browsers).
$SSH "$HOST" "cd $DOCROOT && find . -type f \( -name '*.js' -o -name '*.css' -o -name '*.html' -o -name '*.svg' \) -not -name '*.gz' -exec gzip -kf9 {} \;"

# 4. nginx vhost + TLS, FIRST INSTALL ONLY. certbot rewrites the vhost on the box for 443, and the
# repo file listens on port 80 only: copying it over a live one takes HTTPS down until certbot runs.
# So a vhost that already serves TLS is never written; change it on the box, by hand.
if [[ -z "${SKIP_NGINX:-}" ]]; then
  VHOST="$($SSH "$HOST" "cd /etc/nginx || exit 9
    if ! [ -e sites-available/kelvin ] && ! [ -e sites-enabled/kelvin ]; then echo absent
    elif cat sites-available/kelvin sites-enabled/kelvin 2>/dev/null \
      | grep -Eq '^[[:space:]]*(ssl_certificate|listen[[:space:]].*(443|ssl))'; then echo tls
    else echo plain; fi")" \
    || { echo "could not read the vhost state on $HOST; nginx not touched" >&2; exit 1; }
  case "$VHOST" in
    tls)
      echo "vhost: the live one serves TLS and is left as it is" ;;
    absent|plain)
      scp -i "$HOME/.ssh/om_scaleway" -o StrictHostKeyChecking=no "$HERE/scripts/nginx-kelvin.conf" "$HOST:/etc/nginx/kelvin.vhost.new"
      # A vhost nginx rejects is taken out again: left in place it would break the next reload.
      $SSH "$HOST" "set -e; cd /etc/nginx
        rm -f kelvin.vhost.old; [ ! -e sites-available/kelvin ] || cp -p sites-available/kelvin kelvin.vhost.old
        mv kelvin.vhost.new sites-available/kelvin
        ln -sfn /etc/nginx/sites-available/kelvin sites-enabled/kelvin
        if ! nginx -t; then
          if [ -e kelvin.vhost.old ]; then mv kelvin.vhost.old sites-available/kelvin
          else rm -f sites-available/kelvin sites-enabled/kelvin; fi
          echo 'nginx rejects the vhost; the previous state is restored' >&2; exit 1
        fi
        systemctl reload nginx"
      $SSH "$HOST" "certbot --nginx -d kelvin.openconverters.com --non-interactive --agree-tos -m openmagnetics@protonmail.com && nginx -t && systemctl reload nginx" ;;
    *)
      echo "unexpected vhost state '$VHOST' on $HOST; nginx not touched" >&2; exit 1 ;;
  esac
fi

# 5. Byte-verify the live artifacts against this clean-HEAD build (per artifact). A site that does
# not answer is a failed deploy, never "not answering yet".
curl -sfI "$BASE/" >/dev/null \
  || { echo "DEPLOY FAILED: $BASE/ does not answer after the copy; nothing was verified." >&2; exit 1; }
# Each artifact is checked over BOTH response paths, because nginx has gzip_static
# on: a plain request serves <file>, but any browser (Accept-Encoding: gzip) gets
# <file>.gz instead. A stale sidecar therefore ships old bytes to every real user
# while a plain curl reports success — so checking only the plain path cannot
# detect the very failure this message names. (Cost us a full cycle on 2026-07-20:
# a corrected catalogue was live, plain curl verified clean, and browsers kept
# loading the previous manifest from its stale .gz.)
for f in kelvin.js index.html $(cd "$HERE/dist" && ls assets/*.js assets/*.css); do
  local_=$(sha256sum "$HERE/dist/$f" | cut -d' ' -f1)
  plain=$(curl -sf "$BASE/$f" | sha256sum | cut -d' ' -f1) \
    || { echo "DEPLOY FAILED: $BASE/$f does not answer" >&2; exit 1; }
  if [[ "$plain" != "$local_" ]]; then
    echo "BYTE MISMATCH on $f (live $plain vs built $local_) — stray working-tree change or failed rsync" >&2
    exit 1
  fi
  gz=$(curl -sf --compressed "$BASE/$f" | sha256sum | cut -d' ' -f1) \
    || { echo "DEPLOY FAILED: $BASE/$f (gzip) does not answer" >&2; exit 1; }
  if [[ "$gz" != "$local_" ]]; then
    echo "STALE GZIP SIDECAR on $f — browsers receive $gz, built $local_." >&2
    echo "Regenerate it: ssh $HOST \"cd $DOCROOT && gzip -kf9 $f\"" >&2
    exit 1
  fi
  echo "verified $f (plain + gzip)"
done
# Range sanity: the drawer refuses anything but a 206.
code=$(curl -s -o /dev/null -w '%{http_code}' -H 'Range: bytes=0-99' "$BASE/kelvin/mosfet.ndjson")
[[ "$code" == 206 ]] || { echo "Range check failed: /kelvin/mosfet.ndjson returned $code (need 206)" >&2; exit 1; }
echo "Range 206 OK — deploy verified."
