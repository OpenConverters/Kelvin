"""sitemap.xml for the per-part pages (ABT #1915).

    KELVIN_TAS_DATA_DIR=... python3 mcp/sitemaps.py [OUT_DIR]     # default ~/.kelvin/sitemaps

Writes one sitemap index plus sitemap-<family>-<n>.xml files of at most URLS_PER_FILE part URLs
(the protocol allows 50,000), enumerating the SAME rows the part page can serve — the engine's
shard, not the raw NDJSON — so every URL listed resolves. server.py serves the directory at
/sitemap.xml and /sitemap-*.xml. Rebuilt on every data deploy; the index records the data
version it was built from, and the server refuses to serve a directory built from another one.

The same walk writes parts-<family>.idx beside the sitemaps: every row of the family, findable by
exact MPN without loading the family. The part pages read it (server.py) instead of searching the
shard, because a crawler asking for 100k pages a day otherwise makes the server hold every shard
in memory (2.8 GB, ABT #1915 follow-up, 2026-12-09). Format below, at PartIndexWriter.
"""

from __future__ import annotations

import enum
import json
import mmap
import os
import struct
import sys
import zlib
from collections import Counter
from pathlib import Path
from urllib.parse import quote
from xml.sax.saxutils import escape

URLS_PER_FILE = 40_000
PAGE = 1000                         # the engine's browse() maximum


def default_dir() -> Path:
    return Path(os.environ.get("KELVIN_SITEMAP_DIR", "").strip() or Path.home() / ".kelvin/sitemaps")


def family_rows(S, family: str):
    """Every row (that has an MPN) of one family, as browse returns it, in shard order."""
    offset = 0
    while True:
        page = S._browse(family, {"limit": PAGE, "offset": offset})
        rows = page.get("rows") or []
        for r in rows:
            if r.get("mpn"):
                yield r
        offset += len(rows)
        if len(rows) < PAGE or offset >= page.get("total", offset):
            return


# --- the exact-MPN part index ------------------------------------------------------------------
#
#   header   "<8s16sIIQQQQ"  magic, data version (16 ascii hex), entries, blocks,
#                            entries_at, keys_at, blocks_at, data_at   (absolute file offsets)
#   entries  "<IHIH" each    key offset (from keys_at), key length, block, slot within the block
#                            -- sorted by key bytes, then shard order
#   keys     the lower-cased MPNs, UTF-8, back to back
#   blocks   "<QI" each      compressed block offset (from data_at), length
#   data     zlib(JSON array of up to ROWS_PER_BLOCK browse rows, nulls dropped), shard order
#
# A row is stored as browse returned it, minus its null fields (every reader of a row skips a null
# exactly as it skips an absent key), so a page rendered from it is the page the shard gave.
# Blocks keep the file small (1.9 GB of row JSON becomes a fraction of that) while a lookup still
# inflates only the one block holding the part. Readers mmap the file: nothing is copied to heap.
PART_INDEX_MAGIC = b"KPIDX001"
ROWS_PER_BLOCK = 64
_HEADER = struct.Struct("<8s16sIIQQQQ")
_ENTRY = struct.Struct("<IHIH")
_BLOCK = struct.Struct("<QI")


def part_index_path(directory: Path, family: str) -> Path:
    return Path(directory) / f"parts-{family}.idx"


class PartIndexProblem(enum.Enum):
    """Why a part index cannot answer. The server maps each to its HTTP answer; nothing here
    falls back to searching the family."""
    MISSING = "missing"          # no file: sitemaps.py has not been run for this family
    STALE = "stale"              # built from another catalogue than the one being served
    CORRUPT = "corrupt"          # not a part index, or truncated


class PartIndexError(Exception):
    def __init__(self, problem: PartIndexProblem, message: str):
        super().__init__(message)
        self.problem = problem


