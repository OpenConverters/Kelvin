#!/usr/bin/env bash
# Deploy the Kelvin DATA set (shards + NDJSON + manifest) to /cache/kelvin on the
# Scaleway box, which BOTH kelvin.openconverters.com and kirchhoff.openconverters.com
# read from. The SPA deploy scripts deliberately do not touch this path; this is it.
#
#   web/scripts/deploy-kelvin-data.sh                  # all families
#   web/scripts/deploy-kelvin-data.sh magnetic diode   # only these families
#
# Why this script exists (2026-07-20): the data set was previously deployed by hand.
# Two things went wrong doing it that way, and both are automated here:
#
#  1. A fabricated-parts sweep can be forgotten. The guard runs first, and a failure
#     aborts the deploy — invented parts must never reach a served catalogue.
#
#  2. STALE .gz SIDECARS. nginx has gzip_static on, so it serves <file>.gz in
#     preference to <file> for any client sending Accept-Encoding: gzip — i.e. every
#     browser. Replacing manifest.json without regenerating manifest.json.gz means
#     curl sees the new data and every real user sees the OLD data. That happened:
#     the corrected catalogue was live but browsers kept loading the previous
#     manifest, so the fabricated parts appeared to still be there. Sidecars are now
#     regenerated for every file shipped, always.
#
#  3. THE MCP MUST NOT RUN ACROSS THE SWAP (ABT #3687). Swapping the NDJSON under a running
#     kelvin-mcp-public made it rebuild shards in-process (OOM) and left part pages on 500/503 for
#     ~30 minutes. The deploy now stages everything first, then runs a short window in which the
#     MCPs are stopped, the files are renamed in, the index dirs relinked and the part index
#     activated, and only then starts them. Its length is printed ("MCP DOWNTIME ... s").
#     See the numbered comment at the PLAN step for the full order.
#
#     Environment (all optional):
#       KELVIN_FORMAT_BUMP=1      acknowledge a shard format change (unchanged)
#       SKIP_SITEMAPS=1           do not build/ship the part index (part pages then answer 503
#                                 until ship-sitemaps.sh runs); the data-version guard is skipped
#       SKIP_QUALITY=1            do not ship the /quality page (unchanged)
#       SKIP_PREWARM=1            do not pre-warm the MCPs after the window. The part-page check at
#                                 the end then meets a cold server: it waits out "busy" answers, a
#                                 bounded number of times, and fails the script after that
#       KELVIN_WINDOW_HOOK='cmd'  run (locally, via bash -c) inside the window after the relink,
#                                 before the MCPs start: a release stages its engine files here
#       KELVIN_WINDOW_SERVICES    services stopped/started in the window
#                                 (default "kelvin-mcp-public moebius-kelvin"; a format-bump
#                                 release adds moebius-kirchhoff if it reads these shards)
#       KELVIN_INDEX_DIRS         engine index dirs to relink (default both MCP index dirs)
#
# The shard, its NDJSON and the manifest MUST move together — manifest.sourceSize is
# what the client checks before trusting a byte offset — so they are staged and then
# swapped, never rsynced piecemeal into the live directory.
set -euo pipefail

HERE="$(cd "$(dirname "$0")/.." && pwd)"          # web/
SRC="$HERE/public/kelvin"
HOST=root@51.15.253.66
SSH="ssh -i $HOME/.ssh/om_scaleway -o StrictHostKeyChecking=no"
# shellcheck source=web/scripts/services-active.sh
source "$HERE/scripts/services-active.sh"
REMOTE=/cache/kelvin
STAGE="$REMOTE/.staging-$$"
TAS_DATA="${TAS_DATA:-/home/alf/PSMA/TAS/data}"
MAGNETICS_DATA="${MAGNETICS_DATA:-/home/alf/OpenConverters/Heaviside/TAS/data}"
FAB_GUARD="${FAB_GUARD:-$(dirname "$TAS_DATA")/scripts/check_no_fabricated_parts.py}"

# --check exits after the guards, before anything is staged or swapped. Added because the
# lockstep guard below has an override, and the only way to exercise an override used to be to
# run the real deploy with it set — which on 2026-08-14 shipped a v11 capacitor shard onto a
# v10 prod engine and broke live capacitor browsing until it was rolled back. A safety check
# nobody can rehearse without firing the thing it guards is not a safety check.
DRY_RUN=""
if [[ "${1:-}" == "--check" ]]; then DRY_RUN=1; shift; fi

