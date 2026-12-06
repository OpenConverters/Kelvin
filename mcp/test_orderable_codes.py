"""part_details finds a part by an orderable code its maker lists under it (PEAS
manufacturerInfo.orderableCodes, shard v28; Alf approved 2026-12-06).

    python3 -m pytest mcp/test_orderable_codes.py

Builds its own catalogue from the repo's MOSFET fixture in a temp dir (codes injected there),
through the real PyKelvin engine; it never reads or writes a shared index. Assertions are on the
structured result and the `_matchedBy` enum, never on the text.
"""

import json
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import pytest

import server as S

FIXTURE = Path(__file__).resolve().parent.parent / "tests" / "fixtures" / "mosfets.ndjson"


def _mi(rec):
    return rec["semiconductor"]["mosfet"]["manufacturerInfo"]


def _readable_mpns(tmp_path):
    """The fixture MPNs the engine reads, by maker (an unreadable record has no row)."""
    data, index = tmp_path / "probe", tmp_path / "probe-index"
    data.mkdir()
    index.mkdir()
    (data / "mosfets.ndjson").write_text(FIXTURE.read_text())
    page = S.kelvin.Engine(str(data), str(index), True).browse("mosfet", {"limit": 100000})
    by_maker = {}
    for r in page["rows"]:
        by_maker.setdefault(r["manufacturer"], []).append(r["mpn"])
    return by_maker


@pytest.fixture()
def catalogue(tmp_path, monkeypatch):
    """Three parts of one maker: A lists 'ZQ-77T' and 'ZQ-77/R', B lists 'ZQ-SHARED' as A also
    does, and C lists A's MPN as one of its codes. Returns (A, B, C) MPNs."""
    by_maker = _readable_mpns(tmp_path)
    maker, mpns = next((m, v) for m, v in sorted(by_maker.items()) if len(v) >= 3)
    a, b, c = mpns[:3]
    codes = {a: ["ZQ-77T", "ZQ-77/R", "ZQ-SHARED"], b: ["ZQ-SHARED"], c: [a + "-X", a]}
    lines = []
    for line in FIXTURE.read_text().splitlines():
        if not line.strip():
            continue
        rec = json.loads(line)
        mi = _mi(rec)
        if mi.get("name") == maker and mi.get("reference") in codes:
            mi["orderableCodes"] = [{"code": k} for k in codes.pop(mi["reference"])]
        lines.append(json.dumps(rec))
    assert not codes, f"fixture records not found by reference: {codes}"
    data, index = tmp_path / "data", tmp_path / "index"
    data.mkdir()
    index.mkdir()
    (data / "mosfets.ndjson").write_text("\n".join(lines) + "\n")
    monkeypatch.setenv("KELVIN_TAS_DATA_DIR", str(data))
    monkeypatch.setenv("KELVIN_INDEX_DIR", str(index))
    monkeypatch.setattr(S, "_engine", None)
    monkeypatch.setattr(S, "_DATA_VERSION", None)
    return a, b, c


def test_an_exact_code_returns_the_base_part_and_the_code(catalogue):
    a, _, _ = catalogue
    r = S.part_details("mosfet", "zq-77/r", include_record=True).structuredContent
    assert r["mode"] == "details"
    part = r["part"]
    assert part["mpn"] == a
    assert part["_matchedBy"] == S.MATCH_ORDER_CODE
    assert part["_matchedOrderCode"] == "ZQ-77/R"          # as printed, not as typed
    assert part["_orderCodes"] == ["ZQ-77T", "ZQ-77/R", "ZQ-SHARED"]
    assert "orderCodes" not in part.get("specs", {})        # identity, not a spec
    assert _mi(part["record"])["reference"] == a              # the base part's own record


def test_an_exact_mpn_still_returns_the_part_matched_by_mpn(catalogue):
    _, b, _ = catalogue
    part = S.part_details("mosfet", b, include_record=False).structuredContent["part"]
    assert part["mpn"] == b
    assert part["_matchedBy"] == S.MATCH_MPN
    assert "_matchedOrderCode" not in part


def test_a_code_two_parts_list_stays_ambiguous(catalogue):
    a, b, _ = catalogue
    r = S.part_details("mosfet", "ZQ-SHARED", include_record=False).structuredContent
    assert r["mode"] == "search"
    got = {(c["mpn"], c["_matchedBy"], c["_matchedOrderCode"]) for c in r["candidates"]}
    assert got == {(a, S.MATCH_ORDER_CODE, "ZQ-SHARED"), (b, S.MATCH_ORDER_CODE, "ZQ-SHARED")}


def test_an_mpn_another_part_lists_as_a_code_stays_ambiguous(catalogue):
    # C lists A's MPN as an orderable code: two identities of one maker claim the key, so
    # neither the MPN hit nor the code hit is picked.
    a, _, c = catalogue
    r = S.part_details("mosfet", a, include_record=False).structuredContent
    assert r["mode"] == "search"
    got = {(x["mpn"], x["_matchedBy"]) for x in r["candidates"]}
    assert got == {(a, S.MATCH_MPN), (c, S.MATCH_ORDER_CODE)}


def test_the_hyphen_is_part_of_the_code(catalogue):
    # 'ZQ77T' is not 'ZQ-77T': no exact hit, and not even a substring of any MPN or code.
    with pytest.raises(ValueError):
        S.part_details("mosfet", "ZQ77T", include_record=False)