class PartIndexWriter:
    """Streams rows in shard order; on close() sorts the keys and writes the file atomically."""

    def __init__(self, path: Path, data_version: str):
        if len(data_version.encode("ascii")) != 16:
            raise ValueError(f"data version must be 16 characters, got {data_version!r}")
        self.path = Path(path)
        self.version = data_version.encode("ascii")
        self._data_tmp = self.path.with_suffix(f".data.{os.getpid()}.tmp")
        self._data = open(self._data_tmp, "wb")
        self._pending: list[dict] = []
        self._blocks: list[tuple[int, int]] = []
        self._entries: list[tuple[bytes, int, int]] = []
        self._written = 0

    def add(self, row: dict) -> None:
        key = row["mpn"].lower().encode("utf-8")
        if len(key) > 0xFFFF:
            raise ValueError(f"MPN too long for the part index: {row['mpn'][:60]!r}...")
        self._entries.append((key, len(self._blocks), len(self._pending)))
        self._pending.append({k: v for k, v in row.items() if v is not None})
        if len(self._pending) == ROWS_PER_BLOCK:
            self._flush()

    def _flush(self) -> None:
        if not self._pending:
            return
        blob = zlib.compress(json.dumps(self._pending, separators=(",", ":")).encode("utf-8"), 6)
        self._data.write(blob)
        self._blocks.append((self._written, len(blob)))
        self._written += len(blob)
        self._pending = []

    def close(self) -> int:
        """Write the file; returns the number of rows indexed."""
        self._flush()
        self._data.close()
        self._entries.sort()              # key bytes, then block/slot = shard order
        keys = bytearray()
        table = bytearray()
        for key, block, slot in self._entries:
            if len(keys) > 0xFFFFFFFF:
                raise ValueError("part index key area exceeds 4 GiB")
            table += _ENTRY.pack(len(keys), len(key), block, slot)
            keys += key
        blocks = b"".join(_BLOCK.pack(off, length) for off, length in self._blocks)
        entries_at = _HEADER.size
        keys_at = entries_at + len(table)
        blocks_at = keys_at + len(keys)
        data_at = blocks_at + len(blocks)
        tmp = self.path.with_suffix(f".{os.getpid()}.tmp")
        with open(tmp, "wb") as out, open(self._data_tmp, "rb") as data:
            out.write(_HEADER.pack(PART_INDEX_MAGIC, self.version, len(self._entries),
                                   len(self._blocks), entries_at, keys_at, blocks_at, data_at))
            out.write(table)
            out.write(keys)
            out.write(blocks)
            while chunk := data.read(1 << 20):
                out.write(chunk)
        self._data_tmp.unlink()
        tmp.replace(self.path)
        return len(self._entries)


