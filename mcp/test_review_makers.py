"""Target makers are matched to the catalogue's spelling, and a miss is said (ABT #3928).

    python3 -m pytest mcp/test_review_makers.py

The worker is the repo's xref.mjs on the stand-in engine of review_fakes.py.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import pytest

import review_fakes as F
import server as S
from errors import Reason

ROWS = [F.part("ORIG", "Nexperia"),
        F.part("W1", "Würth Elektronik"), F.part("M1", "Maker1"), F.part("V1", "Vishay Siliconix"),
        F.part("V2", "Vishay Semiconductors"), F.part("J1", "村田製作所"), F.part("J2", "東芝"),
        *[F.part(f"X{i}", f"Filler {i:03d}") for i in range(600)],
        *[F.part(f"Y{i}", "Filler 000") for i in range(3)], F.part("Z1", "Zlast")]


@pytest.fixture(scope="module")
def xref(tmp_path_factory):
    worker = F.XrefWorker(tmp_path_factory.mktemp("xref"), "bjt", ROWS)
    yield worker
    worker.stop()


@pytest.fixture()
def tool(xref, monkeypatch):
    def call(request):
        reply = xref(**{k: v for k, v in request.items() if k != "family"})
        if not reply["ok"]:
            raise S.KelvinError(Reason(reply["reason"]), reply["error"])
        return reply["result"]
    monkeypatch.setattr(S, "_xref", call)
    monkeypatch.setattr(S, "_DATA_VERSION", "test")
    return lambda makers: S.cross_reference("bjt", "ORIG", None, makers)


@pytest.mark.parametrize("asked, makers", [
    ("Maker1", ["Maker1"]), ("maker1", ["Maker1"]), ("wurth", ["Würth Elektronik"]),
    ("Würth", ["Würth Elektronik"]), ("vishay", ["Vishay Semiconductors", "Vishay Siliconix"]),
    ("東芝", ["東芝"]), ("Zlast", ["Zlast"]),
])
def test_a_target_is_matched_to_the_catalogue_spelling(xref, asked, makers):
    r = xref(mpn="ORIG", manufacturers=[asked])
    assert r["ok"], r
    assert sorted(r["result"]["targets"]) == makers
    assert sorted({c["row"]["manufacturer"] for c in r["result"]["ranked"]}) == makers
    assert r["result"]["unmatchedManufacturers"] == []


def test_a_name_in_another_script_matches_no_other_one(xref):
    r = xref(mpn="ORIG", manufacturers=["日立"])
    assert r["reason"] == "UNKNOWN_MANUFACTURER"


def test_no_match_at_all_is_an_error_with_the_nearest_names(xref, tool):
    r = xref(mpn="ORIG", manufacturers=["Vishey"])
    assert r["reason"] == "UNKNOWN_MANUFACTURER"
    assert set(r["choices"]) == {"Vishay Semiconductors", "Vishay Siliconix"}
    with pytest.raises(S.KelvinError) as e:
        tool(["Vishey"])
    assert e.value.reason is Reason.UNKNOWN_MANUFACTURER
    assert "Vishay Siliconix" in str(e.value)


def test_a_partial_match_answers_and_says_what_was_missed(tool):
    r = tool(["maker1", "Nobody Inc"])
    p = r.structuredContent
    assert [c["mpn"] for c in p["candidates"]] == ["M1"]
    assert p["original"]["_unmatchedManufacturers"] == ["Nobody Inc"]
    assert "Nobody Inc" in p["caveat"] and "Nobody Inc" in r.content[0].text


def test_the_catalogue_spelling_adds_no_note(tool):
    p = tool(["Maker1"]).structuredContent
    assert "_unmatchedManufacturers" not in p["original"]
    assert "Maker1" not in (p.get("caveat") or "")


def test_no_targets_still_means_every_other_maker(xref):
    r = xref(mpn="ORIG")["result"]
    assert r["targetsFromFacet"] and len(r["targets"]) == 607 and "Zlast" in r["targets"]
