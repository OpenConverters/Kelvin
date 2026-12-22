#!/usr/bin/env bash
# Build the per-family index shards + manifest the Kelvin site serves from public/kelvin/.
# Build artifacts (gitignored); regenerate whenever the TAS DB changes.
#
#   KELVIN_INDEX=/path/to/Kelvin/build/kelvin-index \
#   TAS_DATA=/path/to/TAS/data \
#   MAGNETICS_DATA=/path/to/dir-with-magnetics.ndjson \
#   web/scripts/build-kelvin-shards.sh
set -euo pipefail

HERE="$(cd "$(dirname "$0")/.." && pwd)"                       # web/
KELVIN_INDEX="${KELVIN_INDEX:-$HERE/../build/kelvin-index}"
TAS_DATA="${TAS_DATA:-/home/alf/PSMA/TAS/data}"
MAGNETICS_DATA="${MAGNETICS_DATA:-/home/alf/OpenConverters/Heaviside/TAS/data}"
OUT="$HERE/public/kelvin"

if [[ ! -x "$KELVIN_INDEX" ]]; then
  echo "kelvin-index not found at $KELVIN_INDEX — build Kelvin (ninja -C build) or set KELVIN_INDEX" >&2
  exit 1
fi

# SOURCES: every family is required. A missing master used to be a WARN, after which the loop below
# indexed whatever an earlier build had left in PUBLIC_DATA and shipped it as current.
STRIP="$HERE/scripts/strip-public-fields.py"
[[ -f "$STRIP" ]] || { echo "REFUSING: $STRIP missing — cannot build the public data set" >&2; exit 1; }
CATALOGUES=(mosfets diodes capacitors resistors controllers igbts bjts varistors analog_ics timing_devices connectors)
MASTERS=()
for src_name in "${CATALOGUES[@]}"; do MASTERS+=("$TAS_DATA/${src_name}.ndjson"); done
MASTERS+=("$MAGNETICS_DATA/magnetics.ndjson")
# A stripped copy as input makes the fabrication guard flag real parts (it reads the descriptions,
# ABT #1631) and would ship data nobody can trace. Refuse it, and any missing file, before the guard.
python3 "$STRIP" --check-master "${MASTERS[@]}"

# GUARD: refuse to index a catalogue containing fabricated (script-synthesized) parts.
# A user found 177 invented Würth/Coilcraft/TDK magnetics on the live site in July 2026 —
# they had been indexed and shipped because nothing stood between the data and the shard.
# This is that something. Never make it non-fatal; a fabricated part must not be indexable.
FAB_GUARD="${FAB_GUARD:-$(dirname "$TAS_DATA")/scripts/check_no_fabricated_parts.py}"
if [[ -f "$FAB_GUARD" ]]; then
  echo "checking catalogues for fabricated parts…"
  python3 "$FAB_GUARD" --data "$TAS_DATA" || {
    echo "REFUSING to build shards: fabricated parts in $TAS_DATA (see above)." >&2; exit 1; }
  if [[ "$MAGNETICS_DATA" != "$TAS_DATA" ]]; then
    python3 "$FAB_GUARD" --data "$MAGNETICS_DATA" || {
      echo "REFUSING to build shards: fabricated parts in $MAGNETICS_DATA (see above)." >&2; exit 1; }
  fi
else
  echo "REFUSING to build shards: fabrication guard not found at $FAB_GUARD" >&2
  exit 1
fi

mkdir -p "$OUT"

# PUBLIC STRIP (ABT #456, 2026-08-01): the served data set is a REDACTED variant of
# the master catalogs — verbatim vendor descriptions and named source endpoints
# (provenance sourceName/sourceUrl) are removed by strip-public-fields.py; the
# coarse provenance kind and all parametric facts stay. The master TAS data keeps
# full attribution. NEVER index or symlink the raw TAS files here again: shipping
# 377k vendor marketing strings as one downloadable file is a takedown-class
# exposure, and this build step is what stands between the master and the site.
PUBLIC_DATA="${PUBLIC_DATA:-$HOME/kelvin-public-data}"
mkdir -p "$PUBLIC_DATA"
for a in "$TAS_DATA" "$MAGNETICS_DATA"; do
  [[ "$(realpath "$a")" != "$(realpath "$PUBLIC_DATA")" ]] || {
    echo "REFUSING: PUBLIC_DATA is the master directory $a — the strip would overwrite it" >&2; exit 1; }
