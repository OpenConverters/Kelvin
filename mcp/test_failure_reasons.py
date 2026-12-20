"""Every failed tool call carries a fixed reason code, and the refusal says what to send instead
(owner 2026-12-20, from the prod usage log: 41 % of real calls failed and the log said only
ok:false).

    KELVIN_TAS_DATA_DIR=/path/to/TAS/data python3 -m pytest mcp/test_failure_reasons.py

Real catalogue through the real engine. Decisions are asserted on the Reason enum (errors.py);
message text is checked only for presence of the names it must teach.
"""

import asyncio
import json
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import pytest

import aliases as A
import server as S
import sitemaps
from errors import KelvinError, Reason, reason_of

REQUIREMENTS_CPP = (Path(__file__).resolve().parent.parent / "src" / "Requirements.cpp").read_text()
KELVIN_API_CPP = (Path(__file__).resolve().parent.parent / "src" / "KelvinApi.cpp").read_text()


def _call(name, args):
    """One call through FastMCP's dispatch, as a client makes it: (result, reason or None)."""
    S._instrument_calls()
    try:
        return asyncio.run(S.mcp.call_tool(name, args)), None
    except Exception as error:                                   # noqa: BLE001
        return error, reason_of(error, S.kelvin)


def _reason(fn, *args, **kwargs) -> Reason:
    with pytest.raises(Exception) as caught:
        fn(*args, **kwargs)
    return reason_of(caught.value, S.kelvin)


# --- the reason reaches the usage log ---------------------------------------------------------

CASES = [
    ("no_such_tool", {}, Reason.UNKNOWN_TOOL),
    ("search_parts", {}, Reason.MISSING_ARGUMENT),
    ("search_parts", {"family": "mosfet", "limit": "many"}, Reason.INVALID_ARGUMENT),
    ("search_parts", {"family": "flux_capacitor"}, Reason.UNKNOWN_FAMILY),
    ("search_parts", {"family": "capacitor", "filters": {"esr_at_100khz": {"min": 1}}},
     Reason.UNKNOWN_FIELD),
    ("search_parts", {"family": "capacitor", "filters": {"capacitance": 1e-6}}, Reason.INVALID_VALUE),
    ("search_parts", {"family": "mosfet", "sort": {"field": "random"}}, Reason.ENGINE_REJECTED),
    ("part_details", {"family": "capacitor", "mpn": "NOT-A-REAL-MPN-XYZ"}, Reason.NOT_FOUND),
    ("recommend_parts", {"family": "mosfet", "requirements": {"ratedDrainSourceVoltage": 100,
                                                              "ratedContinuousDrainCurrent": 20}},
     Reason.MISSING_ARGUMENT),
    ("recommend_parts", {"family": "mosfet", "requirements": {
        "ratedDrainSourceVoltage": 1e9, "ratedContinuousDrainCurrent": 1e9,
        "maximumOnResistance": 1e-12}}, Reason.NO_CANDIDATES),
    ("cross_reference", {"family": "controller", "mpn": "UC3842"}, Reason.NOT_SUPPORTED),
    ("spec_distribution", {"family": "capacitor", "field": "technology"}, Reason.INVALID_VALUE),
]


def test_every_failed_call_logs_its_reason(tmp_path, monkeypatch):
    log = tmp_path / "usage.jsonl"
    monkeypatch.setattr(S, "USAGE_LOG", str(log))
    for name, args, want in CASES:
        _, got = _call(name, args)
        assert got is want, (name, args, got)
    ok, reason = _call("describe_family", {"family": "mosfet"})
    assert reason is None
    lines = [json.loads(x) for x in log.read_text().splitlines()]
    assert [(ln["tool"], ln["ok"], ln["reason"]) for ln in lines] == (
        [(n, False, w.value) for n, _, w in CASES] + [("describe_family", True, None)])


def test_a_raise_site_without_a_code_is_unclassified_not_guessed():
    assert reason_of(ValueError("no mosfet whose MPN contains 'X'")) is Reason.UNCLASSIFIED
    assert reason_of(RuntimeError("worker died")) is Reason.UNCLASSIFIED
    wrapped = RuntimeError("outer")
    wrapped.__cause__ = KelvinError(Reason.NOT_FOUND, "anything")
    assert reason_of(wrapped) is Reason.NOT_FOUND


def test_a_missing_argument_names_it_and_shows_an_example():
    error, reason = _call("spec_distribution", {"family": "mosfet"})
    assert reason is Reason.MISSING_ARGUMENT
    assert "field" in str(error) and "spec_distribution(family=" in str(error)


def test_an_unknown_tool_lists_the_tools():
    error, reason = _call("search_part", {"family": "mosfet"})
    assert reason is Reason.UNKNOWN_TOOL and "search_parts" in str(error)


# --- unknown names teach; exact aliases apply and say so --------------------------------------

