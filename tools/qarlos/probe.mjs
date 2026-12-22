// Qarlos' hands: run Kelvin's REAL cross-reference headlessly.
//
// This is not a re-implementation of the cross-ref pipeline — it imports
// web/src/crossref.js, the same module the site's CrossRefView renders from, and
// runs it against the same kelvin.js WASM the browser loads. Only the transport
// differs: shards are read off disk instead of fetched, and the module is loaded
// in-process instead of in a Worker. An auditor checking a second copy of the
// ranking rules would be auditing a fiction, so there is no second copy.
//
// Emits ONE json line per probed part on stdout:
//   {family, category, original:{...}, targets:[mfr], poolTotal, poolScored,
//    origVerified, missing:[...], caveat, ranked:[{mpn, manufacturer, verdict,
//    score, params:[{name, verdict}], ...}]}
//
//   node probe.mjs --per-family 2 [--seed 12345] [--families mosfet,capacitor]
//                  [--max-results 10] [--shards <dir>] [--engine <kelvin.js>]
//
// ONE PINNED CASE, for a re-test (ABT #3946):
//   node probe.mjs --families resistor --original-mpn EXBV8V510JV --original-mfr Panasonic
//                  --targets '["YAGEO","Vishay"]' [--candidate CR1206-JW-510ELF]
// A seed does NOT pin a part: the draw depends on how many families ran before it and on the
// row count of the shard, so "--seed N --families resistor" picked another original than the
// full run with the same seed had. --candidate keeps the named candidates in the output at
// whatever rank they hold; pinned.candidatesFound says which ones the ranker returned.

import { readFileSync, existsSync, openSync, readSync, closeSync } from 'node:fs'
import { dirname, join, resolve } from 'node:path'
import { fileURLToPath, pathToFileURL } from 'node:url'

const HERE = dirname(fileURLToPath(import.meta.url))
const KELVIN = resolve(HERE, '..', '..')

function arg(name, dflt) {
  const i = process.argv.indexOf(`--${name}`)
  return i >= 0 && process.argv[i + 1] ? process.argv[i + 1] : dflt
}

const SHARDS = resolve(arg('shards', join(KELVIN, 'web', 'public', 'kelvin')))
const PER_FAMILY = Number(arg('per-family', 2))
const MAX_RESULTS = Number(arg('max-results', 10))
const ENGINE = resolve(arg('engine', join(KELVIN, 'web', 'public', 'kelvin.js')))
const PIN_MPN = arg('original-mpn', null)
const PIN_MFR = arg('original-mfr', null)
const PIN_TARGETS = arg('targets', null)
const PIN_CANDIDATE = arg('candidate', null)
const SEED = Number(arg('seed', 0)) || (Date.now() & 0x7fffffff)

// Deterministic PRNG so a reported finding can be reproduced exactly by rerunning
// with the same --seed. Math.random would make every finding unrepeatable.
let _s = SEED >>> 0
function rnd() {
  _s ^= _s << 13; _s >>>= 0
  _s ^= _s >> 17
  _s ^= _s << 5; _s >>>= 0
  return _s / 4294967296
}
const pick = (a) => a[Math.floor(rnd() * a.length)]

// ── the engine, wired for Node ───────────────────────────────────────────────
const wasm = await import(pathToFileURL(ENGINE).href)
const M = await wasm.default()

const loaded = new Map() // family -> load_shard meta
function ensureShard(family) {
  if (loaded.has(family)) return loaded.get(family)
  const p = join(SHARDS, `${family}.kidx`)
  if (!existsSync(p)) {
    throw new Error(`no shard for '${family}' at ${p} — run web/scripts/build-kelvin-shards.sh`)
  }
  const out = M.load_shard(family, readFileSync(p))
  if (typeof out === 'string' && out.startsWith('Exception: ')) {
    throw new Error(`${family}: ${out.slice('Exception: '.length)}`)
  }
  const meta = JSON.parse(out)
  loaded.set(family, meta)
  return meta
}