class PartIndex:
    """A read-only, mmapped part index. lookup() touches only the pages it bisects through and
    the one block holding the part; page() only the blocks of its rows."""

    def __init__(self, path: Path):
        self.path = Path(path)
        try:
            handle = open(self.path, "rb")
        except FileNotFoundError:
            raise PartIndexError(PartIndexProblem.MISSING,
                                 f"no part index at {self.path}; run mcp/sitemaps.py") from None
        with handle:
            size = os.fstat(handle.fileno()).st_size
            if size < _HEADER.size:
                raise PartIndexError(PartIndexProblem.CORRUPT, f"{self.path} is truncated")
            self._mm = mmap.mmap(handle.fileno(), 0, access=mmap.ACCESS_READ)
        (magic, version, self.count, self.blocks, self._entries_at, self._keys_at,
         self._blocks_at, self._data_at) = _HEADER.unpack_from(self._mm, 0)
        if magic != PART_INDEX_MAGIC:
            raise PartIndexError(PartIndexProblem.CORRUPT, f"{self.path} is not a part index")
        if (self._entries_at + self.count * _ENTRY.size != self._keys_at
                or self._blocks_at + self.blocks * _BLOCK.size != self._data_at
                or self._data_at > size):
            raise PartIndexError(PartIndexProblem.CORRUPT, f"{self.path} is truncated or inconsistent")
        self.data_version = version.decode("ascii")

    def _key(self, i: int) -> bytes:
        off, length, _, _ = _ENTRY.unpack_from(self._mm, self._entries_at + i * _ENTRY.size)
        start = self._keys_at + off
        return self._mm[start:start + length]

    def _block(self, n: int) -> list[dict]:
        """Block n's rows. Every block but the last holds ROWS_PER_BLOCK."""
        off, length = _BLOCK.unpack_from(self._mm, self._blocks_at + n * _BLOCK.size)
        start = self._data_at + off
        try:
            rows = json.loads(zlib.decompress(self._mm[start:start + length]))
        except (zlib.error, ValueError) as error:
            raise PartIndexError(PartIndexProblem.CORRUPT,
                                 f"{self.path}: block {n} is unreadable") from error
        if len(rows) != min(ROWS_PER_BLOCK, self.count - n * ROWS_PER_BLOCK):
            raise PartIndexError(PartIndexProblem.CORRUPT,
                                 f"{self.path}: block {n} holds {len(rows)} rows")
        return rows

    def page(self, offset: int, limit: int) -> list[dict]:
        """Rows offset .. offset + limit - 1 in shard order; only their blocks are inflated. Past
        the end there are none."""
        if offset < 0 or limit < 0:
            raise ValueError(f"offset and limit must not be negative, got {offset} and {limit}")
        end = min(offset + limit, self.count)
        if offset >= end:
            return []
        first = offset // ROWS_PER_BLOCK
        rows = [row for n in range(first, (end - 1) // ROWS_PER_BLOCK + 1) for row in self._block(n)]
        return rows[offset - first * ROWS_PER_BLOCK:end - first * ROWS_PER_BLOCK]

    def lookup(self, mpn: str) -> list[dict]:
        """Every row whose MPN equals `mpn` case-insensitively, in shard order."""
        want = mpn.lower().encode("utf-8")
        lo, hi = 0, self.count
        while lo < hi:
            mid = (lo + hi) // 2
            if self._key(mid) < want:
                lo = mid + 1
            else:
                hi = mid
        rows = []
        inflated: dict[int, list] = {}
        while lo < self.count and self._key(lo) == want:
            _, _, block, slot = _ENTRY.unpack_from(self._mm, self._entries_at + lo * _ENTRY.size)
            if block not in inflated:
                inflated[block] = self._block(block)
            rows.append(inflated[block][slot])
            lo += 1
        return rows

    def close(self) -> None:
        self._mm.close()


def part_url(base: str, family: str, mpn: str, manufacturer: str, ambiguous: bool) -> str:
    url = f"{base}/part/{quote(family)}/{quote(mpn, safe='')}"
    return url + (f"?manufacturer={quote(manufacturer, safe='')}" if ambiguous and manufacturer else "")


def write_family(S, out_dir: Path, family: str) -> int:
    """Write one family's sitemap files and its part index (replacing its old ones); returns its
    URL count.

    One family at a time so a deploy host can build under a small memory cap: a full catalogue
    in one process peaks near 2 GB (every shard resident), one family a fraction of that.
    """
    base = "https://" + (S._public_host or "kelvin.openconverters.com")
    out_dir.mkdir(parents=True, exist_ok=True)
    for old in out_dir.glob(f"sitemap-{family}-*.xml"):
        old.unlink()
    index = PartIndexWriter(part_index_path(out_dir, family), S._data_version())
    rows = []
    for row in family_rows(S, family):
        rows.append((row["mpn"], row.get("manufacturer") or ""))
        index.add(row)
    index.close()
    same_mpn = Counter(m.lower() for m, _ in rows)
    seen: set[tuple[str, str]] = set()
    urls = []
    for mpn, maker in rows:
        if (mpn, maker) in seen:                     # the same part twice is one URL
            continue
        seen.add((mpn, maker))
        urls.append(part_url(base, family, mpn, maker, same_mpn[mpn.lower()] > 1))
    for n, start in enumerate(range(0, len(urls), URLS_PER_FILE), 1):
        body = "".join(f"<url><loc>{escape(u)}</loc></url>\n"
                       for u in urls[start:start + URLS_PER_FILE])
        (out_dir / f"sitemap-{family}-{n}.xml").write_text(
            '<?xml version="1.0" encoding="UTF-8"?>\n'
            '<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">\n' + body + "</urlset>\n",
            encoding="utf-8")
    (out_dir / f"family-{family}.json").write_text(
        json.dumps({"urls": len(urls), "dataVersion": S._data_version()}), encoding="utf-8")
    return len(urls)


def finish(S, out_dir: Path, families: list[str] | None = None) -> dict:
    """Write the index and build.json from the family files present; every family must have
    been built from the data version in force now."""
    base = "https://" + (S._public_host or "kelvin.openconverters.com")
    version = S._data_version()
    counts = {}
    for family in families or S.kelvin.family_names():
        marker = out_dir / f"family-{family}.json"
        if not marker.is_file():
            raise ValueError(f"no sitemap built for {family}")
        built = json.loads(marker.read_text())
        if built["dataVersion"] != version:
            raise ValueError(f"{family} sitemap was built from another catalogue")
        counts[family] = built["urls"]
    files = sorted(p.name for p in out_dir.glob("sitemap-*-*.xml")
                   if p.name.split("-")[1] in counts)
    (out_dir / "sitemap.xml").write_text(
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        '<sitemapindex xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">\n'
        + "".join(f"<sitemap><loc>{base}/{f}</loc></sitemap>\n" for f in files)
        + "</sitemapindex>\n", encoding="utf-8")
    (out_dir / "build.json").write_text(json.dumps(
        {"dataVersion": version, "urls": counts, "files": len(files)}), encoding="utf-8")
    return counts


def build(S, out_dir: Path, families: list[str] | None = None) -> dict:
    """Everything in one process (tests, small hosts). `families` limits it; the index then
    lists only those."""
    out_dir.mkdir(parents=True, exist_ok=True)
    for old in (list(out_dir.glob("sitemap*.xml")) + list(out_dir.glob("family-*.json"))
                + list(out_dir.glob("parts-*.idx"))):
        old.unlink()
    names = families or S.kelvin.family_names()
    for family in names:
        write_family(S, out_dir, family)
    return finish(S, out_dir, names)


if __name__ == "__main__":
    import argparse

    sys.path.insert(0, str(Path(__file__).parent))
    import server as S

    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("out_dir", nargs="?", type=Path, default=default_dir())
    ap.add_argument("--family", help="build only this family's files (low memory)")
    ap.add_argument("--finish", action="store_true", help="write the index once every family is built")
    ap.add_argument("--list-families", action="store_true")
    args = ap.parse_args()
    if args.list_families:
        print("\n".join(S.kelvin.family_names()))
    elif args.family:
        print(f"{args.family}: {write_family(S, args.out_dir, args.family):,} URLs")
    elif args.finish:
        result = finish(S, args.out_dir)
        print(f"{sum(result.values()):,} URLs in {len(result)} families -> {args.out_dir}")
    else:
        result = build(S, args.out_dir)
        print(f"{sum(result.values()):,} URLs in {len(result)} families -> {args.out_dir}")