def test_unknown_field_names_the_closest_field_and_applies_nothing():
    with pytest.raises(KelvinError) as caught:
        S.search_parts("capacitor", filters={"voltage": {"min": 50}}, limit=1)
    assert caught.value.reason is Reason.UNKNOWN_FIELD
    assert "v_rated" in str(caught.value)                     # suggested ...
    # ... never applied: 'voltage' is a concept, not an exact synonym.
    assert "voltage" not in A.FIELD_ALIASES["capacitor"]


def test_an_exact_alias_is_applied_and_reported():
    plain = S.search_parts("capacitor", filters={"v_rated": {"min": 50}}, limit=1)
    aliased = S.search_parts("capacitor", filters={"ratedVoltage": {"min": 50}}, limit=1)
    assert aliased.structuredContent["total"] == plain.structuredContent["total"]
    assert aliased.structuredContent["filters"] == {"v_rated": {"min": 50}}
    assert "'ratedVoltage'" in aliased.content[0].text and "'v_rated'" in aliased.content[0].text
    assert "'ratedVoltage'" in aliased.structuredContent["caveat"]
    assert "caveat" not in plain.structuredContent


def test_camel_spelling_of_a_real_field_is_an_exact_alias():
    r = S.search_parts("mosfet", filters={"vdsRated": {"min": 100}}, limit=1)
    assert r.structuredContent["filters"] == {"vds_rated": {"min": 100}}
    assert "'vdsRated'" in r.content[0].text


def test_a_field_given_twice_through_an_alias_is_refused():
    assert _reason(S.search_parts, "capacitor",
                   filters={"v_rated": {"min": 50}, "ratedVoltage": {"min": 60}}) \
        is Reason.INVALID_VALUE


def test_value_forms_are_refused_with_the_expected_form():
    for filters in ({"technology": "GaN"}, {"vds_rated": {"min": "100V"}},
                    {"vds_rated": {"gte": 100}}, {"manufacturer": "Vishay"}):
        assert _reason(S.search_parts, "mosfet", filters=filters) is Reason.INVALID_VALUE, filters


def test_family_synonyms_are_exact_and_reported_ambiguous_ones_suggested():
    r = S.search_parts("inductor", limit=1)
    assert r.structuredContent["family"] == "magnetic" and "'inductor'" in r.content[0].text
    with pytest.raises(KelvinError) as caught:
        S.search_parts("transistor", limit=1)
    assert caught.value.reason is Reason.UNKNOWN_FAMILY
    assert all(f in str(caught.value) for f in ("mosfet", "bjt", "igbt"))


def test_every_field_alias_targets_a_real_field_of_its_family():
    for family, table in A.FIELD_ALIASES.items():
        f = S.kelvin.family_fields(family)
        real = set(f["numeric"]) | set(f["string"]) | set(f["list"]) | set(f["boolean"])
        assert set(table.values()) <= real, (family, set(table.values()) - real)
        assert not set(table) & real, (family, "an alias shadows a real field")
    for alias, family in A.FAMILY_ALIASES.items():
        assert family in S.kelvin.family_names(), alias


# --- recommend_parts: what it requires, said up front --------------------------------------

def test_every_required_and_aliased_requirement_key_is_one_the_engine_reads():
    for family, keys in A.REQUIRED_REQUIREMENTS.items():
        for key, _, _ in keys:
            assert f'"{key}"' in REQUIREMENTS_CPP, (family, key)
    for family, keys in A.REQUIRED_OPTIONS.items():
        for key, _, _ in keys:
            assert f'"{key}"' in KELVIN_API_CPP, (family, key)
    for family, table in A.REQUIREMENT_ALIASES.items():
        for target in table.values():
            assert f'"{target}"' in REQUIREMENTS_CPP, (family, target)


def test_the_documented_requirement_keys_include_every_required_one():
    for family, keys in A.REQUIRED_REQUIREMENTS.items():
        documented = S.FAMILY_NOTES[family][1]
        assert {k for k, _, _ in keys} <= set(documented), family


@pytest.mark.parametrize("family", sorted(A.REQUIREMENT_EXAMPLES))
def test_the_required_table_matches_the_engine(family):
    """The example call is accepted, and each required key the table names is one the engine
    itself refuses to go without — so the check before the engine is never stricter than it."""
    req, opts = A.REQUIREMENT_EXAMPLES[family]
    r = S.recommend_parts(family, req, opts, 2)
    assert r.structuredContent["candidates"], family
    for key, _, _ in A.REQUIRED_REQUIREMENTS[family]:
        without = {k: v for k, v in req.items() if k != key}
        assert _reason(S.recommend_parts, family, without, opts, 2) is Reason.MISSING_ARGUMENT
        with pytest.raises(S.kelvin.InvalidOptions):
            S._eng_for(family).select(family, without, {**opts, "maxCandidates": 2})
    for key, _, _ in A.REQUIRED_OPTIONS.get(family, []):
        without = {k: v for k, v in opts.items() if k != key}
        assert _reason(S.recommend_parts, family, req, without, 2) is Reason.MISSING_ARGUMENT
        with pytest.raises(S.kelvin.InvalidOptions):
            S._eng_for(family).select(family, req, {**without, "maxCandidates": 2})