// v23: a family's measured curves are its own file (<family>.curves.kidx), loaded the first
// time a browse asks for curves (the cross-reference does). A base shard that names a curve
// shard and has none beside it is an error, never "no curves".
const curvesLoaded = new Set()
function ensureCurves(family) {
  const meta = ensureShard(family)
  if (curvesLoaded.has(family) || meta.curvesBuildId === undefined) return
  const p = join(SHARDS, `${family}.curves.kidx`)
  if (!existsSync(p)) {
    throw new Error(`no curve shard for '${family}' at ${p} — run web/scripts/build-kelvin-shards.sh`)
  }
  const out = M.load_curve_shard(family, readFileSync(p))
  if (typeof out === 'string' && out.startsWith('Exception: ')) {
    throw new Error(`${family}: ${out.slice('Exception: '.length)}`)
  }
  curvesLoaded.add(family)
}

function callJson(fn, ...args) {
  const out = M[fn](...args)
  if (typeof out === 'string' && out.startsWith('Exception: ')) {
    throw new Error(out.slice('Exception: '.length))
  }
  return JSON.parse(out)
}

// The RAW catalogue record behind a shard row, by byte span — the same Range fetch
// the site's part drawer does. This is what makes the audit able to tell three
// different faults apart, instead of lumping them together as "the tool is wrong":
//   raw and shard row DISAGREE      -> Kelvin extracted the record wrongly
//   they agree but the value is bad -> the TAS catalogue is wrong
//   both fine, verdict still wrong  -> the ranking logic is wrong
function rawRecord(family, row) {
  if (typeof row?.srcOffset !== 'number' || typeof row?.srcLength !== 'number') return null
  const p = join(SHARDS, `${family}.ndjson`)
  // No raw record means the judge cannot tell a bad extraction from a bad catalogue: stop.
  if (!existsSync(p)) throw new Error(`${p} is missing: the audit needs the source records beside the shards`)
  const fd = openSync(p, 'r')
  try {
    const buf = Buffer.alloc(row.srcLength)
    readSync(fd, buf, 0, row.srcLength, row.srcOffset)
    return JSON.parse(buf.toString('utf8'))
  } finally { closeSync(fd) }
}

const engine = {
  async browse(family, query = {}) {
    ensureShard(family)
    if (query.curves) ensureCurves(family)
    return callJson('browse', family, JSON.stringify(query))
  },
  // `curves` = {family, linenos}: the candidates' shard family and rows. The ranker attaches
  // their measured curves itself from the curve shard (the pool is browsed without them).
  async crossReference(category, original, candidates, options = {}, curves = null) {
    if (!curves) throw new Error('crossReference needs the candidates\' rows ({family, linenos})')
    ensureCurves(curves.family)
    const out = callJson('cross_reference_rows', category, curves.family, JSON.stringify(original),
      JSON.stringify(candidates), JSON.stringify(curves.linenos), JSON.stringify(options))
    if (out?.error) throw new Error(`cross-reference failed: ${out.error}`)
    return out
  },
}

const { XREF, famFor, runCrossRef } = await import(
  pathToFileURL(join(KELVIN, 'web', 'src', 'crossref.js')).href)

// ── probe ────────────────────────────────────────────────────────────────────
const only = (arg('families', '') || '').split(',').filter(Boolean)
const families = XREF.filter((f) => !only.length || only.includes(f.key))

const emit = (o) => process.stdout.write(JSON.stringify(o) + '\n')

function caseOf(family, original, targets, r, ranked, extra = {}) {
  const fam = famFor(family, original)
  return {
    seed: SEED, family, category: fam.category, caveat: fam.caveat ?? null,
    original, targets, poolTotal: r.poolTotal, poolScored: r.poolScored,
    origVerified: r.origVerified, missing: r.missing, originalRetracted: r.originalRetracted,
    origSpec: r.origSpec,
    originalRaw: rawRecord(family, original),
    ranked: ranked.map((c) => {
      const row = r.rowByKey.get(c._key) ?? null
      return { ...c, _row: row, _raw: row ? rawRecord(family, row) : null }
    }),
    ...extra,
  }
}

