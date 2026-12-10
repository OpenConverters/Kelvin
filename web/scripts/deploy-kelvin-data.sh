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
# The shard, its NDJSON and the manifest MUST move together — manifest.sourceSize is
# what the client checks before trusting a byte offset — so they are staged and then
# swapped, never rsynced piecemeal into the live directory.
set -euo pipefail

HERE="$(cd "$(dirname "$0")/.." && pwd)"          # web/
SRC="$HERE/public/kelvin"
HOST=root@51.15.253.66
SSH="ssh -i $HOME/.ssh/om_scaleway -o StrictHostKeyChecking=no"
REMOTE=/cache/kelvin
STAGE="$REMOTE/.staging-$$"
TAS_DATA="${TAS_DATA:-/home/alf/PSMA/TAS/data}"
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
[[ -f "$FAB_GUARD" ]] || { echo "REFUSING: fabrication guard missing at $FAB_GUARD" >&2; exit 1; }
python3 "$FAB_GUARD" --data "$TAS_DATA" || { echo "REFUSING to deploy fabricated parts." >&2; exit 1; }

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

# 3+4. Stage and swap ONE FAMILY AT A TIME (ABT #3510, Alf 2026-12-09).
#     Staging the whole set at once needed ~10 GB free on /cache, which /cache (74 GB, shared
#     with the nightly 2.3 GB OpenMagnetics DB dump and other services) no longer has. Per
#     family, the peak extra space is that family's changed files only.
#     - A file byte-identical to what is live (sha256) is not shipped: an extractor-only
#       release re-ships shards, not the multi-GB catalogue NDJSON.
#     - Free space is measured before every family and the family is refused unless its
#       changed bytes plus a 1 GB margin fit.
#     - The manifest still moves WITH its shards: each family's swap publishes the LIVE manifest
#       with only the families swapped so far replaced by the local entries, so at every
#       moment the manifest describes exactly the files prod serves. After the last family
#       it must equal the local manifest for every deployed family (checked).
#     (--copy-links: public/kelvin/*.ndjson are symlinks into the public-data checkout.)
MARGIN_KB=$((1024 * 1024))
MERGED="$(mktemp -d)"; trap 'rm -rf "$MERGED"' EXIT
$SSH "$HOST" "cat '$REMOTE/manifest.json'" > "$MERGED/manifest.json" \
  || { echo "REFUSING: could not read the live manifest" >&2; exit 1; }
DONE=()
for family in "${FAMILIES[@]}"; do
  CAND=("$family.kidx" "$family.ndjson")
  # v23: the family's curve shard (gzip sidecar regenerated below with the rest).
  [[ -f "$SRC/$family.curves.kidx" ]] && CAND+=("$family.curves.kidx")
  REMOTE_SUMS="$($SSH "$HOST" "cd '$REMOTE' && for f in ${CAND[*]}; do \
    [ -f \"\$f\" ] && sha256sum \"\$f\" || echo \"absent  \$f\"; done")"
  SHIP=(); NEED_KB=0
  for f in "${CAND[@]}"; do
    l="$(sha256sum "$(realpath "$SRC/$f")" | cut -d' ' -f1)"
    r="$(awk -v f="$f" '$2==f{print $1}' <<<"$REMOTE_SUMS")"
    if [[ "$l" == "$r" ]]; then echo "  $f: identical to live, not shipped"; continue; fi
    SHIP+=("$f")
    NEED_KB=$((NEED_KB + $(du -kL "$SRC/$f" | cut -f1)))
  done
  DONE+=("$family")
  # The manifest for this step: live entries, with every family swapped so far replaced.
  python3 - "$SRC/manifest.json" "$MERGED/manifest.json" "${DONE[@]}" <<'MERGE'
import json, sys
local = json.load(open(sys.argv[1]))
merged = json.load(open(sys.argv[2]))
for fam in sys.argv[3:]:
    merged["families"][fam] = local["families"][fam]
