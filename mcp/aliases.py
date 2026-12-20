"""Fixed name tables for the MCP tools: aliases, required inputs, suggestions.

Kelvin has two vocabularies. search_parts / spec_distribution filter on the SHARD's field names
(snake_case: vds_rated, v_rated, capacitance), while recommend_parts reads a designRequirements
block (camelCase: ratedDrainSourceVoltage, ratedVoltage). Callers mix them up — describe_family
shows both — and every mix-up was a failed call.

Rules for these tables (owner, 2026-12-20):
  * an ALIAS is applied only when it is an exact, unambiguous synonym, from an explicit table
    (or the mechanical camelCase <-> snake_case spelling of a real name), and every application
    is reported in the result ("read 'ratedVoltage' as 'v_rated'");
  * a HINT (fuzzy or concept match) is only ever SUGGESTED in an error, never applied;
  * nothing here supplies a value: a missing requirement stays an error.

Pure data and string helpers, no engine import, so it can be tested without a catalogue.
"""

from __future__ import annotations

import difflib
import re

# --- families -------------------------------------------------------------------------------
# Exact, unambiguous names for one family. Plurals and case are normalised separately.
FAMILY_ALIASES = {
    "inductor": "magnetic", "transformer": "magnetic", "choke": "magnetic",
    "ferrite bead": "magnetic", "ferrite": "magnetic", "bead": "magnetic", "coil": "magnetic",
    "magnetics": "magnetic",
    "crystal": "timing", "xtal": "timing", "oscillator": "timing", "resonator": "timing",
    "fet": "mosfet", "power mosfet": "mosfet",
    "mlcc": "capacitor", "cap": "capacitor",
    "op-amp": "analog", "opamp": "analog", "op amp": "analog", "comparator": "analog",
    "adc": "analog", "dac": "analog", "multiplexer": "analog", "analog ic": "analog",
    "mov": "varistor",
    "zener": "diode", "schottky": "diode", "rectifier": "diode",
    "pwm controller": "controller",
    "terminal block": "connector", "header": "connector",
}
# Names that could be several families: suggested, never resolved.
FAMILY_AMBIGUOUS = {
    "transistor": ("mosfet", "bjt", "igbt"),
    "switch": ("mosfet", "igbt", "analog"),
    "tvs": ("diode", "varistor"),
    "surge protector": ("varistor", "diode"),
    "ic": ("analog", "controller"),
    "regulator": ("controller",),
    "passive": ("capacitor", "resistor", "magnetic"),
}

# --- search fields (filters, sort, spec_distribution) -----------------------------------------
# alias -> the family's own shard field. Every target must be a real field of that family (a test
# checks this against the engine). Mostly the designRequirements key that names the same
# quantity, because that is the mix-up the usage log shows.
FIELD_ALIASES: dict[str, dict[str, str]] = {
    "mosfet": {"ratedDrainSourceVoltage": "vds_rated", "vds": "vds_rated",
               "ratedContinuousDrainCurrent": "id_continuous",
               "maximumOnResistance": "rds_on", "rdson": "rds_on",
               "qg": "qg_total", "gateCharge": "qg_total"},
    "diode": {"ratedReverseVoltage": "vrrm_rated", "vrrm": "vrrm_rated",
              "ratedForwardCurrent": "if_avg_rated"},
    "capacitor": {"ratedVoltage": "v_rated", "minimumRippleCurrent": "ripple_current_rms",
                  "rippleCurrent": "ripple_current_rms", "dielectric": "dielectric_code"},
    "resistor": {"powerRating": "power_rating", "power": "power_rating"},
    "igbt": {"ratedCollectorEmitterVoltage": "vces_rated", "vces": "vces_rated",
             "ratedCollectorCurrent": "ic_continuous"},
    "bjt": {"ratedCollectorEmitterVoltage": "vceo_rated", "vceo": "vceo_rated",
            "ratedCollectorCurrent": "ic_continuous", "minimumDcCurrentGain": "hfe_min"},
    "varistor": {"maximumClampingVoltage": "clamping_voltage",
                 "minimumPeakSurgeCurrent": "peak_surge_current",
                 "maximumCapacitance": "capacitance"},
    "magnetic": {"magnetizingInductance": "inductance", "saturationCurrent": "saturation_current",
                 "isat": "saturation_current", "ratedCurrent": "rated_current"},
    "analog": {"deviceType": "device_type", "numberOfChannels": "channels",
               "maximumInputOffsetVoltage": "input_offset_voltage",
               "vos": "input_offset_voltage",
               "maximumInputBiasCurrent": "input_bias_current",
               "minimumGainBandwidthProduct": "gain_bandwidth", "gbw": "gain_bandwidth",
               "minimumSlewRate": "slew_rate",
               "minimumCommonModeRejectionRatio": "cmrr",
               "minimumResolution": "resolution", "minimumSampleRate": "sample_rate",
               "maximumOnResistance": "on_resistance", "inputStage": "input_stage"},
    "timing": {"maximumFrequencyTolerance": "frequency_tolerance",
               "maximumFrequencyStability": "frequency_stability"},
    "connector": {"minimumCurrentPerContact": "rated_current",
                  "ratedCurrentPerContact": "rated_current",
                  "minimumRatedVoltage": "rated_voltage", "ratedVoltage": "rated_voltage"},
    "controller": {"topology": "topologies"},
}

