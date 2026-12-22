"""An exact part number is found whatever longer numbers precede it (ABT #3927).

    python3 -m pytest mcp/test_review_lookup.py

part_details and the cross-reference worker run on the stand-in engine of review_fakes.py. The
tests marked needs_mpn_exact use the real PyKelvin and need one built with the browse filter
`mpnExact`; so do those of test_orderable_codes.py.
"""

import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import pytest

import review_fakes as F
import server as S
from errors import Reason

LONGER = [F.part(f"BC847X{i:03d}", "Longname", vceo=45.0) for i in range(120)]
ROWS = [*LONGER,
        F.part("BC847", "Nexperia", vceo=45.0), F.part("BC847", "Würth Elektronik", vceo=45.0),
        F.part("ONLY1", "Nexperia", vceo=45.0), F.part("ONLY1-LONG", "Onsemi", vceo=45.0),
        F.part("STEM", "Nexperia", vceo=45.0, orderCodes=["STEM-T/R"]),
        F.part("BC847X999", "Diodes Inc", vceo=45.0),
        *[F.part("SHARED", f"Maker {i:02d}", vceo=45.0) for i in range(20)]]


@pytest.fixture()
def details(monkeypatch):
    rows = F.numbered(ROWS)
    monkeypatch.setattr(S, "_browse", lambda family, query: F.browse(rows, query))
    monkeypatch.setattr(S, "_families_holding", lambda mpn: [])
    monkeypatch.setattr(S, "_DATA_VERSION", "test")
    return lambda mpn, maker=None: S.part_details("bjt", mpn, maker, False).structuredContent


@pytest.fixture(scope="module")
def xref(tmp_path_factory):
    worker = F.XrefWorker(tmp_path_factory.mktemp("xref"), "bjt", ROWS)
    yield worker
    worker.stop()


def listed(result):
    return [(c["mpn"], c["manufacturer"]) for c in result["candidates"]]


# --- part_details ---------------------------------------------------------------------------------

def test_every_maker_of_an_exact_number_is_listed(details):
    r = details("bc847")
    assert r["mode"] == "search" and r["total"] == r["shown"] == 2
    assert listed(r) == [("BC847", "Nexperia"), ("BC847", "Würth Elektronik")]
    r = details("SHARED")
    assert r["total"] == r["shown"] == len(r["candidates"]) == 20


@pytest.mark.parametrize("maker", ["Nexperia", "nexp", "wurth", "WÜRTH", "Wu\u0308rth"])
def test_the_maker_picks_one_of_them(details, maker):
    r = details("BC847", maker)
    assert r["mode"] == "details" and r["part"]["mpn"] == "BC847"


def test_an_exact_number_of_another_maker_is_not_swapped_for_a_longer_one(details):
    with pytest.raises(S.KelvinError) as e:
        details("ONLY1", "Onsemi")
    assert e.value.reason is Reason.NOT_FOUND
    assert "Nexperia" in str(e.value)


def test_a_partial_number_is_filtered_by_maker_over_every_hit(details):
    r = details("BC847X", "diodes")
    assert r["mode"] == "details" and r["part"]["mpn"] == "BC847X999"
    r = details("BC847X")
    assert (r["total"], r["shown"], len(r["candidates"])) == (121, 15, 15)
    with pytest.raises(S.KelvinError) as e:
        details("BC847X", "nobody")
    assert e.value.reason is Reason.NOT_FOUND


# --- cross_reference's original -------------------------------------------------------------------

def test_the_worker_finds_the_exact_original(xref):
    r = xref(mpn=" bc847 ", manufacturer="wurth")
    assert r["ok"], r
    assert (r["result"]["original"]["mpn"], r["result"]["original"]["manufacturer"]) \
        == ("BC847", "Würth Elektronik")


def test_the_worker_lists_every_maker_of_an_ambiguous_number(xref):
    r = xref(mpn="SHARED")
    assert r["reason"] == "AMBIGUOUS" and len(r["choices"]) == 20
    r = xref(mpn="BC847")
    assert [c["manufacturer"] for c in r["choices"]] == ["Nexperia", "Würth Elektronik"]


def test_the_worker_names_the_makers_that_ship_the_number(xref):
    r = xref(mpn="ONLY1", manufacturer="Onsemi")
    assert r["reason"] == "NOT_FOUND" and "Nexperia" in r["error"]


def test_the_worker_still_resolves_partial_numbers_and_codes(xref):
    assert xref(mpn="BC847X", manufacturer="diodes")["result"]["original"]["mpn"] == "BC847X999"
    assert xref(mpn="stem-t/r")["result"]["original"]["mpn"] == "STEM"
    assert xref(mpn="BC847X")["reason"] == "AMBIGUOUS"
    assert xref(mpn="NOSUCH")["reason"] == "NOT_FOUND"


# --- the real engine ------------------------------------------------------------------------------

FIXTURE = F.REPO / "tests" / "fixtures" / "mosfets.ndjson"


@pytest.mark.needs_mpn_exact
def test_the_real_engine_finds_a_number_behind_sixty_longer_ones(tmp_path, monkeypatch):
    lines = [x for x in FIXTURE.read_text().splitlines() if x.strip()]
    data, index = tmp_path / "data", tmp_path / "index"
    data.mkdir()
    index.mkdir()
    (data / "mosfets.ndjson").write_text("\n".join(lines) + "\n")
    first = S.kelvin.Engine(str(data), str(index), True).browse("mosfet", {"limit": 1})["rows"][0]
    line = next(x for x in lines if json.loads(x)["semiconductor"]["mosfet"]["manufacturerInfo"]
                .get("reference") == first["mpn"])
    longer = []
    for i in range(60):
        rec = json.loads(line)
        rec["semiconductor"]["mosfet"]["manufacturerInfo"]["reference"] = f"{first['mpn']}Q{i:02d}"
        longer.append(json.dumps(rec))
    other = tmp_path / "other"
    other.mkdir()
    (other / "mosfets.ndjson").write_text("\n".join([*longer, line]) + "\n")
    index2 = tmp_path / "index2"
    index2.mkdir()
    monkeypatch.setenv("KELVIN_TAS_DATA_DIR", str(other))
    monkeypatch.setenv("KELVIN_INDEX_DIR", str(index2))
    monkeypatch.setattr(S, "_engine", None)
    monkeypatch.setattr(S, "_DATA_VERSION", None)
    r = S.part_details("mosfet", first["mpn"], include_record=False).structuredContent
    assert r["mode"] == "details" and r["part"]["mpn"] == first["mpn"]
