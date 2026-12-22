// App state (no router, no pinia — the family pattern is a single reactive module).
import { reactive, watch } from 'vue'
import { fetchRecord } from './engine.js'
import { trackEvent } from './telemetry.js'

// Validated categorical series palette (dataviz six-checks vs the panel surface).
// Fixed order; a pinned part keeps its color for the life of the pin.
export const KSERIES = ['#3b8fdb', '#c77b28', '#26a0b5', '#b08d22', '#7d74d6', '#c25580']
export const MAX_PINS = KSERIES.length

export const store = reactive({
  view: 'home', // home | catalog | recommend | crossref | compare | stats
  family: 'magnetic',
  statsHome: true, // stats view: the all-families overview (true) or one family's survey (false)
  pins: [], // [{family, mpn, manufacturer, srcOffset, srcLength, color}]
  pinNote: '',
  drawer: null, // {family, mpn, manufacturer, srcOffset, srcLength}
})

// A part is its family, maker and part number: two makers use the same number for different parts.
export const pinKey = (family, part) => JSON.stringify([family, part?.manufacturer ?? null, part?.mpn])
const samePart = (family, part) => (p) => pinKey(p.family, p) === pinKey(family, part)

export function isPinned(family, part) {
  return store.pins.some(samePart(family, part))
}

export function pinColor(family, part) {
  return store.pins.find(samePart(family, part))?.color ?? null
}

// Pins live within ONE family at a time (curves are only comparable within a family).
export function togglePin(family, part) {
  store.pinNote = ''
  const i = store.pins.findIndex(samePart(family, part))
  if (i >= 0) {
    store.pins.splice(i, 1)
    trackEvent('unpin', { target: part.mpn, family, manufacturer: part.manufacturer })
    return
  }
  trackEvent('pin', { target: part.mpn, family, manufacturer: part.manufacturer })
  if (store.pins.length && store.pins[0].family !== family) {
    store.pins.splice(0)
    store.pinNote = 'Compare tray cleared — pins compare within one family.'
  }
  if (store.pins.length >= MAX_PINS) {
    store.pinNote = `Compare tray holds ${MAX_PINS} parts — unpin one first.`
    return
  }
  const used = new Set(store.pins.map((p) => p.color))
  const color = KSERIES.find((c) => !used.has(c))
  store.pins.push({
    family,
    mpn: part.mpn,
    manufacturer: part.manufacturer,
    srcOffset: part.srcOffset,
    srcLength: part.srcLength,
    color,
  })
}

export function clearPins() {
  store.pins.splice(0)
  store.pinNote = ''
}

// ── record cache (Range slices are small; keep the session's reads) ───────────
const _records = new Map() // `${family}:${srcOffset}` -> Promise<record>
export function record(family, srcOffset, srcLength) {
  const key = `${family}:${srcOffset}`
  if (!_records.has(key)) {
    _records.set(key, fetchRecord(family, srcOffset, srcLength).catch((e) => {
      _records.delete(key)
      throw e
    }))
  }
  return _records.get(key)
}

// ── URL state: #/<view>/<family> (shareable mode+family; filters stay in-page) ─
export function syncUrl() {
  watch(
    () => [store.view, store.family, store.statsHome],
    ([view, family, statsHome]) => {
      // home is the bare site root: no family to carry, so no hash at all
      if (view === 'home') {
        if (location.hash) history.replaceState(null, '', location.pathname + location.search)
        return
      }
      const h = view === 'stats' && statsHome ? '#/stats' : `#/${view}/${family}`
      if (location.hash !== h) history.replaceState(null, '', h)
    },
    { immediate: true },
  )
  // Interaction telemetry for mode + family switches. Not `immediate` — the
  // initial view/family is already captured by `app_open`; this records only
  // real user navigation (header tabs, family strips, tray CTA, hash nav).
  watch(() => store.view, (to, from) => trackEvent('view_switch', { target: to, from }))
  watch(() => store.family, (to, from) => trackEvent('family_switch', { target: to, from }))
}

export function restoreFromUrl(validFamilies) {
  if (location.hash === '' || location.hash === '#' || location.hash === '#/' || location.hash === '#/home') {
    store.view = 'home'
    return
  }
  if (location.hash === '#/stats') {
    store.view = 'stats'
    store.statsHome = true
    return
  }
  const m = location.hash.match(/^#\/(catalog|recommend|crossref|compare|stats)\/([a-z]+)$/)
  if (!m) return
  store.view = m[1]
  if (validFamilies.includes(m[2])) store.family = m[2]
  if (m[1] === 'stats') store.statsHome = false
}

// Back/forward + pasted #-links switch views without a reload. syncUrl writes via
// replaceState (which never fires hashchange), so this can't loop.
export function bindHashNavigation(validFamilies) {
  window.addEventListener('hashchange', () => restoreFromUrl(validFamilies))
}
