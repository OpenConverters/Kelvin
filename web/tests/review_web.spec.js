// The web findings of the 2026-12-22 review (ABT #3945): late results, refused limits, incomplete
// forms, a failed manifest, keyboard access, pins of two makers.
import { test, expect } from '@playwright/test'

const row = (page) => page.locator('tbody tr').first()

test('a failed manifest request is retried without a reload', async ({ page }) => {
  let n = 0
  await page.route('**/kelvin/manifest.json', (r) => (n++ < 2 ? r.abort() : r.continue()))
  await page.goto('/#/catalog/mosfet')
  await expect(row(page)).toContainText(/\w/, { timeout: 40_000 })
  await expect(page.locator('.led.ok')).toBeVisible({ timeout: 40_000 })
  expect(n).toBeGreaterThan(2)
})

test('an incomplete form says what is missing, a wrong unit is refused', async ({ page }, info) => {
  await page.goto('/#/recommend/diode')
  await page.getByRole('button', { name: 'Find parts' }).click()
  await expect(page.locator('.form-errs')).toContainText('Vrrm >= is required')
  await page.getByLabel(/Vrrm/).fill('100')
  await page.getByLabel(/If >=/).fill('3')
  await page.getByLabel(/Qrr/).fill('50nA')
  await page.getByRole('button', { name: 'Find parts' }).click()
  await expect(page.locator('.form-errs')).toContainText('"50nA" is not in C')
  await page.screenshot({ path: info.outputPath('form.png') })
  await page.getByLabel(/Qrr/).fill('50nC')
  await expect(page.locator('.form-errs')).toHaveCount(0)
  await page.getByRole('button', { name: 'Find parts' }).click()
  await expect(page.locator('.cand').first()).toBeVisible({ timeout: 30_000 })
})

test('results of the family left behind are dropped', async ({ page }) => {
  let release
  const gate = new Promise((r) => { release = r })
  await page.goto('/#/recommend/controller')
  await expect(page.locator('.led.ok')).toBeVisible({ timeout: 30_000 })
  await page.route('**/kelvin/mosfet.kidx*', async (r) => { await gate; await r.continue() })
  await page.getByRole('button', { name: /mosfet/i }).first().click()
  await page.getByLabel(/Vds/).fill('60')
  await page.getByLabel(/Id >=/).fill('5')
  await page.getByLabel(/Rds/).fill('100m')
  await page.getByRole('button', { name: 'Find parts' }).click()
  await expect(page.getByRole('button', { name: 'balancing…' })).toBeVisible()
  await page.getByRole('button', { name: /diode/i }).first().click()
  await expect(page.getByRole('button', { name: 'Find parts' })).toBeEnabled()
  release()
  await page.waitForTimeout(4000)
  await expect(page.locator('.cand')).toHaveCount(0)
})

test('sort headers and rows answer the keyboard; a refused filter is reported', async ({ page }, info) => {
  await page.goto('/#/catalog/mosfet')
  await expect(page.locator('tbody .mpn').first()).toBeVisible({ timeout: 30_000 })
  const vds = page.locator('th', { hasText: 'Vds' })
  await vds.focus()
  await page.keyboard.press('Enter')
  await expect(vds).toHaveAttribute('aria-sort', 'ascending')
  await page.keyboard.press('Space')
  await expect(vds).toHaveAttribute('aria-sort', 'descending')
  await expect(row(page)).toContainText('kV') // the re-sorted rows are in
  const min = page.locator('.num-filter').first().locator('input').first()
  await min.fill('60 A')
  await min.press('Enter')
  await expect(page.locator('.refused')).toContainText('"60 A" is not in V')
  await page.waitForTimeout(600) // the refused limit still re-runs the query (150 ms debounce)
  await row(page).focus()
  await page.screenshot({ path: info.outputPath('catalog.png') })
  await page.keyboard.press('Enter')
  await expect(page.getByTestId('part-drawer').locator('.spec-table').first()).toBeVisible({ timeout: 20_000 })
  await expect(page.getByTestId('part-drawer')).toContainText('(max)')
  await page.screenshot({ path: info.outputPath('drawer.png') })
})

test('a small tolerance reads in percent', async ({ page }) => {
  await page.goto('/#/catalog/resistor')
  await expect(page.locator('tbody .mpn').first()).toBeVisible({ timeout: 60_000 })
  const max = page.locator('.num-filter', { hasText: 'tol' }).first().locator('input').nth(1)
  await max.fill('0.1%')
  await max.press('Enter')
  await expect(page.locator('.chips .chip.on')).toContainText('0.1 %')
  await expect(page.locator('.table-wrap.busy')).toHaveCount(0)
  await row(page).click()
  const strip = page.getByTestId('part-drawer').locator('.kv-strip')
  await expect(strip).toContainText('%')
  await expect(strip).not.toContainText('m%')
})
