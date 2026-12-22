// The browse row -> ranker spec projection of web/src/crossref.js, as data the Catch2 fuzz pass
// (tests/test_crossref_fuzz.cpp) can apply to real rows.
//
//   node tests/crossref_spec_table.mjs            write tests/fixtures/crossref_spec_table.json
//   node tests/crossref_spec_table.mjs --check    compare it with crossref.js; exit 1 on a drift
//
// The table is not written by hand and not parsed out of the source text: each `spec` function is
// CALLED on probe rows, and every field it returns is matched to the row field(s) that move it and
// to one named projection (KINDS below). A field no projection reproduces is an error naming the
// field: add its kind here and in SpecTable::project (test_crossref_fuzz.cpp), never skip it.
// The Catch2 case "fuzz: the spec table is what crossref.js sends" runs --check, so a change to
// crossref.js that is not in the table fails the C++ suite. Needs node (as web/ does).
import fs from 'node:fs'
import { dirname, join } from 'node:path'
import { fileURLToPath, pathToFileURL } from 'node:url'

const here = dirname(fileURLToPath(import.meta.url))
const TABLE = join(here, 'fixtures', 'crossref_spec_table.json')
const { XREF, famFor, magneticVariantFor } = await import(
  pathToFileURL(join(here, '..', 'web', 'src', 'crossref.js')).href)

// Every projection crossref.js uses, as the JS expression it stands for. `p` is the field's
// parameter (a scale), `gate` the value of the row's gate field.
const nz = (v) => (v != null && v > 0 ? v : null)
const KINDS = {
  positive: (v) => nz(v),
  orNull: (v) => v ?? null,
  verbatim: (v) => v,
  orEmpty: (v) => v ?? '',
  truthyOrNull: (v) => v || null,
  isTrue: (v) => v === true,
  booleanOrNull: (v) => (typeof v === 'boolean' ? v : null),
  boolString: (v) => (v === 'true' ? true : v === 'false' ? false : null),
  arrayOrEmpty: (v) => (Array.isArray(v) ? v : []),
  nonEmptyArrayOrNull: (v) => (Array.isArray(v) && v.length ? v : null),
  curveWithCurrentOrNull: (v) => (v && Array.isArray(v.current) ? v : null),
  scaled: (v, p) => (v != null ? v * p : null),
  scaledPositive: (v, p) => (v != null && v > 0 ? v * p : null),
}
const GATED = {
  gatedOrNull: (v, gate) => (gate === true ? v : null),
  gatedIsTrue: (v, gate) => (gate === true ? v === true : null),
}
const PROBES = [undefined, null, 0, -3, 1, 7, 0.037, '', 'x', 'true', 'false', true, false,
  [], [4, 5], { current: [1, 2], ratio: [1, 0.5] }, { x: [1], y: [2] }]

const same = (a, b) => (a === undefined || b === undefined ? a === b
  : typeof a === 'number' && typeof b === 'number' ? Object.is(a, b)
    : JSON.stringify(a) === JSON.stringify(b))

// The row fields a spec function reads, on every branch the probes open.
function rowFieldsOf(spec) {
  const seen = new Set()
  for (const v of PROBES) {
    spec(new Proxy({}, { get: (_, k) => { if (typeof k === 'string') seen.add(k); return v } }))
  }
  return [...seen].sort()
}

function describe(model, spec) {
  const fields = rowFieldsOf(spec)
  const blank = spec({})
  // key -> the row fields that move it on their own
  const movers = new Map(Object.keys(blank).map((k) => [k, []]))
  for (const f of fields) {
    const moved = new Set()
    for (const v of PROBES) {
      const out = spec({ [f]: v })
      if (Object.keys(out).join() !== Object.keys(blank).join())
        throw new Error(`${model}: row field '${f}' changes WHICH keys the spec has`)
      for (const k of Object.keys(out)) if (!same(out[k], blank[k])) moved.add(k)
    }
    for (const k of moved) movers.get(k).push(f)
  }
  const read = new Set()
  const rows = Object.keys(blank).sort().map((key) => {
    const m = movers.get(key)
    if (m.length !== 1)
      throw new Error(`${model}.${key}: moved by ${m.length} row fields (${m.join(', ')}), expected one`)
    const row = m[0]
    read.add(row)
    const hits = []
    for (const [kind, fn] of Object.entries(KINDS)) {
      const scaled = kind.startsWith('scaled')
      const p = scaled ? spec({ [row]: 1 })[key] : undefined
      if (scaled && !(typeof p === 'number' && p !== 1)) continue
      if (PROBES.every((v) => same(fn(v, p), spec({ [row]: v })[key])))
        hits.push(scaled ? { key, row, kind, scale: p } : { key, row, kind })
    }
    if (row.endsWith('_stated')) {
      const value = row.slice(0, -'_stated'.length)
      for (const [kind, fn] of Object.entries(GATED))
        if (PROBES.every((g) => PROBES.every((v) =>
          same(fn(v, g), spec({ [row]: g, [value]: v })[key])))) {
          hits.push({ key, row: value, gate: row, kind })
          read.add(value)
        }
    }
    if (hits.length !== 1)
      throw new Error(`${model}.${key} (row field '${row}'): ${hits.length} projections reproduce it`
        + ` (${hits.map((h) => h.kind).join(', ')}); teach crossref_spec_table.mjs this one`)
    return hits[0]
  })
  const unread = fields.filter((f) => !read.has(f))
  if (unread.length) throw new Error(`${model}: row fields read but not projected: ${unread.join(', ')}`)
  return rows
}