done
PUBLIC_FILES=()
for src in "${MASTERS[@]}"; do
  dst="$PUBLIC_DATA/$(basename "$src")"
  python3 "$STRIP" "$src" "$dst"
  PUBLIC_FILES+=("$dst")
done

# Post-strip guard, BEFORE anything is indexed: the about-to-be-served set must contain no verbatim
# description and no named source endpoint at any depth. It walks the records (the old guard only
# looked for sourceName / sourceUrl and reported "clean" over 34,145 descriptions, ABT #3943).
python3 "$STRIP" --verify "${PUBLIC_FILES[@]}"

# twelve families, ALL indexed from the stripped public copies (byte offsets in the
# shards must match the file that will be served, never the master)
for fam in mosfet diode capacitor resistor controller igbt bjt varistor analog timing connector magnetic; do
  "$KELVIN_INDEX" --data "$PUBLIC_DATA" --out "$OUT" --family "$fam"
done

# Host each catalog's NDJSON next to its shard so the drawer can Range-fetch ONE
# record (bytes=srcOffset-…) on open. Symlinks keep dev disk ~0; the prod deploy
# rsync -L resolves them into real files. Bytes MUST stay identical to what the
# shard was indexed from (manifest.sourceSize guards this at fetch time).
for fam in mosfet diode capacitor resistor controller igbt bjt varistor; do
  ln -sfn "$PUBLIC_DATA/${fam}s.ndjson" "$OUT/${fam}.ndjson"
done
ln -sfn "$PUBLIC_DATA/magnetics.ndjson" "$OUT/magnetic.ndjson"
ln -sfn "$PUBLIC_DATA/analog_ics.ndjson" "$OUT/analog.ndjson"
ln -sfn "$PUBLIC_DATA/timing_devices.ndjson" "$OUT/timing.ndjson"
ln -sfn "$PUBLIC_DATA/connectors.ndjson" "$OUT/connector.ndjson"

# v23: every family the manifest says has curves must have its curve shard beside the base.
python3 - "$OUT" <<'PY'
import json, os, sys
out = sys.argv[1]
m = json.load(open(os.path.join(out, "manifest.json")))["families"]
bad = []
for fam, e in sorted(m.items()):
    c = e.get("curves")
    line = f"  {fam:<11} base {e.get('shardSize', 0)/1e6:8.1f} MB"
    if c:
        p = os.path.join(out, c["shard"])
        if not os.path.exists(p) or os.path.getsize(p) != c["size"]:
            bad.append(f"{fam}: curve shard {p} missing or not the size the manifest names")
        line += f"   curves {c['size']/1e6:8.1f} MB"
    print(line)
if bad:
    sys.exit("REFUSING: " + "; ".join(bad))
PY

# STALE-BINARY GUARD (ABT #2592): on 2026-11-24 a kelvin-index left over from before the
# v25 bump wrote v24 magnetic shards from a v25 checkout, and they went live. Every shard
# (base and curves) must carry the format this checkout's src/Index.cpp declares.
python3 - "$OUT" "$HERE/../src/Index.cpp" <<'PY'
import json, os, re, struct, sys
out, index_cpp = sys.argv[1], sys.argv[2]
want = int(re.search(r'kFormatVersion\s*=\s*(\d+)', open(index_cpp).read()).group(1))
fams = json.load(open(os.path.join(out, "manifest.json")))["families"]
names = [e["shard"] for e in fams.values()] + [e["curves"]["shard"] for e in fams.values() if e.get("curves")]
bad = []
for p in sorted(os.path.join(out, n) for n in names):
    with open(p, "rb") as fh:
        v = struct.unpack("<I", fh.read(12)[8:12])[0]
    if v != want:
        bad.append(f"{os.path.basename(p)} is v{v}")
if bad:
    sys.exit(f"REFUSING: src/Index.cpp declares shard format v{want} but " + ", ".join(bad)
             + f". $KELVIN_INDEX is stale: rebuild it (ninja -C build kelvin-index) and rerun.")
print(f"shard format guard: every shard is v{want}")
PY

echo "Kelvin shards + NDJSON written to $OUT"
ls -la "$OUT"
