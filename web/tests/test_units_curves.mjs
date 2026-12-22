// Reading typed limits, labelling toleranced figures, comparing raw values, pin identity (ABT #3945).
//   node web/tests/test_units_curves.mjs
import assert from 'node:assert/strict'
import { parseQuantity, parseProblem, Parse, si } from '../src/units.js'
import { specRows, fmtSpec, compareSpec } from '../src/curves.js'

const ok = (t, u, v) => assert.deepEqual(parseQuantity(t, u), { status: Parse.OK, value: v }, `${t} in ${u}`)
const no = (t, u, s) => assert.equal(parseQuantity(t, u).status, s, `${t} in ${u}`)
ok('50nC', 'C', 50e-9); ok('50n', 'C', 50e-9); ok('4u7', 'F', 4.7e-6); ok('4u7F', 'F', 4.7e-6)
ok('2k2', 'Ω', 2200); ok('10 mΩ', 'Ω', 0.01); ok('100 mohm', 'Ω', 0.1); ok('80kHz', 'Hz', 80e3)
ok('100 khz', 'Hz', 100e3); ok('10v', 'V', 10); ok('100f', 'F', 100e-15); ok('100F', 'F', 100)
ok('100nf', 'F', 100e-9); ok('1MS/s', 'S/s', 1e6); ok('5%', '%', 5); ok('25 °C', '°C', 25); ok('-40', '°C', -40)
ok('5mm', 'mm', 5); ok('1e-6', 'H', 1e-6); ok('0.33', '', 0.33); ok('5 A', 'A', 5)
no('50nC', 'A', Parse.UNIT_MISMATCH); no('10V', 'A', Parse.UNIT_MISMATCH); no('5 V', '', Parse.UNIT_MISMATCH)
no('4,7u', 'F', Parse.UNREADABLE); no('abc', 'V', Parse.UNREADABLE); no('5m', 'mm', Parse.UNIT_MISMATCH)
no('', 'V', Parse.EMPTY); no(null, 'V', Parse.EMPTY)
assert.match(parseProblem('Qrr <=', '50nA', 'C', Parse.UNIT_MISMATCH), /Qrr <=.*50nA.*C/)
assert.equal(si(0.1, '%'), '0.1 %'); assert.equal(si(12500, 'ppm'), '12500 ppm'); assert.equal(si(0.052, 'Ω'), '52 mΩ')

const rec = (electrical) => ({ x: { manufacturerInfo: { datasheetInfo: { electrical } } } })
const row = (v) => specRows(rec({ onResistance: v }))[0]
assert.equal(fmtSpec(row({ maximum: 0.01 })), '10 mΩ (max)'); assert.equal(fmtSpec(row({ minimum: 0.01 })), '10 mΩ (min)')
assert.equal(fmtSpec(row({ nominal: 0.01, maximum: 0.02 })), '10 mΩ (nom)')
assert.equal(fmtSpec(row({ minimum: 1, maximum: 3 })), '2 Ω (mid)')

const cmp = (...v) => compareSpec(v.map((x) => (x == null ? null : row(x))))
for (const pair of [[25e6, 25.00125e6], [{ nominal: 1, maximum: 2 }, { nominal: 1, maximum: 3 }], [{ maximum: 1 }, { nominal: 1 }]]) {
  const r = cmp(...pair)
  assert.equal(r.diff, true); assert.notEqual(r.texts[0], r.texts[1])
}
assert.equal(cmp(0.1 + 0.2, 0.3).diff, false); assert.deepEqual(cmp(1, null), { texts: ['1', null], diff: false })
console.log('units / curves: ok')
