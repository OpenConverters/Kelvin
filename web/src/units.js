// SI-engineering formatting + unit-aware input parsing ("4.7u", "4u7", "10 mΩ", "2k2").

const PREFIXES = [
  { exp: 12, sym: 'T' }, { exp: 9, sym: 'G' }, { exp: 6, sym: 'M' },
  { exp: 3, sym: 'k' }, { exp: 0, sym: '' }, { exp: -3, sym: 'm' },
  { exp: -6, sym: 'µ' }, { exp: -9, sym: 'n' }, { exp: -12, sym: 'p' },
  { exp: -15, sym: 'f' },
]

// 4.7e-6, 'H' -> "4.7 µH"; 0.052, 'Ω' -> "52 mΩ"; null -> "—"
export function si(value, unit = '', digits = 3) {
  if (value == null || Number.isNaN(value)) return '—'
  if (value === 0) return unit ? `0 ${unit}` : '0'
  const sign = value < 0 ? '-' : ''
  const abs = Math.abs(value)
  if (NO_PREFIX.has(unit)) return `${sign}${Number(abs.toPrecision(Math.max(digits, 4)))} ${unit}`
  let p = PREFIXES[PREFIXES.length - 1]
  for (const cand of PREFIXES) {
    if (abs >= Math.pow(10, cand.exp)) { p = cand; break }
  }
  const scaled = abs / Math.pow(10, p.exp)
  // exponent fell outside the table (ultra small/large): plain exponential
  if (scaled >= 1000 || !Number.isFinite(scaled)) return `${sign}${abs.toExponential(2)} ${unit}`.trim()
  // Number() round-trip kills both trailing zeros and toPrecision's "1.0e+2" form
  const s = String(Number(scaled.toPrecision(digits)))
  return `${sign}${s} ${p.sym}${unit}`.trim()
}

const MULT = {
  T: 1e12, G: 1e9, M: 1e6, k: 1e3, K: 1e3,
  m: 1e-3, u: 1e-6, 'µ': 1e-6, 'μ': 1e-6, n: 1e-9, p: 1e-12, f: 1e-15,
}

// The spellings accepted for each unit a form asks for. Lower case is accepted too, except where
// it would collide with a prefix (see unitOf).
const UNIT_SPELLINGS = {
  'Ω': ['Ω', '\u2126', 'ohm', 'ohms'], Hz: ['Hz'], H: ['H'], F: ['F'], A: ['A'], V: ['V'], W: ['W'],
  C: ['C'], s: ['s'], J: ['J'], m: ['m'], mm: ['mm'], '%': ['%'], ppm: ['ppm'], dB: ['dB'],
  bits: ['bits', 'bit'], '°C': ['°C', 'degC', 'C'], 'V/s': ['V/s'], 'S/s': ['S/s', 'sps'],
}
// Units that never carry an SI prefix: "100 m%" and "1 kppm" are nobody's notation.
const NO_PREFIX = new Set(['%', 'ppm', '°C', 'dB', 'bits', 'LSB', 'mm', 'ppm/K'])

export const Parse = Object.freeze({
  OK: 'ok', EMPTY: 'empty', UNREADABLE: 'unreadable', UNIT_MISMATCH: 'unitMismatch',
})

// The unit `text` names: `unit` itself first ("C" is a coulomb in a charge field, a degree in a
// temperature one), then any other known unit; null when it names none.
function unitOf(text, unit) {
  const names = (u, fold) => (UNIT_SPELLINGS[u] ?? [u]).some((x) => (fold ? x.toLowerCase() === text.toLowerCase() : x === text))
  for (const fold of [false, true]) {
    if (unit && names(unit, fold)) return unit
    const other = Object.keys(UNIT_SPELLINGS).find((u) => names(u, fold))
    if (other) return other
  }
  return null
}

// "4.7u" | "4u7" | "10 mΩ" | "2k2" | "50nC" | "3.3" | "1e-6" read as a quantity in `unit`.
// Returns {status: Parse.*, value}: value is a number only when status is OK. A unit that is
// written must be the field's own; it is never dropped to make the number fit.
export function parseQuantity(text, unit = '') {
  const s = text == null ? '' : String(text).trim()
  if (s === '') return { status: Parse.EMPTY, value: null }
  const fail = (status) => ({ status, value: null })
  let number, tail
  const rkm = s.match(/^([+-]?\d+)([TGMkKmuµμnpf])(\d+)\s*(.*)$/) // 4u7 / 2k2
  if (rkm) {
    number = parseFloat(`${rkm[1]}.${rkm[3]}`)
    tail = rkm[2] + rkm[4]
  } else {
    const m = s.match(/^([+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?)\s*(.*)$/)
    if (!m) return fail(Parse.UNREADABLE)
    number = parseFloat(m[1])
    tail = m[2]
  }
  if (!Number.isFinite(number)) return fail(Parse.UNREADABLE)
  const ok = (mult) => ({ status: Parse.OK, value: mult < 1 ? number / Math.round(1 / mult) : number * mult })
  if (tail === '') return ok(1)
  const exact = !rkm && (UNIT_SPELLINGS[unit] ?? [unit]).includes(tail)
  if (exact) return ok(1)
  // A leading prefix letter is a prefix: "100f" is femto, never 100 farad.
  const mult = MULT[tail[0]]
  if (mult !== undefined && !(NO_PREFIX.has(unit) && !rkm && unitOf(tail, unit))) {
    const rest = tail.slice(1).trim()
    if (rest === '') return NO_PREFIX.has(unit) ? fail(Parse.UNREADABLE) : ok(mult)
    const named = unitOf(rest, unit)
    if (named && named === unit && !NO_PREFIX.has(unit)) return ok(mult)
    if (named) return fail(Parse.UNIT_MISMATCH)
  }
  if (rkm) return fail(Parse.UNREADABLE)
  const named = unitOf(tail, unit)
  if (named === null) return fail(Parse.UNREADABLE)
  return named === unit ? ok(1) : fail(Parse.UNIT_MISMATCH)
}

// What to tell the user about a field that did not read; null when there is nothing to say.
export function parseProblem(label, text, unit, status) {
  if (status === Parse.UNREADABLE) return `${label}: can't read "${text}"${unit ? ` as a value in ${unit}` : ''}`
  if (status === Parse.UNIT_MISMATCH) return `${label}: "${text}" is not in ${unit || 'plain numbers (this field has no unit)'}`
  return null
}

export function pct(x, digits = 0) {
  if (x == null || Number.isNaN(x)) return '—'
  return `${(x * 100).toFixed(digits)}%`
}
