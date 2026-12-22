// Engine worker: hosts the Kelvin WASM module off the main thread so browsing a
// 200k-row shard never freezes the UI. Pure RPC — {id, fn, args} in,
// {id, ok, result|error} out. All results are the engine's raw strings; the
// "Exception: " protocol is handled by the caller (engine.js).

let enginePromise = null
let attempts = 0

function engine() {
  if (!enginePromise) {
    // A failed load is retryable, not cached. The browser's module map may keep the failure of a
    // URL, so a retry asks for a new one.
    const url = new URL('kelvin.js', self.location.origin + '/')
    if (attempts++) url.searchParams.set('retry', attempts)
    enginePromise = import(/* @vite-ignore */ url.href).then((m) => m.default())
    enginePromise.catch(() => { enginePromise = null })
  }
  return enginePromise
}

self.onmessage = async (ev) => {
  const { id, fn, args } = ev.data
  try {
    const M = await engine()
    if (fn === '__init__') {
      self.postMessage({ id, ok: true, result: 'ready' })
      return
    }
    const out = M[fn](...args)
    self.postMessage({ id, ok: true, result: out })
  } catch (e) {
    self.postMessage({ id, ok: false, error: e?.message ?? String(e) })
  }
}