# Concept words -> fields, for "did you mean" ONLY (several may fit; the caller chooses).
FIELD_HINTS: dict[str, dict[str, list[str]]] = {
    "mosfet": {"voltage": ["vds_rated"], "current": ["id_continuous"],
               "resistance": ["rds_on"], "package": ["body_length", "body_width"]},
    "diode": {"voltage": ["vrrm_rated", "vz_min", "vz_max"], "current": ["if_avg_rated"],
              "forwardvoltage": ["vf_typ"]},
    "capacitor": {"voltage": ["v_rated", "v_rated_ac"], "ripple": ["ripple_current_rms"],
                  "tolerance": ["capacitance_min", "capacitance_max"],
                  "temperature": ["temp_min_c", "temp_max_c"], "height": ["height_max", "body_height"]},
    "resistor": {"wattage": ["power_rating"], "voltage": ["max_voltage"],
                 "temperature": ["temp_min_c", "temp_max_c"]},
    "igbt": {"voltage": ["vces_rated"], "current": ["ic_continuous"]},
    "bjt": {"voltage": ["vceo_rated", "vcbo_rated"], "current": ["ic_continuous"],
            "gain": ["hfe_min", "hfe_max"]},
    "varistor": {"voltage": ["varistor_voltage", "max_continuous_dc_voltage",
                             "max_continuous_ac_voltage", "clamping_voltage"],
                 "current": ["peak_surge_current", "clamping_current"]},
    "magnetic": {"current": ["saturation_current", "rated_current"],
                 "resistance": ["dcr"], "type": ["device_type"]},
    "analog": {"type": ["device_type"], "supply": ["vsupply_min", "vsupply_max"],
               "supplyvoltage": ["vsupply_min", "vsupply_max"], "offset": ["input_offset_voltage"]},
    "timing": {"supplyvoltage": ["vsupply_min", "vsupply_max"], "type": ["device_type"],
               "tolerance": ["frequency_tolerance"], "stability": ["frequency_stability"]},
    "connector": {"current": ["rated_current"], "voltage": ["rated_voltage"],
                  "pins": ["positions"], "contacts": ["positions"]},
    "controller": {"type": ["category"]},
}

