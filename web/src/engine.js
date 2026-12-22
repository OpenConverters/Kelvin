// Main-thread facade over the Kelvin WASM worker + the hosted data triple
// (/kelvin/manifest.json + <family>.kidx + <family>.ndjson). Same contract as
// Kirchhoff's kh.js Kelvin section: shards load into WASM by bytes, selection and
// browsing run fully in-browser, and a part's FULL record only ever crosses the
// wire as an HTTP Range slice of the source NDJSON (a 206 of a few KB).

const KELVIN_BASE = '/kelvin'

let _worker = null
let _seq = 0
const _pending = new Map()

function worker() {
  if (!_worker) {
    const w = new Worker(new URL('./worker.js', import.meta.url), { type: 'module' })
    _worker = w
    // A worker script that does not load answers no call at all. Reject what is waiting and drop
    // the worker with everything it held, so the next call starts a fresh one.
    const failed = (ev) => {
      ev.preventDefault?.()
      if (_worker !== w) return
      w.terminate()
      _worker = null
      _fmtPromise = null
      _shards.clear()
      _curves.clear()
      const waiting = [..._pending.values()]
      _pending.clear()
      const error = new Error(`Kelvin engine worker failed${ev.message ? `: ${ev.message}` : ' to load'}`)
      for (const p of waiting) p.reject(error)
    }
    _worker.onerror = failed
    _worker.onmessageerror = failed
    _worker.onmessage = (ev) => {
      const { id, ok, result, error } = ev.data
      const p = _pending.get(id)
      if (!p) return
      _pending.delete(id)
      if (ok) p.resolve(result)
      else p.reject(new Error(error))
    }
  }
  return _worker
}

function call(fn, ...args) {
  return new Promise((resolve, reject) => {
    const id = ++_seq
    _pending.set(id, { resolve, reject })
    worker().postMessage({ id, fn, args })
  })
}

async function callJson(fn, ...args) {
  const out = await call(fn, ...args)
  if (typeof out === 'string' && out.startsWith('Exception: ')) {
    throw new Error(out.slice('Exception: '.length))
  }
  return JSON.parse(out)
}

export function loadEngine() {
  return call('__init__')
}

// ── manifest: the deploy pairing record (per family: buildId + sourceSize) ────
let _manifestPromise = null

export function manifest() {
  if (!_manifestPromise) {
    _manifestPromise = (async () => {
      const res = await fetch(`${KELVIN_BASE}/manifest.json`, { cache: 'no-store' })
      if (!res.ok) throw new Error(`Kelvin manifest not hosted (HTTP ${res.status}) — deploy manifest.json with the shards`)
      const m = await res.json()
      if (!m?.families) throw new Error('Kelvin manifest malformed (no families)')
      return m
    })()
    // A failed request is retryable, not cached: kept, it would fail every family until a reload.
    const mine = _manifestPromise
    mine.catch(() => { if (_manifestPromise === mine) _manifestPromise = null })
  }
  return _manifestPromise
}

async function manifestEntry(family) {
  const m = await manifest()
  const e = m.families[family]
  if (!e) throw new Error(`Kelvin manifest has no entry for '${family}'`)
  return e
}

// ── shard loading, cache-busted by buildId in Cache Storage ──────────────────
const _shards = new Map() // family -> Promise<meta>

// load progress events for the header's temperature rail:
// {family, phase: loading|loaded|error, kind: 'base'|'curves'}
export const shardEvents = new EventTarget()
function emitShard(family, phase, kind = 'base') {
  shardEvents.dispatchEvent(new CustomEvent('shard', { detail: { family, phase, kind } }))
}

// The shard layout this engine build reads, asked of the engine itself so it
// cannot drift from the C++ constant.
let _fmtPromise = null
function shardFormatVersion() {
  if (!_fmtPromise) {
    const mine = call('shard_format_version')
    _fmtPromise = mine
    mine.catch(() => { if (_fmtPromise === mine) _fmtPromise = null })
  }
  return _fmtPromise
}

