# Kelvin

Deterministic parts librarian over the TAS component database — the shared, single-source
component selector for **Kirchhoff** (no-AI candidate list) and **Heaviside** (LLM chooser over
the same list). Given a schema `designRequirements` block, Kelvin returns a ranked, auditable
list of real candidate parts.

Sibling of [Kirchhoff](../Kirchhoff) and [Heaviside](../Heaviside). Design docs live in
`Kirchhoff/docs/KELVIN_PROPOSAL.md` (v2) and `Kirchhoff/docs/KELVIN_IMPLEMENTATION_PLAN.md`.

## What it is

- **One selection authority.** The deterministic filter/rank logic (ported parity-exact from
  Heaviside's `catalogue/selector.py`) + the `designRequirements → constraints` policy mapping
  (ported from `kirchhoff_fill.py`) live here once. KH consumes the candidate list directly; HS
  runs its LLM chooser over it. No two implementations to drift.
- **A compact binary index.** One shard per family holds only the fields selection touches + the
  byte span of the full record in the source NDJSON. A capacitor query scans ~30 MB instead of
  parsing 292 MB — ~50× faster than streaming, exact same pick.
- **Growth-aware.** The TAS nightly appends to the catalogs; the builder does an incremental
  tail index (prefix-hash gate) so re-indexing skips the unchanged prefix.

## Families

- **v1 (parity-locked to the HS Python selector):** MOSFET, diode, capacitor, resistor, controller.
- **Phase 5 (new selectors, no HS reference — physics-sensible bounds, review-gated):** IGBT, BJT,
  varistor.
- **Evidence-ranked (2026-11-15):** timing (crystals / resonators / XO / TCXO / MEMS) and analog
  ICs (per `deviceType`). A requirement the record states and fails rejects the part; one it
  does not state passes UNVERIFIED and ranks after every part with fewer UNVERIFIED items (an
  undeterminable size counts one more). Timing keys: `frequency` + `maximumFrequencyDeviation`
  (required), `maximumFrequencyTolerance`, `maximumFrequencyStability`, `loadCapacitance`,
  `supplyVoltage`, `minimumOperatingTemperature` / `maximumOperatingTemperature`,
  `maximumLength` + `maximumWidth`, `maximumHeight`, `technology`, `outputType`. Analog keys:
  `deviceType` (required) and, per type, `numberOfChannels`, `supplyVoltage`,
  `maximumInputOffsetVoltage`, `maximumInputBiasCurrent`, `minimumGainBandwidthProduct`,
  `minimumSlewRate`, `minimumCommonModeRejectionRatio`, `minimumResolution`,
  `minimumSampleRate`, `maximumOnResistance`, `architecture`, `inputStage` (a key that does not
  apply to the type is refused).

- **By waveform (2026-12-29, C++ only):** for a caller that has the waveforms of a converter's switch,
  `kelvin::waveform::Selector` (`src/WaveformSelect.hpp`) ranks MOSFETs and Schottky diodes by their
  calculated loss at the worst operating point: conduction, switching, output charge, gate drive,
  body diode and its recovery (`src/WaveformLoss.hpp`). A part with a missing value is refused, one
  without a stated production status is marked. Shannon chooses every semiconductor with it. It has
  no JSON form yet, and the buck positions of `lossOperatingPoint` keep their own formulas.

(Analog ICs + the cross-ref ranker are further follow-ups; magnetics stay with MKF; connectors
have no requirements emitter yet.)

## Build

```bash
cmake -S . -B build -G Ninja
ninja -C build -j4            # kelvin lib, kelvin-index CLI, test_kelvin, PyKelvin
./build/test_kelvin          # the C++ suite, see "Tests" below
```

Emscripten/embind (`libKelvin`, for the KH web worker) builds under `emcmake cmake`.

## Tests

The suites are run by hand; the repository has no CI configuration. Run from the repository root.

```bash
# C++ (Catch2). Needs node on PATH: the cross-ref fuzz pass checks its spec table
# (tests/fixtures/crossref_spec_table.json) against web/src/crossref.js.
ninja -C build -j4 test_kelvin && ./build/test_kelvin
./build/test_kelvin --list-tests          # the cases; "[tag]" or a case name runs a part

# after changing a spec field in web/src/crossref.js, regenerate and commit the table
node tests/crossref_spec_table.mjs

# node scripts
node tools/qarlos/test_crossref_variants.mjs
node mcp/test-columns.mjs
node mcp/test-crossref-rows.mjs

# Python: PyKelvin must be built; several files need the real catalogue and fail without it
KELVIN_TAS_DATA_DIR=/path/to/TAS/data python3 -m pytest mcp tools/qarlos

# web end to end (headless Playwright over the production build; needs the WASM engine and
# the shards, see "Web frontend" below)
cd web && npm run build && npm run test:e2e
```

Tests write their scratch files in a temporary directory of their own (`tests/TempDir.hpp`),
never inside `tests/`.

A suggestion, not set up: a CI job on each push that builds and runs `test_kelvin` and the node
scripts. The catalogue-backed Python and Playwright suites would need the data on the runner.

## Index a catalog

```bash
./build/kelvin-index --data /path/to/TAS/data --out ~/.kelvin/index          # all families
./build/kelvin-index --data /path/to/TAS/data --out ~/.kelvin/index --check  # nightly staleness gate
```

## Use from Python (Heaviside)

```python
import PyKelvin
eng = PyKelvin.Engine("/path/to/TAS/data", "~/.kelvin/index")
res = eng.select("mosfet", {"ratedDrainSourceVoltage": 60, "ratedContinuousDrainCurrent": 5,
                            "maximumOnResistance": 0.1}, {})
res["candidates"][0]["mpn"]   # the deterministic default pick
```

## Web frontend (kelvin.openconverters.com)

`web/` is a Vue 3 + Vite SPA over the WASM engine — a browsable/graphable catalogue of the
whole TAS DB plus the deterministic recommender, no backend: shards + NDJSON are static-hosted
under `/kelvin/` and full records are fetched as HTTP Range slices (206).

```bash
source ~/emsdk/emsdk_env.sh && emcmake cmake -S . -B build-wasm -G Ninja && ninja -C build-wasm libKelvin
cd web && npm install
./scripts/build-kelvin-shards.sh   # shards + manifest + NDJSON symlinks into public/kelvin
npm run dev                        # or: npm run build && npm run test:e2e (headless)
```

## MCP server (`mcp/`)

The catalogue as chat-reachable tools — search, part lookup, deterministic recommendation, spec
distributions and cross-reference — plus a ranked-candidate picker as an MCP Apps UI resource.
The questions an FAE asks without a converter design in hand. See `mcp/README.md` (ABT #666).

```bash
cd mcp && npm install && npm run build && cd ..              # the picker widget
KELVIN_TAS_DATA_DIR=/path/to/TAS/data python3 mcp/server.py  # 127.0.0.1:8402/mcp
KELVIN_TAS_DATA_DIR=/path/to/TAS/data python3 mcp/smoke.py   # every tool, real catalogue
```

## Validation

- **`[parity]`** replays a golden generated from the Python selector over committed fixtures:
  `candidates[0].mpn`, rejection histograms, and margins must match exactly. This is the gate.
- **`[index]/[determinism]/[components]`** cover round-trip, byte-identical rebuilds, incremental
  tail builds, lineno tie-breaking, and the TAS-document walk.
- A **differential fuzzer** (`heaviside/tools/diff_kelvin.py`) runs Kelvin vs the Python selector
  over the live full DB — confirmed 0 mismatches across all five families.

See `docs/CONTRACT.md` for the frozen interface.

## Status

- **Core (v1 + Phase 5 + cross-ref ranker):** complete; differential fuzzer 0 mismatches over the
  full DB (selector). `test_kelvin` prints its own case and assertion counts (see "Tests").
- **Kirchhoff (Phase 3):** C++ (`select_components`/`bind_part`) done; web PartDrawer shows real
  WASM-Kelvin candidates (Playwright e2e green). *Remaining:* in-drawer bind+re-sim over hosted
  NDJSON Range requests, and the prod shard/NDJSON deploy (ABT #124 tail).
- **Heaviside cross-ref seam:** landed (HS `bbb2ede`) — `kelvin_adapter.cross_reference()` wraps
  the C++ ranker; parity test (10 cases) proves verdicts match HS `scoring.py`. *Validated but
  not yet activated:* `crossref_pipeline.py` still scores in Python; no live caller routes through
  the adapter.
- **Heaviside selector switchover (Phase 4, ABT #125):** not started — `kirchhoff_fill`/`assemble`
  still run the all-Python selector; `kelvin_adapter.select` has no live caller.

See the implementation plan (`Kirchhoff/docs/KELVIN_IMPLEMENTATION_PLAN.md`) phases 3–4 and ABT
#123/#124/#125.
