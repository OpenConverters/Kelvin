// Kelvin site e2e: engine boots, catalogue browses a real shard, the drawer
// Range-fetches a record, the recommender ranks deterministically, compare pins.
import { test, expect } from '@playwright/test'

test.describe('kelvin site', () => {
  test('boots the engine and browses the magnetic catalogue', async ({ page }) => {
    const errors = []
    page.on('pageerror', (e) => errors.push(String(e)))
    page.on('console', (m) => { if (m.type() === 'error') errors.push(m.text()) })

    await page.goto('/#/catalog/magnetic')
    await expect(page.locator('.led.ok')).toBeVisible({ timeout: 20_000 })
    await expect(page.locator('tbody tr').first()).toBeVisible({ timeout: 20_000 })
    // family cards show manifest counts
    const magCount = await page.locator('.fam-card.active .fam-count').textContent()
    expect(Number(magCount.replace(/,/g, ''))).toBeGreaterThan(1000)
    expect(errors).toEqual([])
  })

  test('a shard that cannot be cached still loads', async ({ page }) => {
    // The Cache API is an OPTIMISATION. Chrome refuses Cache entries for large
    // responses under some quota conditions, and every Kelvin family above ~2 MB
    // hit it (magnetic 12.5 MB, capacitor 31.7 MB). The put was unguarded, so the
    // rejection propagated out of the shard loader and the catalogue showed
    // "0/12 shards" and no parts — with the bytes already fetched and intact.
    // Force that failure and assert the catalogue still populates.
    await page.addInitScript(() => {
      // Break ONLY put(); match()/keys() must keep working, or the loader fails
      // for a different reason and the test proves nothing.
      Cache.prototype.put = async () => {
        throw new DOMException('forced for test', 'NetworkError')
      }
    })
    await page.goto('/#/catalog/magnetic')
    await expect(page.locator('tbody tr').first()).toBeVisible({ timeout: 30_000 })
    const rows = await page.locator('tbody tr').count()
    expect(rows).toBeGreaterThan(1)
  })

  test('numeric filter narrows the result set', async ({ page }) => {
    await page.goto('/#/catalog/magnetic')
    await expect(page.locator('tbody tr').first()).toBeVisible({ timeout: 20_000 })
    const before = await page.locator('.results-head .mono').first().textContent()
    const minL = page.locator('.num-filter').first().locator('input').first()
    await minL.fill('100u')
    await minL.press('Enter')
    await expect(async () => {
      const after = await page.locator('.results-head .mono').first().textContent()
      expect(after).not.toBe(before)
    }).toPass({ timeout: 10_000 })
    await expect(page.locator('.chips .chip.on')).toHaveCount(1)
  })

  test('part drawer Range-fetches the full record', async ({ page }) => {
    await page.goto('/#/catalog/mosfet')
    await expect(page.locator('tbody tr .mpn').first()).toBeVisible({ timeout: 20_000 })
    await page.locator('tbody tr').first().click()
    const drawer = page.getByTestId('part-drawer')
    await expect(drawer).toBeVisible()
    await expect(drawer.locator('.spec-table').first()).toBeVisible({ timeout: 15_000 })
    await expect(drawer.locator('.err')).toHaveCount(0)
    await page.keyboard.press('Escape')
    await expect(drawer).not.toBeVisible()
  })

  test('recommender ranks mosfets deterministically', async ({ page }) => {
    await page.goto('/#/recommend/mosfet')
    const inputs = page.locator('.req input:not([type=checkbox])')
    await inputs.nth(0).fill('60')
    await inputs.nth(1).fill('5')
    await inputs.nth(2).fill('100m')
    await page.getByRole('button', { name: 'Find parts' }).click()
    await expect(page.locator('.cand').first()).toBeVisible({ timeout: 30_000 })
    // deterministic engine: same question, same answer. XP10TN028YT since TAS 6bcb7bb corrected
    // the TI NexFET records (ABT #2426; owner-approved expectation change, 2026-11-15); SQ4064EY
    // since TAS 675f7e1 gave its record the datasheet curves (owner-approved, 2026-12-29)
    await expect(page.locator('.cand').first().locator('.mpn-link')).toHaveText('SQ4064EY')
    await expect(page.locator('.cand').first().locator('.meter.pass').first()).toBeVisible()
  })

  test('impossible spec shows the rejection histogram', async ({ page }) => {
    await page.goto('/#/recommend/mosfet')
    const inputs = page.locator('.req input:not([type=checkbox])')
    await inputs.nth(0).fill('10k')
    await inputs.nth(1).fill('500')
    await inputs.nth(2).fill('1m')
    await page.getByRole('button', { name: 'Find parts' }).click()
    await expect(page.locator('.rejections')).toBeVisible({ timeout: 30_000 })
    await expect(page.locator('.rej-row').first()).toBeVisible()
  })

  test('connector recommender gates on family and ranks by current margin', async ({ page }) => {
    await page.goto('/#/recommend/connector')
    await expect(page.getByRole('button', { name: 'Find parts' })).toBeVisible({ timeout: 30_000 })
    // family select is fed from the live facet
    const familySelect = page.locator('.field select').first()
    await expect(familySelect.locator('option', { hasText: 'terminalBlock' })).toHaveCount(1, { timeout: 15_000 })
    await familySelect.selectOption('terminalBlock')
    await page.locator('.req input:not([type=checkbox])').nth(1).fill('10') // current >= 10 A
    await page.getByRole('button', { name: 'Find parts' }).click()
    await expect(page.locator('.cand').first()).toBeVisible({ timeout: 30_000 })
    await expect(page.locator('.cand').first().locator('.chip', { hasText: 'terminalBlock' })).toBeVisible()
    await expect(page.locator('.cand').first().locator('.meter').first()).toBeVisible()
  })

  // Rewritten 2026-11-15 (owner-approved): timing and analog gained selectors, so their
  // Recommend tabs exist and a submit ranks real parts (it used to assert the tabs were hidden).
  test('timing and analog: catalogue browses, Recommend tabs rank parts', async ({ page }) => {
    const errors = []
    page.on('pageerror', (e) => errors.push(String(e)))
    page.on('console', (m) => { if (m.type() === 'error') errors.push(m.text()) })
    await page.goto('/#/catalog/timing')
    await expect(page.locator('tbody tr .mpn').first()).toBeVisible({ timeout: 20_000 })
    await expect(page.locator('.facet label', { hasText: 'quartzCrystal' })).toBeVisible()

    await page.goto('/#/recommend/mosfet')
    await page.reload()
    await expect(page.getByRole('button', { name: 'Find parts' })).toBeVisible({ timeout: 20_000 })
    await expect(page.locator('.fam-tab', { hasText: 'Timing' })).toHaveCount(1)
    await expect(page.locator('.fam-tab', { hasText: 'Analog' })).toHaveCount(1)

    // timing: a 16 MHz crystal, tolerance <= 30 ppm, 18 pF load
    await page.locator('.fam-tab', { hasText: 'Timing' }).click()
    const field = (re) => page.locator('label.field', { hasText: re }).locator('input')
    await field(/^\s*Frequency \(Hz\)/).fill('16M')
    await field(/Frequency match within/).fill('0')
    await field(/Frequency tolerance/).fill('30')
    await field(/Load capacitance/).fill('18p')
    await page.getByRole('button', { name: 'Find parts' }).click()
    await expect(page.locator('.cand').first()).toBeVisible({ timeout: 30_000 })
    expect(await page.locator('.cand').count()).toBeGreaterThan(1)
    await expect(page.locator('.cand .rank').first()).toBeVisible()

    // analog: a dual op-amp, GBW >= 10 MHz
    await page.locator('.fam-tab', { hasText: 'Analog' }).click()
    const typeSelect = page.locator('label.field', { hasText: 'Device type' }).locator('select')
    await expect(typeSelect.locator('option', { hasText: 'operationalAmplifier' })).toHaveCount(1, { timeout: 15_000 })
    await typeSelect.selectOption('operationalAmplifier')
    await field(/Channels/).fill('2')
    await field(/GBW/).fill('10M')
    await page.getByRole('button', { name: 'Find parts' }).click()
    await expect(page.locator('.cand').first()).toBeVisible({ timeout: 30_000 })
    expect(await page.locator('.cand').count()).toBeGreaterThan(1)
    expect(errors).toEqual([])
  })

  test('connectors browse with family facet', async ({ page }) => {
    await page.goto('/#/catalog/connector')
    await expect(page.locator('tbody tr .mpn').first()).toBeVisible({ timeout: 30_000 })
    await expect(page.locator('.facet label', { hasText: 'boardToBoard' })).toBeVisible()
  })

  test('cross-ref ranks substitutes from marked manufacturers deterministically', async ({ page }) => {
    const errors = []
    page.on('pageerror', (e) => errors.push(String(e)))
    page.on('console', (m) => { if (m.type() === 'error') errors.push(m.text()) })

    await page.goto('/#/crossref/mosfet')
    // pick the original by MPN search
    await page.locator('.mpn-search').fill('CSD18536')
    await page.locator('.hit', { hasText: 'CSD18536KCS' }).first().click({ timeout: 30_000 })
    await expect(page.getByTestId('original-card')).toBeVisible()
    // mark every other manufacturer and run the analytical ranker
    await expect(page.getByTestId('mfr-list').locator('.mfr-row').first()).toBeVisible({ timeout: 15_000 })
    await page.getByRole('button', { name: 'mark all others' }).click()
    await page.getByRole('button', { name: 'Find cross references' }).click()
    const table = page.getByTestId('xref-table')
    const dataRows = table.locator('tbody tr:not(.notes-row)')
    await expect(dataRows.first()).toBeVisible({ timeout: 30_000 })
    // every row carries a status chip and per-parameter verdict cells
    // the status chip now carries the industry-style GRADE (what work the swap costs)
    await expect(dataRows.first().locator('.chip')).toHaveText(
      /drop-in|minor review|major review|redesign|no substitute/)
    await expect(dataRows.first().locator('td.num').first()).toBeVisible()
    // physical-fit verdict is now part of every row
    await expect(dataRows.first().locator('td[class^="fp-"]')).toBeVisible()
    const mpns = await dataRows.locator('.mpn-link').allTextContents()
    // deterministic engine: re-running the same question returns the same answer. The first run's
    // table is marked, so what is compared is a table the second run built, not the text already
    // on screen (ABT #3947).
    await table.evaluate((el) => el.setAttribute('data-first-run', ''))
    await page.getByRole('button', { name: 'Find cross references' }).click()
    await expect(page.locator('[data-testid="xref-table"][data-first-run]')).toHaveCount(0)
    await expect(dataRows.first()).toBeVisible({ timeout: 30_000 })
    expect(await dataRows.locator('.mpn-link').allTextContents()).toEqual(mpns)
    expect(errors).toEqual([])
  })

  test('cross-ref table sorts by its columns and keeps the notes out of the way', async ({ page }) => {
    const errors = []
    page.on('pageerror', (e) => errors.push(String(e)))
    await page.goto('/#/crossref/mosfet')
    await page.locator('.mpn-search').fill('CSD18536')
    await page.locator('.hit', { hasText: 'CSD18536KCS' }).first().click({ timeout: 30_000 })
    await expect(page.getByTestId('mfr-list').locator('.mfr-row').first()).toBeVisible({ timeout: 15_000 })
    await page.getByRole('button', { name: 'mark all others' }).click()
    await page.getByRole('button', { name: 'Find cross references' }).click()
    const table = page.getByTestId('xref-table')
    const dataRows = table.locator('tbody tr:not(.notes-row)')
    await expect(dataRows.first()).toBeVisible({ timeout: 30_000 })
    // notes: none shown until asked for, then in full, then hidden again
    await expect(table.locator('.notes-row')).toHaveCount(0)
    const toggle = table.locator('.note-toggle').first()
    await expect(toggle).toHaveText(/^\d+ notes?$/)
    await toggle.click()
    await expect(table.locator('.notes-row li').first()).toBeVisible()
    await toggle.click()
    await expect(table.locator('.notes-row')).toHaveCount(0)
    // the ranking is the default order; each header sorts asc, desc, then back to it
    const ranks = () => dataRows.locator('td.rank').allTextContents()
    const ranked = await ranks()
    expect(ranked).toEqual([...ranked].sort())
    const mpns = () => dataRows.locator('.mpn-link').allTextContents()
    const byName = (a, b) => a.localeCompare(b, 'en', { numeric: true })
    const mpnHead = table.getByRole('columnheader', { name: 'MPN' })
    await mpnHead.click()
    await expect(mpnHead).toHaveAttribute('aria-sort', 'ascending')
    const asc = await mpns()
    expect(asc).toEqual([...asc].sort(byName))
    await mpnHead.click()
    await expect(mpnHead).toHaveAttribute('aria-sort', 'descending')
    const desc = await mpns()
    expect(desc).toEqual([...desc].sort((a, b) => byName(b, a)))
    await mpnHead.click()
    expect(await ranks()).toEqual(ranked)
    // a spec column: values in order by magnitude, rows that state none last both ways
    const col = await table.locator('thead th').evaluateAll((h) => h.findIndex((x) => /qg/i.test(x.textContent)))
    expect(col).toBeGreaterThan(3)
    const PREFIX = { p: 1e-12, n: 1e-9, '\u00b5': 1e-6, u: 1e-6, m: 1e-3, k: 1e3 }
    const num = (t) => { const m = /([\d.]+)\s*([pn\u00b5umk]?)/.exec(t); return m ? Number(m[1]) * (PREFIX[m[2]] ?? 1) : null }
    for (const sign of [1, -1]) {
      await table.locator('thead th').nth(col).click()
      const v = (await dataRows.locator(`td:nth-child(${col + 1})`).allTextContents()).map((t) => num(t.trim()))
      const stated = v.filter((x) => x !== null)
      expect(stated.length).toBeGreaterThan(5)
      expect(v.slice(0, stated.length)).toEqual(stated)
      for (let i = 1; i < stated.length; i++) expect((stated[i] - stated[i - 1]) * sign).toBeGreaterThanOrEqual(0)
    }
    expect(errors).toEqual([])
  })

  test('stats tab opens the all-families overview, a family opens its survey', async ({ page }) => {
    await page.goto('/')
    await page.locator('nav.modes').getByRole('button', { name: 'Stats' }).click()
    await expect(page).toHaveURL(/#\/stats$/)
    await expect(page.locator('.stats-home .tile-value').first()).toBeVisible()
    await expect(page.locator('.stats-home .bar-row')).toHaveCount(12)
    await expect(page.locator('.hist')).toHaveCount(0)
    await page.locator('.stats-home .bar-row', { hasText: 'Magnetics' }).click()
    await expect(page).toHaveURL(/#\/stats\/magnetic$/)
    await expect(page.locator('.hist svg rect').first()).toBeVisible({ timeout: 30_000 })
    await page.getByRole('button', { name: '‹ All stats' }).click()
    await expect(page).toHaveURL(/#\/stats$/)
    await expect(page.locator('.stats-home')).toBeVisible()
  })

  test('stats view renders tiles, vendor share and histograms', async ({ page }) => {
    await page.goto('/#/stats/magnetic')
    await expect(page.locator('.tile-value').first()).toBeVisible({ timeout: 30_000 })
    await expect(page.locator('.bar-row').first()).toBeVisible()
    await expect(page.locator('.hist svg rect').first()).toBeVisible({ timeout: 20_000 })
    const parts = await page.locator('.tile-value').first().textContent()
    expect(Number(parts.replace(/,/g, ''))).toBeGreaterThan(1000)
  })

  test('pins overlay curves in compare', async ({ page }) => {
    await page.goto('/#/catalog/magnetic')
    await expect(page.locator('tbody tr .mpn').first()).toBeVisible({ timeout: 20_000 })
    const firstBefore = await page.locator('tbody tr .mpn').first().textContent()
    // chip beads carry impedance curves
    await page.locator('.facet label', { hasText: 'chipBead' }).locator('input').check()
    await expect(page.locator('.chips .chip.on')).toHaveCount(1)
    // wait for the FILTERED rows (pinning the stale pre-filter rows would compare inductors)
    await expect(page.locator('tbody tr .mpn').first()).not.toHaveText(firstBefore, { timeout: 10_000 })
    // the catalogue's default order is random (owner, 2026-11-15): narrow to the Würth 742792
    // beads the test pinned in file order before, and sort by MPN so the same two are pinned
    // every run (owner-approved test change, 2026-11-15). Both are named since 2026-12-13
    // (owner-approved): 742792903, picked by position, states a single |Z| point, so the |Z|
    // chart held one part; 74279201 and 742792011 both state the |Z|, R and X curves.
    await page.getByPlaceholder('search part number').fill('74279201')
    await expect(page.locator('tbody tr .mpn').first()).toContainText('74279201', { timeout: 10_000 })
    await page.locator('th.sortable', { hasText: 'MPN' }).click()
    await expect(page.locator('th.sorted-asc', { hasText: 'MPN' })).toBeVisible()
    await page.waitForLoadState('networkidle')
    for (const mpn of ['74279201', '742792011'])
      await page.locator('tbody tr').filter({ has: page.getByText(mpn, { exact: true }) }).locator('.pin-btn').click()
    await page.getByRole('button', { name: /overlay curves/ }).click()
    await expect(page.locator('.overlay-grid .curve').first()).toBeVisible({ timeout: 20_000 })
    // Every overlay chart shows BOTH pinned parts. Counted per chart (owner-approved change,
    // 2026-11-13): chip beads now carry |Z|, R and X curves, so the page holds three charts and
    // a page-wide count of 2 no longer measured "both parts are overlaid".
    const charts = page.locator('.overlay-grid > *')
    const n = await charts.count()
    expect(n).toBeGreaterThan(0)
    for (let i = 0; i < n; i++) await expect(charts.nth(i).locator('.legend-item')).toHaveCount(2)
  })
})