# --- recommend_parts: designRequirements ------------------------------------------------------
# The keys the native selector REQUIRES (src/Requirements.cpp req_num / req_dim / the analog
# deviceType check; controller reads its three from options). A missing one is refused here with
# the family's example, before the engine refuses it with a bare key name. kind: "num" = a plain
# number; "dim" = a number or a dimensionWithTolerance {nominal|minimum|maximum}; "str" = a string.
REQUIRED_REQUIREMENTS: dict[str, list[tuple[str, str, str]]] = {
    "mosfet": [("ratedDrainSourceVoltage", "num", "V, the drain-source voltage rating the part needs"),
               ("ratedContinuousDrainCurrent", "num", "A, the continuous drain current rating it needs"),
               ("maximumOnResistance", "num", "Ω, the highest on-resistance you accept")],
    "diode": [("ratedReverseVoltage", "num", "V, the repetitive reverse voltage rating it needs"),
              ("ratedForwardCurrent", "num", "A, the average forward current rating it needs")],
    "capacitor": [("capacitance", "dim", "F, the capacitance needed"),
                  ("ratedVoltage", "num", "V, the DC voltage rating it needs")],
    "resistor": [("resistance", "dim", "Ω, the resistance needed")],
    "igbt": [("ratedCollectorEmitterVoltage", "num", "V, the collector-emitter voltage rating"),
             ("ratedCollectorCurrent", "num", "A, the collector current rating")],
    "bjt": [("ratedCollectorEmitterVoltage", "num", "V, the collector-emitter voltage rating"),
            ("ratedCollectorCurrent", "num", "A, the collector current rating")],
    "varistor": [("ratedContinuousVoltage", "num", "V, the continuous working voltage")],
    "timing": [("frequency", "dim", "Hz, the frequency needed"),
               ("maximumFrequencyDeviation", "num",
                "fraction, how far the part's stated frequency may be from it (0 = exact)")],
    "analog": [("deviceType", "str", "operationalAmplifier, comparator, instrumentationAmplifier, "
                "programmableGainAmplifier, differenceAmplifier, buffer, multiplier, adc, dac, "
                "analogSwitch or multiplexer")],
    "magnetic": [],
    "connector": [],
    "controller": [],
}
# Selector inputs a family reads from `options` instead of `requirements`.
REQUIRED_OPTIONS: dict[str, list[tuple[str, str, str]]] = {
    "controller": [("topology", "str", "a value of the topologies field: buck, boost, flyback, ..."),
                   ("inputVoltage", "num", "V, the nominal input voltage"),
                   ("switchingFrequency", "num", "Hz, the switching frequency")],
}
# One call per family that the selector accepts (a test runs each through the engine).
REQUIREMENT_EXAMPLES: dict[str, tuple[dict, dict]] = {
    "mosfet": ({"ratedDrainSourceVoltage": 100, "ratedContinuousDrainCurrent": 20,
                "maximumOnResistance": 0.01}, {}),
    "diode": ({"ratedReverseVoltage": 100, "ratedForwardCurrent": 3}, {}),
    "capacitor": ({"capacitance": 1e-5, "ratedVoltage": 50}, {}),
    "resistor": ({"resistance": 1000}, {}),
    "igbt": ({"ratedCollectorEmitterVoltage": 1200, "ratedCollectorCurrent": 40}, {}),
    "bjt": ({"ratedCollectorEmitterVoltage": 45, "ratedCollectorCurrent": 0.1}, {}),
    "varistor": ({"ratedContinuousVoltage": 275}, {}),
    "timing": ({"frequency": 16e6, "maximumFrequencyDeviation": 0}, {}),
    "analog": ({"deviceType": "operationalAmplifier", "minimumGainBandwidthProduct": 1e6}, {}),
    "magnetic": ({"magnetizingInductance": 1e-5}, {}),
    "connector": ({"positions": 4, "minimumCurrentPerContact": 3}, {}),
    "controller": ({}, {"topology": "buck", "inputVoltage": 48, "switchingFrequency": 2e5}),
}
# shard field -> requirement key, for a requirements block written in the search vocabulary.
REQUIREMENT_ALIASES: dict[str, dict[str, str]] = {
    "mosfet": {"vds_rated": "ratedDrainSourceVoltage", "id_continuous": "ratedContinuousDrainCurrent",
               "rds_on": "maximumOnResistance"},
    "diode": {"vrrm_rated": "ratedReverseVoltage", "if_avg_rated": "ratedForwardCurrent"},
    "capacitor": {"v_rated": "ratedVoltage", "ripple_current_rms": "minimumRippleCurrent"},
    "igbt": {"vces_rated": "ratedCollectorEmitterVoltage", "ic_continuous": "ratedCollectorCurrent",
             "vce_sat": "maximumSaturationVoltage"},
    "bjt": {"vceo_rated": "ratedCollectorEmitterVoltage", "ic_continuous": "ratedCollectorCurrent",
            "hfe_min": "minimumDcCurrentGain"},
    "varistor": {"clamping_voltage": "maximumClampingVoltage",
                 "peak_surge_current": "minimumPeakSurgeCurrent"},
    "analog": {"device_type": "deviceType", "channels": "numberOfChannels",
               "input_offset_voltage": "maximumInputOffsetVoltage",
               "input_bias_current": "maximumInputBiasCurrent",
               "gain_bandwidth": "minimumGainBandwidthProduct", "slew_rate": "minimumSlewRate",
               "cmrr": "minimumCommonModeRejectionRatio", "resolution": "minimumResolution",
               "sample_rate": "minimumSampleRate", "on_resistance": "maximumOnResistance",
               "input_stage": "inputStage"},
    "timing": {"frequency_tolerance": "maximumFrequencyTolerance",
               "frequency_stability": "maximumFrequencyStability",
               "load_capacitance": "loadCapacitance", "output_type": "outputType"},
    "connector": {"rated_current": "minimumCurrentPerContact", "rated_voltage": "minimumRatedVoltage"},
}
# Concept words -> requirement keys, for "did you mean" only.
REQUIREMENT_HINTS: dict[str, dict[str, list[str]]] = {
    "mosfet": {"voltage": ["ratedDrainSourceVoltage"], "current": ["ratedContinuousDrainCurrent"],
               "resistance": ["maximumOnResistance"], "rdson": ["maximumOnResistance"]},
    "diode": {"voltage": ["ratedReverseVoltage"], "current": ["ratedForwardCurrent"]},
    "capacitor": {"voltage": ["ratedVoltage"]},
    "igbt": {"voltage": ["ratedCollectorEmitterVoltage"], "current": ["ratedCollectorCurrent"]},
    "bjt": {"voltage": ["ratedCollectorEmitterVoltage"], "current": ["ratedCollectorCurrent"]},
    "varistor": {"voltage": ["ratedContinuousVoltage"], "ratedVoltage": ["ratedContinuousVoltage"]},
    "magnetic": {"inductance": ["magnetizingInductance"]},
}


