"""A stand-in Kelvin engine for the lookup tests: browse() over a list of rows, for the Python
server and, as a kelvin.js module, for the Node cross-reference worker.

It covers what those lookups ask of the real engine (src/Browse.hpp): `mpn` is a substring of the
MPN or an orderable code, `mpnExact` equals one of them, case ignored; `manufacturer` is a list of
exact names; an unknown filter is refused; a page is at most 1,000 rows. The rows are made up:
these tests are about which rows are found, not about any part's data.
"""

import json
import shutil
import subprocess
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent


def part(mpn, manufacturer, **fields):
    return {"mpn": mpn, "manufacturer": manufacturer, **fields}


def numbered(rows):
    return [{**r, "lineno": i, "line": i, "srcOffset": 0, "srcLength": 0}
            for i, r in enumerate(rows)]


def browse(rows, query):
    filters = dict(query.get("filters") or {})
    sub, exact = filters.pop("mpn", None), filters.pop("mpnExact", None)
    makers = filters.pop("manufacturer", None)
    assert not filters, f"unknown filter {filters}"

    def names(r):
        return [n.lower() for n in [r["mpn"], *(r.get("orderCodes") or [])]]

    hits = [r for r in rows
            if (sub is None or any(sub.lower() in n for n in names(r)))
            and (exact is None or exact.lower() in names(r))]
    page = {}
    if query.get("withFacets"):
        counts = {}
        for r in hits:                                 # over every filter but the maker's own
            counts[r["manufacturer"]] = counts.get(r["manufacturer"], 0) + 1
        values = sorted(([m, n] for m, n in counts.items()), key=lambda v: (-v[1], v[0]))
        top = query.get("facetTop", 100)
        page["facets"] = {"manufacturer": {"values": values[:top],
                                           "omitted": len(values[top:])}}
    if makers is not None:
        hits = [r for r in hits if r["manufacturer"] in makers]
    start = query.get("offset", 0)
    return {**page, "total": len(hits),
            "rows": hits[start:start + min(query.get("limit", 50), 1000)]}


# The same engine as the module xref.mjs loads. Only the filters above and numeric ranges are
# known. The ranker returns every candidate, in pool order.
_KELVIN_JS = """
import { readFileSync } from 'node:fs'
const ROWS = JSON.parse(readFileSync(new URL('./rows.json', import.meta.url), 'utf8'))
const names = (r) => [r.mpn, ...(r.orderCodes ?? [])].map((n) => n.toLowerCase())
function browse(family, text) {
  const q = JSON.parse(text)
  const { mpn, mpnExact, manufacturer, ...ranges } = q.filters ?? {}
  for (const [k, v] of Object.entries(ranges)) {
    if (typeof v !== 'object' || Array.isArray(v) || !ROWS.some((r) => k in r)) {
      return `Exception: browse: unknown filter field '${k}'`
    }
  }
  let hits = ROWS.filter((r) =>
    (mpn === undefined || names(r).some((n) => n.includes(mpn.toLowerCase())))
    && (mpnExact === undefined || names(r).includes(mpnExact.toLowerCase()))
    && Object.entries(ranges).every(([k, v]) => r[k] >= (v.min ?? -Infinity) && r[k] <= (v.max ?? Infinity)))
  const out = {}
  if (q.withFacets) {
    const counts = new Map()
    for (const r of hits) counts.set(r.manufacturer, (counts.get(r.manufacturer) ?? 0) + 1)
    const values = [...counts].sort((a, b) => b[1] - a[1])
    out.facets = { manufacturer: { values: values.slice(0, q.facetTop ?? 100),
                                   omitted: Math.max(0, values.length - (q.facetTop ?? 100)) } }
  }
  if (manufacturer) hits = hits.filter((r) => manufacturer.includes(r.manufacturer))
  const at = q.offset ?? 0
  return JSON.stringify({ ...out, total: hits.length,
                          rows: hits.slice(at, at + Math.min(q.limit ?? 50, 1000)) })
}
export default async () => ({
  load_shard: () => '{}',
  browse,
  cross_reference_rows: (category, family, original, candidates) => {
    const c = JSON.parse(candidates)
    return JSON.stringify({ candidates: c.map((x) => ({ _key: x._key, mpn: x.mpn, status: 'recommended' })),
                            rowCurves: Object.fromEntries(c.map((x) => [x._key, {}])) })
  },
})
"""


class XrefWorker:
    """The repo's own xref.mjs and crossref.js in a scratch tree, on the engine above."""

    def __init__(self, root: Path, family: str, rows: list[dict]):
        (root / "mcp").mkdir()
        shutil.copy(REPO / "mcp" / "xref.mjs", root / "mcp")
        shutil.copytree(REPO / "web" / "src", root / "web" / "src")
        (root / "web" / "package.json").write_text('{"type": "module"}')
        public = root / "web" / "public"
        (public / "kelvin").mkdir(parents=True)
        (public / "kelvin" / f"{family}.kidx").write_text("")
        (public / "kelvin.js").write_text(_KELVIN_JS)
        (public / "rows.json").write_text(json.dumps(numbered(rows)))
        self.family = family
        self.proc = subprocess.Popen(["node", str(root / "mcp" / "xref.mjs")], text=True,
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        assert json.loads(self.proc.stdout.readline())["ready"]

    def __call__(self, op="crossref", **request) -> dict:
        self.proc.stdin.write(json.dumps({"id": 1, "op": op, "family": self.family,
                                          **request}) + "\n")
        self.proc.stdin.flush()
        return json.loads(self.proc.stdout.readline())

    def stop(self):
        self.proc.stdin.close()
        self.proc.wait(timeout=10)
        self.proc.stdout.close()