def test_a_missing_on_resistance_is_not_defaulted_and_points_at_search():
    with pytest.raises(KelvinError) as caught:
        S.recommend_parts("mosfet", {"ratedDrainSourceVoltage": 100,
                                     "ratedContinuousDrainCurrent": 20})
    assert caught.value.reason is Reason.MISSING_ARGUMENT
    assert "maximumOnResistance" in str(caught.value) and "search_parts(" in str(caught.value)


def test_requirements_in_the_search_vocabulary_are_read_exactly_and_reported():
    r = S.recommend_parts("mosfet", {"vds_rated": 100, "id_continuous": 20, "rds_on": 0.01}, None, 3)
    direct = S.recommend_parts("mosfet", {"ratedDrainSourceVoltage": 100,
                                          "ratedContinuousDrainCurrent": 20,
                                          "maximumOnResistance": 0.01}, None, 3)
    assert ([c["mpn"] for c in r.structuredContent["candidates"]]
            == [c["mpn"] for c in direct.structuredContent["candidates"]])
    assert "'rds_on'" in r.structuredContent["caveat"]


def test_a_requirement_given_as_a_range_is_refused_with_the_form():
    assert _reason(S.recommend_parts, "mosfet", {"ratedDrainSourceVoltage": {"min": 100},
                                                 "ratedContinuousDrainCurrent": 20,
                                                 "maximumOnResistance": 0.01}) \
        is Reason.INVALID_VALUE


def test_varistor_is_selected_on_the_key_describe_family_lists():
    keys = S.describe_family("varistor").structuredContent["requires"]
    assert keys[0] == "ratedContinuousVoltage"
    assert S.recommend_parts("varistor", {keys[0]: 275}, None, 2).structuredContent["candidates"]
    assert _reason(S.recommend_parts, "varistor", {"ratedVoltage": 275}) is Reason.MISSING_ARGUMENT


# --- part_details / cross_reference without a family ----------------------------------------

@pytest.fixture()
def part_indexes(tmp_path, monkeypatch):
    """A part index per family, as sitemaps.py writes them, holding one real MOSFET (and, under
    'both', the same number in diode too)."""
    row = S._browse("mosfet", {"limit": 1})["rows"][0]
    monkeypatch.setenv("KELVIN_SITEMAP_DIR", str(tmp_path))

    def build(also_in_diode=False):
        for family in S.kelvin.family_names():
            w = sitemaps.PartIndexWriter(sitemaps.part_index_path(tmp_path, family),
                                         S._data_version())
            if family == "mosfet" or (also_in_diode and family == "diode"):
                w.add(row)
            w.close()
        S._part_indexes.clear()
        return row["mpn"]
    yield build
    S._part_indexes.clear()


def test_an_exact_mpn_finds_its_family(part_indexes):
    mpn = part_indexes()
    r = S.part_details(mpn=mpn, include_record=False)
    assert r.structuredContent["family"] == "mosfet"
    assert r.structuredContent["part"]["mpn"] == mpn
    assert "'mosfet'" in r.content[0].text


def test_an_mpn_in_two_families_is_ambiguous_and_one_in_none_not_found(part_indexes):
    mpn = part_indexes(also_in_diode=True)
    assert _reason(S.part_details, mpn=mpn) is Reason.AMBIGUOUS
    assert _reason(S.part_details, mpn="NO-SUCH-PART-XYZ") is Reason.NOT_FOUND


def test_without_part_indexes_the_family_is_required(tmp_path, monkeypatch):
    monkeypatch.setenv("KELVIN_SITEMAP_DIR", str(tmp_path / "none"))
    S._part_indexes.clear()
    assert _reason(S.part_details, mpn="IRF540") is Reason.INDEX_UNAVAILABLE


def test_the_family_is_optional_in_the_schema_and_mpn_required():
    tools = {t.name: t for t in asyncio.run(S.mcp.list_tools())}
    for name in ("part_details", "cross_reference"):
        assert tools[name].inputSchema["required"] == ["mpn"], name
        error, reason = _call(name, {"family": "mosfet"})
        assert reason is Reason.MISSING_ARGUMENT, name


def test_the_cross_reference_worker_reports_its_reason():
    assert _reason(S.cross_reference, "mosfet", "NO-SUCH-PART-XYZ") is Reason.NOT_FOUND


# --- prompts -----------------------------------------------------------------------------

def test_prompts_describe_their_arguments_and_the_bom_one_fits_the_server():
    prompts = {p.name: p for p in asyncio.run(S.mcp.list_prompts())}
    assert set(prompts) == {"find_replacement", "replace_obsolete", "check_bom",
                            "shortlist_parts", "spec_landscape"}
    for p in prompts.values():
        assert p.description and all(a.description for a in p.arguments or []), p.name
    text = S.crossref_bom_prompt("C1 GRM188R71H104KA93D")
    assert ("crossref_bom" in text) == (S.mcp._tool_manager.get_tool("crossref_bom") is not None)