async function fetchShardBytes(family, buildId, { skipCache = false, file = `${family}.kidx` } = {}) {
  // buildId hashes the serialized ROWS, and nothing else. A format bump that
  // leaves a family's rows byte-identical therefore leaves its buildId — and so
  // its URL — unchanged, while .kidx is served "public, immutable" for a year:
  // the browser answers from its own cache forever and the new engine rejects
  // what it gets with "unsupported shard format version 10". Seen in production
  // after v10 -> v11, on every family the bump did not touch. The version the
  // engine expects is part of what makes a response acceptable, so it belongs
  // in the URL alongside the build.
  const fmt = await shardFormatVersion()
  const url = `${KELVIN_BASE}/${file}?b=${buildId}&v=${fmt}`
  // `.kidx` is served public, immutable for a year, so the browser's OWN http
  // cache will answer this URL for a year too — including with bytes that were
  // stored under it while the wrong file was being served. Clearing Cache
  // Storage does not touch that copy: only `cache: 'reload'` goes past it. A
  // guard that can detect a poisoned shard but not replace it just leaves the
  // catalogue broken with a good explanation.
  const init = skipCache ? { cache: 'reload' } : undefined
  if (typeof caches === 'undefined') {
    const res = await fetch(url, init)
    if (!res.ok) throw new Error(`Kelvin shard '${file}' not hosted (HTTP ${res.status})`)
    return new Uint8Array(await res.arrayBuffer())
  }
  const cache = await caches.open('kelvin-shards')
  if (skipCache) await cache.delete(url)
  const hit = skipCache ? null : await cache.match(url)
  if (hit) return new Uint8Array(await hit.arrayBuffer())
  for (const req of await cache.keys()) {            // drop older builds of this family
    if (req.url.includes(`/${file}?`) && req.url !== new Request(url).url)
      await cache.delete(req)
  }
  const res = await fetch(url, init)
  if (!res.ok) throw new Error(`Kelvin shard '${file}' not hosted (HTTP ${res.status})`)
  // The cache is an OPTIMISATION. Its failure must cost speed, never correctness:
  // the bytes are already in `res`, so a shard that cannot be cached still loads.
  // Unguarded, this put took the whole family down — Chrome refuses Cache entries
  // for large responses under some quota conditions, and every family above ~2 MB
  // (magnetic 12.5 MB, capacitor 31.7 MB) threw NetworkError here, propagated to
  // ensureShard's catch, and left the catalogue showing "0/12 shards" and no parts
  // while the data sat fetched and intact.
  try {
    await cache.put(url, res.clone())
  } catch (e) {
    console.warn(`Kelvin: shard '${file}' not cached (${e.name}); loading without cache`)
  }
  return new Uint8Array(await res.arrayBuffer())
}

export function ensureShard(family) {
  if (!_shards.has(family)) {
    emitShard(family, 'loading')
    const mine = (async () => {
      const entry = await manifestEntry(family)
      // The URL promises a buildId; nothing until now checked that the BYTES
      // are that build. The shard's own header check is self-consistency — an
      // old but intact shard passes it — so a cache entry stored under this
      // key during a deploy window loads silently, and every record offset in
      // it then points into a different NDJSON. That surfaces far away, as
      // JSON.parse failing on a fragment of some other part's record, with
      // nothing to connect it back to a stale shard.
      // Anything wrong with the bytes we were handed is treated the same way,
      // because a cached copy is the one thing that can be wrong while the
      // server is right: a build that is not the one asked for, or bytes the
      // engine refuses outright (a stale entry can be another family's shard,
      // and load_shard throws before any comparison of ours). Either way, the
      // repair is the same — go and get it again, past every cache.
      const load = async (opts) => {
        const bytes = await fetchShardBytes(family, entry.buildId, opts)
        const meta = await callJson('load_shard', family, bytes)
        if (String(meta.buildId) !== String(entry.buildId)) {
          throw new Error(`${family}: shard is build ${meta.buildId} but the manifest `
            + `asks for ${entry.buildId} — its record offsets belong to a different `
            + `catalogue. Redeploy the shard, NDJSON and manifest together.`)
        }
        return meta
      }
      let meta
      try {
        meta = await load()
      } catch (first) {
        // One retry, and only past the caches: if the server itself is serving
        // the wrong shard this fails again and says so, which is the truth.
        meta = await load({ skipCache: true }).catch(() => { throw first })
      }
      emitShard(family, 'loaded')
      return meta
    })().catch((e) => {
      if (_shards.get(family) === mine) _shards.delete(family) // a failed load is retryable, not cached
      emitShard(family, 'error')
      throw e
    })
    _shards.set(family, mine)
  }
  return _shards.get(family)
}

export function shardLoaded(family) {
  return _shards.has(family)
}

// ── curve shards (v23, owner 2026-11-15) ─────────────────────────────────────
// A family's measured curves (ESR / |Z| / L(I) / Coss / Vf ... curves) are a separate file,
// <family>.curves.kidx, fetched only when something reads curves: the cross-reference
// (browse with curves: true) and the operating-point loss ranking (select with a
// lossOperatingPoint). Catalogue browsing, stats and the home view never load them. The
// engine refuses a curve shard of another build (it names the base build it pairs with), and
// a curve read before the curve shard is loaded throws — never an empty curve.
const _curves = new Map() // family -> Promise<meta>

