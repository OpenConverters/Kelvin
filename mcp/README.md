# Kelvin as an MCP App

Exposes the Kelvin parts catalogue as [MCP](https://modelcontextprotocol.io) tools, plus a
ranked-candidate **picker** as an [MCP Apps](https://modelcontextprotocol.io/extensions/apps/build)
(SEP-1865) UI resource.

The point: catalogue questions do not need a converter design to exist first. *"What film caps do
we have between 100 nF and 470 nF rated over 300 V?"*, *"what does this competitor part
cross-reference to?"*, *"how is Rds(on) distributed across 100 V silicon?"* are the daily
ADM/FAE questions, and until now the only way to reach Kelvin from an assistant was through
Kirchhoff's `select_parts` — a design-oriented slice of it. (ABT #666.)

No LLM enters this server. Every verdict is Kelvin's deterministic C++; the server is a
transport, not a second opinion.

Hosts that understand MCP Apps (Claude web/Desktop, ChatGPT, VS Code Copilot) render the picker.
Hosts that speak only plain MCP still get the tools and the text answer — the `_meta` they do not
understand is ignored.

## Build and run

```bash
cmake -S . -B build -G Ninja && ninja -C build PyKelvin     # the engine
cd mcp && npm install && npm run build && cd ..             # the widget

KELVIN_TAS_DATA_DIR=/path/to/TAS/data python3 mcp/server.py # 127.0.0.1:8402/mcp
```

Python needs `mcp`, `uvicorn`, `starlette`, `openpyxl` (for .xlsx BOMs) and a built `PyKelvin`; the tests also need `jsonschema` and `pytest`. `cross_reference` also needs
`node` and prebuilt shards. The widget bundle must exist before the server starts — it raises
rather than advertising a UI the host cannot fetch (see *Widgets*).

| Variable | Meaning | Default |
|---|---|---|
| `KELVIN_TAS_DATA_DIR` | the TAS NDJSON catalogue (`capacitors.ndjson`, `mosfets.ndjson`, …) | **required** |
| `KELVIN_INDEX_DIR` | where the native engine keeps (and may rebuild) its `.kidx` shards | `~/.kelvin/index` |
| `KELVIN_SHARD_DIR` | prebuilt `<family>.kidx` + `<family>.ndjson` the cross-reference worker reads | `web/public/kelvin` |
| `KELVIN_SITEMAP_DIR` | the sitemaps and the `parts-<family>.idx` exact-MPN index the part pages read (`sitemaps.py` writes both) | `~/.kelvin/sitemaps` |
| `KELVIN_XREF_IDLE_SECONDS` | a cross-reference worker that has served nothing this long is stopped (its WASM memory never shrinks); the next request starts a new one | `600` |
| `KELVIN_XREF_MAX_FAMILIES` | families one cross-reference worker may hold; a request for one more gets a fresh process | no limit |
| `KELVIN_ENGINE_MAX_FAMILIES` | families the in-process engine may hold; a call for one more gets a fresh engine once the running calls end | no limit |
| `KELVIN_MEMORY_BUDGET_MB` | estimated memory (10^6 bytes) the families in the engine and in the workers may take together; an idle holder is emptied to make room, one in use makes the call wait up to 30 s, then `NOT_READY`. Linux with glibc only | no limit |
| `KELVIN_WORK_DIR` | where `crossref_bom` stores each run in full, for `crossref_bom_line`. A result is deleted 48 h after it was last written or read | `~/.kelvin/work` |
| `KELVIN_ARTIFACT_BASE` / `KELVIN_ARTIFACT_TOKEN` | resolve an `artifact://<id>` BOM against the orchestrator's artifact endpoint (`artifacts.py`, the same convention as Faraday / Hertz / Kirchhoff) | — |
| `KELVIN_PUBLIC_HOST` / `KELVIN_ALLOW_ANY_HOST` / `KELVIN_ALLOWED_ORIGINS` | tunnel allowlisting | — |

`KELVIN_INDEX_DIR` deliberately defaults away from `web/public/kelvin`: those shards are the
deployed site's and are shared with Kirchhoff, and a rebuild triggered by whatever data dir this
server happens to point at would overwrite them. First run against a fresh index dir builds the
shards it needs (~16 s for the whole catalogue) and says so on stderr.

**Point `KELVIN_TAS_DATA_DIR` and `KELVIN_SHARD_DIR` at the same catalogue.** They are read by
two different engines — native for search/lookup/recommend, WASM for cross-reference — and if one
describes the public catalogue while the other describes the full TAS one, `search_parts` and
`cross_reference` will disagree about which parts exist, silently. The public site's data
(`web/public/kelvin` + the NDJSON it symlinks) is a consistent pair; so is
`PSMA/TAS/data` with shards built from it.

## Use it from Claude (web or Desktop)

Claude reaches your server over the public internet, so a localhost port needs a tunnel. Custom
connectors require a paid plan. Hertz uses 8400, Kirchhoff 8401 and Kelvin 8402, so all three can
run at once as separate connectors.

1. **Start the tunnel first** — you need its hostname before starting the server:

   ```bash
   npx cloudflared tunnel --url http://localhost:8402
   ```

2. **Start the server with that hostname allowed:**

   ```bash
   KELVIN_TAS_DATA_DIR=/path/to/TAS/data \
   KELVIN_PUBLIC_HOST=<random>.trycloudflare.com python3 mcp/server.py
   ```

   A pasted URL is fine — the scheme and path are stripped for you. `KELVIN_ALLOW_ANY_HOST=1`
   skips the check for throwaway tunnels (fine for a laptop, not for anything public).

   > **Why:** the MCP SDK enables DNS-rebinding protection by default and rejects unrecognised
   > `Host` headers with a bare `421 Invalid Host header`. Behind a tunnel the Host is the
   > *public* name, so every request 421s. Claude then cannot speak MCP, falls back to probing
   > for OAuth, and reports **"Couldn't register with <name>'s sign-in service"** — an
   > authentication error for what is actually a Host-header rejection. If you see that message,
   > `curl -i https://<tunnel>/mcp` before touching anything OAuth.

3. **Add the connector.** Claude → **Settings** → **Connectors** → **Add custom connector**,
   pasting the tunnel URL **with the `/mcp` path**. The bare hostname 404s, which produces the
   same misleading OAuth error. A connector added earlier serves a *cached* tool list — remove
   and re-add it after the tool surface changes.

## Public deployment (kelvin.openconverters.com/mcp)

Live at `https://kelvin.openconverters.com/mcp` — add it as a custom connector (no sign-in). It
is a **second instance** beside Moebius's `moebius-kelvin.service` (:8402, loopback), run as
`kelvin-mcp-public.service` (`web/scripts/kelvin-mcp-public.service`, :8412, `KELVIN_PUBLIC_MODE=1`)
from `/cache/kelvin-mcp-public/` (code rsynced from `mcp/`; `build` and `web` symlink to the
Moebius engine copy; its own `index/`). nginx proxies `/mcp` to it (`web/scripts/nginx-kelvin.conf`).

Public mode serves the seven read-only catalogue tools only. The BOM tools read a file the caller
names, so they are not registered (and their widget is dropped) unless `KELVIN_ARTIFACT_BASE` is
set, and then only `artifact://` references are accepted. There is no auth, by decision: the
catalogue is already public on the site. Abuse limits: nginx allows each client IP 40 requests/min
(burst 20, 6 concurrent; excess gets HTTP 429 — `web/scripts/nginx-mcp-limits.conf` + the `/mcp`
block), and a search returns at most its first 1000 matches (`PUBLIC_MAX_WINDOW`), so the catalogue
is queried with filters, not paged out. To update: rsync `mcp/` to the box and
`systemctl restart kelvin-mcp-public`.

**Memory.** All families together need more than the machine can give (about 3.7 GB for capacitors,
resistors and connectors in the engine, 2.6 GB in a worker), so the unit file limits what is held
as well as what is allowed: `KELVIN_ENGINE_MAX_FAMILIES=1`, `KELVIN_XREF_MAX_FAMILIES=1`,
`KELVIN_XREF_IDLE_SECONDS=120`, `KELVIN_MEMORY_BUDGET_MB=3200`, `MemoryMax=4G` and
`MemorySwapMax=0` (without it the service pushes the rest of the machine into swap instead of being
stopped). The price is a cold load when callers alternate between families. Production also has a drop-in the unit file does not carry, because it
names that machine's disk: `IOReadBandwidthMax=/dev/sda 40M`.

The first two limit one holder each; `KELVIN_MEMORY_BUDGET_MB` limits their sum (capacitor in the
engine beside another large family in the worker, 1.88 + 1.24 GB, was the OOM kill of 2026-12-25).
A family counts as 6 times its `.kidx` in the engine and 3.5 times its `.kidx` and `.curves.kidx`
in a worker. The resistors of format 35 (525 MB) count 3151 in the engine: a
budget below that refuses every resistor search. Capacitor in both does not fit in 3200: a search and then a cross-reference of
capacitors loads the family again each time. After a family has pushed another out it is kept for
10 s, so callers alternating between two large families take turns. A BOM counts as every family,
more than this budget: serve BOMs from an instance without one. A family that alone passes the
budget is refused with `CONFIGURATION`; check the shard sizes when a release grows them.

**Waiting.** No call waits for ever, and one kind of call cannot take the others' places:

| Limit | Value | Then |
|---|---|---|
| waiting for the interactive cross-reference worker | 30 s | `NOT_READY` |
| its answer, or its start | 90 s | the worker is killed, `WORKER_TIMEOUT` |
| a BOM answered in its call: waiting, then each chunk's answer | 600 s each | `NOT_READY`, `WORKER_TIMEOUT` |
| a job's chunk: waiting / answer | none / 600 s | the job fails with `WORKER_TIMEOUT` |
| calls at once: cross-reference 16, search and lookup 16, BOM 4, pages and stored results 16 | | `NOT_READY` at once |

`/health` answers 503 with `stalled` when all places of a kind are taken and none of its calls has
ended for longer than one may take (5 minutes; pages 2, BOMs 30), so the health timer restarts a
server that is stuck and leaves a busy one alone.

### Telemetry

Every tool call and part-page view is reported to the same two sinks as the web app — the
`oc-telemetry` receiver (Postgres, site `kelvin`) and the shared Umami instance (website
`kelvin.openconverters.com`) — as events `mcp_<tool>` (`mcp_part_page` for the pages), with
`channel`, `ok`, `empty` and `ms` props and the family as target. Never filters, search text, part
numbers or IPs; a tool or family name Kelvin does not know is not sent either (`mcp_unknown_tool`).
Configured by `KELVIN_TELEMETRY_URL`, `KELVIN_UMAMI_URL` and `KELVIN_UMAMI_WEBSITE_ID`; fire-and-forget
on a bounded queue, so it can never slow or fail a call. All MCP calls arrive from the server itself,
so Umami shows them as one visitor — use the event counts, not the visitor count. The raw
per-call log is `KELVIN_USAGE_LOG` (JSONL).

### Connecting any AI

Plain MCP over Streamable HTTP, no sign-in, so nothing is Claude-specific:

```bash
claude mcp add --transport http kelvin https://kelvin.openconverters.com/mcp   # Claude Code
codex mcp add kelvin --url https://kelvin.openconverters.com/mcp               # Codex CLI
```

Cursor / VS Code / Gemini CLI / ChatGPT connectors: add a remote server with that URL.
Discovery for agents and crawlers that do not speak MCP yet: `/llms.txt`,
`/.well-known/mcp/server-card.json` (also `/.well-known/mcp.json`), and `mcp/server.json` for the
official MCP registry (`io.github.OpenConverters/kelvin`; publishing it is a manual, authenticated step).
The server also offers three prompts (`find_replacement`, `shortlist_parts`, `spec_landscape`).

## Tools

Nine. The catalogue has twelve families and dozens of query shapes; collapsing them into one
`search_parts` with a real filter language beats a tool per family (past ~25 tools, hosts start
picking the wrong one).

| Tool | Answers | Widget |
|---|---|---|
| `list_families` | what is in the catalogue at all | — |
| `describe_family` | the exact fields one family can be filtered/sorted/bucketed on | — |
| `search_parts` | "what parts do we have that …" — numeric ranges, categorical values, MPN, manufacturer, facet counts | picker |
| `part_details` | one part by MPN, with the full TAS record behind it | — |
| `recommend_parts` | "rank real parts for this requirement" — Kelvin's deterministic selector | picker |
| `spec_distribution` | "what is actually available" — histogram of one spec over a filtered slice | — |
| `cross_reference` | "what can replace this part" — scored substitutes with per-parameter verdicts. Target makers are matched to the catalogue's spelling; names that match nothing are listed in `original._unmatchedManufacturers` and the caveat, and it is an error (`UNKNOWN_MANUFACTURER`) when none matches | picker |
| `crossref_bom` | "cross-reference this BOM file into Würth" — every designator of a .csv / .txt / .xlsx BOM identified and ranked; compact, one `bom` line per designator | — |
| `crossref_bom_line` | one line of a `crossref_bom` run in full: every candidate's spec table, check and note | — |
| `crossref_bom_lines` | a page of a `crossref_bom` run's compact lines (what the table widget loads for a long BOM) | — |
| `job_status` / `job_result` | a BOM of more than 150 distinct lines (`KELVIN_BOM_SYNC_MAX_LINES`) is not answered in the call: `crossref_bom` returns a job (`mode: "job"`, the contract's shared envelope) at once, runs it on a second, batch xref worker so the interactive tools stay sub-second, and these follow and fetch it | crossref table (`job_result`) |

`describe_family` exists because the query vocabulary is per-family and generated from
`Browse.hpp`'s field table — so a caller learns the real field names instead of guessing, and an
unknown filter field is an error naming the alternatives, never a silently ignored filter.

Absence is never reported as a value: a part whose record does not state a field you filtered on
is excluded by that filter (a browse filter is a user filter, not the selector's rank-not-gate),
`spec_distribution` reports how many parts state the value at all, and a margin the record could
not state stays `null` rather than becoming a 0 that would read as the binding constraint.

## HTTP API (`/api/v1`)

The same engine over plain URLs, for scripts and tools that do not speak MCP (ABT #1916). There is
no second implementation: each route calls the MCP tool of the same name and returns its structured
payload, plus `dataVersion` (identifies the catalogue the answer came from) and a `permalink` on
every part. No auth, CORS open, rate-limited per client address (`KELVIN_API_RATE_LIMIT` requests per
`KELVIN_API_RATE_WINDOW` seconds, default 60 per 60; the address is held in memory only).

| Route | Tool |
|---|---|
| `GET /api/v1/families` | list_families |
| `GET /api/v1/search/{family}?filters=<json>&sort=<json>&limit=&offset=&with_facets=` | search_parts |
| `GET /api/v1/part/{family}/{mpn}?manufacturer=` | part_details |
| `GET /api/v1/crossref/{family}/{mpn}?manufacturer=&target_manufacturers=a,b&same_type=&max_results=` | cross_reference |
| `POST /api/v1/select/{family}` `{"requirements": {...}, "options": {...}, "max_results": 12}` | recommend_parts |
| `GET /api/v1/openapi.json` | the OpenAPI 3.1 description |

Errors are always `{"error": {"code", "message"}}`: 400 `bad_request`, 404 `not_found`, 429
`rate_limited`, 500 `internal_error`, 503 `unavailable` (busy, or a fault on the server), 504
`timeout`; with `Retry-After` where the same request can succeed later. The status comes from the
failure's reason (`errors.HTTP_STATUS`, one table for the API and the pages). A fault's message is a
fixed sentence; the full error, which may name files, is on the server's stderr. Tests: `KELVIN_TAS_DATA_DIR=... python3 -m pytest mcp/test_api.py` compares each
route with its tool and validates the OpenAPI document (needs `openapi-spec-validator`).

## Sitemaps and family index pages

`python3 mcp/sitemaps.py [OUT_DIR]` (default `~/.kelvin/sitemaps`, or `KELVIN_SITEMAP_DIR`) writes a
sitemap index plus `sitemap-<family>-<n>.xml` files of 40,000 part URLs each, one per row the part
page can serve (a part whose MPN is shipped by several vendors gets `?manufacturer=`). Run it on
every data deploy; the server serves them at `/sitemap.xml` and `/sitemap-*.xml`, and answers 503
for a directory built from a different catalogue instead of listing parts that may no longer exist.
`/part/<family>?page=N` is a plain HTML index of 200 parts a page with previous/next links, so a
crawler that ignores sitemaps can still walk the whole catalogue. It reads the same `parts-<family>.idx`
as the part pages (below): 200 rows are at most five blocks, and no family is loaded. `web/public/robots.txt` points at
the sitemap and keeps crawlers out of `/api/` (an API call is a computation, not a page).

The same walk writes `parts-<family>.idx`, every row of the family sorted by lower-cased MPN in
zlib blocks of 64 rows. `/part/<family>/<mpn>` bisects it through mmap and reads the one NDJSON
record by byte range: a part page never loads a family's shard and runs no cross-reference (the
substitutes section links to `/api/v1/crossref`). Crawlers fetch ~100k part pages a day; served
from the shards, that kept every family resident (2.8 GB in Python plus 2.6 GB in the xref worker)
and the service died under its 3 GB cap. A missing, stale or corrupt index answers 503 with a
`reason` (`missing` / `stale` / `corrupt`), never a quiet family load.
Tests: `python3 -m pytest mcp/test_sitemaps.py`.

## Cross-referencing a BOM file

`crossref_bom(bom, target_manufacturers=None, same_type=True, max_results=5, top=30)` takes a
**path** — local, `file://`, `artifact://<id>` or `https://` — never the file's contents, so a
spreadsheet does not travel through the model context. `bomfile.py` reads it: comma, semicolon
or tab text (UTF-8, UTF-16 with its BOM, or Windows-1252 — which is accepted but stated in the
payload `caveat`, because a misread µ changes a value) and `.xlsx`. A title block above the
header, grouped designators (`C1-C4`, `R1, R2`), totals rows and repeated headers are fine; a
Quantity that disagrees with its designators, a row with no designator, a designator claimed
twice, an ambiguous separator or several BOM-looking sheets are refused with the row named.
Columns it does not recognise are listed in `diagnostics`, never silently dropped.

Each designator is then identified in the catalogue (`xref.mjs`, op `bom`):

| certainty | how | cross-referenced? |
|---|---|---|
| `exact` | a part-number candidate equals a catalogue MPN (ignoring case; `normalised` when only punctuation differs). `"ST USBLC6-2SC6"`-style cells are also tried without the maker word | yes — the web app's own `runCrossRef` |
| `ambiguous` | several catalogue parts carry that exact MPN and the BOM's maker does not pick one | no — listed |
| `substring` | catalogue MPNs merely contain it (an all-digit number must start the MPN) | no — listed |
| `value-package` | no usable part number: the value (and rated voltage) in the family its unit names, and the footprint's package | no — listed, the target maker's parts first |
| `none` / `unlookupable` / `not-a-part` | nothing matched / the BOM gives neither number nor value / a fiducial, hole, logo | no |

The designator prefix, value unit and footprint name only ORDER the family search; every family
is searched before a part number is called absent. Only an exact line is ranked, because the
ranker needs one original; a part already from a target maker is `exact` itself. A family the
ranker has no model for (`controller`, `analog`, …) is refused per line, never ranked with
another family's model. Lines are never dropped: an unidentified line is `unsourced` with its
reason in `notes`.

The payload is compact — every line, but the best two ranked candidates with only their failing
checks, three unranked rows, and `_sameAs` for designators that share a BOM row's answer (a
test holds it under 800 characters a line). The full run is stored under a handle named in the
`caveat`; `crossref_bom_line(crossref, ref)` returns one line exactly as computed.

The identification heuristics restate the few functions of Faraday's `web/src/parts.js` they
need (value parsing, package codes, family order) — Faraday imports Kelvin, not the other way
round. If the two drift, the fix is to move those functions into Kelvin's `web/src` and have
Faraday import them.

## Where each answer comes from

```
list_families / describe_family / search_parts / part_details        PyKelvin  (native, in-process)
recommend_parts                                                      PyKelvin  Engine.select
cross_reference / crossref_bom                                       xref.mjs  (Node + the WASM build)
```

The split is deliberate. The substitute **ranker** is C++ (`CrossRef.hpp`) and PyKelvin exposes
it directly — but turning *"this MPN"* into a scored list also needs the per-family candidate
pre-gate and the shard-row → ranker-spec projection, and those live in `web/src/crossref.js`:
the module the site's CrossRefView renders from and the one Qarlos (the standing cross-reference
auditor) drives. A Python copy of that table would be a third copy, and copies drift — the file
says so itself. So `xref.mjs` is a thin long-lived worker that imports the real module and runs
it over the same `kelvin.js` WASM the browser loads, exactly as `tools/qarlos/probe.mjs` does;
only the transport differs (shards read off disk, not fetched). It starts on first use and
restarts if it dies. A worker idle for `KELVIN_XREF_IDLE_SECONDS` (10 minutes) is stopped, because
WASM memory never shrinks and every family it touched stays loaded; the next request starts a new
one the same way as the first (`python3 -m pytest mcp/test_xref_reaper.py`).

Consequence worth knowing: `cross_reference` covers the seven families the ranker has a parameter
model for (`magnetic`, `capacitor`, `resistor`, `mosfet`, `timing`, `connector`, `diode`) and
refuses the rest by name. Search and lookup cover all twelve.

## Widgets

`ui://kelvin/picker.html` — sortable spec table, per-parameter pass/warn/fail pills, the ranker's
notes, margin chips, and a "use this" action that reports the choice back to the agent through
`updateModelContext`. Built from `src/picker.js` with `@modelcontextprotocol/ext-apps` and
bundled single-file by `vite-plugin-singlefile`, because MCP App resources render in a
deny-by-default CSP iframe.

One widget serves `search_parts`, `recommend_parts` and `cross_reference`: all three return the
same shape (a ranked list of candidates) and pose the same question (pick one), so they
normalise to one `candidates[]` envelope rather than three. The other six tools carry no
`ui/resourceUri` at all — advertising a UI a tool does not fill is how you get a broken panel.

The resource reads `dist/` from disk on every request, and hosts fetch the widget over MCP per
mount rather than caching a copy, so **editing a widget is `npm run build` and nothing else** —
no server restart, and every consumer has the new bundle on its next mount. (Verified against
Moebius: the bytes it hands the browser matched `dist/picker.html` with no action on its side.)

`assert_widgets_resolve()` runs at startup and refuses to serve if a registered `ui://` has no
bundle behind it. That failure is not hypothetical: OpenMagnetics ships a curves widget URI with
no bundle and no build tooling in the repo, so eight sweep tools advertise a chart the host can
never fetch and nothing complained (ABT #651).

**ABT #663** asks `websharedcomponents` for a shared ranked-candidate picker covering Kirchhoff,
OpenMagnetics and Hertz as well. This widget is deliberately generic and deliberately disposable:
when that lands, this server should adopt it rather than keep a private copy.

## Testing

```bash
KELVIN_TAS_DATA_DIR=/path/to/TAS/data python3 mcp/smoke.py [--skip-xref]
python3 -m pytest mcp/test_bomfile.py            # the BOM-file parser, no catalogue needed
```

`smoke.py` runs `crossref_bom` on the fixtures in `fixtures/bom/` (an Altium CSV in
Windows-1252 under a title block, a KiCad CSV, a tab-separated `.txt`) and on an `.xlsx` it
writes, and validates every payload against the Moebius pipeline contract.

Calls every tool against the real catalogue and asserts the answers are the catalogue's — that
gates hold, that an impossible requirement names the gate that rejected it, that a missing part
is refused rather than silently empty, that the cross-reference digest carries the ranker's
reasoning and not just names and scores, and that every advertised widget resolves. A broken tool
fails there, not in a chat session where "no candidates" and "nobody looked" read the same.

The engine underneath is covered by `test_kelvin` (Catch2); the browse vocabulary and the
record-span fetch this server depends on are in `[browse]`.

## Status

Spike. Not done: auth (bind to loopback and put a reverse proxy in front if it is ever exposed),
a histogram widget for `spec_distribution`, and a shard-side MPN index — `part_details` and
`cross_reference` resolve an MPN by scanning the shard, which is keyed for selection, not lookup.

Known catalogue gap, not a server gap: there is **no safety-class or AC-voltage field** anywhere
in the capacitor records (filed as ABT #677), so "X2 rated 310 VAC" cannot be expressed as a
filter — the X1/X2 distinction only exists as prose in `part.series` / `manufacturerInfo.family`.
That prose now travels on the shard row as `family` and the cross-reference reads a class out of
it (ABT #557): an X1 original against a declared X2 candidate is REJECTED, and against a
candidate whose series names no class the row is demoted with `safety_class: unverified` and a
note. What the gap still costs is the other direction — an original whose own series names no
class cannot be recognised as a safety part at all, and a filter on "X2" is still impossible.
