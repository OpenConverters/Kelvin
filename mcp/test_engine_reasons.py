"""The engine's refusals reach the MCP with their own reason (ABT #3693), not one ENGINE_REJECTED.

    KELVIN_TAS_DATA_DIR=/path/to/TAS/data PYTHONPATH=<build dir> python3 -m pytest mcp/test_engine_reasons.py

PyKelvin attaches an InvalidReason to every InvalidOptions it raises; errors.reason_of maps it to
the MCP's Reason. Decisions are asserted on the enum, never on the message.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import pytest

import server as S
from errors import KelvinError, Reason, reason_of


def _engine_reason(family, req, opts=None):
    with pytest.raises(S.kelvin.InvalidOptions) as caught:
        S._eng_for(family).select(family, req, {**(opts or {}), "maxCandidates": 2})
    return caught.value


def _tool_reason(family, req, opts=None):
    with pytest.raises(Exception) as caught:
        S.recommend_parts(family, req, opts, 2)
    return reason_of(caught.value, S.kelvin)


MOSFET = {"ratedDrainSourceVoltage": 100, "ratedContinuousDrainCurrent": 20,
          "maximumOnResistance": 0.01}


def test_the_engine_exception_carries_its_reason_enum():
    e = _engine_reason("mosfet", {**MOSFET, "maximumPowerDissipation": 2.0})
    assert e.reason == S.kelvin.InvalidReason.UNKNOWN_REQUIREMENT
    e = _engine_reason("mosfet", {"ratedDrainSourceVoltage": 100})
    assert e.reason == S.kelvin.InvalidReason.MISSING_REQUIREMENT
    e = _engine_reason("magnetic", {"magnetizingInductance": "10uH"})
    assert e.reason == S.kelvin.InvalidReason.INVALID_VALUE
    # A refusal the engine has not classified says so.
    e = _engine_reason("mosfet", MOSFET, {"tiebreaker": "no_such_order"})
    assert e.reason == S.kelvin.InvalidReason.UNCLASSIFIED


def test_reason_of_maps_each_engine_reason():
    assert reason_of(_engine_reason("mosfet", {**MOSFET, "maximumPowerDissipation": 2.0}),
                     S.kelvin) is Reason.UNKNOWN_FIELD
    assert reason_of(_engine_reason("mosfet", {"ratedDrainSourceVoltage": 100}),
                     S.kelvin) is Reason.MISSING_ARGUMENT
    assert reason_of(_engine_reason("magnetic", {"magnetizingInductance": "10uH"}),
                     S.kelvin) is Reason.INVALID_VALUE
    assert reason_of(_engine_reason("mosfet", MOSFET, {"tiebreaker": "no_such_order"}),
                     S.kelvin) is Reason.ENGINE_REJECTED


def test_recommend_parts_refuses_a_key_the_selector_does_not_read():
    # A limit the selector cannot apply, and a misspelt one: neither is dropped silently.
    assert _tool_reason("mosfet", {**MOSFET, "maximumPowerDissipation": 2.0}) \
        is Reason.UNKNOWN_FIELD
    assert _tool_reason("resistor", {"resistance": 1000, "tolerence": 0.01}) \
        is Reason.UNKNOWN_FIELD
    assert _tool_reason("magnetic", {"magnetizingInductance": 1e-5, "insulation": {}}) \
        is Reason.UNKNOWN_FIELD
    # The labels that impose no limit are accepted.
    r = S.recommend_parts("mosfet", {**MOSFET, "name": "Q1", "role": "mainSwitch",
                                     "deviceType": "mosfet"}, None, 2)
    assert r.structuredContent["candidates"]


def test_recommend_parts_refuses_an_unreadable_magnetic_inductance():
    assert _tool_reason("magnetic", {"magnetizingInductance": {"nominal": "x"}}) \
        is Reason.INVALID_VALUE


def test_resistor_power_rating_gates_the_selection():
    plain = S.recommend_parts("resistor", {"resistance": 1000, "tolerance": 0.01}, None, 2)
    rated = S.recommend_parts("resistor", {"resistance": 1000, "tolerance": 0.01,
                                           "powerRating": 1.0}, None, 2)
    assert rated.structuredContent["candidates"]
    rej = rated.structuredContent["rejections"]
    # power_unstated is covered by the C++ [requirements-strict] case: in this catalogue every
    # 1 kohm / 1 % row that reaches the power gate states a rating (0 power_unstated, 2026-12-21).
    assert rej.get("power_low", 0) > 0
    assert rated.structuredContent["total"] < plain.structuredContent["total"]
    assert "power_low" not in (plain.structuredContent.get("rejections") or {})


class _OldEngine:
    """An engine built before InvalidReason: its refusals stay ENGINE_REJECTED."""

    class InvalidOptions(ValueError):
        pass

    class NoCandidates(ValueError):
        pass

    class DataError(ValueError):
        pass


def test_an_engine_without_reasons_stays_engine_rejected():
    assert reason_of(_OldEngine.InvalidOptions("x"), _OldEngine) is Reason.ENGINE_REJECTED
    wrapped = RuntimeError("tool error")
    wrapped.__cause__ = _OldEngine.InvalidOptions("x")
    assert reason_of(wrapped, _OldEngine) is Reason.ENGINE_REJECTED
    assert isinstance(KelvinError(Reason.UNKNOWN_FIELD, "m"), ValueError)


def test_kirchhoff_limits_are_gated_not_refused():
    # Decision 2026-12-21: the limits Kirchhoff sends that Kelvin's rows hold are applied; a
    # record not stating the value lands in its own *_unstated bucket, never passes.
    diode = S.recommend_parts("diode", {"ratedReverseVoltage": 600, "ratedForwardCurrent": 3,
                                        "maximumForwardVoltage": 1.3,
                                        "maximumReverseRecoveryTime": 6e-8}, None, 2)
    rej = diode.structuredContent["rejections"]
    assert diode.structuredContent["candidates"]
    assert rej.get("vf_basis_unstated", 0) > 0 and rej.get("trr_unstated", 0) > 0
    cap = S.recommend_parts("capacitor", {"capacitance": {"nominal": 1e-3}, "ratedVoltage": 35,
                                          "maximumEsr": 0.05}, None, 2)
    assert cap.structuredContent["candidates"]
    assert cap.structuredContent["rejections"].get("esr_unstated", 0) > 0
    fet = S.recommend_parts("mosfet", {**MOSFET, "maximumJunctionTemperature": 125}, None, 2)
    assert fet.structuredContent["candidates"]
    assert fet.structuredContent["rejections"].get("tj_max_unstated", 0) > 0
