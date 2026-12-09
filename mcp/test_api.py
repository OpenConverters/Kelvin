"""The public /api/v1 routes return exactly what the MCP tools return (ABT #1916).

    KELVIN_TAS_DATA_DIR=/path/to/TAS/data python3 -m pytest mcp/test_api.py

Parity is the point: the API has no engine of its own, so for the same inputs the payload must
equal the tool's structured result once the two things the API adds (dataVersion, permalink)
are taken away. Needs the real catalogue — it fails loudly without one, it does not skip.
"""

import json
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import pytest
import server as S
from starlette.testclient import TestClient

SIX = "https://kelvin.openconverters.com/part/"


@pytest.fixture(scope="module")
def client(tmp_path_factory):
    # Part pages read the exact-MPN index sitemaps.py writes (they never load a family), so the
    # capacitor pages these tests open need it built, as every data deploy does.
    import os
    import sitemaps
    out = tmp_path_factory.mktemp("sitemaps")
    sitemaps.write_family(S, out, "capacitor")
    previous = os.environ.get("KELVIN_SITEMAP_DIR")
    os.environ["KELVIN_SITEMAP_DIR"] = str(out)
    yield TestClient(S.build_app(), raise_server_exceptions=False)
    if previous is None:
        os.environ.pop("KELVIN_SITEMAP_DIR")
    else:
        os.environ["KELVIN_SITEMAP_DIR"] = previous


def strip(o):
    """Remove what the API adds, so the rest can be compared with the tool's payload."""
    if isinstance(o, dict):
        return {k: strip(v) for k, v in o.items()
                if k not in ("permalink", "sourceUrl", "dataVersion",
                             "_permalink", "_sourceUrl", "_dataVersion", "reportUrl", "_reportUrl")}
    if isinstance(o, list):
        return [strip(v) for v in o]
    return o


def tool_payload(result):
    return json.loads(json.dumps(result.structuredContent))


def first_mpn(client):
    r = client.get("/api/v1/search/capacitor",
                   params={"filters": json.dumps({"manufacturer": ["Murata"]}), "limit": 1})
    assert r.status_code == 200
    return r.json()["candidates"][0]["mpn"]


def test_search_part_select_match_the_tools(client):
    mpn = first_mpn(client)
    cases = [
        (client.get("/api/v1/search/capacitor",
                    params={"filters": json.dumps({"manufacturer": ["Murata"]}), "limit": 3}),
         S.search_parts("capacitor", {"manufacturer": ["Murata"]}, None, 3, 0, False)),
        (client.get(f"/api/v1/part/capacitor/{mpn}"), S.part_details("capacitor", mpn, None, True)),
        (client.post("/api/v1/select/capacitor",
                     json={"requirements": {"capacitance": 1e-7, "ratedVoltage": 50}, "max_results": 3}),
         S.recommend_parts("capacitor", {"capacitance": 1e-7, "ratedVoltage": 50}, None, 3, False)),
    ]
    for response, result in cases:
        assert response.status_code == 200
        body = response.json()
        assert re.fullmatch(r"[0-9a-f]{16}", body["dataVersion"])
        assert strip(body) == strip(tool_payload(result))


def test_crossref_matches_the_tool(client):
    mpn = first_mpn(client)
    response = client.get(f"/api/v1/crossref/capacitor/{mpn}", params={"max_results": 3})
    assert response.status_code == 200
    assert strip(response.json()) == strip(tool_payload(
        S.cross_reference("capacitor", mpn, None, None, True, 3)))


def test_every_part_carries_its_permalink(client):
    body = client.get("/api/v1/search/capacitor", params={"limit": 3}).json()
    assert body["candidates"]
    for c in body["candidates"]:
        assert c["permalink"].startswith(SIX + "capacitor/"), c
    assert "_permalink" not in json.dumps(body)


def test_errors_have_one_closed_shape(client):
    for response, status in [
        (client.get("/api/v1/part/capacitor/NO-SUCH-PART-XYZ"), 404),
        (client.get("/api/v1/part/zzz/x"), 400),
        (client.post("/api/v1/select/capacitor", json={"requirements": {"capacitance": {"nominal": 1}}}), 400),
        (client.post("/api/v1/select/capacitor", content=b"not json"), 400),
        (client.get("/api/v1/search/capacitor", params={"filters": "{"}), 400),
    ]:
        assert response.status_code == status, response.text
        assert set(response.json()) == {"error"}
        assert set(response.json()["error"]) == {"code", "message"}


def test_rate_limit_answers_429_with_retry_after(client, monkeypatch):
    import api
    monkeypatch.setattr(api, "RATE_LIMIT", 2)
    api._hits.clear()
    responses = [client.get("/api/v1/families") for _ in range(3)]
    api._hits.clear()
    assert [r.status_code for r in responses] == [200, 200, 429]
    assert responses[2].headers["retry-after"].isdigit()
    assert responses[2].json()["error"]["code"] == "rate_limited"


