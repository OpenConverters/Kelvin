import { test, expect } from '@playwright/test'

test.setTimeout(180000)

const LOAD_TIMEOUT = 60_000
const CATALOG = '/#/catalog/bjt'
const isShard = (url, family) => new URL(url).pathname.endsWith(`/kelvin/${family}.kidx`)

test('a poisoned shard cache repairs itself', async ({ page }) => {
  // Every Cache Storage read the page makes, and whether it hit. Without this the test cannot
  // tell a repair from a poisoned entry the app never looked at: both end with a full table.
  await page.addInitScript(() => {
    const match = Cache.prototype.match
    window.__cacheReads = []
    Cache.prototype.match = async function (req, opts) {
      const hit = await match.call(this, req, opts)
      const url = new URL(typeof req === 'string' ? req : req.url, location.href).href
      window.__cacheReads.push({ url, hit: hit !== undefined })
      return hit
    }
  })

  // The url to poison is the one the app itself asks for: engine.js builds it from the
  // manifest's buildId and the engine's own shard_format_version(). A version written here
  // goes stale at the next format bump, and the test then passes without testing anything.
  const firstRequest = page.waitForRequest((r) => isShard(r.url(), 'bjt'))
  await page.goto(CATALOG)
  const url = (await firstRequest).url()
  expect(new URL(url).searchParams.get('v')).toMatch(/^\d+$/)
  await expect(page.locator('tbody tr').nth(10)).toBeVisible({ timeout: LOAD_TIMEOUT })

  // Exactly the state a user was left in: the CURRENT url holding the WRONG bytes, stored
  // while the server was briefly serving a different file. A DIFFERENT family's shard stands
  // in for the bjt one.
  const size = await page.evaluate(async (url) => {
    const c = await caches.open('kelvin-shards')
    const good = await c.match(url)
    if (!good) throw new Error(`the app did not cache ${url}`)
    const res = await fetch(url.replace('/bjt.kidx', '/varistor.kidx'))
    if (!res.ok) throw new Error(`varistor shard: HTTP ${res.status}`)
    const wrong = await res.arrayBuffer()
    await c.put(url, new Response(wrong))
    return { good: (await good.arrayBuffer()).byteLength, wrong: wrong.byteLength }
  }, url)
  expect(size.wrong).not.toBe(size.good)

  const repair = page.waitForRequest((r) => r.url() === url, { timeout: LOAD_TIMEOUT })
  await page.reload()
  await repair
  await expect(page.locator('tbody tr').nth(10)).toBeVisible({ timeout: LOAD_TIMEOUT })

  // The app read the poisoned entry, and what it left in its place is the right shard.
  const after = await page.evaluate(async (url) => {
    const reads = window.__cacheReads.filter((r) => r.url === url)
    const entry = await (await caches.open('kelvin-shards')).match(url)
    return { reads, size: entry ? (await entry.arrayBuffer()).byteLength : null }
  }, url)
  expect(after.reads[0]).toEqual({ url, hit: true })
  expect(after.size).toBe(size.good)
})