def camel_to_snake(name: str) -> str:
    s = re.sub(r"[\s\-]+", "_", name.strip())
    s = re.sub(r"(?<=[a-z0-9])([A-Z])", r"_\1", s)
    return s.lower()


def snake_to_camel(name: str) -> str:
    head, *rest = name.strip().split("_")
    return head + "".join(p[:1].upper() + p[1:] for p in rest)


def resolve_name(name: str, known: set[str] | list[str], aliases: dict[str, str],
                 spelling: str) -> tuple[str | None, str | None]:
    """(canonical, how) for a field or key name: itself if known, else an explicit alias, else its
    exact camel/snake respelling. `spelling` is "snake" (shard fields) or "camel" (requirement
    keys). (None, None) when nothing exact matches — the caller raises, with suggestions."""
    known = set(known)
    if name in known:
        return name, None
    target = aliases.get(name)
    if target is not None and target in known:
        return target, "alias"
    respelled = camel_to_snake(name) if spelling == "snake" else snake_to_camel(camel_to_snake(name))
    if respelled in known:
        return respelled, "spelling"
    return None, None


def suggest(name: str, known: list[str], aliases: dict[str, str] | None = None,
            hints: dict[str, list[str]] | None = None, n: int = 3) -> list[str]:
    """The closest valid names for a misspelt or foreign one — for an error message ONLY."""
    out: list[str] = []
    low = name.lower().replace("_", "").replace(" ", "")
    for word, targets in (hints or {}).items():
        if word.lower() in low or low in word.lower():
            out += [t for t in targets if t in known]
    pool = {k.lower(): k for k in known}
    for alias, target in (aliases or {}).items():
        pool.setdefault(alias.lower(), target)
    for hit in difflib.get_close_matches(name.lower(), list(pool), n=n, cutoff=0.6):
        out.append(pool[hit])
    seen: list[str] = []
    for s in out:
        if s not in seen:
            seen.append(s)
    return seen[:n]