export function ensureCurves(family) {
  if (!_curves.has(family)) {
    const mine = (async () => {
      await ensureShard(family)
      const entry = await manifestEntry(family)
      if (!entry.curves) return null // a family without curves (resistor, timing, ...)
      emitShard(family, 'loading', 'curves')
      const load = async (opts) => {
        const bytes = await fetchShardBytes(family, entry.curves.buildId,
          { ...opts, file: entry.curves.shard })
        const meta = await callJson('load_curve_shard', family, bytes)
        if (String(meta.curvesBuildId) !== String(entry.curves.buildId)) {
          throw new Error(`${family}: curve shard is build ${meta.curvesBuildId} but the manifest `
            + `asks for ${entry.curves.buildId}. Redeploy the shards and manifest together.`)
        }
        return meta
      }
      try {
        let meta
        try {
          meta = await load()
        } catch (first) {
          // As for the base shard: one retry past every cache, then the truth.
          meta = await load({ skipCache: true }).catch(() => { throw first })
        }
        emitShard(family, 'loaded', 'curves')
        return meta
      } catch (e) {
        emitShard(family, 'error', 'curves')
        throw e
      }
    })().catch((e) => {
      if (_curves.get(family) === mine) _curves.delete(family) // a failed load is retryable, not cached
      throw e
    })
    _curves.set(family, mine)
  }
  return _curves.get(family)
}

// ── browse: filter/sort/facet/paginate over the loaded shard (see Browse.hpp) ─
export async function browse(family, query = {}) {
  await ensureShard(family)
  if (query.curves) await ensureCurves(family)
  return callJson('browse', family, JSON.stringify(query))
}

// ── select: the deterministic recommender. Returns a SelectionResult or
//    {error:'NoCandidates', rejections, ...} — the caller renders both honestly. ─
export async function select(family, requirements, options = {}) {
  await ensureShard(family)
  // The operating-point loss reads the candidates' curves (Coss(Vds), Rds(on)(Tj), ESR(f),
  // L(I), Vf(If) ...): load them first. Without it the engine throws "curve shard not loaded".
  if (options.lossOperatingPoint) await ensureCurves(family)
  return callJson('select', family, JSON.stringify(requirements), JSON.stringify(options))
}

// ── cross-reference: the deterministic substitute ranker (CrossRef.hpp), over spec
//    blocks the caller built from browse rows WITHOUT curves. `curves` = {family,
//    linenos} names the candidates' shard family and rows: the engine attaches their
//    measured curves from the curve shard (owner 2026-11-20), so that shard is loaded
//    first; an unloaded one throws (CurvesNotLoaded), never ranks without curves. ──
export async function crossReference(category, original, candidates, options = {}, curves = null) {
  if (!curves) throw new Error('crossReference needs the candidates\' rows ({family, linenos})')
  await ensureCurves(curves.family)
  const out = await callJson('cross_reference_rows', category, curves.family,
    JSON.stringify(original), JSON.stringify(candidates), JSON.stringify(curves.linenos),
    JSON.stringify(options))
  if (out?.error) throw new Error(`cross-reference failed: ${out.error}`)
  return out
}

// ── record fetch: ONE part's full datasheet record by byte span (Range, 206) ──
export async function fetchRecord(family, srcOffset, srcLength) {
  if (typeof srcOffset !== 'number' || typeof srcLength !== 'number') {
    throw new Error('record fetch needs a byte span (srcOffset/srcLength)')
  }
  const entry = await manifestEntry(family)
  const res = await fetch(`${KELVIN_BASE}/${family}.ndjson`,
    // cache: 'no-store' — never let the HTTP cache join in. Chrome keeps ranged reads as a sparse
    // cache entry and sends the NEXT range with If-Range: <cached ETag>. After a data deploy that ETag
    // is stale, so the server (correctly) answers 200 with the whole catalogue, and the 206 check
    // below refuses it: "host ignored Range" for every user who had range-read the file before.
    { headers: { Range: `bytes=${srcOffset}-${srcOffset + srcLength - 1}` }, cache: 'no-store' })
  // A 206 is a genuine ranged read. A 200 means the host IGNORED Range and would
  // stream the whole multi-hundred-MB catalog — refuse without reading the body.
  if (res.status !== 206) {
    throw new Error(res.ok
      ? `${family}.ndjson host ignored Range (HTTP ${res.status}) — enable byte-range serving`
      : `record fetch failed (HTTP ${res.status}) — is ${family}.ndjson hosted next to the shard?`)
  }
  // Version guard: hosted NDJSON size must equal the size the shard was indexed
  // against, or these byte offsets could point at the wrong record.
  const total = Number(res.headers.get('Content-Range')?.split('/')[1])
  if (Number.isFinite(total) && total !== entry.sourceSize) {
    throw new Error(`${family}: shard/catalog version mismatch (NDJSON ${total} B vs shard-indexed ${entry.sourceSize} B) — redeploy shards + NDJSON + manifest together`)
  }
  return JSON.parse(await res.text())
}