// Is this exact part number named in the text? "DCP4L053507ID2JSC9 (on all six)" names it;
// a longer number that merely contains it does not.
function names(text, mpn) {
  const word = /[A-Za-z0-9\-/.+_#]/
  for (let i = text.indexOf(mpn); i >= 0; i = text.indexOf(mpn, i + 1)) {
    if (!word.test(text[i - 1] ?? ' ') && !word.test(text[i + mpn.length] ?? ' ')) return true
  }
  return false
}

const PINNED = Boolean(PIN_MPN || PIN_MFR || PIN_TARGETS || PIN_CANDIDATE)
if (PINNED) {
  if (!PIN_MPN || !PIN_MFR || !PIN_TARGETS || only.length !== 1 || families.length !== 1) {
    throw new Error('a pinned case needs --original-mpn, --original-mfr, --targets and exactly one known family')
  }
  const targets = JSON.parse(PIN_TARGETS)
  const family = families[0].key
  const page = await engine.browse(family, { filters: { mpn: PIN_MPN, manufacturer: [PIN_MFR] },
    sort: { field: 'lineno', dir: 'asc' }, limit: 1000 })
  const hits = page.rows.filter((r) => r.mpn === PIN_MPN && r.manufacturer === PIN_MFR)
  if (hits.length !== 1) throw new Error(`${hits.length} rows are ${PIN_MPN} (${PIN_MFR}) in ${family}, expected 1`)
  const facets = await engine.browse(family, { withFacets: true, facetTop: 100000, limit: 0 })
  const makers = new Set(facets.facets.manufacturer.values.map((x) => x[0]))
  const unknown = targets.filter((t) => !makers.has(t))
  if (!targets.length || unknown.length) throw new Error(`target makers not in ${family}: ${JSON.stringify(unknown)}`)
  // The whole scored pool comes back, so a pinned candidate is seen at its real rank.
  const r = await runCrossRef({ family, original: hits[0], manufacturers: targets,
    sameType: true, maxResults: 100000, engine })
  const all = r.ranked.map((c, i) => ({ ...c, rank: i + 1 }))
  const isOriginal = PIN_CANDIDATE !== null && names(PIN_CANDIDATE, PIN_MPN)
  const pinned = PIN_CANDIDATE === null ? [] : all.filter((c) => names(PIN_CANDIDATE, c.mpn))
  emit(caseOf(family, hits[0], targets, r,
    all.filter((c) => c.rank <= MAX_RESULTS || pinned.includes(c)),
    { pinned: { candidate: PIN_CANDIDATE, candidateIsOriginal: isOriginal,
                candidatesFound: pinned.map((c) => c._key), rankedTotal: all.length } }))
}

process.stderr.write(`qarlos probe: seed=${SEED} families=${families.map((f) => f.key).join(',')}\n`)

for (const f of PINNED ? [] : families) {
  for (let n = 0; n < PER_FAMILY; n++) {
    try {
      // A random ORIGINAL, drawn from the whole shard so the audit is not biased
      // to whatever sorts first. Take a random offset into the family's rows.
      const head = await engine.browse(f.key, { limit: 1 })
      const total = head.total ?? 0
      if (!total) { process.stderr.write(`${f.key}: empty shard, skipped\n`); break }
      const offset = Math.floor(rnd() * total)
      const one = await engine.browse(f.key, { limit: 1, offset,
        sort: { field: 'lineno', dir: 'asc' } })
      const original = one.rows?.[0]
      if (!original) { process.stderr.write(`${f.key}: no row at ${offset}\n`); continue }

      // Cross-ref needs a target manufacturer. Take the biggest OTHER vendor in
      // the family — that is what a user marking "find me a second source" does.
      // Same request the view makes (withFacets/facetTop), same response shape:
      // facets.manufacturer.values is [[name, count], ...].
      const facets = await engine.browse(f.key, { withFacets: true, facetTop: 500, limit: 0 })
      const mfrs = (facets.facets?.manufacturer?.values ?? [])
        .map((x) => (Array.isArray(x) ? x[0] : x?.value))
        .filter((m) => m && m !== original.manufacturer)
      if (!mfrs.length) { process.stderr.write(`${f.key}: single-vendor catalogue, skipped\n`); break }
      // Mark the largest few other vendors, which is what the view's "mark all
      // others" does. Marking ONE random vendor mostly yields an empty pool (EPC
      // has no 650 V silicon MOSFET), which audits nothing: the interesting
      // question is whether the parts it DOES return are defensible.
      const targets = mfrs.slice(0, 5)

      const r = await runCrossRef({
        family: f.key, original, manufacturers: targets,
        sameType: true, maxResults: MAX_RESULTS, engine,
      })
      emit(caseOf(f.key, original, targets, r, r.ranked))
    } catch (e) {
      process.stdout.write(JSON.stringify({
        seed: SEED, family: f.key, error: String(e.message || e),
      }) + '\n')
    }
  }
}