// Which model famFor puts in force. Only the magnetic family changes its spec with the original:
// asked over every device type crossref.js names, with each deciding field stated or not.
const DEVICE_TYPES = ['inductor', 'transformer', 'chipBead', 'commonModeChoke', 'cableCore']
const DECIDERS = { inductance: 1e-5, impedance_100mhz: 100, impedance_curve: { x: [1e6], y: [10] } }
function build() {
  const models = {}
  const bySpec = new Map()
  for (const f of XREF) {
    models[f.key] = { family: f.key, category: f.category, fields: describe(f.key, f.spec) }
    bySpec.set(f.spec, f.key)
  }
  const magneticModels = []
  for (const [, t] of magneticVariantFor.toString().matchAll(/device_type === '(\w+)'/g))
    if (!DEVICE_TYPES.includes(t)) throw new Error(`magneticVariantFor names '${t}': add it to DEVICE_TYPES`)
  for (const device_type of DEVICE_TYPES) {
    for (let bits = 0; bits < 8; ++bits) {
      const names = Object.keys(DECIDERS)
      const stated = names.filter((_, i) => bits & (1 << i))
      const f = famFor('magnetic', { device_type,
        ...Object.fromEntries(stated.map((n) => [n, DECIDERS[n]])) })
      if (!bySpec.has(f.spec)) {
        const name = `magnetic:${device_type}`
        models[name] = { family: 'magnetic', category: f.category, fields: describe(name, f.spec) }
        bySpec.set(f.spec, name)
      }
      magneticModels.push({ device_type, stated, model: bySpec.get(f.spec) })
    }
  }
  // Every other family must keep ONE spec whatever the original is, or the table lies about it.
  for (const f of XREF) {
    if (f.key === 'magnetic') continue
    for (const technology of ['zener', 'metalOxide', 'quartzCrystal', 'programmable', 'x'])
      for (const device_type of ['adc', 'analogSwitch', 'digitalIsolator', 'differenceAmplifier',
        'oscillator', 'crystal', 'x'])
        if (famFor(f.key, { technology, device_type }).spec !== f.spec)
          throw new Error(`${f.key}: the spec now depends on the original; teach the table its models`)
  }
  return { generatedBy: 'node tests/crossref_spec_table.mjs', magneticDeciders: Object.keys(DECIDERS),
    magneticModels, models }
}

function render(t) {
  const line = (o) => JSON.stringify(o)
  const models = Object.entries(t.models).map(([name, m]) =>
    `    ${line(name)}: {"family": ${line(m.family)}, "category": ${line(m.category)}, "fields": [\n`
    + m.fields.map((f) => `      ${line(f)}`).join(',\n') + '\n    ]}')
  return `{\n  "generatedBy": ${line(t.generatedBy)},\n`
    + `  "magneticDeciders": ${line(t.magneticDeciders)},\n`
    + `  "magneticModels": [\n${t.magneticModels.map((m) => `    ${line(m)}`).join(',\n')}\n  ],\n`
    + `  "models": {\n${models.join(',\n')}\n  }\n}\n`
}

const want = render(build())
if (process.argv.includes('--check')) {
  const have = fs.readFileSync(TABLE, 'utf8')
  if (have !== want) {
    const h = new Set(have.split('\n')), w = new Set(want.split('\n'))
    console.error('tests/fixtures/crossref_spec_table.json is not what web/src/crossref.js sends:')
    for (const l of w) if (!h.has(l)) console.error(`  crossref.js: ${l.trim()}`)
    for (const l of h) if (!w.has(l)) console.error(`  the table:   ${l.trim()}`)
    console.error('Regenerate it: node tests/crossref_spec_table.mjs')
    process.exit(1)
  }
  console.log('the spec table is what crossref.js sends')
} else {
  fs.writeFileSync(TABLE, want)
  console.log(`wrote ${TABLE}`)
}