def test_openapi_is_valid_and_covers_every_route(client):
    from openapi_spec_validator import validate
    spec = client.get("/api/v1/openapi.json").json()
    validate(spec)
    served = {r.path for r in S.mcp._custom_starlette_routes if r.path.startswith("/api/v1/")}
    documented = {re.sub(r"\{mpn\}", "{mpn:path}", p) for p in spec["paths"]} | {"/api/v1/openapi.json"}
    assert served == documented


def test_part_page_links_to_its_json_alternate(client):
    mpn = first_mpn(client)
    html = client.get(f"/part/capacitor/{mpn}").text
    href = re.search(r"<link rel=alternate type='application/json' href='([^']+)'", html).group(1)
    assert href.startswith("https://kelvin.openconverters.com/api/v1/part/capacitor/")
    local = href.split("kelvin.openconverters.com", 1)[1]
    assert client.get(local).status_code == 200


def test_non_finite_numbers_become_null_not_a_500(client, monkeypatch):
    """The engine reports an unstated value as NaN; JSON cannot carry it (found live: a select
    result with a NaN margin answered 500)."""
    from mcp.types import CallToolResult, TextContent
    nan = CallToolResult(content=[TextContent(type="text", text="x")],
                         structuredContent={"mode": "recommend", "family": "capacitor",
                                            "candidates": [{"mpn": "A", "margins": {"m": float("nan"),
                                                                                    "n": float("inf")}}]})
    monkeypatch.setattr(S, "recommend_parts", lambda *a, **k: nan)
    response = client.post("/api/v1/select/capacitor", json={"requirements": {}})
    assert response.status_code == 200
    assert response.json()["candidates"][0]["margins"] == {"m": None, "n": None}


def test_part_page_links_to_the_cross_reference_and_runs_none(monkeypatch, client):
    """Replaces the old inline-substitutes test (ABT #1915's crawlable substitutes list was
    retired by Alf on 2026-12-09): a part page runs no cross-reference and loads no family, so a
    crawler cannot fill the xref worker or the server with shards. The substitutes section is a
    link to the cross-reference API instead. Same page and part as the test it replaces."""
    mpn = first_mpn(client)                 # before the probes: finding it uses the search API
    real = S._eng_handle()

    class RecordsOnly:                      # the engine, minus everything but one-record reads
        def fetch_record(self, *args):
            return real.fetch_record(*args)

    def no_browse(*_args, **_kwargs):
        raise AssertionError("a part page loaded the family")

    def no_xref(*_args, **_kwargs):
        raise AssertionError("a part page ran a cross-reference")

    monkeypatch.setattr(S, "_browse", no_browse)
    monkeypatch.setattr(S, "_eng_handle", lambda: RecordsOnly())
    monkeypatch.setattr(S, "_xref", no_xref)
    page = client.get(f"/part/capacitor/{mpn}")
    assert page.status_code == 200, page.text
    html = page.text
    assert "<h2>Substitutes</h2>" in html
    link = re.search(r'<p>Computed on request: <a href="([^"]+)" rel="nofollow">'
                     r"full cross-reference as JSON</a>\.</p>", html)
    assert link and link.group(1).startswith(
        f"https://kelvin.openconverters.com/api/v1/crossref/capacitor/{mpn}")
    assert "<th>Grade</th>" not in html


def test_quality_page_and_json_come_from_the_published_report(tmp_path, monkeypatch, client):
    report = tmp_path / "quality.json"
    monkeypatch.setattr(S, "QUALITY_FILE", report)
    assert client.get("/quality").status_code == 503              # nothing published: say so
    assert client.get("/api/v1/quality").status_code == 503
    doc = {"date": "2026-10-26", "specVersion": "1", "wholeDatabase": {"quality": 0.64424, "coverage": 0.29404},
           "families": {"igbt": {"live": 1978, "quarantined": 779, "quality": 0.29493, "coverage": 0.50485,
                                 "checks": {"existence": 0.66382, "traced": 0.21149, "fields": 0.36725,
                                            "curves": None, "url": 0.66317, "valid": 1.0}}}}
    report.write_text(json.dumps(doc))
    page = client.get("/quality").text
    assert "64.4 %" in page and "29.5 %" in page and "n/a" in page and "not an accuracy rate" in page
    assert client.get("/api/v1/quality").json()["families"]["igbt"]["quality"] == 0.29493


def test_report_link_is_a_prefilled_public_issue_everywhere(client):
    mpn = first_mpn(client)
    html = client.get(f"/part/capacitor/{mpn}").text
    assert "Report a problem with this part" in html
    part = client.get(f"/api/v1/part/capacitor/{mpn}").json()["part"]
    url = part["reportUrl"]
    assert url.startswith("https://github.com/OpenConverters/Kelvin/issues/new?")
    from urllib.parse import parse_qs, urlsplit
    q = parse_qs(urlsplit(url).query)
    assert mpn in q["title"][0] and part["permalink"] in q["body"][0] and q["labels"] == ["data-quality"]
    assert url in S.part_details("capacitor", mpn).content[0].text
