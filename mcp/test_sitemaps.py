"""Sitemaps and family index pages (ABT #1915).

    KELVIN_TAS_DATA_DIR=/path/to/TAS/data python3 -m pytest mcp/test_sitemaps.py

Every URL a sitemap lists must resolve to a part page — a sitemap that lists parts the site
cannot serve sends crawlers to 404s — so the test fetches a sample of them through the app.
"""

import re
import sys
from pathlib import Path
from urllib.parse import urlsplit
from xml.etree import ElementTree

sys.path.insert(0, str(Path(__file__).parent))

import pytest
import server as S
import sitemaps
from starlette.testclient import TestClient

NS = {"s": "http://www.sitemaps.org/schemas/sitemap/0.9"}


@pytest.fixture(scope="module")
def built(tmp_path_factory):
    out = tmp_path_factory.mktemp("sitemaps")
    counts = sitemaps.build(S, out, families=["igbt", "bjt"])
    return out, counts


@pytest.fixture()
def client(built, monkeypatch):
    monkeypatch.setenv("KELVIN_SITEMAP_DIR", str(built[0]))
    return TestClient(S.build_app(), raise_server_exceptions=False)


def locs(xml: str) -> list[str]:
    return [e.text for e in ElementTree.fromstring(xml).iterfind(".//s:loc", NS)]


def test_index_lists_files_and_every_listed_part_resolves(built, client):
    index = client.get("/sitemap.xml")
    assert index.status_code == 200 and index.headers["content-type"].startswith("application/xml")
    files = locs(index.text)
    assert files and all(re.search(r"/sitemap-(igbt|bjt)-\d+\.xml$", f) for f in files)
    urls = []
    for f in files:
        child = client.get(urlsplit(f).path)
        assert child.status_code == 200
        urls += locs(child.text)
    assert len(urls) == sum(built[1].values()) and len(set(urls)) == len(urls)
    for url in urls[:: max(1, len(urls) // 25)]:         # a spread over both families
        parts = urlsplit(url)
        response = client.get(parts.path + ("?" + parts.query if parts.query else ""))
        assert response.status_code == 200, url


def test_a_catalogue_change_makes_the_sitemap_refuse_to_serve(built, client, monkeypatch):
    import json
    build_file = built[0] / "build.json"
    good = build_file.read_text()
    try:
        build_file.write_text(json.dumps({**json.loads(good), "dataVersion": "0" * 16}))
        assert client.get("/sitemap.xml").status_code == 503
    finally:
        build_file.write_text(good)
    assert client.get("/sitemap.xml").status_code == 200


def test_no_path_tricks_and_unknown_files_404(client):
    assert client.get("/sitemap-nosuch-9.xml").status_code == 404
    assert client.get("/sitemap-..%2Fbuild.json.xml").status_code == 404


def test_family_index_pages_page_through_the_family(client):
    first = client.get("/part/igbt")
    assert first.status_code == 200 and "page 1 of" in first.text and "/part/igbt/" in first.text
    assert client.get("/part/igbt?page=99999").status_code == 404
    assert client.get("/part/igbt?page=x").status_code == 400
    assert client.get("/part/nosuchfamily").status_code == 404


def test_data_version_depends_on_names_and_sizes_not_mtimes(tmp_path, monkeypatch):
    """The sitemaps are built on one machine and checked by another: the same data must give the
    same version on both, or the server refuses every sitemap it is sent."""
    import os
    data = tmp_path / "data"
    data.mkdir()
    (data / "capacitors.ndjson").write_text("{}\n")
    monkeypatch.setenv("KELVIN_TAS_DATA_DIR", str(data))
    monkeypatch.setenv("KELVIN_SHARD_DIR", str(tmp_path))
    (tmp_path / "manifest.json").write_text("{}")

    def version():
        monkeypatch.setattr(S, "_DATA_VERSION", None)
        return S._data_version()

    first = version()
    os.utime(data / "capacitors.ndjson", (1_000_000_000, 1_000_000_000))
    assert version() == first
    (data / "capacitors.ndjson").write_text("{}\n{}\n")
    assert version() != first


# --- the exact-MPN part index the part pages read (2026-12-09) ---------------------------------

def test_part_index_holds_exactly_the_shard_rows_for_each_mpn(built):
    """Every MPN's rows from the index equal the rows browse returns for it, in the same order
    (nulls dropped: every reader of a row skips a null exactly as it skips an absent key)."""
    index = sitemaps.PartIndex(sitemaps.part_index_path(built[0], "igbt"))
    rows = S._browse("igbt", {"limit": 1000})["rows"]
    assert index.count == S._browse("igbt", {"limit": 1})["total"]
    for row in rows[::7]:
        found = S._browse("igbt", {"filters": {"mpn": row["mpn"]}, "limit": 50})["rows"]
        exact = [{k: v for k, v in r.items() if v is not None and k != "matchedOrderCodes"}
                 for r in found if r["mpn"].lower() == row["mpn"].lower()]
        assert index.lookup(row["mpn"]) == exact, row["mpn"]
        assert index.lookup(row["mpn"].upper()) == index.lookup(row["mpn"].lower())
    assert index.lookup("NO-SUCH-PART-XYZ") == []


def test_part_page_is_served_without_loading_the_family(built, client, monkeypatch):
    """The page reads the index and one record; any browse (a family load) is a failure."""
    real = S._eng_handle()

    class RecordsOnly:
        def fetch_record(self, *args):
            return real.fetch_record(*args)

    def no_browse(*_args, **_kwargs):
        raise AssertionError("a part page loaded the family")

    monkeypatch.setattr(S, "_browse", no_browse)
    monkeypatch.setattr(S, "_eng_handle", lambda: RecordsOnly())
    index = sitemaps.PartIndex(sitemaps.part_index_path(built[0], "bjt"))
    mpn = index._key(index.count // 2).decode()
    page = client.get(f"/part/bjt/{mpn}")
    assert page.status_code == 200 and "<table><tr><th>" in page.text
    assert "<h2>Substitutes</h2>" in page.text and "/api/v1/crossref/bjt/" in page.text
    assert client.get(f"/part/bjt/{mpn}.json").json()["record"]
    assert client.get("/part/bjt/NO-SUCH-PART-XYZ").status_code == 404


def test_a_missing_stale_or_corrupt_index_is_a_503_never_a_family_load(built, monkeypatch,
                                                                        tmp_path):
    import shutil
    monkeypatch.setattr(S, "_browse", lambda *a, **k: (_ for _ in ()).throw(
        AssertionError("fell back to loading the family")))
    copy = tmp_path / "sitemaps"
    shutil.copytree(built[0], copy)
    monkeypatch.setenv("KELVIN_SITEMAP_DIR", str(copy))
    client = TestClient(S.build_app(), raise_server_exceptions=False)
    path = sitemaps.part_index_path(copy, "igbt")
    mpn = sitemaps.PartIndex(path)._key(0).decode()
    good = path.read_bytes()

    def answer(content: bytes | None):
        if content is None:
            path.unlink()
        else:
            path.write_bytes(content)
        response = client.get(f"/part/igbt/{mpn}")
        return response.status_code, (response.json().get("reason")
                                      if response.status_code != 200 else None)

    assert answer(None) == (503, "missing")
    assert answer(good[:8] + b"0" * 16 + good[24:]) == (503, "stale")
    assert answer(b"NOTANIDX" + good[8:]) == (503, "corrupt")
    assert answer(good[:40]) == (503, "corrupt")
    assert answer(good) == (200, None)