FAMILIES=("$@")
if [[ ${#FAMILIES[@]} -eq 0 ]]; then
  FAMILIES=(mosfet diode capacitor resistor controller igbt bjt varistor analog timing connector magnetic)
fi

# 1. Fabrication guard — fail closed.
#    It must read the MASTER (a stripped copy hides the descriptions it needs, ABT #1631), and the
#    magnetics come from their own directory (same default as build-kelvin-shards.sh).
[[ -f "$FAB_GUARD" ]] || { echo "REFUSING: fabrication guard missing at $FAB_GUARD" >&2; exit 1; }
STRIP="$HERE/scripts/strip-public-fields.py"
python3 "$STRIP" --check-master "$TAS_DATA/mosfets.ndjson" "$MAGNETICS_DATA/magnetics.ndjson"
python3 "$FAB_GUARD" --data "$TAS_DATA" || { echo "REFUSING to deploy fabricated parts." >&2; exit 1; }
if [[ "$(realpath "$MAGNETICS_DATA")" != "$(realpath "$TAS_DATA")" ]]; then
  python3 "$FAB_GUARD" --data "$MAGNETICS_DATA" || { echo "REFUSING to deploy fabricated parts." >&2; exit 1; }
fi

# 1b. What ships must be the public strip: no vendor description, no named source, at any depth.
PUBLIC_FILES=()
for family in "${FAMILIES[@]}"; do PUBLIC_FILES+=("$(realpath "$SRC/$family.ndjson")"); done
python3 "$STRIP" --verify "${PUBLIC_FILES[@]}"

# 2. Local set must be self-consistent: every shard's manifest.sourceSize must equal
#    the NDJSON it will ship next to, or the client's version guard will reject reads.
python3 - "$SRC" "${FAMILIES[@]}" <<'PY'
import json, os, sys
src, families = sys.argv[1], sys.argv[2:]
manifest = json.load(open(os.path.join(src, "manifest.json")))
bad = []
for family in families:
    entry = manifest["families"].get(family)
    if entry is None:
        bad.append(f"{family}: absent from manifest.json"); continue
    ndjson = os.path.realpath(os.path.join(src, f"{family}.ndjson"))
    if not os.path.exists(ndjson):
        bad.append(f"{family}: {ndjson} missing"); continue
    size = os.path.getsize(ndjson)
    if size != entry["sourceSize"]:
        bad.append(f"{family}: ndjson {size} B != manifest sourceSize {entry['sourceSize']} B "
                   "(rebuild shards — they were indexed against a different catalogue)")
    # v23: a family with curves ships its curve shard with the base; the engine refuses a
    # curve shard of another build, so the pair must be the one the manifest names.
    curves = entry.get("curves")
    if curves:
        cp = os.path.join(src, curves["shard"])
        if not os.path.exists(cp):
            bad.append(f"{family}: curve shard {cp} missing")
        elif os.path.getsize(cp) != curves["size"]:
            bad.append(f"{family}: curve shard {os.path.getsize(cp)} B != manifest curves.size "
                       f"{curves['size']} B (rebuild shards)")
if bad:
    sys.exit("REFUSING to deploy:\n  " + "\n  ".join(bad))
print(f"local set consistent for: {', '.join(families)}")
PY

# 2b. Families NOT being sent. On 2026-09-07 a `deploy-kelvin-data.sh resistor` shipped the
#     whole local manifest, which described local magnetic and capacitor NDJSONs that had never
#     been uploaded; every record drawer on those families then died on the client's version
#     guard (fetchRecord compares Content-Range total against manifest.sourceSize). Since
#     ABT #3510 the published manifest is the LIVE manifest with only the families actually
#     swapped replaced (step 3+4), so a family not sent keeps exactly the entry prod already
#     serves it with; the step-3+4 final check proves it. The old guard here (local entry must
#     match prod for every family not sent) would only refuse partial deploys now.

# 2b. SHARD FORMAT LOCKSTEP. /cache/kelvin is read by TWO independently deployed engines —
#     kelvin.openconverters.com's kelvin.js and kirchhoff.openconverters.com's, which embeds
#     its own copy of the same C++ via deps/Kelvin. The shard header carries a format version
#     and the reader demands an EXACT match, throwing "unsupported shard format version"
#     rather than degrading. So a format bump cannot be deployed one artifact at a time: ship
#     new shards to old engines and both sites break; ship a new engine against live old
#     shards and that site breaks. There is no safe order, only a coordinated swap.
#
#     This is not hypothetical. On 2026-08-14 Kelvin's engine had been on v11 for two days
#     while Kirchhoff's embedded copy was still v10 and prod served v10 shards — a live
#     mismatch waiting for whoever deployed next. Nothing in this script noticed, because it
#     only ever checked the data against itself.
#
#     So: refuse unless the shards being shipped, this checkout's engine, and Kirchhoff's
#     embedded engine all agree — and refuse again if that version differs from what is
#     LIVE, because that is the coordinated-swap case and it needs a human who knows both
#     SPAs are going out with it.
KELVIN_SRC_INDEX="$HERE/../src/Index.cpp"
KIRCHHOFF_INDEX="${KIRCHHOFF_DIR:-$HERE/../../Kirchhoff}/deps/Kelvin/src/Index.cpp"
#
#     2026-11-24: magnetic.kidx + magnetic.curves.kidx were rebuilt with a STALE kelvin-index
#     binary (format v24) and copied to prod by hand, under v25 engines. Magnetics was broken
#     on both sites and in the MCP for three days (ABT #2592). So, on top of the above:
#       - every live shard is read (base AND curves), not just the first one listed;
#       - curve shards being shipped are checked too;
#       - shipping a format OLDER than what is live is refused with no override;
#       - the engine version this checkout claims must not be behind origin/main.
LIVE_VERS="$($SSH "$HOST" "for f in $REMOTE/*.kidx; do printf '%s ' \"\$(basename \"\$f\")\"; \
  od -An -tu4 -j8 -N4 \"\$f\" | tr -d ' '; done" 2>/dev/null || true)"
[[ -n "$LIVE_VERS" ]] || { echo "REFUSING: could not read the live shard formats on $HOST" >&2; exit 1; }
MAIN_INDEX_VER="$(git -C "$HERE/.." fetch -q origin main 2>/dev/null; \
  git -C "$HERE/.." show origin/main:src/Index.cpp 2>/dev/null \
  | sed -n 's/.*kFormatVersion *= *\([0-9]*\).*/\1/p' | head -1)"
[[ -n "$MAIN_INDEX_VER" ]] || { echo "REFUSING: could not read kFormatVersion on origin/main" >&2; exit 1; }
python3 - "$SRC" "$KELVIN_SRC_INDEX" "$KIRCHHOFF_INDEX" "$LIVE_VERS" "$MAIN_INDEX_VER" \
         "${KELVIN_FORMAT_BUMP:-}" "${FAMILIES[@]}" <<'PY'
import json, os, re, struct, sys
src, kelvin_index, kirchhoff_index, live_list, main_v, acknowledged, families = (
    sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4], int(sys.argv[5]), sys.argv[6],
    sys.argv[7:])
tok = live_list.split()
live_by_file = {tok[i]: int(tok[i + 1]) for i in range(0, len(tok) - 1, 2)}
live_set = set(live_by_file.values())
if len(live_set) != 1:
    # Prod is already mixed: say which files, so the odd one out is rebuilt, not shipped around.
    sys.exit("REFUSING to deploy: the LIVE shards are not one format — "
             + ", ".join(f"{k}=v{v}" for k, v in sorted(live_by_file.items()))
             + ". Repair prod first (rebuild the odd shard with the current kelvin-index).")
live = str(live_set.pop())

def engine_version(path, label):
    if not os.path.exists(path):
        sys.exit(f"REFUSING to deploy: cannot read {label}'s shard format from {path}. "
                 "Both engines must be verifiable before shards move; set KIRCHHOFF_DIR "
                 "if that checkout lives elsewhere.")
    m = re.search(r'kFormatVersion\s*=\s*(\d+)', open(path).read())
    if not m:
        sys.exit(f"REFUSING to deploy: no kFormatVersion in {path} ({label}).")
    return int(m.group(1))

shard = {}
manifest = json.load(open(os.path.join(src, "manifest.json")))["families"]
for family in families:
    names = [f"{family}.kidx"]
    curves = manifest.get(family, {}).get("curves")
    if curves:
        names.append(curves["shard"])
    for name in names:
        with open(os.path.join(src, name), "rb") as fh:
            head = fh.read(12)
        shard[name] = struct.unpack("<I", head[8:12])[0]
versions = set(shard.values())
if len(versions) != 1:
    sys.exit("REFUSING to deploy: the shards being shipped are not one format — "
             + ", ".join(f"{k}=v{v}" for k, v in sorted(shard.items())))
ship = versions.pop()

kelvin_v = engine_version(kelvin_index, "kelvin.openconverters.com")
kirch_v = engine_version(kirchhoff_index, "kirchhoff.openconverters.com")
if not (ship == kelvin_v == kirch_v):
    sys.exit(f"REFUSING to deploy: shard format v{ship} but Kelvin's engine reads v{kelvin_v} "
             f"and Kirchhoff's embedded engine reads v{kirch_v}. Both sites read these files "
             "and the reader is an exact-match check. Advance the lagging engine "
             "(Kirchhoff: deps/Kelvin submodule) and rebuild before shipping data.")

if kelvin_v < main_v:
    sys.exit(f"REFUSING to deploy: this checkout's engine reads v{kelvin_v} but origin/main is "
             f"v{main_v}. The checkout (and so its kelvin-index) is stale; update it and rebuild.")
if ship < int(live):
    sys.exit(f"REFUSING to deploy: these shards are v{ship}, OLDER than the live v{live}. "
             "Every live engine would reject them. They were built by a stale kelvin-index: "
             "rebuild it from origin/main, then rebuild the shards. (No override exists.)")
if int(live) != ship and not acknowledged:
    sys.exit(
        f"REFUSING to deploy: this is a FORMAT BUMP — live shards are v{live}, these are "
        f"v{ship}. Whichever artifact lands first, the other site is broken until its engine "
        "follows, so the SPAs must go out with the data rather than after it. Deploy both "
        "engines in the same window, then re-run with KELVIN_FORMAT_BUMP=1 to acknowledge.")
print(f"shard format lockstep ok: shards v{ship}, both engines v{ship}, live v{live}")
PY
if [[ -n "${KELVIN_FORMAT_BUMP:-}" ]]; then
  echo "KELVIN_FORMAT_BUMP set — proceeding with a coordinated format swap."
fi

if [[ -n "$DRY_RUN" ]]; then
  echo "--check: guards passed, nothing staged or deployed."
  exit 0
fi

# 3. PLAN (read-only on the box). Per family: which files differ from live (sha256; a file
#    byte-identical to live is not shipped, so an extractor-only release re-ships shards, not the
#    multi-GB catalogue NDJSON) and how much space staging needs.
#
#    ORDER OF A DATA DEPLOY (ABT #3687; r51 2026-12-20 gave the public MCP ~30 minutes of errors):
#      A. before the window, kelvin-mcp-public still serving the OLD data untouched:
#           build the part index (sitemaps + parts-*.idx) from the NEW data, upload it to
#           <sitemaps>.new, stage every changed file (+ .gz sidecars + one manifest per step)
#           in a staging dir ON THE SAME FILESYSTEM as /cache/kelvin.
#      B. the window (this is the only downtime; its length is printed):
#           stop the health timer (it restarts a dead public MCP within a minute), stop the MCPs,
#           rename the staged files over the live ones, relink the engines' index dirs to the new
#           shards, activate the part index, run KELVIN_WINDOW_HOOK (a release stages its engine
#           files here), prove the part index matches the data, start the MCPs, wait for /health.
#      C. after the window: pre-warm, check what browsers receive, sample the part pages live, in
#         that order. "Busy, retry" answers (503 with Retry-After) are asked again a bounded number
#         of times; any other failure stops the script at once or after the sample, and then the
#         new data is live while the site deploys that follow a release have not run (ABT #4094).
#    Why the MCP must be OFF during the swap and not merely restarted afterwards: its engines hold
#    the OLD shards (hard links in KELVIN_INDEX_DIR) and re-check them against the NDJSON path on
#    every open. Once the path holds the new file the check fails ("the index does not match its
#    source") and the engine rebuilds the shard in-process under its MemoryMax (3G then): 112 errors and two
#    OOM kills in r51. And the part index must change in the same window as the data, or every part
#    page answers 503 PartIndexError until it is shipped (848 x 503 in r51).
#
#    Space: staging holds ALL changed files at once now (the swap must be renames only), so the
#    plan refuses unless the changed bytes (+ about half again for the .gz of each shard) plus a
#    1 GB margin fit. If /cache is too small, deploy the families in groups (a second group is
#    refused while live is mixed-format, so a FORMAT BUMP needs the space in one go) -- free
#    space, do not shrink the guard.
MARGIN_KB=$((1024 * 1024))
WINDOW_SERVICES="${KELVIN_WINDOW_SERVICES:-kelvin-mcp-public moebius-kelvin}"
INDEX_DIRS="${KELVIN_INDEX_DIRS:-/cache/kelvin-mcp-public/index /cache/moebius-kelvin-index}"
REMOTE_TAS_DIR="${KELVIN_REMOTE_TAS_DIR:-/cache/kelvin-tas}"   # the engines' KELVIN_TAS_DATA_DIR
REMOTE_MCP_DIR="${KELVIN_REMOTE_MCP_DIR:-/cache/kelvin-mcp-public/mcp}"
REMOTE_PY="${KELVIN_REMOTE_PY:-/cache/moebius/venv/bin/python}"
HEALTH_URL="${KELVIN_HEALTH_URL:-http://127.0.0.1:8412/health}"
SITEMAP_OUT="$HERE/.sitemaps"
MERGED="$(mktemp -d)"
WINDOW_OPEN=""
on_exit() {
  local rc=$?
  rm -rf "$MERGED"
  if [[ $rc -ne 0 && -n "$WINDOW_OPEN" ]]; then
    {
      echo
      echo "!!! The deploy failed INSIDE the window. The MCPs (${WINDOW_SERVICES}) and"
      echo "!!! kelvin-mcp-health.timer are STOPPED on purpose: starting them with data and part"
      echo "!!! index out of step is exactly the failure this order exists to prevent."
      echo "!!! Inspect $REMOTE and the staging dir $STAGE, fix, then on the box:"
      echo "!!!   systemctl start ${WINDOW_SERVICES}; systemctl start kelvin-mcp-health.timer"
    } >&2
  fi
}
trap on_exit EXIT

$SSH "$HOST" "cat '$REMOTE/manifest.json'" > "$MERGED/manifest.live.json" \
  || { echo "REFUSING: could not read the live manifest" >&2; exit 1; }
declare -A PLAN_SHIP
TOTAL_NEED_KB=0
STEP=0
DONE=()
for family in "${FAMILIES[@]}"; do
  CAND=("$family.kidx" "$family.ndjson")
  # v23: the family's curve shard.
  [[ -f "$SRC/$family.curves.kidx" ]] && CAND+=("$family.curves.kidx")
  REMOTE_SUMS="$($SSH "$HOST" "cd '$REMOTE' && for f in ${CAND[*]}; do \
    [ -f \"\$f\" ] && sha256sum \"\$f\" || echo \"absent  \$f\"; done")"
  SHIP=()
  for f in "${CAND[@]}"; do
    l="$(sha256sum "$(realpath "$SRC/$f")" | cut -d' ' -f1)"
    r="$(awk -v f="$f" '$2==f{print $1}' <<<"$REMOTE_SUMS")"
    if [[ "$l" == "$r" ]]; then echo "  $f: identical to live, not shipped"; continue; fi
    SHIP+=("$f")
    kb=$(du -kL "$SRC/$f" | cut -f1)
    TOTAL_NEED_KB=$((TOTAL_NEED_KB + kb))
    [[ "$f" == *.ndjson ]] || TOTAL_NEED_KB=$((TOTAL_NEED_KB + kb / 2))   # its .gz sidecar
  done
  PLAN_SHIP[$family]="${SHIP[*]:-}"
  DONE+=("$family")
  STEP=$((STEP + 1))
  # The manifest for step N: live entries, with every family swapped up to N replaced. It moves
  # WITH its shards, so at every moment the manifest describes exactly the files prod serves.
  python3 - "$SRC/manifest.json" "$MERGED/manifest.live.json" "$MERGED/manifest.$STEP.json" "${DONE[@]}" <<'MERGE'
import json, sys
local = json.load(open(sys.argv[1]))
merged = json.load(open(sys.argv[2]))
for fam in sys.argv[4:]:
    merged["families"][fam] = local["families"][fam]
merged["formatVersion"] = local["formatVersion"]
# The MCP servers fingerprint the catalogue with the manifest's exact BYTES (server.py
# _data_version), and the sitemaps are built against the local file. So once the merged content
# equals the local manifest, publish the local bytes verbatim; before that, write the builder's
# format (indent=2 + newline). On 2026-12-10 an indent=1 merge made every part page and the
# sitemap answer 503 "built from a different catalogue" although the content was identical.
if merged == local:
    open(sys.argv[3], "w").write(open(sys.argv[1]).read())
else:
    open(sys.argv[3], "w").write(json.dumps(merged, indent=2) + "\n")
MERGE
done
python3 - "$SRC/manifest.json" "$MERGED/manifest.$STEP.json" "${FAMILIES[@]}" <<'FINAL'
import json, sys
local = json.load(open(sys.argv[1]))["families"]
merged = json.load(open(sys.argv[2]))["families"]
bad = [f for f in sys.argv[3:] if merged.get(f) != local[f]]
if bad:
    sys.exit("published manifest differs from the local one for: " + ", ".join(bad))
print("published manifest will carry the local entry for every deployed family")
FINAL
FREE_KB="$($SSH "$HOST" "df -k --output=avail '$REMOTE' | tail -1" | tr -d ' ')"
if (( FREE_KB < TOTAL_NEED_KB + MARGIN_KB )); then
  echo "REFUSING: staging needs $((TOTAL_NEED_KB / 1024)) MB but $REMOTE has $((FREE_KB / 1024)) MB" \
       "free (1 GB margin kept). Free space on the box, or deploy fewer families per run." >&2
  exit 1
fi
echo "plan: $((TOTAL_NEED_KB / 1024)) MB to stage, $((FREE_KB / 1024)) MB free on $REMOTE"

# 3b. The part index is built from the LOCAL data set and must describe what the box will serve
#     after the swap. Its data version hashes the NDJSON file sizes and the manifest bytes, so it
#     matches only if (a) the manifest the deploy ends on is the local manifest byte for byte
#     (checked above for the deployed families; the whole file here) and (b) every family NOT
#     being shipped has the size prod already has. Refuse BEFORE building if it cannot match.
if [[ -z "${SKIP_SITEMAPS:-}" ]]; then
  REMOTE_SIZES="$($SSH "$HOST" "stat -L -c '%n %s' '$REMOTE'/*.ndjson")"
  python3 - "$SRC" "$MERGED/manifest.$STEP.json" "$REMOTE_SIZES" "${FAMILIES[@]}" <<'VERSION'
import json, os, sys
src, final, sizes, shipped = sys.argv[1], sys.argv[2], sys.argv[3], set(sys.argv[4:])
if open(final, "rb").read() != open(os.path.join(src, "manifest.json"), "rb").read():
    sys.exit("REFUSING: after this deploy the box's manifest would differ from the local one "
             "(families not being shipped are at another version). The part index is built from "
             "the local data and the server refuses one built from other data: deploy every "
             "family whose live entry differs from the local manifest, or SKIP_SITEMAPS=1 and "
             "ship the part index yourself once the data is complete.")
remote = {os.path.basename(l.rsplit(" ", 1)[0]): int(l.rsplit(" ", 1)[1]) for l in sizes.splitlines()}
bad = []
for family in json.load(open(os.path.join(src, "manifest.json")))["families"]:
    if family in shipped:
        continue
    local = os.path.getsize(os.path.realpath(os.path.join(src, f"{family}.ndjson")))
    if remote.get(f"{family}.ndjson") != local:
        bad.append(f"{family}.ndjson: box {remote.get(f'{family}.ndjson')} B, local {local} B")
if bad:
    sys.exit("REFUSING: families not being shipped differ from the local data, so the part index "
             "built from it could never match what the box serves:\n  " + "\n  ".join(bad))
print("part index will match the data the box serves after the swap")
VERSION
fi

# A. BEFORE THE WINDOW ---------------------------------------------------------------------------
if [[ -z "${SKIP_SITEMAPS:-}" ]]; then
  "$HERE/scripts/build-sitemaps.sh" "$SRC" "$SITEMAP_OUT"
  "$HERE/scripts/ship-sitemaps.sh" --upload "$SITEMAP_OUT"
else
  echo "WARNING: SKIP_SITEMAPS set -- the part index is NOT built or shipped. Part pages answer" \
       "503 until ship-sitemaps.sh runs against the new data." >&2
fi
STAGED=()
for family in "${FAMILIES[@]}"; do
  [[ -n "${PLAN_SHIP[$family]}" ]] && STAGED+=(${PLAN_SHIP[$family]})
done
echo "staging ${#STAGED[@]} file(s) + $STEP manifest step(s) -> $STAGE"
if (( ${#STAGED[@]} > 0 )); then
  (cd "$SRC" && rsync -az --copy-links -e "$SSH" "${STAGED[@]}" \
    "$HOST:$STAGE/" --rsync-path="mkdir -p $STAGE && rsync")
fi
(cd "$MERGED" && rsync -az -e "$SSH" manifest.[0-9]*.json "$HOST:$STAGE/" \
  --rsync-path="mkdir -p $STAGE && rsync")
# STALE .gz SIDECARS (header note 2): every shipped non-NDJSON file and every manifest step gets
# its sidecar made HERE, so the window only renames. NDJSON is Range-served, never gzip_static.
$SSH "$HOST" "set -e; cd '$STAGE'
  for f in ${STAGED[*]:-} manifest.[0-9]*.json; do
    case \"\$f\" in *.ndjson) continue;; esac
    nice -n 10 gzip -kf9 \"\$f\"
  done
  chown alf:sudo * 2>/dev/null || true"

# B. THE WINDOW ----------------------------------------------------------------------------------
# The shard cache key is FNV-1a 64 of the engines' data dir (KelvinApi.cpp Engine::shard_path); the
# relink must name the index files exactly as the engines will look for them.
KEY="$(python3 -c "
import sys
h = 1469598103934665603
for c in sys.argv[1].encode(): h = ((h ^ c) * 1099511628211) % (1 << 64)
print('%016x' % h)" "$REMOTE_TAS_DIR")"
SWAP="set -e; cd '$STAGE'"$'\n'
STEP=0
for family in "${FAMILIES[@]}"; do
  STEP=$((STEP + 1))
  for f in ${PLAN_SHIP[$family]}; do
    SWAP+="mv -f '$f' '$REMOTE/$f'"$'\n'
    [[ "$f" == *.ndjson ]] || SWAP+="mv -f '$f.gz' '$REMOTE/$f.gz'"$'\n'
  done
  SWAP+="mv -f manifest.$STEP.json '$REMOTE/manifest.json'; mv -f manifest.$STEP.json.gz '$REMOTE/manifest.json.gz'"$'\n'
done
SWAP+="cd /; rm -rf '$STAGE'"$'\n'
RELINK="set -e; cd '$REMOTE'
  for f in *.kidx; do fam=\${f%%.*}; rest=\${f#*.}
    for d in $INDEX_DIRS; do
      ln -f '$REMOTE'/\$f \$d/\$fam-$KEY.\$rest
      [ \"\$(stat -c %i \$f)\" = \"\$(stat -c %i \$d/\$fam-$KEY.\$rest)\" ] || { echo \"relink failed \$d \$f\" >&2; exit 1; }
    done
  done"

echo "=== WINDOW OPEN: stopping ${WINDOW_SERVICES} ==="
T0=$(date +%s.%N)
WINDOW_OPEN=1
# The health timer restarts a public MCP that stops answering (kelvin-mcp-health.sh): without
# stopping it first, it would bring the service back on the OLD shards inside the window.
$SSH "$HOST" "systemctl stop kelvin-mcp-health.timer kelvin-mcp-health.service; systemctl stop ${WINDOW_SERVICES}
  for s in ${WINDOW_SERVICES}; do [ \"\$(systemctl is-active \$s)\" != active ] || { echo \"\$s still active\" >&2; exit 1; }; done"
$SSH "$HOST" "$SWAP"
echo "  data swapped"
$SSH "$HOST" "$RELINK"
echo "  index dirs relinked (key $KEY)"
if [[ -z "${SKIP_SITEMAPS:-}" ]]; then "$HERE/scripts/ship-sitemaps.sh" --activate "$SITEMAP_OUT"; fi
if [[ -n "${KELVIN_WINDOW_HOOK:-}" ]]; then
  echo "  window hook: $KELVIN_WINDOW_HOOK"
  KELVIN_WINDOW_SERVICES="$WINDOW_SERVICES" bash -c "$KELVIN_WINDOW_HOOK"
fi
if [[ -z "${SKIP_SITEMAPS:-}" ]]; then
  # Never start the MCP with a part index built from other data: ask the box's own server code
  # (the very function the part pages compare against) and compare with the index's version.
  BUILT_VER="$(python3 -c "import json,sys;print(json.load(open(sys.argv[1]))['dataVersion'])" "$SITEMAP_OUT/build.json")"
  BOX_VER="$($SSH "$HOST" "cd '$REMOTE_MCP_DIR' && KELVIN_TAS_DATA_DIR='$REMOTE_TAS_DIR' KELVIN_SHARD_DIR='$REMOTE' \
    '$REMOTE_PY' -W ignore -c 'import server; print(server._data_version())' 2>/dev/null | tail -1")"
  [[ "$BOX_VER" == "$BUILT_VER" ]] \
    || { echo "REFUSING TO START: the part index is version $BUILT_VER, the data on the box is $BOX_VER" >&2; exit 1; }
  echo "  part index matches the data (version $BUILT_VER)"
fi
$SSH "$HOST" "systemctl start ${WINDOW_SERVICES}; systemctl start kelvin-mcp-health.timer
  for i in \$(seq 1 120); do curl -fsS -m 5 -o /dev/null '$HEALTH_URL' && exit 0; sleep 1; done
  echo 'kelvin-mcp-public did not answer /health within 120 s' >&2; exit 1"
T1=$(date +%s.%N)
WINDOW_OPEN=""
# shellcheck disable=SC2086  # a space-separated list of units
require_active $WINDOW_SERVICES || { echo "a service is not active after the window" >&2; exit 1; }
DOWN="$(python3 -c "print(f'{$T1 - $T0:.0f}')")"
echo "=== WINDOW CLOSED: MCP DOWNTIME ${DOWN} s (systemctl stop -> /health 200) ==="

# C. AFTER THE WINDOW ----------------------------------------------------------------------------
# Pre-warm: each new shard's first load streams its NDJSON through a hash (~90 s capacitor/
# resistor). Slow, not wrong, and only for the first call of a family.
if [[ -z "${SKIP_PREWARM:-}" ]]; then "$HERE/scripts/prewarm-mcp.sh" "${FAMILIES[@]}"; fi

# 5. Verify what browsers actually receive (--compressed => the .gz path).
echo "verifying live…"
for base in https://kelvin.openconverters.com https://kirchhoff.openconverters.com; do
  curl -sf --compressed "$base/kelvin/manifest.json" -o /tmp/kelvin-live-manifest.$$ || {
    echo "  $base: manifest not reachable" >&2; exit 1; }
  python3 - "$SRC/manifest.json" /tmp/kelvin-live-manifest.$$ "$base" "${FAMILIES[@]}" <<'PY'
import json, sys
local = json.load(open(sys.argv[1]))["families"]
live = json.load(open(sys.argv[2]))["families"]
base, families = sys.argv[3], sys.argv[4:]
bad = [f"{f}: live buildId {live.get(f,{}).get('buildId')} != local {local[f]['buildId']}"
       for f in families if live.get(f, {}).get("buildId") != local[f]["buildId"]]
if bad:
    sys.exit(f"STALE at {base} (a .gz sidecar is almost certainly the cause):\n  " + "\n  ".join(bad))
print(f"  {base}: serving the deployed buildIds")
PY
  rm -f /tmp/kelvin-live-manifest.$$
done
# 6. The part index went live inside the window; prove it serves real part pages. It runs after the
# pre-warm, and waits out a busy server (see ship-sitemaps.sh). (SKIP_SITEMAPS=1
# leaves the part index alone: it then goes stale and the service answers 503 for part pages
# built from a different catalogue until ship-sitemaps.sh is run.)
if [[ -z "${SKIP_SITEMAPS:-}" ]]; then "$HERE/scripts/ship-sitemaps.sh" --verify "$SITEMAP_OUT"; fi
# 7. The public /quality page, from the latest metrics run (refuses a stale run).
if [[ -z "${SKIP_QUALITY:-}" ]]; then "$HERE/scripts/ship-quality.sh"; fi
echo "Kelvin data deploy verified. MCP downtime was ${DOWN} s."