merged["formatVersion"] = local["formatVersion"]
# The MCP servers fingerprint the catalogue with the manifest's exact BYTES (server.py
# _data_version), and the sitemaps are built against the local file. So once the merged content
# equals the local manifest, publish the local bytes verbatim; before that, write the builder's
# format (indent=2 + newline). On 2026-12-10 an indent=1 merge made every part page and the
# sitemap answer 503 "built from a different catalogue" although the content was identical.
if merged == local:
    open(sys.argv[2], "w").write(open(sys.argv[1]).read())
else:
    open(sys.argv[2], "w").write(json.dumps(merged, indent=2) + "\n")
MERGE
  FREE_KB="$($SSH "$HOST" "df -k --output=avail '$REMOTE' | tail -1" | tr -d ' ')"
  if (( FREE_KB < NEED_KB + MARGIN_KB )); then
    echo "REFUSING $family: it ships $((NEED_KB / 1024)) MB but $REMOTE has $((FREE_KB / 1024)) MB" \
         "free (1 GB margin kept). Families already swapped: ${DONE[*]:0:${#DONE[@]}-1}" >&2
    exit 1
  fi
  echo "staging $family (${SHIP[*]:-manifest only}, $((NEED_KB / 1024)) MB; $((FREE_KB / 1024)) MB free) -> $STAGE"
  if (( ${#SHIP[@]} > 0 )); then
    (cd "$SRC" && rsync -az --copy-links -e "$SSH" "${SHIP[@]}" \
      "$HOST:$STAGE/" --rsync-path="mkdir -p $STAGE && rsync")
  fi
  rsync -az -e "$SSH" "$MERGED/manifest.json" "$HOST:$STAGE/manifest.json" \
    --rsync-path="mkdir -p $STAGE && rsync"
  # Swap: data files first, the manifest last; regenerate every shipped file's .gz sidecar
  # (see header note 2). NDJSON is Range-served, never gzip_static.
  $SSH "$HOST" "set -e
    cd '$STAGE'
    for f in ${SHIP[*]:-}; do mv -f \"\$f\" '$REMOTE'/\"\$f\"; done
    mv -f manifest.json '$REMOTE'/manifest.json
    cd '$REMOTE'
    for f in ${SHIP[*]:-} manifest.json; do
      case \"\$f\" in *.ndjson) continue;; esac
      gzip -kf9 \"\$f\"
    done
    chown alf:sudo ${SHIP[*]:-} manifest.json manifest.json.gz 2>/dev/null || true
    rmdir '$STAGE'"
  echo "  $family swapped in"
done
python3 - "$SRC/manifest.json" "$MERGED/manifest.json" "${FAMILIES[@]}" <<'FINAL'
import json, sys
local = json.load(open(sys.argv[1]))["families"]
merged = json.load(open(sys.argv[2]))["families"]
bad = [f for f in sys.argv[3:] if merged.get(f) != local[f]]
if bad:
    sys.exit("published manifest differs from the local one for: " + ", ".join(bad))
print("published manifest carries the local entry for every deployed family")
FINAL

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
# 6. Sitemaps for the per-part pages. Built from the data set just shipped (never the master
# TAS data) and proven live by ship-sitemaps.sh, which rolls back if the box refuses them or any
# sampled URL is not a part page. SKIP_SITEMAPS=1 to leave them alone (they then go stale: the
# service answers 503 for sitemaps built from a different catalogue until this is run).
if [[ -z "${SKIP_SITEMAPS:-}" ]]; then
  "$HERE/scripts/build-sitemaps.sh" "$SRC"
  "$HERE/scripts/ship-sitemaps.sh"
fi
# 7. The public /quality page, from the latest metrics run (refuses a stale run).
if [[ -z "${SKIP_QUALITY:-}" ]]; then "$HERE/scripts/ship-quality.sh"; fi
echo "Kelvin data deploy verified."
