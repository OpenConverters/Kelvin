// Cross-reference ranker — the deterministic "score substitutes for an original
// part" verb. Program-only and LLM-free: Kirchhoff and the Kelvin web frontend
// consume the ranked list directly; Heaviside runs its LLM chooser over the same
// list.
//
// Given an ORIGINAL part's spec block and a list of candidate spec blocks (both
// category-appropriate JSON, SI base units), returns a ranked, gated, honest
// result: each candidate carries a status (recommended/partial/no_substitute),
// per-parameter verdicts, a total penalty, and an original_verified flag.
//
// The scoring model is Heaviside's, reused rather than re-derived:
//   * primary value          CrossRefScore.hpp   (score_primary_value)
//   * per-parameter verdicts CrossRefParams.hpp  (params_for/compare_param — the
//                            PARAM_SPECS table, 9 categories, incl. class/exact
//                            gates and %-drop-normalized saturation current)
//   * physical fit           CrossRefDimensions.hpp (case-code resolution,
//                            3-axis orientation-agnostic footprint, mount type)
//   * MPN-derived gates      CrossRefDecode.hpp  (AEC-Q grade, rated voltage,
//                            MLCC DC-bias effective capacitance)
// Critical ratings the PARAM_SPECS table deliberately leaves to Heaviside's
// stress guardrails (Vds, Vrrm, rated voltage, Id, If) are gated here instead,
// since this ranker has no guardrail stage behind it.
//
// The honesty rule (the FAE finding): when the ORIGINAL's specs are unverified,
// a candidate can never be a clean 'recommended' — it is capped at 'partial' and
// flagged original_unverified. A candidate whose primary value is out of range,
// whose critical rating falls short of a KNOWN original's, whose identity
// parameters differ, or whose mount type is incompatible, is rejected outright.
#pragma once
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <map>
#include <tuple>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "CrossRefClasses.hpp"
#include "CrossRefCurveChecks.hpp"
#include "CrossRefCurves.hpp"
#include "CrossRefDecode.hpp"
#include "CrossRefDimensions.hpp"
#include "CrossRefMagneticCurves.hpp"  // magnetic curves (owner 2026-11-14)
#include "CrossRefParams.hpp"
#include "CrossRefScore.hpp"
#include "OptionCheck.hpp"
#include "OrderCodeFacts.hpp"  // what the orderable codes state (v34, ABT #4012, #3642)
#include "Rows.hpp"  // MagneticApplication (v33, ABT #3649)
#include "TerminalForm.hpp"

namespace kelvin::crossref {

using json = nlohmann::json;

inline std::optional<double> num(const json& o, const char* k) {
    auto it = o.find(k);
    if (it == o.end() || it->is_null()) return std::nullopt;
    if (it->is_number()) return it->get<double>();
    return std::nullopt;
}

inline bool flag(const json& o, const char* k) {
    auto it = o.find(k);
    return it != o.end() && it->is_boolean() && it->get<bool>();
}
inline std::string str(const json& o, const char* k) {
    auto it = o.find(k);
    if (it == o.end() || it->is_null() || !it->is_string()) return "";
    return it->get<std::string>();
}

// A percentage as an engineer writes it in a note: two decimals at most, no
// trailing zeros ("0.93 %", "5 %"). The other numeric notes here round to whole
// units, which would print a 0.25 % tolerance as "0 %".
inline std::string plain_pct(double v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.2f", v);
    std::string s(buf);
    if (s.find('.') != std::string::npos) {
        s.erase(s.find_last_not_of('0') + 1);
        if (!s.empty() && s.back() == '.') s.pop_back();
    }
    return s + " %";
}
// The same, sign always shown — a shift has a direction and it matters.
inline std::string signed_pct(double v) { return (v >= 0 ? "+" : "") + plain_pct(v); }

//: Transformer turns ratio (owner 2026-11-13, R2): equal within print rounding passes, up to
//: 15 % off warns ("turns ratio can be +-15%, but with care"), beyond that fails.
inline constexpr double kTurnsRatioPassRel = 0.01;
inline constexpr double kTurnsRatioWarnRel = 0.15;
// A cable core whose opening is more than this many times the original's fits the original's
// cable loosely (owner 2026-11-14): a PASS with a note.
inline constexpr double kCableLooseFitRatio = 1.5;
// A capacitor's ESL curve is graded from this multiple of the original's self-resonance up
// (owner 2026-11-14): X/omega = L(1 - 1/k^2), within about 11 % of L from k = 3.
inline constexpr double kEslBandOfResonance = 3.0;

// A resistance as an engineer writes it: SI prefix, up to six significant digits,
// no trailing zeros ("14.7 kΩ", "15 kΩ", "0.5 Ω").
inline std::string ohms(double v) {
    static const struct { double scale; const char* unit; } k[] = {
        {1e9, " GΩ"}, {1e6, " MΩ"}, {1e3, " kΩ"}, {1.0, " Ω"}, {1e-3, " mΩ"}, {1e-6, " µΩ"}};
    const double a = std::fabs(v);
    for (const auto& p : k)
        if (a >= p.scale || p.scale == 1e-6) {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%.6g", v / p.scale);
            return std::string(buf) + p.unit;
        }
    throw std::logic_error("ohms: unreachable");
}

// Representation epsilon for "the same nominal resistance": two records stating
// 14.7 kΩ as 14700 and 1.47e4 must compare equal, and nothing else may.
constexpr double kResistanceIdentityRelEps = 1e-9;

// A length as a mechanical drawing states it: metres in, millimetres out, two
// decimals at most, no trailing zeros ("6.36", "4"). Bare, so a note can write
// the unit once for a pair ("10.4 x 10.3 mm").
inline std::string mm(double metres) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.2f", metres * 1000.0);
    std::string s(buf);
    if (s.find('.') != std::string::npos) {
        s.erase(s.find_last_not_of('0') + 1);
        if (!s.empty() && s.back() == '.') s.pop_back();
    }
    return s;
}

// A temperature as a datasheet states it, sign always shown ("+125", "-55"): the
// sign is half the meaning of an operating limit. Bare, so a note can write the
// unit once for a pair ("+105 vs +125 degC").
inline std::string degc(double c) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1f", c);
    std::string s(buf);
    if (s.find('.') != std::string::npos) {
        s.erase(s.find_last_not_of('0') + 1);
        if (!s.empty() && s.back() == '.') s.pop_back();
    }
    return (c > 0 ? "+" : "") + s;
}

// A voltage as a datasheet states it ("3.56", "15.75"): three decimals at most, no
// trailing zeros. Bare, so a note can write the unit once for a band.
inline std::string volts(double v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.3f", v);
    std::string s(buf);
    if (s.find('.') != std::string::npos) {
        s.erase(s.find_last_not_of('0') + 1);
        if (!s.empty() && s.back() == '.') s.pop_back();
    }
    return s;
}

// The breakdown window a diode record GUARANTEES, written as a zener datasheet
// writes it: "3.56-3.64 V (a 1.11 % grade)". Both halves earn their place — the
// volts are what the circuit is checked against, the percentage is the grade the
// part is ordered by.
inline std::string vz_band(const json& p) {
    auto lo = num(p, "vz_min_V"), hi = num(p, "vz_max_V"), tol = num(p, "vz_tolerance_pct");
    if (!lo || !hi) return tol ? "a " + plain_pct(*tol) + " grade" : "";
    std::string s = volts(*lo) + "-" + volts(*hi) + " V";
    if (tol) s += " (a " + plain_pct(*tol) + " grade)";
    return s;
}

// The supply range an oscillator record states, for a note: "2.5 V" for a fixed-rail
// part, "1.71-3.63 V" for a wide-range one, and says so when one end is not stated
// rather than inventing it.
inline std::string supply_range(const json& p) {
    auto lo = num(p, "supply_min_V"), hi = num(p, "supply_max_V");
    if (lo && hi) return *lo == *hi ? volts(*lo) + " V" : volts(*lo) + "-" + volts(*hi) + " V";
    if (lo) return "at least " + volts(*lo) + " V (no maximum stated)";
    if (hi) return "at most " + volts(*hi) + " V (no minimum stated)";
    return "an unstated supply";
}

// The land a footprint note is talking about, longest axis first — the same way
// round the fit test compares them, so two parts read comparably. A record that
// states only one land axis says which axis it is and that the other is absent,
// rather than inventing it.
// The inductance-drop criteria a saturation-current record states, for a note.
inline std::string isat_basis(const std::vector<isat::Point>& pts) {
    std::string out;
    for (const auto& p : pts) {
        if (!p.percent_drop) continue;
        char buf[48];
        std::snprintf(buf, sizeof buf, "%g A at %g %% drop", p.current, *p.percent_drop);
        out += (out.empty() ? "" : ", ") + std::string(buf);
    }
    if (out.empty()) {
        char buf[64];
        std::snprintf(buf, sizeof buf, "%g A at no stated criterion",
                      pts.empty() ? 0.0 : pts.front().current);
        out = buf;
    }
    return out;
}

inline std::string land_mm(const Dims& d) {
    if (has_land(d))
        return mm(std::max(*d.length, *d.width)) + " x " + mm(std::min(*d.length, *d.width)) +
               " mm";
    if (d.length) return mm(*d.length) + " mm long, width not stated";
    if (d.width) return mm(*d.width) + " mm wide, length not stated";
    return "no land dimensions on record";
}

// The height above the board an FFC/FPC connector's record states through its counterpart
// (mating.matesWith[].matedHeight, ABT #4039), when it states no height of its own. Nothing for
// any other connector family, or when the counterparts' figures differ (no single height).
inline std::optional<double> ffc_mated_height(const json& rec) {
    if (str(rec, "family") != "fpcFfc") return std::nullopt;
    if (const auto h = num(rec, "height_m"); h && *h > 0) return std::nullopt;
    const auto it = rec.find("mated_heights_m");
    if (it == rec.end() || !it->is_array() || it->size() != 1) return std::nullopt;
    return it->front().get<double>();
}

// Whether a record states its drain current in the points form.
inline bool mosfet_id_listed(const json& p) {
    const auto it = p.find("id_points_tc");
    return it != p.end() && !it->is_null();
}

// ── Which datasheet fields a comparison rests on (owner 2026-11-13, S1) ─────
// A row's `retracted_fields` lists the datasheetInfo fields of its record that rest only on
// retracted provenance (two path segments, Views.hpp retracted_only_fields). A comparison
// drawn from one of them is UNVERIFIED. This names, per category and comparison (params[] name),
// the fields the compared value is read from by the extractor (src/Views.cpp). A comparison
// not listed here is not attributed to any field, so a retraction never touches it.
inline std::vector<std::string> comparison_source_fields(const std::string& cat,
                                                         const std::string& name,
                                                         const json& row) {
    using V = std::vector<std::string>;
    // Body size and case code: the footprint and clearance axes (fill_dimensions).
    static const V kBody = {"mechanical.length",  "mechanical.width",     "mechanical.height",
                            "mechanical.diameter", "mechanical.thickness", "mechanical.dimensions",
                            "mechanical.landPattern", "mechanical.case",   "part.case",
                            "part.package"};
    static const V kHeight = {"mechanical.height", "mechanical.thickness", "mechanical.dimensions"};
    static const V kMount = {"mechanical.assemblyType", "mechanical.mountingStyle",
                             "mechanical.shape", "mechanical.mounting"};
    static const V kOpTemp = {"thermal.operatingTemperature"};
    if (name == "footprint") return kBody;
    // ABT #4039: read from the counterpart's figure, a retraction of that figure is what counts.
    if (name == "height" && cat == "connector" && ffc_mated_height(row))
        return {"mating.matesWith"};
    if (name == "height") return kHeight;
    if (name == "mounting") return kMount;
    if (cat == "diode") {
        if (name == "vrrm") {
            const std::string t = str(row, "technology");
            if (t == "tvs" || t == "esd") return {"electrical.standoffVoltage"};
            if (t == "zener") return {"electrical.breakdownVoltage"};
            return {"electrical.reverseVoltage"};
        }
        if (name == "if_avg") return {"electrical.forwardCurrent"};
        if (name == "rectified_output_current") return {"electrical.rectifiedOutputCurrent"};
        if (name == "vf") return {"electrical.forwardVoltage"};
        if (name == "qrr") return {"electrical.reverseRecoveryCharge"};
        if (name == "trr") return {"electrical.reverseRecoveryTime"};
        if (name == "zener_voltage" || name == "breakdown_window" || name == "vz_tolerance_pct")
            return {"electrical.breakdownVoltage"};
        if (name == "standoff_band") return {"electrical.standoffVoltage"};
        if (name == "power_dissipation") return {"electrical.powerDissipation"};
        if (name == "tj_max") return {"thermal.junctionTemperatureMax"};
        if (name == "surge_current") return {"electrical.surgeCurrent"};
        if (name == "reverse_leakage") return {"electrical.reverseLeakageCurrent"};  // ABT #3166
        if (name == "esd_voltage_contact") return {"electrical.esdVoltageContact"};  // v27
        if (name == "esd_voltage_air") return {"electrical.esdVoltageAir"};          // v27
        if (name == "junction_capacitance") return {"electrical.junctionCapacitance"};
        // The measured curves (owner curve rule 2026-11-14), each read from its own curve.
        if (name == "vf_vs_if") return {"curves.forwardVoltageVsCurrent"};
        if (name == "ir_vs_vr") return {"curves.reverseCurrentVsVoltage"};
        if (name == "cj_vs_vr") return {"curves.capacitanceVsVoltage"};
        if (name == "junction_capacitance_basis")
            return {"electrical.junctionCapacitance", "electrical.junctionCapacitanceVr"};
        if (name == "clamping_voltage") return {"electrical.clampingVoltage"};
        if (name == "peak_pulse_power") return {"electrical.peakPulsePower"};
        if (name == "peak_pulse_current") return {"electrical.peakPulseCurrent"};
        if (name == "configuration") return {"part.dieConfiguration", "part.internalConnection"};
        if (name == "technology") return {"part.subType"};
        if (name == "automotive_grade") return {"part.qualification"};
        if (name == "temp_min_C" || name == "temp_max_C") return kOpTemp;
        return {};
    }
    if (cat == "mosfet") {
        if (name == "vds") return {"electrical.drainSourceVoltage"};
        if (name == "id") {
            // A part with no continuous rating is judged on its pulsed one (ABT #4127).
            if (!num(row, "id") && !mosfet_id_listed(row))
                return {"electrical.continuousDrainCurrent", "electrical.pulsedDrainCurrent"};
            return {"electrical.continuousDrainCurrent"};
        }
        if (name == "rds_on") return {"electrical.onResistance"};
        // The measured curves (owner curve rule 2026-11-14), each read from its own curve.
        if (name == "ciss_vs_vds") return {"curves.cissVsVds"};
        if (name == "coss_vs_vds") return {"curves.cossVsVds"};
        if (name == "crss_vs_vds") return {"curves.crssVsVds"};
        if (name == "rds_on_vs_id") return {"curves.rdsOnVsId"};
        if (name == "rds_on_vs_tj") return {"curves.rdsOnVsTj"};
        if (name == "qg_vs_vgs") return {"curves.gateCharge"};
        if (name == "id_vs_ambient") return {"electrical.ambientRatings"};
        if (name == "rds_on_basis") return {"electrical.onResistance", "electrical.onResistanceVgs"};
        if (name == "qg") return {"electrical.totalGateCharge"};
        if (name == "qg_basis")
            return {"electrical.totalGateCharge", "electrical.totalGateChargeVgs"};
        if (name == "coss") return {"electrical.outputCapacitance"};
        if (name == "coss_basis")
            return {"electrical.outputCapacitance", "electrical.capacitanceMeasurementVds"};
        if (name == "vgs_threshold_max") return {"electrical.gateThresholdVoltage"};
        if (name == "vgs_max") return {"electrical.gateSourceVoltageMax"};
        if (name == "tj_max") return {"thermal.junctionTemperatureMax"};
        if (name == "power_dissipation") return {"electrical.powerDissipation"};
        if (name == "rth_jc") return {"thermal.thermalResistanceJunctionCase"};
        if (name == "qrr") return {"electrical.reverseRecoveryCharge"};
        if (name == "trr") return {"electrical.reverseRecoveryTime"};
        if (name == "channel") return {"part.subType"};
        if (name == "technology") return {"part.technology"};
        if (name == "automotive_grade") return {"part.qualification"};
        return {};
    }
    // Resistors (ABT #3934). A network described element by element (RAS `elements`,
    // extract_resistor) states its electrical and thermal blocks under elements[], whose
    // retracted path is "elements.electrical" / "elements.thermal" (indices are dropped).
    if (cat == "resistor") {
        if (name == "value") return {"electrical.resistance", "elements.electrical"};
        if (name == "power_rating")
            return {"electrical.powerRating", "electrical.powerRatingTemperature",
                    "factors.powerDerating", "elements.electrical"};
        if (name == "tolerance_pct") return {"electrical.tolerance", "elements.electrical"};
        if (name == "tcr") return {"electrical.temperatureCoefficient", "elements.electrical"};
        if (name == "temp_min_C") return {"thermal.operatingTemperature", "elements.thermal"};
        if (name == "temp_max_C") {
            // No stated maximum: it is read off the derating curve (resistor_max_temperature).
            if (!num(row, "temp_max_C")) return {"factors.powerDerating"};
            return {"thermal.operatingTemperature", "elements.thermal"};
        }
        // Compared as min(maxVoltage, sqrt(P x R)) (resistor_working_voltage).
        if (name == "max_voltage_V")
            return {"electrical.maxVoltage", "electrical.powerRating", "electrical.resistance",
                    "elements.electrical"};
        if (name == "max_overload_voltage_V")
            return {"electrical.maxOverloadVoltage", "elements.electrical"};
        if (name == "technology") return {"part.technology"};
        if (name == "current_sense" || name == "pulse_withstanding")  // resistor_function_class
            return {"part.technology", "part.series", "part.description"};
        if (name == "number_of_elements") return {"electrical.numberOfElements"};
        if (name == "automotive_grade") return {"part.qualification"};  // ABT #3327
        if (name == "internal_connection") return {"part.internalConnection"};
        return {};
    }
    if (cat == "capacitor") {
        if (name == "value") return {"electrical.capacitance"};
        if (name == "capacitance_tolerance" || name == "tolerance_pct")
            return {"electrical.capacitance"};
        if (name == "dissipation_factor")
            return {"electrical.dissipationFactor", "electrical.dissipationFactorFrequency"};
        // The measured curves, each read from its own points (extract_capacitor).
        if (name == "esr_curve") return {"electrical.esrPoints"};
        if (name == "capacitance_bias") return {"electrical.capacitanceBiasPoints"};
        if (name == "impedance_curve") return {"electrical.impedancePoints"};
        if (name == "capacitance_frequency_curve")
            return {"electrical.capacitanceFrequencyPoints"};
        if (name == "esl_curve") return {"electrical.inductanceFrequencyPoints"};
        if (name == "voltage") return {"electrical.ratedVoltage"};
        if (name == "voltage_ac") return {"electrical.voltageRatedAcMax"};
        if (name == "esr") return {"electrical.esr", "electrical.esrPoints"};
        if (name == "esr_basis") return {"electrical.esr", "electrical.esrFrequency"};
        if (name == "dissipation_factor_kind") return {"electrical.dissipationFactor"};
        if (name == "ripple_current")
            return {"electrical.rippleCurrent", "electrical.rippleCurrentFrequency",
                    "electrical.rippleCurrentTemperature"};
        if (name == "technology") return {"part.technology", "part.subType"};
        if (name == "dielectric_code") return {"part.dielectricCode"};
        if (name == "safety_class") return {"part.safetyClass"};
        if (name == "qualified_reliability") return {"part.qualifiedReliability"};
        if (name == "lead_form" || name == "terminal_form") return {"mechanical.shape"};
        if (name == "flexible_termination") return {"part.termination"};  // ABT #2783
        if (name == "automotive_grade")
            return {"application", "part.safetyClass", "part.qualification"};
        if (name == "temp_min_C" || name == "temp_max_C")
            return {"thermal.operatingTemperature", "thermal.temperature"};
        if (name == "endurance_h")
            return {"lifetime.lifetimeEndurance", "thermal.operatingTemperature",
                    "thermal.temperature"};
        return {};
    }
    if (cat == "magnetic" || cat == "chipBead") {
        if (name == "value") return {"electrical.inductance"};
        if (name == "inductance_tolerance") return {"electrical.inductance"};
        if (name == "saturation_current")
            return {"electrical.saturationCurrents", "electrical.saturationCurrentPeak"};
        if (name == "rated_current") return {"electrical.ratedCurrents", "electrical.ratedCurrentPoints"};
        if (name == "rated_current_far_above")  // ABT #3736
            return {"electrical.ratedCurrents", "electrical.ratedCurrentPoints"};
        if (name == "dcr") return {"electrical.dcResistance", "electrical.dcResistances"};
        if (name == "srf") return {"electrical.selfResonantFrequency"};
        if (name == "impedance_100mhz" || name == "impedance_peak" || name == "impedance_peak_freq")
            return {"electrical.impedancePoints"};
        if (name == "temp_min_C" || name == "temp_max_C") return kOpTemp;
        if (name == "shielded") return {"part.shielded"};
        if (name == "automotive_grade") return {"part.automotive"};  // v29 (ABT #3199)
        if (name == "application") return {"part.application"};     // v33 (ABT #3649)
        if (name == "number_of_windings") return {"part.numberOfWindings"};  // v34 (ABT #4134)
        if (name == "mounting_form") return {"electrical.mountingForm"};     // v34 (ABT #4138)
        return {};
    }
    if (cat == "connector") {
        if (name == "rated_current_A") return {"electrical.ratedCurrentPerContact"};
        // The derating curve is a fraction, compared in amperes (x the rated current).
        if (name == "current_vs_ambient")
            return {"derating.currentVsAmbient", "electrical.ratedCurrentPerContact"};
        if (name == "rated_voltage_V") return {"electrical.ratedVoltage"};
        if (name == "positions") return {"mechanical.positions"};
        if (name == "pitch_mm") return {"mechanical.pitch"};
        if (name == "rows") return {"mechanical.rows"};
        if (name == "mating_cycles") return {"mechanical.matingCycles"};
        if (name == "contact_resistance") return {"electrical.contactResistance"};
        if (name == "tail_length_m") return {"familyDetails.tailLength"};  // ABT #3070
        if (name == "dielectric_withstanding_V")  // ABT #3085
            return {"electrical.dielectricWithstandingVoltage"};
        if (name == "levels") return {"familyDetails.levels"};  // ABT #3101
        if (name == "stack_height_m") return {"familyDetails.stackHeight"};  // ABT #3102
        if (name == "mated_height_m")  // ABT #3284
            return {"mating.matesWith", "familyDetails.stackHeight"};
        if (name == "wire_range") return {"familyDetails.wireGaugeRange"};  // ABT #3652
        if (name == "orientation") return {"mechanical.orientation"};
        if (name == "polarity") return {"part.matingPolarity"};
        if (name == "contact_plating") return {"material.contactPlating"};
        if (name == "family" || name == "interface_standard" || name == "termination" ||
            name == "actuator_type" || name == "coupling_type" || name == "coding" ||
            name == "shell_size")
            return {"familyDetails." + std::string(name == "interface_standard" ? "interfaceStandard"
                                                   : name == "actuator_type"    ? "actuatorType"
                                                   : name == "coupling_type"    ? "couplingType"
                                                   : name == "shell_size"       ? "shellSize"
                                                                                : name)};
        if (name == "temp_min_C" || name == "temp_max_C") return {"environmental.operatingTemperature"};
        return {};
    }
    if (cat == "igbt") {
        if (name == "vces") return {"electrical.collectorEmitterVoltage"};
        if (name == "ic") return {"electrical.continuousCollectorCurrent"};
        if (name == "vce_sat" || name == "vce_sat_basis")
            return {"electrical.collectorEmitterSaturation",
                    "electrical.collectorEmitterSaturationIc"};
        if (name == "tj_max") return {"thermal.junctionTemperatureMax"};
        if (name == "rth_jc") return {"thermal.thermalResistanceJunctionCase"};
        if (name == "eoff") return {"electrical.turnOffEnergy"};
        if (name == "short_circuit_time") return {"electrical.shortCircuitTime"};
        if (name == "gate_voltage_max") return {"electrical.gateEmitterVoltageMax"};  // ABT #4011
        if (name == "qg") return {"electrical.totalGateCharge"};                      // ABT #4011
        if (name == "eon") return {"electrical.turnOnEnergy"};                        // ABT #4011
        if (name == "anti_parallel_diode") return {"part.antiParallelDiode"};  // R7 (ABT #3089)
        if (name == "isolated_package") return {"part.isolatedPackage"};    // ABT #3245
        if (name == "isolation_voltage") return {"part.isolationVoltage"};  // ABT #3245
        if (name == "clamp_voltage")
            return {"electrical.collectorEmitterClampVoltage"};  // ABT #3641
        if (name == "process") return {"part.technology"};
        return {};
    }
    if (cat == "bjt") {
        if (name == "vceo") return {"electrical.collectorEmitterVoltage"};
        if (name == "ic") return {"electrical.collectorCurrent"};
        if (name == "hfe_min") return {"electrical.dcCurrentGain"};
        if (name == "transition_frequency") return {"electrical.transitionFrequency"};
        if (name == "vcbo") return {"electrical.collectorBaseVoltage"};
        if (name == "input_voltage_max") return {"electrical.inputVoltageMax"};  // #4026
        if (name == "input_reverse_voltage_max") return {"electrical.inputReverseVoltageMax"};
        if (name == "package_power_dissipation") return {"packagePowerDissipation"};  // #3652
        if (name == "hfe_max") return {"electrical.dcCurrentGain"};
        if (name == "power_dissipation")
            return {"electrical.powerDissipation", "electrical.powerDissipationBasis"};  // #3739
        if (name == "vce_sat" || name == "vce_sat_basis") return {"electrical.saturationVoltage"};
        if (name == "tj_max") return {"thermal.junctionTemperatureMax"};
        if (name == "polarity") return {"part.subType"};
        if (name == "configuration") return {"electrical.biasResistors"};
        if (name == "darlington") return {"part.darlington"};
        // A retracted path is cut to two segments, so the block is named, not its members
        // (three-segment paths here could never match; ABT #3934).
        if (name == "bias_r1" || name == "bias_r2") return {"electrical.biasResistors"};
        return {};
    }
    if (cat == "varistor") {
        if (name == "value") return {"electrical.varistorVoltage"};
        if (name == "clamping_voltage") return {"electrical.clampingVoltage"};
        if (name == "peak_surge_current") return {"electrical.peakSurgeCurrent"};
        if (name == "max_continuous_dc_voltage") return {"electrical.maxContinuousDcVoltage"};
        if (name == "max_continuous_ac_voltage") return {"electrical.maxContinuousAcVoltage"};
        if (name == "energy_absorption") return {"electrical.energyAbsorption"};
        if (name == "energy_absorption_2ms") return {"electrical.energyAbsorption2ms"};
        if (name == "capacitance") return {"electrical.capacitance"};
        if (name == "peak_surge_current_basis")
            return {"electrical.peakSurgeCurrent", "electrical.surgeWaveform"};
        if (name == "clamping_voltage_basis")
            return {"electrical.clampingVoltage", "electrical.clampingCurrent"};
        if (name == "temp_min_C" || name == "temp_max_C") return kOpTemp;
        return {};
    }
    if (cat == "analog") {
        if (name == "channels") {
            // An isolator's total is the sum of its two direction counts (B4).
            if (str(row, "subtype") == "digitalIsolator")
                return {"electrical.forwardChannels", "electrical.reverseChannels"};
            return {str(row, "subtype") == "analogSwitch" ? "electrical.numberOfSwitches"
                                                          : "electrical.numberOfChannels"};
        }
        if (name == "configuration")
            return {str(row, "subtype") == "multiplexer" ? "electrical.multiplexerConfiguration"
                                                         : "electrical.switchConfiguration"};
        if (name == "forward_channels") return {"electrical.forwardChannels"};
        if (name == "reverse_channels") return {"electrical.reverseChannels"};
        if (name == "supply_min_V" || name == "supply_max_V" || name == "quiescent_current")
            return {"electrical.supply"};
        if (name == "gbw") return {"electrical.gainBandwidthProduct"};
        if (name == "slew_rate") return {"electrical.slewRate"};
        if (name == "input_offset_voltage") return {"electrical.inputOffsetVoltage"};
        if (name == "offset_drift") return {"electrical.inputOffsetVoltageDrift"};
        if (name == "input_bias_current") return {"electrical.inputBiasCurrent"};
        if (name == "cmrr_db") return {"electrical.commonModeRejectionRatio"};
        if (name == "rail_to_rail_input") return {"electrical.railToRailInput"};
        if (name == "rail_to_rail_output") return {"electrical.railToRailOutput"};
        if (name == "propagation_delay") return {"electrical.propagationDelay"};
        if (name == "output_stage") return {"electrical.outputStage"};
        if (name == "resolution") return {"electrical.resolution"};
        if (name == "sample_rate") return {"electrical.sampleRate"};
        if (name == "data_rate") return {"electrical.maximumDataRate"};  // ABT #2933
        if (name == "bandwidth") return {"electrical.bandwidth"};        // ABT #2977
        if (name == "charge_injection") return {"electrical.chargeInjection"};  // ABT #2931
        if (name == "default_output_state") return {"electrical.defaultOutputState"};  // #2932
        if (name == "shutdown_pins") return {"pinout"};                                // #2949
        if (name == "sfdr_db") return {"electrical.dynamics"};                         // #3146
        if (name == "output_enable") return {"electrical.outputEnable"};               // #3170
        if (name == "integrated_isolated_power")
            return {"electrical.integratedIsolatedPower"};                             // #3169
        if (name == "cmti") return {"electrical.isolation"};                           // #3171
        if (name == "isolation_class") return {"electrical.isolation"};                // #4064
        if (name == "output_current") return {"electrical.outputCurrent"};             // #3731
        if (name == "integral_nonlinearity") return {"electrical.integralNonlinearity"};  // #4065
        if (name == "surge_isolation_voltage" || name == "creepage_m" || name == "clearance_m")
            return {"electrical.isolation"};                                           // #3652
        if (name == "digital_interface") return {"electrical.digitalInterface"};       // #3145
        if (name == "update_rate") return {"electrical.updateRate"};                   // #4108
        if (name == "settling_time") return {"electrical.settlingTime"};               // #4108
        if (name == "dac_output_type") return {"electrical.outputType"};               // #4108
        if (name == "total_resistance") return {"electrical.totalResistance"};         // #4107
        if (name == "wiper_positions") return {"electrical.numberOfPositions"};        // #4107
        if (name == "resistance_tolerance")
            return {"electrical.resistanceTolerance", "electrical.totalResistance"};   // #4107
        if (name == "temperature_coefficient")
            return {"electrical.temperatureCoefficient"};                              // #4107
        if (name == "potentiometer_configuration") return {"electrical.configuration"};  // #4107
        if (name == "on_resistance") return {"electrical.onResistance"};
        if (name == "architecture") return {"electrical.architecture"};
        if (name == "gain_min") return {"electrical.minimumGain"};
        if (name == "gain_max") return {"electrical.maximumGain"};
        if (name == "automotive_grade") return {"part.qualification"};  // v27 (ABT #2875)
        if (name == "fixed_gain") return {"electrical.gain"};
        if (name == "isolation_voltage_V") return {"electrical.isolation"};
        if (name == "snr_db") return {"electrical.dynamics"};
        if (name == "temp_min_C" || name == "temp_max_C") return kOpTemp;
        return {};
    }
    if (cat == "timeBase") {
        if (name == "frequency") return {"electrical.frequency"};
        if (name == "tolerance_ppm") return {"electrical.frequencyTolerance"};
        if (name == "stability_ppm") return {"electrical.frequencyStability"};
        if (name == "aging_ppm_y") return {"electrical.agingPerYear"};
        if (name == "package") return {"part.package", "part.case"};
        if (name == "load_capacitance" || name == "load_capacitance_pF")
            return {"electrical.loadCapacitance"};
        if (name == "built_in_capacitance") return {"electrical.builtInCapacitance"};
        if (name == "esr") return {"electrical.equivalentSeriesResistance"};
        if (name == "rms_phase_jitter") return {"electrical.rmsPhaseJitter"};  // ABT #3115
        if (name == "resonant_impedance") return {"electrical.resonantImpedance"};  // ABT #3426
        if (name == "pull_range") return {"electrical.pullRange"};  // ABT #3652
        if (name == "spread_bandwidth") return {"electrical.spreadSpectrum"};  // ABT #4143
        if (name == "supply_min_V" || name == "supply_max_V" || name == "current_consumption")
            return {"electrical.supply"};
        if (name == "technology") return {"electrical.technology"};
        if (name == "output_type") return {"electrical.outputType"};
        if (name == "mode") return {"electrical.mode"};
        if (name == "enable_function") return {"electrical.enableFunction"};
        if (name == "temp_min_C" || name == "temp_max_C") return kOpTemp;
        return {};
    }
    return {};
}

// Whether a comparison drawn from `row` rests on a field only retracted provenance states.
inline bool rests_on_retracted(const std::string& cat, const std::string& name, const json& row) {
    const auto it = row.find("retracted_fields");
    if (it == row.end() || !it->is_array() || it->empty()) return false;
    const auto fields = comparison_source_fields(cat, name, row);
    for (const json& f : *it)
        if (f.is_string() &&
            std::find(fields.begin(), fields.end(), f.get<std::string>()) != fields.end())
            return true;
    return false;
}
// A rating the row leaves unstated because its only source is retracted (Views.cpp
// unstate_retracted_ratings) is on record, so a note may not say the record states none (ABT
// #4125: VS-HFA08TA60C-M3, 600 V). Returns "of 600 V is withdrawn: its only source is retracted
// (<reason>)", the figure only where the row carries it (<key>_withdrawn), or "" when nothing was
// withdrawn.
inline std::string withdrawn_rating_text(const std::string& cat, const std::string& key,
                                         const json& row) {
    if (num(row, key.c_str()) || !rests_on_retracted(cat, key, row)) return "";
    std::string t;
    if (const auto v = num(row, (key + "_withdrawn").c_str())) {
        char b[48];
        std::snprintf(b, sizeof b, "of %g V ", *v);
        t = b;
    }
    const std::string why = str(row, "retraction_reason");
    return t + "is withdrawn: its only source is retracted" +
           (why.empty() ? std::string() : " (" + why + ")");
}

// ── Critical ratings ─────────────────────────────────────────────────────────
// Directional ratings that PARAM_SPECS leaves out because Heaviside gates them
// in its stress guardrails (G7 voltage stress, G8 current stress). `hard` means
// a FAIL against a KNOWN original rejects the candidate: shipping a 40 V FET in
// place of a 100 V one is not a partial substitution, it is a field failure.
struct Rating {
    const char* key;
    Mode mode;
    double warn_factor;
    double gate_factor;
    bool hard;
};

inline std::vector<Rating> critical_ratings(const std::string& cat, bool bridge_pair = false) {
    if (cat == "mosfet")
        return {{"vds", Mode::HigherBetter, 0.95, 0.9, true},
                {"id", Mode::HigherBetter, 0.9, 0.7, false}};
    // A bridge rectifier against a bridge rectifier (ABT #2768): the current rating is the
    // bridge's rectified output current Io, not a per-diode If(AV).
    if (cat == "diode" && bridge_pair)
        return {{"vrrm", Mode::HigherBetter, 0.95, 0.9, true},
                {"rectified_output_current", Mode::HigherBetter, 0.9, 0.7, false}};
    if (cat == "diode")
        return {{"vrrm", Mode::HigherBetter, 0.95, 0.9, true},
                {"if_avg", Mode::HigherBetter, 0.9, 0.7, false}};
    if (cat == "capacitor") return {{"voltage", Mode::HigherBetter, 0.95, 0.9, true}};
    if (cat == "igbt")
        return {{"vces", Mode::HigherBetter, 0.95, 0.9, true},
                {"ic", Mode::HigherBetter, 0.9, 0.7, false}};
    // A BJT: the IGBT's ratings under the BJT's names (owner 2026-11-15). Vceo is the hard
    // gate, Ic the soft one; both are magnitudes (a PNP's are stated negative, the shard
    // stores their magnitude).
    if (cat == "bjt")
        return {{"vceo", Mode::HigherBetter, 0.95, 0.9, true},
                {"ic", Mode::HigherBetter, 0.9, 0.7, false}};
    // A varistor's working voltages and energy rating (owner 2026-11-15): hard, higher is
    // better, and ANY value below the original's rejects (warn and gate factor 1.0) — below
    // its maximum continuous voltage the original never conducts, and a substitute rated
    // lower conducts on the original's line. A record that omits one is UNVERIFIED, never
    // refused (score_directional).
    if (cat == "varistor")
        return {{"max_continuous_dc_voltage", Mode::HigherBetter, 1.0, 1.0, true},
                {"max_continuous_ac_voltage", Mode::HigherBetter, 1.0, 1.0, true},
                {"energy_absorption", Mode::HigherBetter, 1.0, 1.0, true},
                // The same rating at a 2 ms pulse (ABT #4024); energy_axis_for picks the row.
                {"energy_absorption_2ms", Mode::HigherBetter, 1.0, 1.0, true}};
    return {};
}

// FEATURE rows (owner 2026-12-03, ABT #2803): a protective construction or a qualification the
// original was chosen for, graded as its own row rather than as a rating. A FAIL on one of them
// is a lost property, so the overall direction can never read 'upgrade' or 'equivalent' whatever
// the ratings say: it reads 'mixed' (see the direction block of score_candidate). Decided on the row key
// and its verdict enum only, every family.
inline bool is_feature_row(const std::string& name) {
    static const std::set<std::string> k = {
        "sulfur_resistance",      // resistor anti-sulfuration class (ABT #518)
        "current_sense",          // resistor stated function
        "pulse_withstanding",     // resistor stated function (anti-surge)
        "automotive_grade",       // AEC-Q qualification
        "qualified_reliability",  // MIL established-reliability / QPL qualification
        "safety_class",           // X / Y line-safety approval class
        "shielded",               // magnetic shielding
        "shutdown_pins",          // analog shutdown function (owner 2026-12-05, ABT #2949)
    };
    return k.count(name) > 0;
}

// Rows whose WARN / FAIL never counts toward the direction (ABT #3935, decision 2026-12-22: an
// established WARN or FAIL on any OTHER axis counts as worse, so 'upgrade' never stands beside
// it). How the part fits the board has its own output fields (footprint, height_fit) and its own
// grade tiers, the mount is judged with it, and the lifecycle is availability, not performance.
// required_<key> is the circuit's requirement, not the original: its WARN means "not stated".
// The exemptions that depend on the pair are at the direction block of score_candidate.
inline bool is_direction_exempt_row(const std::string& name) {
    return name == "footprint" || name == "height" || name == "mounting" ||
           name == "lifecycle" || name.rfind("required_", 0) == 0;
}

// Parameters inside PARAM_SPECS whose FAIL is fatal rather than a demotion:
// a severe shortfall on a magnetic's current rating, or a mismatch on an
// IDENTITY parameter (a 6-position connector is not a 4-position one; a dual
// op-amp is not a quad). Everything else demotes to 'partial'.
// Primary RATINGS for the original-only rule (owner 2026-11-13, Y2): a rating the ORIGINAL's
// record does not state while the substitute's does caps every such candidate at
// minor_review, with a note — nothing holds the substitute to the original's requirement on
// the axis the match turns on, so "drop_in" would be a claim about a comparison never made.
// The axes are the primary ratings of the grade table in score_candidate; identities (connector
// gender / positions, analog channels, timing frequency, ...) are not ratings and keep their
// own rules, as do the current ratings (Id / If(AV) / Ic) that Y1 already caps from either side.
inline bool is_primary_rating(const std::string& cat, const std::string& key) {
    static const std::map<std::string, std::set<std::string>> k = {
        {"mosfet", {"vds", "rds_on"}},
        {"diode", {"vrrm", "power_dissipation", "peak_pulse_power", "peak_pulse_current"}},
        {"igbt", {"vces"}},
        // hFE(min) beside Vceo (owner 2026-12-05, ABT #2939): a small-signal BJT is chosen for
        // its gain as much as its voltage. BSS64LT1G (hFE >= 20) came back a recommended drop-in
        // for BC846A (hFE >= 110), ranked above BC846BLT1G (hFE >= 200).
        {"bjt", {"vceo", "hfe_min"}},
        {"capacitor", {"voltage", "ripple_current"}},
        {"magnetic", {"saturation_current", "rated_current"}},
        {"chipBead", {"impedance_100mhz", "impedance_peak", "rated_current"}},
        {"connector", {"rated_current_A", "rated_voltage_V"}},
        {"varistor", {"clamping_voltage", "peak_surge_current", "max_continuous_dc_voltage",
                      "max_continuous_ac_voltage", "energy_absorption",
                      "energy_absorption_2ms"}},
        {"resistor", {"power_rating"}}};
    const auto it = k.find(cat);
    return it != k.end() && it->second.count(key);
}
// The analog PRIMARY axes (owner 2026-11-21, B2), with the label a note uses; nullptr for any
// other key. Stated by one record only, each is UNVERIFIED, noted, demoted and capped at
// minor_review (analog_primary_one_sided in score_candidate); an established difference keeps
// its table verdict. The supply range applies to every analog subtype, the rail-to-rail input
// to an operational-amplifier original, the on-resistance to an analog-switch or multiplexer
// original (the only subtypes whose records state them), the gain range (minimum / maximum
// gain, owner 2026-11-21, B5) to an instrumentation-amplifier original, the withstand isolation
// voltage (owner 2026-11-21, B10) to a digital-isolator original. Stated by neither record: no cap
// from this rule (the all-electricals-unverified cap, B1, may still apply).
// The number of leads a package string states in so many words: "48-Lead LQFP (7mm x 7mm)",
// "144-Ball CSPBGA", "16 Pin SOIC" -> 48 / 144 / 16 (ABT #3125). Only a count written next to
// the word Lead / Ball / Pin / Bump is read; a family name with a fused count ("SOIC8") or a
// bare number is not, so nothing is decoded from a family or series name. nullopt when the
// string states no count that way.
inline std::optional<double> package_stated_lead_count(const std::string& s) {
    auto lower = [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); };
    for (size_t i = 0; i < s.size(); ++i) {
        if (!std::isdigit(static_cast<unsigned char>(s[i])) ||
            (i > 0 && std::isalnum(static_cast<unsigned char>(s[i - 1]))))
            continue;
        size_t j = i;
        double n = 0;
        while (j < s.size() && std::isdigit(static_cast<unsigned char>(s[j])) && j - i < 5)
            n = n * 10 + (s[j++] - '0');
        if (j < s.size() && std::isdigit(static_cast<unsigned char>(s[j]))) continue;
        size_t k = j;
        while (k < s.size() && (s[k] == ' ' || s[k] == '-')) ++k;
        for (const char* w : {"lead", "ball", "pin", "bump"}) {
            const size_t wl = std::char_traits<char>::length(w);
            if (k + wl > s.size()) continue;
            bool eq = true;
            for (size_t q = 0; q < wl; ++q)
                if (lower(s[k + q]) != w[q]) eq = false;
            if (!eq) continue;
            size_t e = k + wl;
            if (e < s.size() && lower(s[e]) == 's') ++e;
            if (e < s.size() && std::isalpha(static_cast<unsigned char>(s[e]))) continue;
            if (n > 0) return n;
        }
        i = j;
    }
    return std::nullopt;
}
// A part's lead count as its record states it (ABT #3125): its pinout's contiguous 1..N pin
// count (AnalogRow.pinout_pins) when it states one, else the count its case / package string
// writes out (package_stated_lead_count).
inline std::optional<double> stated_lead_count(const json& p) {
    if (const auto n = num(p, "pinout_pins")) return n;
    return package_stated_lead_count(str(p, "case_code"));
}
// A comparator this many times faster than the original, or more, is a different speed class (ABT
// #2874: HMC974, 88 ps, for the 700 ns LM293-N), not a better one: noted, and never counted as a
// gain. Rule of 2026-12-25 (coordinating session, non-magnetic).
inline constexpr double kComparatorSpeedClassRatio = 10.0;
// A value with its SI prefix and unit, for a note: 20000, "ohm" -> "20 kohm".
inline std::string analog_si(double v, const char* unit) {
    static constexpr std::pair<double, const char*> kPrefixes[] = {
        {1e9, "G"}, {1e6, "M"}, {1e3, "k"}, {1.0, ""}, {1e-3, "m"}, {1e-6, "u"}, {1e-9, "n"}};
    const std::pair<double, const char*>* use = &kPrefixes[std::size(kPrefixes) - 1];
    for (const auto& p : kPrefixes)
        // A stored 1e-06 may sit a representation error below its own prefix.
        if (std::fabs(v) >= p.first || same_stated_value(std::fabs(v), p.first)) {
            use = &p;
            break;
        }
    char b[64];
    std::snprintf(b, sizeof b, "%g %s%s", v / use->first, use->second, unit);
    return b;
}
inline const char* analog_primary_axis(const std::string& key, const std::string& orig_subtype) {
    if (key == "supply_min_V" || key == "supply_max_V") return "supply range";
    if (key == "rail_to_rail_input" && orig_subtype == "operationalAmplifier")
        return "rail-to-rail input";
    if (key == "on_resistance" &&
        (orig_subtype == "analogSwitch" || orig_subtype == "multiplexer"))
        return "on-resistance";
    // The gain range of an instrumentation amplifier (owner 2026-11-21, B5).
    if ((key == "gain_min" || key == "gain_max") && orig_subtype == "instrumentationAmplifier")
        return "gain range";
    // A digital isolator's withstand isolation voltage (owner 2026-11-21, B10).
    if (key == "isolation_voltage_V" && orig_subtype == "digitalIsolator")
        return "isolation voltage";
    // A difference amplifier's fixed gain (owner 2026-11-21, B12).
    if (key == "fixed_gain" && orig_subtype == "differenceAmplifier") return "fixed gain";
    // A digital potentiometer's end-to-end resistance (ABT #4107): compared by its own block, not
    // by the PARAM_SPECS loop; named here for the order within a grade (ABT #2874).
    if (key == "total_resistance" && orig_subtype == "digitalPotentiometer")
        return "end-to-end resistance";
    // A DAC's speed (ABT #4108), likewise.
    if (key == "update_rate" && orig_subtype == "dac") return "update rate";
    if (key == "settling_time" && orig_subtype == "dac") return "settling time";
    return nullptr;
}
// Both-unknown primary cap (owner decision 2026-11-14; both_unstated_primary in
// score_candidate): a primary axis stated by NEITHER record caps the grade at minor_review —
// but only where that axis is a real datasheet rating for the ORIGINAL's technology. A rating
// the technology does not publish (ripple current on an MLCC, If(AV) on a TVS) is missing from
// every record of that kind, so its absence says nothing about the pair. The one table:
//
//   category   axis (key)                       technologies it applies to
//   ---------  -------------------------------  -------------------------------------------
//   capacitor  ripple current (ripple_current)  aluminium electrolytic (wet, hybrid, polymer)
//                                               and tantalum polymer; NOT ceramic (MLCC),
//                                               film, tantalum MnO2, others
//   diode      If(AV) (if_avg)                  rectifier, schottky, sicSchottky,
//                                               fastRecovery, ultrafast; NOT tvs/esd/zener/
//                                               switching/pin
//   diode      Ppk, Ipp (peak_pulse_power,      tvs, esd
//              peak_pulse_current)
//   diode      Pd (power_dissipation)           zener, tvs, esd, switching, pin; NOT the
//                                               rectifiers (rectifier, schottky, sicSchottky,
//                                               fastRecovery, ultrafast)
//   magnetic   Isat, rated current              inductor, coupledInductor (device_type);
//              (saturation_current,             NOT transformer, commonModeChoke, cableCore
//              rated_current)
//   mosfet     Vds, Id, Rds(on)                 every MOSFET
//   connector  rated current (rated_current_A)  every connector; NOT rated voltage
//   varistor   energy (energy_absorption)       metal-oxide (metalOxide) only (owner
//                                               2026-11-21, A2; varistor_energy_applies)
//   varistor   surge current, clamping voltage  every varistor (owner 2026-11-21, A2)
//              (peak_surge_current,
//               clamping_voltage)
//
// Every other primary axis (capacitor rated voltage, diode Vrrm, IGBT, chip bead, varistor
// working voltages, resistor power, connector rated voltage) has no both-unknown cap. An original whose
// technology is not stated gives no cap on a technology-scoped axis: whether the rating exists
// for it is unknown, and no technology is assumed.
inline bool both_unknown_cap_applies(const std::string& cat, const std::string& key,
                                     const std::string& original_technology) {
    const std::string& t = original_technology;
    if (cat == "mosfet") return key == "vds" || key == "id" || key == "rds_on";
    if (cat == "connector") return key == "rated_current_A";
    if (cat == "magnetic")
        return (key == "saturation_current" || key == "rated_current") &&
               (t == "inductor" || t == "coupledInductor");
    if (cat == "capacitor") {
        if (key != "ripple_current") return false;
        const CapFamily f = cap_family(t);
        return f == CapFamily::AluminiumWet || f == CapFamily::AluminiumHybrid ||
               f == CapFamily::AluminiumPolymer || f == CapFamily::TantalumPolymer;
    }
    if (cat == "diode") {
        static const std::set<std::string> rectifiers{"rectifier", "schottky", "sicSchottky",
                                                      "fastRecovery", "ultrafast"};
        static const std::set<std::string> pd{"zener", "tvs", "esd", "switching", "pin"};
        if (key == "if_avg") return rectifiers.count(t) > 0;
        if (key == "rectified_output_current") return true;
        if (key == "peak_pulse_power" || key == "peak_pulse_current")
            return t == "tvs" || t == "esd";
        if (key == "power_dissipation") return pd.count(t) > 0;
        return false;
    }
    // Varistor (owner 2026-11-21, A2): the energy, surge and clamping ratings stated by neither
    // record cap the grade. The energy rating only where it is one (varistor_energy_applies:
    // metal-oxide discs / blocks; critical_ratings skips the axis for any other original).
    if (cat == "varistor") {
        if (key == "energy_absorption") return t == "metalOxide";
        return key == "peak_surge_current" || key == "clamping_voltage";
    }
    return false;
}
// A diode original that states a junction capacitance, against a substitute whose record does
// not: whether that carries the missing-required-data consequence (FAIL penalty, capped at
// major_review) or is a secondary note only. Owner decision 2026-11-30 (ABT #2649): the cap and
// penalty are skipped for POWER diodes only —
//  * technology rectifier, fastRecovery, ultrafast, sicSchottky: skipped;
//  * technology schottky: skipped only when the original's own rated average forward current
//    If(AV) is stated and above kDiodeCjPowerSchottkyMinIfAvg; a Schottky rated at or below it,
//    or with If(AV) unstated, is a small-signal part (BAS70JW, 70 mA) and keeps the cap;
//  * every other technology (switching, esd, tvs, zener, pin, ...) and an unstated technology
//    keeps the cap (no technology is assumed).
// Read from the original's structured fields only (SAS part.subType, electrical.forwardCurrent),
// never a name.
// Owner decision 2026-11-30 (ABT #2649): a Schottky original rated above 0.5 A If(AV) is a power
// Schottky, for which a missing Cj on the substitute is a secondary note, not a graded gap.
inline constexpr double kDiodeCjPowerSchottkyMinIfAvg = 0.5;  // A
inline bool diode_cj_missing_caps(const std::string& original_technology,
                                  std::optional<double> original_if_avg) {
    static const std::set<std::string> power_always{"rectifier", "fastRecovery", "ultrafast",
                                                    "sicSchottky"};
    if (power_always.count(original_technology)) return false;
    if (original_technology == "schottky")
        return !(original_if_avg && *original_if_avg > kDiodeCjPowerSchottkyMinIfAvg);
    return true;
}
// The varistor energy rating (RAS electrical.energyAbsorption, 10/1000 us) as a hard gate
// (owner 2026-11-15) applies only to the technologies that publish it: the disc / block
// metal-oxide varistor (RAS part.technology 'metalOxide'). NOT a multilayer chip varistor
// ('multiLayer'), which is specified by its 8/20 us surge current instead. An original whose
// technology is not stated gets no energy gate: no technology is assumed (the
// both_unknown_cap_applies rule).
inline bool varistor_energy_applies(const std::string& original_technology) {
    return original_technology == "metalOxide";
}
// Which of a varistor's two energy rows a pair is compared on (ABT #4024). RAS states a single
// pulse's energy at 10/1000 us (energyAbsorption) and at 2 ms (energyAbsorption2ms), two different
// ratings that are never compared with each other. 614 records state only the 2 ms one.
//  * a pulse both records state: its own row, by the hard-rating rule (both rows when both
//    records state both, so the worse one decides);
//  * no common pulse, each record stating one: PulsesDiffer, one UNVERIFIED row (the key is the
//    original's pulse) with a note quoting both;
//  * one record stating nothing: the one-sided rule on the pulse the other states (10/1000 us
//    when it states both);
//  * neither stating any: the 10/1000 us row, unstated on both sides, as before.
enum class EnergyAxis { Skip, Compare, PulsesDiffer };
inline EnergyAxis varistor_energy_axis(bool is_2ms, bool o10, bool s10, bool o2, bool s2) {
    if ((o10 && s10) || (o2 && s2))
        return (is_2ms ? (o2 && s2) : (o10 && s10)) ? EnergyAxis::Compare : EnergyAxis::Skip;
    // No common pulse: at most one figure is stated on each side when both sides state one.
    if ((o10 || o2) && (s10 || s2)) return is_2ms == o2 ? EnergyAxis::PulsesDiffer : EnergyAxis::Skip;
    const bool only_2ms = (o2 || s2) && !(o10 || s10);
    return is_2ms == only_2ms ? EnergyAxis::Compare : EnergyAxis::Skip;
}
inline std::string primary_rating_label(const std::string& key) {
    static const std::map<std::string, std::string> k = {
        {"vds", "drain-source voltage rating (Vds)"},
        {"rds_on", "on-resistance (Rds(on))"},
        {"vrrm", "reverse voltage rating"},
        {"power_dissipation", "power dissipation rating"},
        {"peak_pulse_power", "peak pulse power"},
        {"peak_pulse_current", "peak pulse current"},
        {"vces", "collector-emitter voltage rating (Vces)"},
        {"vceo", "collector-emitter voltage rating (Vceo)"},
        {"hfe_min", "minimum DC current gain (hFE)"},
        {"voltage", "rated voltage"},
        {"rated_current", "rated current"},
        {"clamping_voltage", "clamping voltage"},
        {"peak_surge_current", "peak surge current"},
        {"max_continuous_dc_voltage", "maximum continuous DC voltage"},
        {"max_continuous_ac_voltage", "maximum continuous AC voltage"},
        {"energy_absorption", "energy rating (10/1000 us)"},
        {"energy_absorption_2ms", "energy rating (2 ms)"},
        {"power_rating", "power rating"}};
    const auto it = k.find(key);
    return it != k.end() ? it->second : param_label(key);
}

// Whether a spec states ANY physical datum: a case / package string, a body or lead-pitch
// dimension, or a mount (connectors: `mounting`). The no-physical-data rule
// (kNoPhysicalDataPenalty) reads it.
inline bool states_physical_data(const json& p) {
    for (const char* k : {"case_code", "package", "mount", "mounting"})
        if (!str(p, k).empty()) return true;
    for (const char* k : {"length_m", "width_m", "height_m", "lead_pitch_m"})
        if (num(p, k)) return true;
    // Packages stated on the orderable codes only (ABT #3642).
    if (const auto it = p.find("order_code_packages"); it != p.end() && !it->empty()) return true;
    return false;
}

// A spec's list of strings (order_code_statuses / order_code_packages). Empty when the spec has no
// such key; anything but an array of strings is a caller error.
inline std::vector<std::string> string_list(const json& p, const char* key) {
    std::vector<std::string> out;
    const auto it = p.find(key);
    if (it == p.end() || it->is_null()) return out;
    if (!it->is_array())
        throw std::invalid_argument(std::string("cross_reference: '") + key + "' is not a list");
    for (const json& v : *it) {
        if (!v.is_string())
            throw std::invalid_argument(std::string("cross_reference: '") + key +
                                        "' holds an entry that is not a string");
        out.push_back(v.get<std::string>());
    }
    return out;
}

// The package a part's orderable codes state, consulted only when the part itself states no case
// and no package (ABT #3642). `spec` is the spec to compare with, set only when the codes add
// something to it: the one outline they agree on as its case_code, and the mount every package
// reads as when the part states none.
struct OrderCodePackage {
    OrderCodeOutline outline;
    std::optional<json> spec;
};
inline OrderCodePackage order_code_package(const std::string& cat, const json& p) {
    OrderCodePackage r;
    if (!str(p, "case_code").empty() || !str(p, "package").empty()) return r;
    r.outline = order_code_outline(cat, string_list(p, "order_code_packages"));
    using Kind = OrderCodeOutline::Kind;
    if (r.outline.kind == Kind::None) return r;
    r.spec = p;
    if (r.outline.kind == Kind::One) (*r.spec)["case_code"] = r.outline.package;
    // Only for the families whose mount gate reads package strings at all. One package the gate
    // classifies by itself keeps its name in the gate's notes.
    if (mount_gate_applies(cat) && cat != "connector" && str(p, "mount").empty() &&
        !r.outline.mount.empty() && mount_class("", r.outline.package).empty())
        (*r.spec)["mount"] = r.outline.mount == "smd" ? "smt" : "tht";
    return r;
}

inline bool is_hard_param(const std::string& cat, const std::string& key) {
    static const std::set<std::string> magnetic{"saturation_current", "rated_current"};
    // A connector is half of a mated pair: the other gender or another interface
    // standard does not plug into what is on the board. Only a MISMATCH rejects — a
    // record that omits one is unverified, not refused (none of these excludes a
    // missing substitute). Pitch is deliberately NOT here: a different pitch is
    // reported as a land-pattern change (partial, redesign), ranked below every part
    // that keeps the pads. The board attach (smt / tht / pressFit ...) and the
    // mating-axis orientation are identities too, but each is decided by its own
    // gate (the shared mount gate, the connector orientation block), not here.
    // termination (familyDetails.termination: crimp / idc / poke-in / solderCup / screw ...)
    // is the wire-side attach — an IDC socket for a crimp housing changes the harness, not a
    // parameter of the part — so a STATED difference rejects like the other identities
    // (Qarlos 2026-11-09, HIF3B-10D-2.54R(63)). One side only: unverified and capped below
    // drop_in (the one-sided identity block after the PARAM_SPECS loop).
    // The family-variant identities (familyFpcFfc.actuatorType, familyCircular.couplingType /
    // .coding / .shellSize) follow interface_standard exactly (owner 2026-11-12, "Identity
    // when stated"): a stated difference rejects; one side only is unverified with a note.
    static const std::set<std::string> connector{
        "family",        "positions",     "polarity", "interface_standard", "termination",
        "actuator_type", "coupling_type", "coding",   "shell_size"};
    // architecture: an ADC's conversion architecture (Qarlos 2026-11-20); the PARAM_SPECS loop
    // compares it for ADC originals only.
    // configuration: a switch's pole/throw arrangement or a multiplexer's ratio (Qarlos r32-33);
    // the PARAM_SPECS loop compares it for analogSwitch / multiplexer originals only.
    // forward_channels / reverse_channels: a digital isolator's channels per direction (owner
    // 2026-11-21, B4), each an identity.
    static const std::set<std::string> analog{"subtype",       "channels",
                                              "architecture",  "configuration",
                                              "forward_channels", "reverse_channels",
                                              "fixed_gain"};
    // mode: a 3rd-overtone crystal cannot cross with a fundamental one in either
    // direction — an overtone circuit's LC tank is inductive at the fundamental,
    // so the loop cannot close there; drop an overtone part into a fundamental
    // circuit and it either fails to start or runs near a third of the marking.
    // output_type: LVDS / HCSL / LVPECL / CMOS are different termination
    // networks, not a parameter — swapping one for another is a board respin.
    // Both are self-selecting: mode is absent on oscillators and output_type on
    // bare crystals, and an absent parameter is simply not compared.
    // enable_function: pin 1's function (output enable / standby / none) is wired by the
    // board, so a different one is a different pinout (CrossRefParams.hpp kTimeBase).
    // technology: an identity except the two owner-approved crossings (MEMS <-> quartz XO,
    // TCXO for a quartz XO; timing_technology_cross), which score_candidate turns into a WARN
    // before this gate is consulted.
    static const std::set<std::string> timebase{"subtype", "technology", "frequency", "mode",
                                                "output_type", "enable_function"};
    if (cat == "magnetic" || cat == "chipBead") return magnetic.count(key) > 0;
    if (cat == "mosfet") return key == "channel";
    if (cat == "bjt") return key == "polarity";  // NPN / PNP, like the MOSFET channel
    if (cat == "connector") return connector.count(key) > 0;
    if (cat == "analog") return analog.count(key) > 0;
    if (cat == "timeBase") return timebase.count(key) > 0;
    return false;
}

// The family-variant connector identities (owner 2026-11-12): the label a note uses,
// naming the CONAS field it was read from. nullptr for any other key.
inline const char* connector_variant_axis_label(const std::string& key) {
    if (key == "actuator_type") return "FPC actuator type (familyFpcFfc.actuatorType)";
    if (key == "coupling_type") return "circular coupling type (familyCircular.couplingType)";
    if (key == "coding") return "circular coding (familyCircular.coding)";
    if (key == "shell_size") return "circular shell size (familyCircular.shellSize)";
    return nullptr;
}

struct Options {
    double primary_weight = 4.0;    // value proximity dominates (_VALUE_MATCH_WEIGHT)
    double gate_weight = 1.0;
    double overdim_weight = 0.1;    // small tie-breaker toward right-sizing
    double footprint_weight = 1.0;  // Heaviside's penalties are already scaled
    bool original_verified = true;  // caller: was the original's spec block resolved?
    bool check_footprint = true;
    bool check_lifecycle = true;
    std::optional<double> operating_voltage;  // enables the MLCC DC-bias comparison
    // What the CIRCUIT needs, not what the original happened to have: the
    // minimum value of a higher-is-better parameter at the operating point
    // (a magnetic's saturation_current >= the peak current, a capacitor's voltage
    // >= V_peak x derating). Callers own the margins; the ranker only enforces
    // them. Below a requirement is a hard reject; a record that does not state
    // the parameter cannot be shown to meet it and is capped at partial.
    std::map<std::string, double> requirements;
    size_t max_results = 25;
};

// A capacitor above this multiple of the original's value is capped at partial.
inline constexpr double kCapDropInMaxRatio = 1.2;
// When the original states no temperature grade, a candidate below 125 C pays
// this much per degree short — a tie-breaker only (85 C X5R vs 125 C X7R costs
// 0.08, far under any real parameter term), so the more capable grade wins a tie.
inline constexpr double kUnknownTempGradePenaltyPerC = 0.002;

// Non-numeric verdict penalties. Sized to sit in the same 0-5 band as the
// numeric terms so no single categorical miss can outweigh the primary value.
inline constexpr double kVerdictWarnPenalty = 0.5;
inline constexpr double kVerdictFailPenalty = 3.0;
// Chip-bead impedance at the rated frequency, substitute / original (owner 2026-12-03,
// ABT #2774): [0.5, 2] passes, (2, 4] passes with a note, beyond either end WARNs (major_review).
inline constexpr double kBeadImpedanceLowRatio = 0.5;
inline constexpr double kBeadImpedanceHighRatio = 2.0;
inline constexpr double kBeadImpedanceFarRatio = 4.0;
// Owner 2026-11-21 (C5): two lands 2x or more apart in area (either way) are a footprint FAIL.
inline constexpr double kFootprintAreaFailRatio = 2.0;
// Two BJT minimum DC current gains this far apart are graded whatever test currents they are
// stated at (ABT #3323; see the hFE basis block of score_candidate).
inline constexpr double kHfeGapRatio = 10.0;
enum class HfeGap { None, FarBelow, FarAbove };
// Gross over-rating (owner 2026-11-13, Y4; resistor power rating added by the owner
// 2026-11-14): a substitute whose primary voltage, current or (resistor) power rating is
// more than kGrossOverRatingFactor times the original's costs
// kGrossOverRatingPenalty per such axis, plus a note naming it — a 200 V / 3 A rectifier for
// a 70 V / 70 mA signal Schottky is "better" on paper and very likely a bigger body, more
// cost and more capacitance. A fixed step, well below a WARN (0.5), so it only orders among
// otherwise-equal candidates; grade and direction are unchanged.
inline constexpr double kGrossOverRatingFactor = 3.0;
// A candidate that states NO physical data at all — no case / package string, no body or lead
// dimension, no mount — against an original that states at least one (owner 2026-11-14;
// states_physical_data): capped at minor_review, a note, and this small step on top of the
// unknown-footprint penalty, so parts of a known size rank first. Below a WARN: it orders, it
// does not judge (Qarlos r31 seed 34608982: Vishay D2TO020C1R910FTE3, whose record states no
// case at all, against a Bourns 0201 chip).
inline constexpr double kNoPhysicalDataPenalty = 0.25;
static_assert(kNoPhysicalDataPenalty < kVerdictWarnPenalty,
              "the no-physical-data step must stay below a WARN");
inline constexpr double kGrossOverRatingPenalty = 0.15;
static_assert(kGrossOverRatingPenalty < kVerdictWarnPenalty / 2,
              "Y4: the over-rating step must stay well below a WARN");
// A NUMERIC WARN's penalty scales with its deviation (owner, 2026-11-13). Every WARN used to
// cost a flat kVerdictWarnPenalty, so a Qg 3 % over the original's and one 93 % over it (both
// inside the 2x WARN band; STL13NM60N -> SiHH11N60EF / SiHF12N60E) cost the same, and so did
// a TVS standoff +17 % and +40 % (1.5SMC100CA -> 5.0SMDJ100CA / 5.0SMDJ120CA): the ranking
// could not tell a near-miss from a near-FAIL. The rule, linear in the compared value:
//
//     penalty = W + d * k * (F - W),   d = (value - pass limit) / (fail limit - pass limit)
//
// with W = kVerdictWarnPenalty, F = kVerdictFailPenalty, d in [0, 1] and
// k = kWarnDepthFailFraction. So a WARN at the pass boundary costs W (0.5) as before, one at
// the fail boundary costs W + 0.95 (F - W) = 2.875 — just under a FAIL's 3.0, so the FAIL
// stays the worse answer — and the penalty is monotonic in between. The GRADE is untouched:
// a WARN is still a WARN. A WARN that is not a position between two numeric limits (a class
// difference, an unstated basis, a numeric axis with no fail limit) keeps the flat W.
inline constexpr double kWarnDepthFailFraction = 0.95;
inline double warn_penalty(std::optional<double> depth) {
    if (!depth) return kVerdictWarnPenalty;
    const double d = std::clamp(*depth, 0.0, 1.0);
    return kVerdictWarnPenalty + d * kWarnDepthFailFraction * (kVerdictFailPenalty - kVerdictWarnPenalty);
}
// The note for two figures compared as stated because NEITHER record states the condition they
// are specified at (ABT #3382 / #3459 for the MOSFET Qg; ABT #3762 for its Coss, which said
// nothing). One wording for every such basis: `what` names the quantity ("total gate charge"),
// `values` both figures, `cond` the condition ("Vgs"), `symbol` the quantity's symbol and
// `moves` how it depends on the condition ("grows with").
inline std::string compared_as_stated_note(const std::string& what, const std::string& values,
                                           const std::string& cond, const std::string& symbol,
                                           const std::string& moves) {
    return what + " (" + values + ") is compared as stated: neither record states the " + cond +
           " it is specified at, and " + symbol + " " + moves +
           " that voltage; confirm from the datasheets that both are at the same " + cond;
}
// plain_pct prints a percentage to 0.01 %: the resolution a breakdown-grade note shows.
inline constexpr double kVzGradePrintResolutionPct = 0.01;

// Zener datasheet rounding (owner 2026-12-06, ABT #3023). Two vendors print the same 5 %
// 43 V zener as 40.9-45.2 V (Vishay SMAZ5940B, 43 V x 0.95 / 1.05 rounded to 0.1 V) and
// 40.85-45.15 V (Taiwan Semiconductor 1SMA5940, unrounded): a 0.05 V edge difference that
// was graded a looser grade (vz_tolerance_pct WARN, 4.99 % vs 5 %) AND a band reaching
// outside the original's (zener_voltage FAIL, major_review downgrade). Rule: a Vz
// difference of at most 0.5 % of the original's nominal Vz is rounding — the same voltage,
// both rows PASS and no note. Larger differences keep the existing grading. Applies to a
// zener original with a stated band on BOTH sides; the nominal is the original's marked Vz
// (vrrm), else its band midpoint.
inline constexpr double kZenerRoundingFracOfNominal = 0.005;
inline bool zener_band_same_by_rounding(const json& original, const json& cand) {
    if (str(original, "technology") != "zener") return false;
    const auto olo = num(original, "vz_min_V"), ohi = num(original, "vz_max_V");
    const auto slo = num(cand, "vz_min_V"), shi = num(cand, "vz_max_V");
    if (!olo || !ohi || !slo || !shi || *ohi < *olo || *shi < *slo) return false;
    const auto marked = num(original, "vrrm");
    const double nominal = marked ? *marked : 0.5 * (*olo + *ohi);
    if (!(nominal > 0.0)) return false;
    const double tol = kZenerRoundingFracOfNominal * nominal;
    return std::fabs(*slo - *olo) <= tol && std::fabs(*shi - *ohi) <= tol;
}

// TVS peak pulse current rounding (ABT #4048). 5.0SMDJ7.5A prints 387.7 A and 5.0SMDJ7.5AS
// 387.6 A, both 5000 W and 12.9 V at 10/1000 us (5000 / 12.9 = 387.6): a 0.03 % print
// difference was graded a WARN and a downgrade. The zener rounding rule's 0.5 % (above), only
// where the records show the two ratings to be one: the same stated pulse power and clamping
// voltage, and one stated waveform on all three figures of both records. Anything else, or a
// larger difference, keeps the existing grading.
inline constexpr double kTvsIppRoundingFrac = 0.005;
inline bool tvs_ipp_same_by_rounding(const json& original, const json& cand) {
    const std::string wf = str(original, "peak_pulse_current_waveform");
    if (wf.empty()) return false;
    for (const json* p : {&original, &cand})
        for (const char* k : {"peak_pulse_current_waveform", "peak_pulse_power_waveform",
                              "clamping_waveform"})
            if (str(*p, k) != wf) return false;
    for (const char* k : {"peak_pulse_power", "clamping_voltage"}) {
        const auto o = num(original, k), s = num(cand, k);
        if (!o || !s || !same_stated_value(*o, *s)) return false;
    }
    const auto o = num(original, "peak_pulse_current"), s = num(cand, "peak_pulse_current");
    return o && s && std::fabs(*s - *o) <= kTvsIppRoundingFrac * *o;
}

// The footprint term is a LADDER whose rungs must be monotone in how much board
// work the verdict implies, and the UNVERIFIED rung (kUnknownDimPenalty) is its
// hinge: the substitute might still drop in, the record just does not say. A
// footprint the ranker has ESTABLISHED to be a different land pattern — another
// case code, a body that no longer covers the pads, one that overhangs them — is
// a strictly WORSE answer than "cannot tell", because the answer is known and it
// is "no". So an established mismatch costs the unverified fit plus a warn step,
// and never less.
//
// Left unfloored, the categorical warn (0.5) and the dimensional scale (2.0 for
// an unverified fit) were two unrelated scales: a 0402 -> 0102 MELF the tool
// itself annotates as "a substitute to re-lay-out, not a drop-in" scored 0.5,
// while the exact-value, exact-power 0402 thin films whose records merely omit a
// width scored 2.0, and the re-layout parts headed the list (ABT #498).
//
// Owner 2026-11-13 (Y3) had set the unverified rung equal to the established-mismatch rung.
// Owner 2026-12-04 (ABT #2824) reversed that: a footprint KNOWN not to match ranks below one
// nobody could verify, in every family, so an established mismatch costs the unverified rung
// plus a warn step (2.5 + 0.5). The ladder is fits < unverified < established different case
// <= the continuous overhang / undersize terms (floored at this value).
inline constexpr double kEstablishedFootprintMismatchPenalty = kUnknownDimPenalty + kVerdictWarnPenalty;
static_assert(kEstablishedFootprintMismatchPenalty > kUnknownDimPenalty,
              "ABT #2824: a known different footprint must cost more than an unknown one");

// ── Match grade ──────────────────────────────────────────────────────────────
// The industry cross-reference graders (SiliconExpert A / A-U / A-D / B / C / D
// / SF, Z2Data Drop-In A / B / C) all express two things our status alone does
// not: whether the swap needs a BOARD change, and whether the substitute is
// better or worse than the original. Both are what an engineer actually asks.
//
// We express the same two axes, but from published rules rather than an
// undisclosed algorithm:
//   drop_in        — fits the original's footprint, no parameter regressions
//   minor_review   — fits, but with warnings worth a look
//   major_review   — fits, but a parameter regressed materially
//   redesign       — does not fit, or mount/family/process differs
//   no_substitute  — a hard gate failed
// direction: upgrade / equivalent / downgrade, from the per-parameter verdicts.
//
// `footprint_unverified` is set when the ORIGINAL has a known footprint but the
// substitute's could not be established (no mechanical drawing). "drop_in" asserts
// the part fits the original's land pattern — a claim we cannot make without the
// substitute's dimensions — so an unverified footprint caps the grade at
// minor_review however clean the electricals are.
//
// `missing_required_data` is the electrical twin of that: the substitute's record
// carries no value at all for a PRIMARY rating whose absence is disqualifying (ripple
// current on a capacitor, Isat on a magnetic; owner's primary/secondary rule of
// 2026-11-09, table at the grade site in score_candidate). Nothing FAILED — nothing
// was compared — but a part nobody can check on the spec that defines it is not a drop-in either,
// so it takes the same major_review cap a real regression would.
inline const char* grade_for(const std::string& status, FootprintTier fit, bool any_warn,
                             bool any_fail, bool footprint_unverified = false,
                             bool missing_required_data = false,
                             HeightFit height = HeightFit::Unknown) {
    if (status == "no_substitute") return "no_substitute";
    // Either axis can put the part outside the original's board space: the land
    // overhanging the pads, or the body no longer clearing what is above it.
    if (fit == FootprintTier::Overflows || height == HeightFit::MuchTaller) return "redesign";
    if (any_fail || missing_required_data) return "major_review";
    // A materially smaller body (strict_case families) is a footprint CHANGE — the
    // pads won't match — so it is a review, not a true drop-in.
    if (any_warn || fit == FootprintTier::OneSizeLarger || fit == FootprintTier::Smaller ||
        footprint_unverified)
        return "minor_review";
    return "drop_in";
}

// A case string that is the bare family name "SOT-23" ("SOT_23", "SOT23"). TI and others print it
// for the 5-, 6- and 8-lead packages too, so on an analog record it does not name the 3-lead
// TO-236 outline by itself (ABT #3470).
inline bool bare_sot23(const std::string& code) { return dims_detail::pkg_key(code) == "SOT23"; }

// Physical size of a part: an explicit mechanical drawing when the record has
// one, else the category-aware case-code resolution. Metres.
//
// A drawing that states only ONE land axis is kept, not thrown away: the axis it
// does state settles what it settles (see compare_land). Requiring both blanked
// the footprint verdict entirely for the ~8.6k catalogue rows that state one —
// 3.2 x 1.6 mm 1206 bodies were offered against a 2.0 mm 0805 original with
// "footprint": null, no note, and the same penalty as the true 0805 parts (ABT
// #516). A case code that resolves to a COMPLETE outline still wins over a
// half-stated drawing; the partial drawing is the fallback, never the loser.
inline std::optional<Dims> dims_of(const json& p, const std::string& category) {
    auto l = num(p, "length_m"), w = num(p, "width_m"), h = num(p, "height_m");
    Dims drawn;
    if (l && *l > 0) drawn.length = *l;
    if (w && *w > 0) drawn.width = *w;
    if (h && *h > 0) drawn.height = *h;
    if (has_land(drawn)) return drawn;
    // Every axis the drawing states is kept, land or not. A record that states a
    // HEIGHT and no land is not a record with no dimensions: throwing it away made
    // the ranker print "mechanical dimensions unavailable for the substitute" beside
    // the height it had just listed, and silently disabled the clearance axis that
    // judges that height — an Abracon ALFB-01 (5.0 mm tall) came back minor_review
    // against a 0.35 mm chip bead with no height verdict at all (ABT #499). What a
    // land-less drawing cannot do is answer a FOOTPRINT question; that is what
    // has_any_land guards, not what is kept here.
    const auto partial = [&]() -> std::optional<Dims> {
        if (drawn.length || drawn.width || drawn.height) return drawn;
        return std::nullopt;
    };
    // Magnetics and chip beads: a bare case code is NOT a reliable footprint. A
    // 4-digit magnetic code like "1210" is ambiguous between an EIA chip
    // (3.2 x 2.5 mm) and a molded power inductor (~12 x 10 mm) — resolving it
    // either way fabricates a footprint the datasheet never gave us, and would let
    // a physically larger part read as a drop-in. For these families the footprint
    // is verified ONLY from an explicit mechanical drawing; absent that it stays
    // unknown, so the part cannot be graded a drop-in. (Same reason these
    // categories are excluded from the mount gate — their package strings vary too
    // much by series to classify.)
    if (category == "magnetic" || category == "chipBead") return partial();
    std::string code = str(p, "case_code");
    if (code.empty()) code = str(p, "package");
    // An analog "SOT-23" whose pinout states another lead count than 3 is not the 3-lead outline
    // (ABT #3470: OPA387, 5 pins, read 2.9 x 1.3 mm). 5 and 6 leads are the table's SOT-23-5 /
    // SOT-23-6 rows, 2.90 x 1.60 mm: TI drawing DBV0005A (OPA387 datasheet, "SOT-23 - 1.45 mm
    // max height"), body 2.75-3.05 x 1.45-1.75 mm. Any other count has no outline in the table:
    // none is claimed. No pinout count: the name is read as before.
    if (category == "analog" && bare_sot23(code)) {
        if (const auto pins = num(p, "pinout_pins"); pins && *pins != 3.0) {
            if (*pins == 5.0) code = "SOT-23-5";
            else if (*pins == 6.0) code = "SOT-23-6";
            else return partial();
        }
    }
    // A leaded capacitor (through-hole mount or an axial / radial form on record) is never
    // sized from a chip case table (resolve_dimensions, leaded_body).
    const bool leaded_body = category == "capacitor" && (normalize_mount(str(p, "mount")) == "leaded" ||
                                                         !str(p, "lead_form").empty());
    // A single-letter capacitor case is a tantalum case letter, and a letter means a size
    // only within its series (owner 2026-11-13): CWR06's "A" is 2.54 x 1.27 mm, the EIA "A"
    // 3.2 x 1.6. Resolved through the series' own table, or not at all — then the record's
    // drawing stands, or the footprint is unverified. Never the EIA table by default.
    const bool letter_code = category == "capacitor" && !leaded_body && is_case_letter(code);
    if (auto coded = letter_code ? resolve_tantalum_letter(code, str(p, "family"))
                                 : resolve_dimensions(code, category, leaded_body)) {
        // The drawing's own height still stands where the table fixes no height —
        // a chip's height is not encoded in its case code.
        //
        // And a height the code resolver took from its outline TABLE is not the record's: it
        // is the table's typical body for the code. Judging clearance from it graded
        // CR0603-FX-1743ELF's height 'pass' against a 0.45 mm AC0603FR-07174KL when the
        // Bourns record states no height at all (Qarlos 2026-11-08). Only the record's own
        // drawing, or a code that spells its height out, answers the clearance question.
        if (!coded->height || coded->height_from_table) {
            coded->height = drawn.height;
            coded->height_from_table = false;
        }
        return coded;
    }
    return partial();
}

// ── Varistor disc diameters by kind of figure (ABT #4023) ───────────────────
// Littelfuse and Bourns records state a disc's nominal size, YAGEO and Ruilongyuan its maximum. A
// 20 mm nominal set against a 23 mm maximum read "one case size larger", which neither record
// supports. Rule (2026-12-25): figures of the same kind compare as they are; figures of different
// kinds that are not the same are UNVERIFIED, except where they still prove the order (a nominal
// above the other's maximum, or below its stated minimum).
struct DiscDiameter {
    DiameterKind kind;
    double value;                   // the figure length_m carries, m
    std::optional<double> minimum;  // the minimum stated beside it, m
};

// Nothing when the row states no kind (its body is not stated by a diameter, or a spec without the
// key): the size compare is then unchanged.
inline std::optional<DiscDiameter> disc_diameter(const json& p) {
    const auto it = p.find("diameter_kind");
    if (it == p.end() || it->is_null()) return std::nullopt;
    const auto kind = it->is_string() ? diameter_kind_from(it->get<std::string>()) : std::nullopt;
    if (!kind)
        throw std::invalid_argument("cross_reference: '" + str(p, "mpn") + "' diameter_kind " +
                                    it->dump() + " is not nominal / maximum / minimum or null");
    const auto value = num(p, "length_m");
    if (!value || *value <= 0) return std::nullopt;
    return DiscDiameter{*kind, *value, num(p, "diameter_min")};
}

inline std::string disc_said(const DiscDiameter& d) {
    std::string s = std::string("a ") + diameter_kind_name(d.kind) + " of " + mm(d.value) + " mm";
    if (d.kind != DiameterKind::Minimum && d.minimum)
        s += " (minimum " + mm(*d.minimum) + " mm)";
    return s;
}

enum class DiscOrder {
    AsStated,    // the stated figures compare as they are
    AtMinimum,   // the disc stated by a maximum is larger even at its stated minimum: compare that
    Unverified,  // different kinds, and neither is proven larger
};

inline DiscOrder compare_discs(const DiscDiameter& o, const DiscDiameter& s) {
    if (o.kind == s.kind || same_stated_value(o.value, s.value)) return DiscOrder::AsStated;
    // The least and the most each record allows its disc to be.
    auto least = [](const DiscDiameter& d) {
        return d.kind == DiameterKind::Maximum ? d.minimum : std::optional<double>(d.value);
    };
    auto most = [](const DiscDiameter& d) {
        return d.kind == DiameterKind::Minimum ? std::nullopt : std::optional<double>(d.value);
    };
    auto above = [](const std::optional<double>& a, const std::optional<double>& b) {
        return a && b && *a > *b && !same_stated_value(*a, *b);
    };
    const bool s_larger = above(least(s), most(o)), o_larger = above(least(o), most(s));
    if (!s_larger && !o_larger) return DiscOrder::Unverified;
    return (s_larger ? s : o).kind == DiameterKind::Maximum ? DiscOrder::AtMinimum
                                                            : DiscOrder::AsStated;
}

// One capacitor's side of the case gate (capacitor_case_identities): its case string, series,
// technology, whether its letter may be read as a chip case (never for a leaded body: the
// leaded_body rule dims_of applies), and the body its record DRAWS — length_m / width_m as
// stated, never a table outline resolved from the code.
inline CapacitorCaseSide capacitor_case_side(const json& p) {
    CapacitorCaseSide x;
    x.code = str(p, "case_code");
    x.series = str(p, "family");
    x.technology = str(p, "technology");
    x.letter_ok = !(normalize_mount(str(p, "mount")) == "leaded" || !str(p, "lead_form").empty());
    const auto l = num(p, "length_m"), w = num(p, "width_m");
    if (l && *l > 0 && w && *w > 0) {
        Dims d;
        d.length = *l;
        d.width = *w;
        x.drawn = d;
    }
    return x;
}

// The two case identities the case-kept gates compare. For capacitors they are
// series-aware: an EIA-letter series' case letter is its EIA size code (owner 2026-11-13,
// capacitor_case_identities); a leaded capacitor's letter is never a chip case (the same
// leaded_body rule dims_of applies). Every other family: case_identity on both codes.
inline std::pair<std::string, std::string> case_identities_of(const std::string& cat,
                                                              const json& original,
                                                              const json& cand) {
    const std::string oc = str(original, "case_code"), sc = str(cand, "case_code");
    if (cat != "capacitor") return {case_identity(cat, oc), case_identity(cat, sc)};
    return capacitor_case_identities(capacitor_case_side(original), capacitor_case_side(cand));
}

// ── programmable oscillator frequency range (owner 2026-11-13, K2) ───────────
// A factory-programmable blank (TDAS technology "programmable", e.g. SiTime SiT3901) is sold
// for a SPAN of frequencies, stated as electrical.frequencyRange {minimum, maximum} (TDAS
// ab9f3c4); `frequency` is then absent, or the one frequency it was ordered at. The span is
// read only between two programmable parts: the technology is an identity
// (timing_technology_cross lists no crossing for "programmable"), so a programmable part
// never stands in for, or is replaced by, a fixed XO / MEMS / TCXO. Rules:
//   * the original states a frequency -> a substitute that states a frequency must equal it
//     (the ordinary exact identity, not handled here); a BLANK substitute (range, no
//     frequency) is admitted when the original's frequency lies inside its range — PASS,
//     with a note to order it programmed to that frequency — and rejected otherwise;
//   * the original states only a range -> the substitute's range must cover it, at both
//     ends; a substitute stating a frequency (an ordered part) cannot cover a range, and is
//     rejected;
//   * anything else (no range on the side that needs one) is the ordinary frequency compare.
// An original with neither a frequency nor a range is refused before ranking
// (web/src/crossref.js timingNeedsFrequency), worded as every missing-primary refusal.
// Range ends are compared within the representation epsilon (same_stated_value).
struct ProgrammableFrequencyFit {
    bool applies = false;  // the frequency verdict below replaces the ordinary compare
    bool pass = false;
    // A blank substitute admitted for an original stating one fixed frequency: it needs an
    // ordering step (programmed to that frequency), so the grade is capped at minor_review.
    bool blank_for_fixed = false;
    // The rejection is for an ABSENT datum (the substitute states neither a frequency nor a
    // range), not a compared mismatch: the reject reads direction 'unknown'.
    bool unverifiable = false;
    std::string note;
    const char* reject_reason = nullptr;
};

inline ProgrammableFrequencyFit programmable_frequency_fit(const json& original,
                                                           const json& cand) {
    ProgrammableFrequencyFit out;
    if (str(original, "technology") != "programmable" ||
        str(cand, "technology") != "programmable")
        return out;
    const auto o_f = num(original, "frequency"), s_f = num(cand, "frequency");
    const auto o_lo = num(original, "frequency_range_min"),
               o_hi = num(original, "frequency_range_max");
    const auto s_lo = num(cand, "frequency_range_min"), s_hi = num(cand, "frequency_range_max");
    const bool o_range = o_lo && o_hi, s_blank = !s_f && s_lo && s_hi;
    auto at_or_above = [](double v, double floor) { return v >= floor || same_stated_value(v, floor); };
    auto hz = [](double v) {
        char b[64];
        std::snprintf(b, sizeof b, "%.10g Hz", v);
        return std::string(b);
    };
    auto span = [&](double lo, double hi) { return hz(lo) + " to " + hz(hi); };
    if (o_f) {
        if (!s_blank) return out;  // a stated frequency: the ordinary exact identity
        out.applies = true;
        out.pass = at_or_above(*o_f, *s_lo) && at_or_above(*s_hi, *o_f);
        out.blank_for_fixed = out.pass;
        if (out.pass) {
            out.note = "programmable blank: the original's " + hz(*o_f) +
                       " lies inside the substitute's programmable range (" + span(*s_lo, *s_hi) +
                       ") — order it programmed to " + hz(*o_f);
        } else {
            out.note = "the original's " + hz(*o_f) +
                       " lies outside the substitute's programmable range (" + span(*s_lo, *s_hi) +
                       ") — it cannot be programmed to the original's frequency";
            out.reject_reason = "the original's frequency lies outside the substitute's "
                                "programmable range";
        }
        return out;
    }
    if (!o_range) return out;
    out.applies = true;
    if (s_blank) {
        out.pass = at_or_above(*o_lo, *s_lo) && at_or_above(*s_hi, *o_hi);
        if (out.pass) {
            out.note = "programmable range covers the original's: the substitute spans " +
                       span(*s_lo, *s_hi) + ", the original " + span(*o_lo, *o_hi);
        } else {
            out.note = "programmable range does not cover the original's: the substitute spans " +
                       span(*s_lo, *s_hi) + ", the original " + span(*o_lo, *o_hi) +
                       " — it cannot be programmed to every frequency the original can";
            out.reject_reason = "the substitute's programmable range does not cover the original's";
        }
        return out;
    }
    out.pass = false;
    out.note = s_f ? "the original is a programmable blank spanning " + span(*o_lo, *o_hi) +
                         "; the substitute is ordered at one frequency (" + hz(*s_f) +
                         ") — it does not cover the original's range"
                   : "the original is a programmable blank spanning " + span(*o_lo, *o_hi) +
                         "; the substitute's record states neither a frequency nor a "
                         "programmable range — its span cannot be checked";
    out.unverifiable = !s_f;
    out.reject_reason = s_f ? "a fixed-frequency part does not cover the original's "
                              "programmable range"
                            : "a parameter the match turns on is absent from the substitute's "
                              "record — cannot be verified";
    return out;
}

// ── resistor working voltage: like with like ─────────────────────────────────
// RAS electrical.maxVoltage is written two ways. Most records state the series LIMITING
// element voltage (RNMF14FTC12R4: 200 V); others state the rated continuous working voltage,
// which the datasheets define as sqrt(P x R) or that limit, whichever is less (YAGEO
// MFR-25FBF52-12R4: 1.76 V = sqrt(0.25 W x 12.4 ohm), its provenance says so). Compared as
// stated, the 1.76 V was FAILed against the 200 V, for two parts that carry the same voltage
// (Qarlos bench 20269028). The voltage a resistor can take continuously IS
// min(maxVoltage, sqrt(P x R)), and that reading is the same for both conventions — so when
// BOTH records state the voltage, the power rating and the resistance, the two are compared
// on it. Anything less stated on either side: compared exactly as stated, as before.
//
// The power in sqrt(P x R) is each record's power AT THE ORIGINAL'S RATING TEMPERATURE when
// both records state a derating curve (ABT #2807, owner 2026-12-03): RN73R2ATTE2431B50 is
// 0.25 W at 85 degC, RT0805BRB072K43L 0.125 W at 70 degC and 0.103 W at 85 degC on its curve,
// and the nameplate figures compared each part at its own temperature. The temperature is the
// one the power comparison uses (power_at_rating_temperature: the stated rating temperature,
// else the knee of the original's curve). A temperature above the substitute's curve is 0 W
// there (not rated to operate); one outside either curve's start, or no curve on either
// side, compares the nameplate ratings as before.
struct WorkingVoltage {
    bool applies = false;
    double orig = 0.0, subst = 0.0;     // V, min(maxVoltage, sqrt(P x R)) of each record
    bool orig_limited = false, subst_limited = false;  // sqrt(P x R) below the stated voltage
    // The powers were read off both derating curves at t_ref (degC), not the nameplates.
    bool at_temperature = false;
    double t_ref = 0.0, orig_p = 0.0, subst_p = 0.0;  // degC, W, W
};

// ── resistor power at the original's rating temperature ─────────────────────
// A resistor's power rating is the power it carries up to a STATED ambient, and above that
// ambient it derates along its curve. RN50C5000FR36 is 0.05 W at 125 degC (flat to 125,
// zero at 175); CR0603-FX-5100ELF is 0.1 W at 70 degC and zero at 125 degC. Compared as
// 0.05 vs 0.1 the thick-film part "passed"; at the temperature the original is rated for it
// delivers nothing. So the comparison is made at the ORIGINAL's rating temperature, from
// what each record states — never from a typical curve:
//   * T_ref is the original's powerRatingTemperature, else the knee of its stated curve
//     (the end of the leading full-power run). Neither stated -> the ratings are compared
//     as stated, exactly as before (no basis exists for any candidate, so none is skewed).
//   * The original delivers its rating at T_ref (that is what the rating says).
//   * The substitute: from its stated curve, linearly interpolated at T_ref (the curves are
//     straight-line segments in the datasheets); 0 W above the curve's last temperature,
//     where the part is not rated to operate at all. With no curve, its full rating holds
//     when its own rating temperature is at or above T_ref (the definition of a rating
//     temperature). Anything else — no curve and a lower or unstated rating temperature,
//     or T_ref below the curve's first point — is NOT ON RECORD, and the verdict is
//     UNVERIFIED, never a pass on the nominal.
//
// Above the knee (Qarlos 2026-11-08, seed 20276947): RN55E90R9BRE6 is 0.125 W at 70 degC and
// still 0.1 W at 125 degC (curve 70/125/175 -> 100/80/0 %); MFP-25BRD52-91R is 0.25 W at 70
// degC but derates to zero at 155 degC, so at 125 degC it carries 0.088 W. Compared at T_ref
// alone it read "pass / upgrade". The rule is: the substitute must deliver at least the
// original's power at EVERY temperature where both records state a curve — the overlap of the
// two curves' spans. Both curves are straight-line segments, so the worst ratio s(T)/o(T) is
// found at a breakpoint of one curve or the other; every breakpoint in the overlap is checked
// (points where the original delivers nothing are skipped: nothing is required there). The
// verdict, penalty and direction are taken at the WORST such temperature. Outside the overlap
// nothing is compared from the curves (the operating-range rule answers that).
struct PowerAtTemperature {
    bool applies = false;          // the original states a temperature basis
    double t_ref = 0.0;            // degC, where the comparison is made (see `at_knee`)
    std::optional<double> orig;    // W the original delivers at t_ref
    std::optional<double> subst;   // W the substitute delivers at t_ref; nullopt = not on record
    std::string how;               // how `subst` was established, or why it could not be
    // True when t_ref is the original's rating temperature; false when the curve scan found a
    // worse temperature above it and t_ref was moved there.
    bool at_rating_temperature = true;
    double rating_temperature = 0.0;  // degC, the original's rating temperature
    // Owner 2026-12-03 (ABT #2790 / #2862): with a curve on BOTH records the power is also
    // compared at 70 degC, from both curves (kPowerCompareTemperatureC). Set only then, and
    // only when 70 degC lies on both curves.
    std::optional<double> orig_at_70, subst_at_70;
};
inline constexpr double kPowerCompareTemperatureC = 70.0;

namespace power_detail {
// Reads a stated curve as two equal-length arrays. Absent/null -> empty. A malformed curve is
// a caller error (the extractor validates every record), so it throws.
inline void curve(const json& p, std::vector<double>& t, std::vector<double>& a) {
    t.clear();
    a.clear();
    const auto ti = p.find("derating_temperature"), ai = p.find("derating_amplitude");
    const bool t_has = ti != p.end() && !ti->is_null(), a_has = ai != p.end() && !ai->is_null();
    if (!t_has && !a_has) return;
    if (!t_has || !a_has || !ti->is_array() || !ai->is_array() || ti->size() != ai->size() ||
        ti->size() < 2)
        throw std::invalid_argument("cross_reference: '" + str(p, "mpn") +
                                    "' derating_temperature/derating_amplitude must be "
                                    "equal-length arrays of >= 2 points");
    for (size_t i = 0; i < ti->size(); ++i) {
        if (!(*ti)[i].is_number() || !(*ai)[i].is_number())
            throw std::invalid_argument("cross_reference: '" + str(p, "mpn") +
                                        "' derating curve holds a non-numeric point");
        t.push_back((*ti)[i].get<double>());
        a.push_back((*ai)[i].get<double>());
        if (i > 0 && !(t[i] > t[i - 1]))
            throw std::invalid_argument("cross_reference: '" + str(p, "mpn") +
                                        "' derating temperatures must strictly increase");
    }
}
// End of the leading full-power run: the temperature up to which the curve carries 100 %.
inline std::optional<double> knee(const std::vector<double>& t, const std::vector<double>& a) {
    std::optional<double> k;
    for (size_t i = 0; i < t.size() && a[i] >= 1.0; ++i) k = t[i];
    return k;
}
inline std::string celsius(double t) {
    char b[32];
    std::snprintf(b, sizeof b, "%g degC", t);
    return b;
}
inline std::string watts(double w) {
    char b[32];
    std::snprintf(b, sizeof b, "%.3g W", w);
    return b;
}
// Amplitude of a stated curve at temperature x, linearly interpolated. The caller keeps x
// inside [t.front(), t.back()].
inline double amplitude_at(const std::vector<double>& t, const std::vector<double>& a, double x) {
    for (size_t i = 0; i + 1 < t.size(); ++i) {
        if (x >= t[i] && x <= t[i + 1]) {
            const double f = (x - t[i]) / (t[i + 1] - t[i]);
            return a[i] + f * (a[i + 1] - a[i]);
        }
    }
    throw std::logic_error("power_detail::amplitude_at: temperature outside the curve");
}
// The first temperature at which a stated curve reaches 0 W; nullopt when it never does. A
// negative amplitude is not a derating (the extractor validates every record), so it throws.
inline std::optional<double> zero_power_temperature(const std::vector<double>& t,
                                                    const std::vector<double>& a,
                                                    const std::string& mpn) {
    for (size_t i = 0; i < t.size(); ++i) {
        if (a[i] < 0.0)
            throw std::invalid_argument("cross_reference: '" + mpn +
                                        "' derating curve holds a negative amplitude");
        if (a[i] == 0.0) return t[i];
    }
    return std::nullopt;
}
}  // namespace power_detail

// ── resistor maximum operating temperature, stated or read from the curve ───
// Owner 2026-12-03 (ABT #2790): a resistor record that states no maximum operating temperature
// but states a derating curve that reaches 0 W takes that temperature as its maximum — no load
// can be carried above it. YAGEO MFR1WSFTE52-2K states no thermal.operatingTemperature and
// derates [-55, 70, 155] degC / [1, 1, 0]: its maximum is 155 degC, below the 250 degC of the
// Vishay RH0102K000FE02 it was offered for, which read 'unverified'. A stated maximum always
// wins; a curve that never reaches 0 W gives nothing (the range stays unstated).
struct ResistorMaxTemperature {
    std::optional<double> t;  // degC
    bool from_curve = false;  // read from the derating curve, not stated
};
inline ResistorMaxTemperature resistor_max_temperature(const json& p) {
    ResistorMaxTemperature r;
    if ((r.t = num(p, "temp_max_C"))) return r;
    std::vector<double> t, a;
    power_detail::curve(p, t, a);
    if (t.empty()) return r;
    r.t = power_detail::zero_power_temperature(t, a, str(p, "mpn"));
    r.from_curve = r.t.has_value();
    return r;
}

inline PowerAtTemperature power_at_rating_temperature(const json& original, const json& cand) {
    using namespace power_detail;
    PowerAtTemperature r;
    const auto o_p = num(original, "power_rating"), s_p = num(cand, "power_rating");
    std::vector<double> ot, oa, st, sa;
    curve(original, ot, oa);
    curve(cand, st, sa);
    std::optional<double> t_ref = num(original, "power_rating_temperature");
    if (!t_ref && !ot.empty()) t_ref = knee(ot, oa);
    if (!t_ref || !o_p || !s_p) return r;  // no basis, or a rating absent: plain compare
    r.applies = true;
    r.t_ref = *t_ref;
    r.rating_temperature = *t_ref;
    r.orig = *o_p;
    if (!ot.empty() && !st.empty()) {
        const double x = kPowerCompareTemperatureC;
        if (x >= ot.front() && x <= ot.back() && x >= st.front() && x <= st.back()) {
            r.orig_at_70 = *o_p * amplitude_at(ot, oa, x);
            r.subst_at_70 = *s_p * amplitude_at(st, sa, x);
        }
    }
    if (!st.empty()) {
        if (r.t_ref < st.front()) {
            r.how = "the substitute's derating curve starts at " + celsius(st.front()) +
                    ", above the original's rating temperature of " + celsius(r.t_ref);
            return r;
        }
        if (r.t_ref > st.back()) {
            r.subst = 0.0;
            r.how = "the substitute's derating curve ends at " + celsius(st.back()) +
                    " — it is not rated to operate at the original's " + celsius(r.t_ref);
            return r;
        }
        r.subst = *s_p * amplitude_at(st, sa, r.t_ref);
        r.how = "from the substitute's derating curve";
        // Above the knee: both curves stated -> every breakpoint of either curve inside
        // their common span (see the struct comment). The worst ratio wins, and only a
        // strictly worse one moves the comparison off the rating temperature.
        if (!ot.empty() && *r.orig > 0.0) {
            const double lo = std::max(ot.front(), st.front());
            const double hi = std::min(ot.back(), st.back());
            if (lo <= hi) {
                std::vector<double> probe{lo, hi};
                for (double x : ot)
                    if (x >= lo && x <= hi) probe.push_back(x);
                for (double x : st)
                    if (x >= lo && x <= hi) probe.push_back(x);
                double worst_ratio = *r.subst / *r.orig;
                for (double x : probe) {
                    const double o_w = *o_p * amplitude_at(ot, oa, x);
                    if (!(o_w > 0.0)) continue;  // the original carries nothing here
                    const double s_w = *s_p * amplitude_at(st, sa, x);
                    if (s_w / o_w < worst_ratio - 1e-12) {
                        worst_ratio = s_w / o_w;
                        r.t_ref = x;
                        r.orig = o_w;
                        r.subst = s_w;
                        r.at_rating_temperature = false;
                    }
                }
                if (!r.at_rating_temperature) r.how = "from both records' derating curves";
            }
        }
        return r;
    }
    if (const auto s_t = num(cand, "power_rating_temperature")) {
        if (*s_t >= r.t_ref) {
            r.subst = *s_p;
            r.how = "the substitute's rating holds to " + celsius(*s_t);
        } else {
            r.how = "the substitute is rated at " + celsius(*s_t) +
                    " and its record states no derating curve above that";
        }
        return r;
    }
    r.how = "the substitute's record states neither the temperature its rating applies at "
            "nor a derating curve";
    return r;
}

inline WorkingVoltage resistor_working_voltage(const json& original, const json& cand) {
    using namespace power_detail;
    WorkingVoltage w;
    const auto ov = detail::jnum(original, "max_voltage_V"), sv = detail::jnum(cand, "max_voltage_V");
    const auto op = detail::jnum(original, "power_rating"), sp = detail::jnum(cand, "power_rating");
    const auto orr = detail::jnum(original, "value_si"), sr = detail::jnum(cand, "value_si");
    if (!ov || !sv || !op || !sp || !orr || !sr) return w;
    if (!(*ov > 0 && *sv > 0 && *op > 0 && *sp > 0 && *orr > 0 && *sr > 0)) return w;
    double o_w = *op, s_w = *sp;
    std::vector<double> ot, oa, st, sa;
    curve(original, ot, oa);
    curve(cand, st, sa);
    if (!ot.empty() && !st.empty()) {
        std::optional<double> t = num(original, "power_rating_temperature");
        if (!t) t = knee(ot, oa);
        if (t && *t >= ot.front() && *t <= ot.back() && *t >= st.front()) {
            w.at_temperature = true;
            w.t_ref = *t;
            o_w = *op * amplitude_at(ot, oa, *t);
            s_w = *t > st.back() ? 0.0 : *sp * amplitude_at(st, sa, *t);
            w.orig_p = o_w;
            w.subst_p = s_w;
        }
    }
    const double o_pr = std::sqrt(o_w * *orr), s_pr = std::sqrt(s_w * *sr);
    w.applies = true;
    w.orig = std::min(*ov, o_pr);
    w.subst = std::min(*sv, s_pr);
    w.orig_limited = o_pr < *ov;
    w.subst_limited = s_pr < *sv;
    return w;
}

// ── connector pitch: does the pin field line up? ─────────────────────────────
// A connector record carries no body outline, so its contact pitch IS its land pattern:
// contact k of a row sits (k-1) x pitch from contact 1. Two pitches that differ by a few
// hundredths of a millimetre (5.00 / 5.08, 2.50 / 2.54) are a fit on a two-hole pattern
// and a misfit on a long row, because the difference ADDS UP along the row: a 24-way
// 5.00 mm strip in a 5.08 mm board puts its end pin 23 x 0.08 = 1.84 mm off its hole. A
// relative tolerance on the pitch alone (the old 2 % ExactMatch band) passed that pair.
//
// Rule (owner decision to confirm: the 0.1 mm limit is the one the owner approved for a
// two-hole 2.50/2.54 and 5.00/5.08 pattern, applied here to the FARTHEST pin):
//   offset = (positions_per_row - 1) x |pitch_original - pitch_substitute|
//   offset <= 0.1 mm  -> pass (the pin field lines up);
//   offset >  0.1 mm  -> fail: a different land pattern, reported exactly like any other
//                        pitch mismatch (footprint different_land_pattern, partial), with
//                        a note giving both pitches, the per-row count and the end-pin offset.
// positions_per_row = ceil(positions / rows), taken from each record that states both
// (mechanical.positions and mechanical.rows); when both records state it, the LONGER row
// decides (that row's end pin is the one that has to reach its hole). When neither record
// states rows, the row length is not known and is only BOUNDED, never assumed:
//   * from below by 2 — a stated contact-to-contact pitch means at least two contacts sit
//     that far apart, so a difference over 0.1 mm already misplaces the first neighbour
//     -> fail (certain whatever the row length);
//   * from above by the stated position count (a row cannot hold more contacts than the
//     part has), so an offset within 0.1 mm even over the whole count -> pass;
//   * in between, the arrangement decides and nobody stated it -> unverified with a note.
// With no position count on either side, a non-zero difference within 0.1 mm is
// unverified: two positions is NOT assumed as the row length.
// Only decides when BOTH pitches are stated; otherwise the PARAM_SPECS table's own
// missing-value handling applies.
// Row count: when BOTH records state mechanical.rows and they differ (1 row against 2), the
// pins are arranged differently and cannot meet the same holes whatever the pitch — a
// different pin field, reported like a pitch mismatch (pitch FAIL when both pitches are
// stated, footprint different_land_pattern in every case), with a note naming both row
// counts. A row count stated on one side only, or on neither, gives no verdict on its own.
struct ConnectorPitchFit {
    const char* verdict = nullptr;  // PASS / FAIL / UNVERIFIED; nullptr = not decided here
    double per_row = 0.0;           // contacts per row the verdict was taken over (0 = unknown)
    // The records' own per-row count was below 2 and per_row is the lower bound of 2 (two
    // contacts a stated pitch apart), not a stated row length (ABT #3192).
    bool per_row_is_bound = false;
    // Only the SUBSTITUTE's record states a row count (ABT #3342, #3462). The verdict stands: the
    // original either has those rows, and the offset below is its offset, or has others, and the
    // pin fields differ anyway. The note may not present the count as the original's (R4).
    bool row_from_substitute = false;
    double offset_mm = 0.0;         // end-pin offset over that row
    bool rows_differ = false;       // both records state rows, and they differ
    double o_rows = 0.0, s_rows = 0.0;
    std::string note;
};
constexpr double kConnectorPinFieldLimitMm = 0.1;
inline ConnectorPitchFit connector_pitch_fit(const json& original, const json& cand) {
    ConnectorPitchFit f;
    const auto o_r = num(original, "rows"), s_r = num(cand, "rows");
    if (o_r && s_r && *o_r != *s_r) {
        f.rows_differ = true;
        f.o_rows = *o_r;
        f.s_rows = *s_r;
    }
    const auto o_p = num(original, "pitch_mm"), s_p = num(cand, "pitch_mm");
    if (!o_p || !s_p) return f;
    if (f.rows_differ) {
        f.verdict = FAIL;
        return f;
    }
    const double d = std::fabs(*o_p - *s_p);
    // Floating-point equality only: any real catalogue difference is >= 0.01 mm.
    if (d <= 1e-9 * std::max(*o_p, *s_p)) {
        f.verdict = PASS;
        return f;
    }
    double per_row = 0.0;
    for (const json* rec : {&original, &cand}) {
        const auto n = num(*rec, "positions"), rows = num(*rec, "rows");
        if (n && rows && *rows >= 1.0) per_row = std::max(per_row, std::ceil(*n / *rows));
    }
    // The lower bound of 2 above holds here too: a stated contact-to-contact pitch means two
    // contacts sit that far apart, so a row is never read as one contact long. Amphenol
    // 10167520-121253CLF states 6 positions in 6 rows; the per-row count came out 1, the
    // end-pin offset 0, and its 3.0 mm pitch was graded 'pass' against TE 3-641148-5's
    // 3.96 mm (Qarlos r17 seed 27487410).
    if (per_row > 0.0 && per_row < 2.0) {
        per_row = 2.0;
        f.per_row_is_bound = true;
    }
    const std::string pitches =
        "pitch " + mm(*o_p * 1e-3) + " -> " + mm(*s_p * 1e-3) + " mm";
    if (per_row > 0.0) {
        f.per_row = per_row;
        f.row_from_substitute = !o_r && s_r;
        f.offset_mm = (per_row - 1.0) * d;
        f.verdict = f.offset_mm <= kConnectorPinFieldLimitMm ? PASS : FAIL;
        return f;
    }
    if (d > kConnectorPinFieldLimitMm) {
        // The adjacent contact already misses; the row length does not change the verdict.
        f.verdict = FAIL;
        return f;
    }
    double bound = 0.0;
    for (const json* rec : {&original, &cand})
        if (const auto n = num(*rec, "positions")) bound = std::max(bound, *n);
    if (bound >= 1.0 && (bound - 1.0) * d <= kConnectorPinFieldLimitMm) {
        f.verdict = PASS;
        return f;
    }
    f.verdict = UNVERIFIED;
    if (bound >= 1.0)
        f.note = pitches + ": neither record states how the " +
                 std::to_string(static_cast<long>(bound)) +
                 " positions are split into rows, and in a single row the end pin would sit " +
                 mm((bound - 1.0) * d * 1e-3) +
                 " mm off its hole (over 0.1 mm) — confirm the pin field lines up";
    else
        f.note = pitches + ": neither record states a position count, so the end-pin offset "
                 "cannot be worked out — confirm the pin field lines up";
    return f;
}

// A surge impulse written "t1/t2" in microseconds (the SAS diode waveform strings, "8/20",
// "10/1000"): {rise, decay to half}. nullopt for any other spelling, so nothing is read from a
// string that does not state both times (ABT #3259).
inline std::optional<std::pair<double, double>> impulse_times(const std::string& wf) {
    const auto slash = wf.find('/');
    if (slash == std::string::npos || slash == 0 || slash + 1 >= wf.size()) return std::nullopt;
    auto number = [](const std::string& t) -> std::optional<double> {
        if (t.empty() || t.find_first_not_of("0123456789.") != std::string::npos)
            return std::nullopt;
        char* end = nullptr;
        const double v = std::strtod(t.c_str(), &end);
        if (end != t.c_str() + t.size() || !(v > 0)) return std::nullopt;
        return v;
    };
    const auto a = number(wf.substr(0, slash)), b = number(wf.substr(slash + 1));
    if (!a || !b) return std::nullopt;
    return std::make_pair(*a, *b);
}

// A record's stated continuous currents by case temperature, as parallel arrays in the points form
// (`tc_key` / `a_key`), or nothing when it states a bare number or none. A malformed pair is a
// caller error and throws, as the derating curve does. `sym` names the current in the message.
inline std::map<double, double> case_current_points(const json& p, const char* tc_key,
                                                    const char* a_key, const char* sym) {
    std::map<double, double> out;
    const auto ti = p.find(tc_key), ai = p.find(a_key);
    const bool t_has = ti != p.end() && !ti->is_null(), a_has = ai != p.end() && !ai->is_null();
    if (!t_has && !a_has) return out;
    if (!t_has || !a_has || !ti->is_array() || !ai->is_array() || ti->size() != ai->size() ||
        ti->empty())
        throw std::invalid_argument("cross_reference: '" + str(p, "mpn") + "' " + tc_key + "/" +
                                    a_key + " must be equal-length, non-empty arrays");
    for (size_t i = 0; i < ti->size(); ++i) {
        if (!(*ti)[i].is_number() || !(*ai)[i].is_number())
            throw std::invalid_argument("cross_reference: '" + str(p, "mpn") + "' " + sym +
                                        " points hold a non-numeric value");
        out[(*ti)[i].get<double>()] = (*ai)[i].get<double>();
    }
    return out;
}
// An IGBT record's continuous collector currents by case temperature (ABT #3183): its points, else
// its bare 25 degC rating `ic`, else nothing.
inline std::map<double, double> igbt_ic_points(const json& p) {
    auto out = case_current_points(p, "ic_points_tc", "ic_points_a", "Ic");
    if (out.empty())
        if (const auto ic = num(p, "ic")) out[25.0] = *ic;
    return out;
}
// A MOSFET record's case-referred continuous drain currents (ABT #4196): its points, else its bare
// 25 degC rating `id` with the 100 degC one stated beside it (`id_100c`, unless that field rests
// only on retracted provenance), else nothing.
inline std::map<double, double> mosfet_id_points(const json& p) {
    auto out = case_current_points(p, "id_points_tc", "id_points_a", "Id");
    if (!out.empty()) return out;
    if (const auto id = num(p, "id")) out[25.0] = *id;
    if (const auto hot = num(p, "id_100c")) {
        const auto rf = p.find("retracted_fields");
        const bool gone = rf != p.end() && rf->is_array() &&
                          std::find(rf->begin(), rf->end(),
                                    json("electrical.continuousDrainCurrentAt100C")) != rf->end();
        if (!gone) out[100.0] = *hot;
    }
    return out;
}

// A T_A-only MOSFET record's ambient-referred drain currents by ambient temperature (Alf
// 2026-12-09; id_ambient_ta / id_ambient_a, parallel arrays), or nothing. A malformed pair is a
// caller error and throws, as igbt_ic_points does.
inline std::map<double, double> mosfet_id_ambient_points(const json& p) {
    std::map<double, double> out;
    const auto ti = p.find("id_ambient_ta"), ai = p.find("id_ambient_a");
    const bool t_has = ti != p.end() && !ti->is_null(), a_has = ai != p.end() && !ai->is_null();
    if (!t_has && !a_has) return out;
    if (!t_has || !a_has || !ti->is_array() || !ai->is_array() || ti->size() != ai->size() ||
        ti->empty())
        throw std::invalid_argument("cross_reference: '" + str(p, "mpn") +
                                    "' id_ambient_ta/id_ambient_a must be equal-length, "
                                    "non-empty arrays");
    for (size_t i = 0; i < ti->size(); ++i) {
        if (!(*ti)[i].is_number() || !(*ai)[i].is_number())
            throw std::invalid_argument("cross_reference: '" + str(p, "mpn") +
                                        "' ambient Id points hold a non-numeric value");
        out[(*ti)[i].get<double>()] = (*ai)[i].get<double>();
    }
    return out;
}
// "0.3 A at 25 degC, 0.24 A at 70 degC ambient"
inline std::string ambient_id_text(const std::map<double, double>& pts) {
    std::string t;
    for (const auto& [ta, a] : pts) {
        char b[64];
        std::snprintf(b, sizeof b, "%s%.3g A at %g degC", t.empty() ? "" : ", ", a, ta);
        t += b;
    }
    return t + " ambient";
}

// A MOSFET record's time-limited ambient drain current (v34, ABT #4046: id_transient_a / _ta /
// _s), or "" when it states none. A record holding only part of it is a caller error and throws.
inline std::string transient_id_text(const json& p) {
    const auto a = num(p, "id_transient_a"), ta = num(p, "id_transient_ta"),
               t = num(p, "id_transient_s");
    if (!a && !ta && !t) return "";
    if (!a || !ta || !t)
        throw std::invalid_argument("cross_reference: '" + str(p, "mpn") +
                                    "' id_transient_a/_ta/_s must be stated together");
    char b[120];
    std::snprintf(b, sizeof b, "%.3g A at %g degC ambient for at most %g s", *a, *ta, *t);
    return b;
}
// What a MOSFET record states about its drain current, for the note of a comparison that could not
// be made: its case-referred ratings, else a time-limited one named with its limit (ABT #4046),
// else its ambient ones, else none.
inline std::string mosfet_id_states(const json& rec) {
    const auto amb = mosfet_id_ambient_points(rec);
    if (const auto pts = mosfet_id_points(rec); !pts.empty()) {
        std::string t;
        for (const auto& [tc, a] : pts) {
            char b[64];
            std::snprintf(b, sizeof b, "%s%g A at Tc = %g degC", t.empty() ? "" : ", ", a, tc);
            t += b;
        }
        return "states " + t;
    }
    if (const std::string tr = transient_id_text(rec); amb.empty() && !tr.empty())
        return "states only a time-limited rating, " + tr;
    return amb.empty() ? std::string("states no drain current rating")
                       : "states only ambient-referred ratings, " + ambient_id_text(amb);
}
// The same for a power dissipation stated only at an ambient temperature (pd_ambient_w / _ta, and
// pd_ambient_limit_s when it is time-limited).
inline std::string ambient_pd_text(const json& p) {
    const auto w = num(p, "pd_ambient_w"), ta = num(p, "pd_ambient_ta"),
               t = num(p, "pd_ambient_limit_s");
    if (!w && !ta && !t) return "";
    if (!w || !ta)
        throw std::invalid_argument("cross_reference: '" + str(p, "mpn") +
                                    "' pd_ambient_w/_ta must be stated together");
    char b[120];
    std::snprintf(b, sizeof b, "%g W at %g degC ambient", *w, *ta);
    std::string s = b;
    if (t) {
        std::snprintf(b, sizeof b, " for at most %g s", *t);
        s += b;
    }
    return s;
}

// ── A FAIL that is not a rejection names both values (ABT #3733) ─────────────
// The PARAM_SPECS loop demotes and penalises a non-hard FAIL; a bare 'fail' row with no note
// left the engineer guessing what failed and by how much (Qarlos r48: TE 345-024-521-678, 3 A
// per contact, took Molex 2089886478, 0.5 A, with no word on current). The rows below are named
// with both values by a rule of their own AFTER the loop, so the loop does not add a second note
// for them; anything else the loop FAILs gets fail_shortfall_note. A rule that adds a FAIL note
// for a PARAM_SPECS key after the loop lists the key here.
inline bool fail_noted_later(const std::string& cat, const std::string& key) {
    // The operating-range block names both temperatures for every category.
    if (key == "temp_min_C" || key == "temp_max_C") return true;
    static const std::set<std::pair<std::string, std::string>> k = {
        {"resistor", "tcr"},          {"resistor", "max_voltage_V"},
        // The working-voltage block names both overload voltages (ABT #3737).
        {"resistor", "max_overload_voltage_V"},
        {"diode", "tj_max"},          {"igbt", "tj_max"},
        {"bjt", "tj_max"},            {"mosfet", "tj_max"},
        {"diode", "surge_current"},   {"diode", "esd_voltage_contact"},
        {"diode", "esd_voltage_air"}, {"mosfet", "power_dissipation"},
        {"bjt", "power_dissipation"}, {"bjt", "vcbo"},
        {"analog", "snr_db"},         {"analog", "data_rate"},
        {"analog", "bandwidth"},      {"analog", "supply_min_V"},
        {"analog", "supply_max_V"},   {"capacitor", "endurance_h"},
        {"magnetic", "srf"},
        // The pin-field rule names the pitch (or the row counts) and the plating block both
        // finishes.
        {"connector", "pitch_mm"},    {"connector", "contact_plating"},
        // The dielectric block decides and names a code change (dielectric_regression, or an
        // undecidable pair turned UNVERIFIED); the crystal-pull gate names both load
        // capacitances.
        {"capacitor", "dielectric_code"}, {"timeBase", "load_capacitance_pF"},
        // The gate-drive block names both Vgs(th) maxima for a higher threshold.
        {"mosfet", "vgs_threshold_max"}};
    return k.count({cat, key}) > 0;
}
// The SI unit a PARAM_SPECS key is stated in, for the note; "" when the key carries none or it
// is not listed (the values are still named, unit-less).
inline std::string param_unit(const std::string& key) {
    static const std::map<std::string, std::string> k = {
        {"rated_current", "A"},     {"saturation_current", "A"}, {"ripple_current", "A"},
        {"quiescent_current", "A"}, {"current_consumption", "A"}, {"input_bias_current", "A"},
        {"surge_current", "A"},     {"peak_surge_current", "A"}, {"peak_pulse_current", "A"},
        {"voltage", "V"},           {"clamping_voltage", "V"},   {"input_offset_voltage", "V"},
        {"vce_sat", "V"},           {"vf", "V"},                 {"vcbo", "V"},
        {"dcr", "ohm"},             {"esr", "ohm"},              {"on_resistance", "ohm"},
        {"resonant_impedance", "ohm"}, {"impedance_100mhz", "ohm"}, {"impedance_peak", "ohm"},
        {"impedance_spot", "ohm"},  {"rds_on", "ohm"},           {"srf", "Hz"},
        {"gbw", "Hz"},              {"bandwidth", "Hz"},         {"frequency", "Hz"},
        {"impedance_peak_freq", "Hz"}, {"transition_frequency", "Hz"}, {"sample_rate", "S/s"},
        {"data_rate", "bit/s"},     {"slew_rate", "V/s"},        {"capacitance", "F"},
        {"inductance", "H"},        {"power_rating", "W"},       {"power_dissipation", "W"},
        {"peak_pulse_power", "W"},  {"energy_absorption", "J"},  {"eoff", "J"},
        {"energy_absorption_2ms", "J"},
        {"tcr", "ppm/K"},           {"offset_drift", "V/K"},     {"rth_jc", "K/W"},
        {"tj_max", "degC"},         {"propagation_delay", "s"},  {"short_circuit_time", "s"},
        {"cmrr_db", "dB"},          {"snr_db", "dB"},            {"sfdr_db", "dB"},
        {"tolerance_ppm", "ppm"},   {"stability_ppm", "ppm"},    {"load_capacitance_pF", "pF"},
        {"endurance_h", "h"}};
    if (const auto it = k.find(key); it != k.end()) return it->second;
    auto ends = [&](const char* suf) {
        const std::string sf(suf);
        return key.size() > sf.size() && key.compare(key.size() - sf.size(), sf.size(), sf) == 0;
    };
    if (ends("_A")) return "A";
    if (ends("_V")) return "V";
    if (ends("_C")) return "degC";
    if (ends("_m")) return "m";
    if (ends("_s")) return "s";
    if (ends("_h")) return "h";
    if (ends("_pct")) return "%";
    if (ends("_db")) return "dB";
    return "";
}
// A stated value as a note prints it: a number with its unit, a string as stated, a flag as
// yes / no. Empty when the record states nothing usable.
inline std::string stated_value_text(const json& rec, const std::string& key,
                                     const std::string& unit) {
    const auto it = rec.find(key);
    if (it == rec.end() || it->is_null()) return "";
    char b[64];
    if (it->is_number()) {
        std::snprintf(b, sizeof b, "%g", it->get<double>());
        return unit.empty() ? std::string(b) : std::string(b) + " " + unit;
    }
    if (it->is_boolean()) return it->get<bool>() ? "yes" : "no";
    if (it->is_string()) return it->get<std::string>().empty() ? "" : "'" + it->get<std::string>() + "'";
    return "";
}
// The note for a non-rejecting FAIL: the parameter, the substitute's value, the original's, and
// for a numeric direction the signed share. o / s are the two values the verdict was read on
// (a curve point or a rating-temperature power where one decided it), else the stated scalars.
// None when a side has no value to name (a FAIL without both operands has a note of its own).
inline std::optional<std::string> fail_shortfall_note(const ParamSpec& spec, const json& original,
                                                      const json& cand,
                                                      const std::optional<double>& o,
                                                      const std::optional<double>& s) {
    const std::string label = param_label(spec.key), unit = param_unit(spec.key);
    const bool numeric = spec.dir == Dir::Lower || spec.dir == Dir::Higher;
    if (numeric && o && s) {
        const double so = spec.magnitude ? std::fabs(*s) : *s;
        const double oo = spec.magnitude ? std::fabs(*o) : *o;
        const std::string u = unit.empty() ? "" : " " + unit;
        char b[256];
        std::snprintf(b, sizeof b, "%s %g%s against the original's %g%s", label.c_str(), so,
                      u.c_str(), oo, u.c_str());
        std::string n(b);
        if (oo != 0.0) n += " (" + signed_pct(100.0 * (so / oo - 1.0)) + ")";
        return n + (spec.dir == Dir::Higher
                        ? " — below the original's, beyond what this comparison accepts; confirm "
                          "the application's requirement is covered from the datasheet"
                        : " — above the original's, beyond what this comparison accepts; confirm "
                          "the application tolerates it from the datasheet");
    }
    const std::string sv = stated_value_text(cand, spec.key, unit),
                      ov = stated_value_text(original, spec.key, unit);
    if (sv.empty() || ov.empty()) return std::nullopt;
    return label + " differs: the substitute's " + sv + " against the original's " + ov +
           " — not a match for the original; confirm the design accepts it";
}

// A critical rating (critical_ratings) as the notes and the reject text name it, with its unit.
inline std::pair<const char*, const char*> critical_rating_name(const std::string& key) {
    static const std::map<std::string, std::pair<const char*, const char*>> kWhat = {
        {"vds", {"drain-source voltage rating", "V"}},
        {"id", {"continuous drain current rating", "A"}},
        {"vrrm", {"reverse voltage rating", "V"}},
        {"if_avg", {"average forward current rating", "A"}},
        {"rectified_output_current", {"bridge rectified output current rating", "A"}},
        {"voltage", {"rated voltage", "V"}},
        {"vces", {"collector-emitter voltage rating", "V"}},
        {"vceo", {"collector-emitter voltage rating", "V"}},
        {"ic", {"continuous collector current rating", "A"}},
        {"max_continuous_dc_voltage", {"maximum continuous DC voltage", "V"}},
        {"max_continuous_ac_voltage", {"maximum continuous AC voltage", "V"}},
        {"energy_absorption", {"energy rating", "J"}},
        {"energy_absorption_2ms", {"energy rating (2 ms)", "J"}}};
    return kWhat.at(key);
}
// The reject text for a hard rating that falls short: which one, and both values (ABT #4147:
// V10P75P, 102 Vdc, refused CV75K14BL1, 100 Vdc, as "falls far below" with no figure).
inline std::string rating_shortfall_reason(const std::string& what, const std::string& unit,
                                           double o, double s) {
    const std::string u = unit.empty() ? "" : " " + unit;
    char b[256];
    std::snprintf(b, sizeof b, ": the substitute's %g%s is below the original's %g%s", s,
                  u.c_str(), o, u.c_str());
    return "a critical rating does not cover the original's — " + what + b +
           (o != 0.0 ? " (" + signed_pct(100.0 * (s / o - 1.0)) + ")" : std::string());
}

// Score one candidate against the original. Returns a per-candidate JSON verdict.
inline json score_candidate(const std::string& cat, const json& original_stated,
                            const json& cand_stated, const Options& opt) {
    // A package only the orderable codes state joins the spec here (ABT #3642).
    const OrderCodePackage o_order = order_code_package(cat, original_stated),
                           s_order = order_code_package(cat, cand_stated);
    const json& original = o_order.spec ? *o_order.spec : original_stated;
    const json& cand = s_order.spec ? *s_order.spec : cand_stated;
    json out;
    out["mpn"] = str(cand, "mpn");
    // Optional caller-supplied identity, echoed verbatim. Two vendors can ship
    // the same MPN string, so a caller that needs to map a result back to its
    // own row passes a key rather than overloading `mpn` — `mpn` must stay the
    // REAL part number, because the AEC-Q and rated-voltage gates decode it.
    //
    // The field is `_key`, deliberately underscore-prefixed: it previously used
    // `id`, which COLLIDES with the MOSFET drain-current parameter of the same
    // name. The identity string overwrote the current, num() then read a string
    // as absent, and the drain-current comparison silently disabled itself — a
    // 31 A part ranked top against a 200 A original. A datasheet parameter will
    // never be named with a leading underscore, so the namespace is safe.
    if (!str(cand, "_key").empty()) out["_key"] = str(cand, "_key");
    // Guard the class of bug rather than just this instance: a caller that puts
    // a STRING where a physical parameter is expected has masked that parameter,
    // and num() would read it as simply absent — the comparison then disables
    // itself in silence. Say so instead.
    for (const bool bridge_set : {false, true})
        for (const auto& r : critical_ratings(cat, bridge_set)) {
            auto it = cand.find(r.key);
            if (it != cand.end() && it->is_string())
                throw std::invalid_argument(std::string("cross_reference: '") + r.key +
                                            "' is a numeric parameter for category '" + cat +
                                            "' but was given a string — a caller key must not "
                                            "reuse a parameter name (use `_key`)");
        }
    double penalty = 0.0;
    // The right-sizing cost of a rating above its requirement. Resistors and capacitors pay none
    // for a surplus within the 0.5 % rounding rule (decision 2026-12-25, ABT #4170).
    auto overdim_penalty = [&](std::optional<double> required, std::optional<double> actual) {
        if ((cat == "resistor" || cat == "capacitor") && required && actual &&
            rounding_surplus(*required, *actual))
            return 0.0;
        return over_dimensioning_penalty(required, actual, 1.0);
    };
    std::string status = "recommended";
    json params = json::array();
    std::vector<std::string> notes;
    // A parameter whose absence disqualifies was absent on the substitute — an
    // unknown, not a regression, so it caps the grade rather than reading as one.
    bool missing_required_data = false;
    // A resistor's power at the original's rating temperature is not on the substitute's
    // record (see power_at_rating_temperature): UNVERIFIED, and the grade cannot be drop_in.
    bool power_basis_unverified = false;
    // SMD vs through-hole could not be established for this pair (compare_mount Unknown).
    bool mount_unverified = false;
    // The part says production, every one of its orderable codes says otherwise (ABT #4012).
    bool lifecycle_contradiction = false;
    // A bare die against a record stating no package, case or mount (ABT #3763): WARN, capped
    // at major_review.
    bool bare_die_unstated = false;
    // An original's AC rating the substitute does not state (owner 2026-11-14): capped
    // minor_review like a missing primary rating.
    bool ac_rating_unverified = false;
    // A primary current rating (MOSFET Id, diode If(AV), IGBT Ic) stated by one record only
    // (owner 2026-11-13, Y1): UNVERIFIED with a note, capped at minor_review.
    bool current_rating_one_sided = false;
    // A HARD critical rating (critical_ratings, hard = true) the original states and the
    // substitute's record does not (owner 2026-11-15, Qarlos: varistor 471KD20-P7.5 ->
    // V300LA20CP was drop_in with its Vdc max unverified and no note). The rule Y1 applies to
    // the one-sided current ratings: capped at minor_review, with a note naming the rating.
    bool hard_rating_unverified = false;
    // A cable core's cable diameter or pass count the substitute does not state while the
    // original does (owner 2026-11-14): UNVERIFIED, capped at minor_review.
    bool cable_core_unverified = false;
    // A transformer whose turns ratio NEITHER record states (owner 2026-11-21, C4): UNVERIFIED,
    // capped at minor_review, with a note telling the user to confirm the ratio.
    bool turns_ratio_unstated_both = false;
    // Two zeners whose Vz are stated at different test currents (owner 2026-11-21, C3):
    // zener_voltage UNVERIFIED, capped at minor_review.
    bool zener_iz_unverified = false;
    // A zener original whose Vz the substitute is not verified against (any UNVERIFIED
    // zener_voltage verdict; owner 2026-11-29, ABT #2625): Vz is the axis a zener match turns
    // on, so it is capped at minor_review — never drop_in.
    bool zener_vz_unverified = false;
    // Primary ratings the ORIGINAL does not state and the substitute does (owner 2026-11-13,
    // Y2; is_primary_rating): each candidate is capped at minor_review with a note.
    std::vector<std::string> orig_unstated_primary;
    std::vector<std::string> orig_withdrawn_primary;  // ABT #4125: "<rating> of 600 V is withdrawn..."
    auto orig_unstated = [&](const std::string& key) {
        const std::string l = primary_rating_label(key);
        if (const std::string w = withdrawn_rating_text(cat, key, original); !w.empty()) {
            if (std::find(orig_withdrawn_primary.begin(), orig_withdrawn_primary.end(),
                          l + " " + w) == orig_withdrawn_primary.end())
                orig_withdrawn_primary.push_back(l + " " + w);
            return;
        }
        if (std::find(orig_unstated_primary.begin(), orig_unstated_primary.end(), l) ==
            orig_unstated_primary.end())
            orig_unstated_primary.push_back(l);
    };
    // Primary ratings stated by NEITHER record (owner decision 2026-11-14): each candidate is
    // capped at minor_review with a note naming the axes. This reverses, for primary axes
    // only, the 2026-11-12 rule "missing data on both sides is not capped": a drop_in claims
    // the axis the match turns on was compared, and here it never was. Scoped (owner
    // 2026-11-14) to the axes that are a real datasheet rating for the original's technology:
    // both_unknown_cap_applies holds the one table. Secondary axes stay uncapped, and the
    // footprint keeps its own owner rules (N1b: neither side states a land -> uncapped).
    std::vector<std::string> both_unstated_primary;
    auto both_unstated = [&](const std::string& key) {
        static const std::map<std::string, std::string> kCurrent = {
            {"id", "continuous drain current (Id)"},
            {"if_avg", "average forward current (If(AV))"},
            {"rectified_output_current", "bridge rectified output current (Io)"}};
        const std::string tech =
            cat == "magnetic" ? str(original, "device_type") : str(original, "technology");
        if (!both_unknown_cap_applies(cat, key, tech)) return;
        const auto c = kCurrent.find(key);
        const std::string l = c != kCurrent.end() ? c->second : primary_rating_label(key);
        if (std::find(both_unstated_primary.begin(), both_unstated_primary.end(), l) ==
            both_unstated_primary.end())
            both_unstated_primary.push_back(l);
    };
    // Y4: one note and one small penalty per grossly over-rated primary V / A rating.
    // The note promises only what the penalty does (Qarlos r32, seed 35132627): it said
    // "ranked after closer-rated parts", yet SRU6013-1R0Y's 13 A VLS6045EX-1R0N-H ranked
    // FIRST, because every closer-rated part was a smaller body (footprint WARN, a larger
    // penalty). A penalty orders otherwise equal parts; it is not a sort tier. The same
    // holds for the no-physical-data note below (RN73H2ETTD8763F50: 2nd of 5).
    //
    // A capacitor's note claims a bigger body only when the records establish one (ABT #3080,
    // #3097, #3131; the batch's R4 rule, "a note only states what the records support"):
    // GRM2195C1H123JA01D (0805, 2.0 x 1.25 mm) for 0805Y0160123JCR, B32642B1153J000 (18 x 6 x
    // 11 mm) for FKP1G021504C00JJ00 (18 x 6 x 12.5 mm) and PFR5151J400J11L4BULK for
    // FKP2D001501D00KSC9 (both 7.2 x 4.5 x 6 mm) were all told "a bigger body ... likely". The
    // note is written here with the cost claim only, and the body claim is added once the
    // physical-fit block has compared the bodies (over_rating_body_bigger, below): a land that
    // overflows the original's (footprint tier one_size_larger / overflows) or a taller body
    // (height_fit taller / much_taller). A body the records show to be no larger, or one they
    // cannot compare, gets no body claim.
    // The same rule holds for a resistor's power and a magnetic's (or chip bead's) current
    // over-rating (Alf 2026-12-08, ABT #3407, #3353): MFS1/2CC1583D for RNC55H1583BSRSL and
    // NLCV25T-R22M-EFR for LQW2UASR22F0C (the same length and width) were told "a bigger body".
    std::vector<std::pair<std::string, std::string>> over_rating_body_notes;
    bool over_rating_body_bigger = false;
    auto gross_over_rating = [&](const std::string& key, std::optional<double> o,
                                 std::optional<double> s) {
        if (!o || !s || !(*o > 0) || !(*s > kGrossOverRatingFactor * *o)) return;
        static const std::map<std::string, std::pair<const char*, const char*>> kWhat = {
            {"vds", {"drain-source voltage rating", "V"}},
            {"id", {"continuous drain current rating", "A"}},
            {"vrrm", {"reverse voltage rating", "V"}},
            {"if_avg", {"average forward current rating", "A"}},
            {"rectified_output_current", {"bridge rectified output current rating", "A"}},
            {"voltage", {"rated voltage", "V"}},
            {"vces", {"collector-emitter voltage rating", "V"}},
            {"vceo", {"collector-emitter voltage rating", "V"}},
            {"ic", {"continuous collector current rating", "A"}},
            {"max_continuous_dc_voltage", {"maximum continuous DC voltage", "V"}},
            {"max_continuous_ac_voltage", {"maximum continuous AC voltage", "V"}},
            {"energy_absorption", {"energy rating", "J"}},
            {"energy_absorption_2ms", {"energy rating (2 ms)", "J"}},
            {"saturation_current", {"saturation current", "A"}},
            {"rated_current", {"rated current", "A"}},
            {"rated_current_A", {"rated current", "A"}},
            {"rated_voltage_V", {"rated voltage", "V"}},
            // A resistor's power rating (owner 2026-11-14): a 35 W power resistor for a 50 mW
            // chip is the same over-rating — a bigger body and more cost (no capacitance claim).
            {"power_rating", {"power rating", "W"}}};
        const auto it = kWhat.find(key);
        if (it == kWhat.end()) return;
        penalty += opt.gate_weight * kGrossOverRatingPenalty;
        // A capacitor's capacitance is its stated, compared primary value (the value row), so
        // a higher voltage rating promises no "more capacitance" there (ABT #2782 / #2785:
        // C0805X220M3HAC7800, 22 pF against a 22 pF 1500 V DK11XEA220K86HAH01).
        // A capacitor, resistor or magnetic (chip bead included) claims the bigger body only once
        // the records show one (body_claim_after_fit, below; ABT #3080, #3407, #3353): `likely`
        // is then the claim without it, and `likely_body` the one swapped in.
        const bool body_claim_after_fit = cat == "capacitor" || cat == "resistor" ||
                                          cat == "magnetic" || cat == "chipBead";
        const char* likely_body = cat == "capacitor" || key == "power_rating"
                                      ? "a bigger body and higher cost are likely"
                                      : "a bigger body, higher cost and more capacitance are "
                                        "likely";
        const char* likely = cat == "capacitor"        ? "higher cost is likely"
                             : key == "power_rating" ? (body_claim_after_fit
                                                            ? "higher cost is likely"
                                                            : likely_body)
                             : body_claim_after_fit ? "higher cost and more capacitance are "
                                                      "likely"
                                                    : likely_body;
        char b[320];
        std::snprintf(b, sizeof b,
                      "%s %g %s is %.3gx the original's %g %s — far above what the original is "
                      "rated for (more than %gx): %s; a ranking penalty, so it ranks after an "
                      "otherwise equal closer-rated part",
                      it->second.first, *s, it->second.second, *s / *o, *o, it->second.second,
                      kGrossOverRatingFactor, likely);
        notes.push_back(b);
        if (body_claim_after_fit) {
            char w[400];
            std::snprintf(w, sizeof w,
                          "%s %g %s is %.3gx the original's %g %s — far above what the original "
                          "is rated for (more than %gx): %s (the recorded body is bigger than "
                          "the original's: see the footprint / height rows); a ranking penalty, "
                          "so it ranks after an otherwise equal closer-rated part",
                          it->second.first, *s, it->second.second, *s / *o, *o,
                          it->second.second, kGrossOverRatingFactor, likely_body);
            over_rating_body_notes.emplace_back(b, w);
        }
    };
    // Direction bookkeeping: on each directional parameter we could compare,
    // did the substitute come out strictly ahead of the original, or behind?
    int better = 0, worse = 0;
    // A direction computed on the axes that happened to be present is not a verdict when
    // the axis the match TURNS ON was not among them. The case is specific: the SUBSTITUTE
    // states a hard-gate parameter and the ORIGINAL's record does not. The mirror image —
    // original states it, substitute silent — already rejects above, and when NEITHER states
    // it the axis is missing identically for every candidate, so it cannot skew one against
    // another. Only here did the ranker hold a real number it had no basis to judge, and
    // "upgrade" would be a claim about a comparison that never happened.
    bool direction_blind = false;
    std::vector<std::string> blind_axes;
    // A varistor pair whose energy ratings are stated at different pulses (ABT #4024): neither
    // better nor worse is known, so a reassuring direction reads 'unknown', as for direction_blind.
    bool energy_pulse_blind = false;
    // Isat on both sides but at criteria that cannot be brought together (ABT #2042): the
    // same blindness, with its own note (written where it is detected).
    bool isat_basis_blind = false;
    // Magnetics: a key electrical axis the ORIGINAL states and the substitute's record does
    // not (rated current, DCR, SRF; Isat in that position already rejects). The axis stays
    // UNVERIFIED, and a direction drawn from the remaining axes would claim the substitute
    // is not behind on it: LQW04AN47NH20D came back 'upgrade' for CWW0402-47RGS on its rated
    // current alone, with the original's 0.83 ohm DCR and 2.1 GHz SRF unanswered (Qarlos
    // 2026-11-09, seed 20784754). Chip beads and signal CMCs (impedance model) take the same
    // rule. Rule: any such axis turns 'upgrade' / 'equivalent' into
    // 'unknown', exactly as direction_blind does; a measured regression still stands.
    std::vector<std::string> magnetic_unweighed;
    // Timing: the frequency tolerance or stability the ORIGINAL states and the substitute's
    // record does not. The grade is untouched (owner: stability / tolerance unstated is a
    // secondary axis, note only), but the direction follows the magnetic rule above: an
    // 'upgrade' drawn from the supply range alone claimed the TCXO was not behind on the
    // accuracy it exists for (AVTX-13-E-40.000MHZ-E05, +/-0.5 ppm -> ECS-TXO-25CSMV-400-AN-TR,
    // no stability on record; Qarlos r20 28744158). 'upgrade' / 'equivalent' -> 'unknown'.
    bool timing_accuracy_unweighed = false;
    // The RMS phase jitter the ORIGINAL states and the substitute's record does not (ABT #3243):
    // the same rule as the accuracy above — note only, grade untouched, 'upgrade' / 'equivalent'
    // -> 'unknown' (XLL736408.000000I came back 'equivalent' for the 125 fs AX7DAF1-408.0000T).
    bool timing_jitter_unweighed = false;
    // The same rule for the pull range the ORIGINAL states and the substitute's record does not
    // (ABT #3652).
    bool timing_pull_unweighed = false;
    // A connector's rated voltage the ORIGINAL states and the substitute's record does not (ABT
    // #2857: Samtec TW-32-09-F-S-235-090, 350 V, took TE 6600330-9, no voltage on record, as
    // 'upgrade' with no word on the voltage). R1: UNVERIFIED with a note naming the original's
    // rating; R4: 'upgrade' / 'equivalent' would claim the substitute is not behind on a primary
    // rating never weighed, so either reads 'unknown'. No new cap (the one-sided rated voltage
    // keeps the cap it has, none: see the grade table).
    bool connector_voltage_unweighed = false;
    // The same rule for a ceramic resonator's resonant impedance (ABT #3426).
    bool timing_impedance_unweighed = false;
    // A crystal's load capacitance stated by one record only (ABT #2656). CL is one of the
    // timing family's hard-gate specs (web/src/crossref.js hardKeys) — a crystal oscillates on
    // its marked frequency only AT its CL — so an unchecked CL takes the rule the other
    // unverified hard gates take (hard_rating_unverified, zener_vz_unverified): capped at
    // minor_review, never drop_in, and the direction 'unknown' (the magnetic_unweighed rule:
    // 'upgrade' would claim the substitute is not behind on the axis the match turns on).
    bool crystal_cl_unverified = false;
    // A magnetic's rated current stated by the original and absent from the substitute's
    // record (owner, 2026-11-13; precedent: capacitor ESR absent): the FAIL-sized penalty so
    // a part that states its rating ranks first, a note, the direction 'unknown' (as for the
    // other unweighed axes above), and NO demotion and NO cap. 744766115 (0.6 A) took
    // AMT45S-150-2P-TL000, whose record states no rated current, ahead of B82432T1153K000
    // (0.902 A stated; Qarlos r14 25916475). Magnetics only: chip beads share the axis in the
    // code (same PARAM_SPECS row and hard-param set) but the owner's decision names
    // magnetics, so a bead keeps the unweighed treatment.
    bool magnetic_rated_absent = false;
    // ... and the substitute's record states no saturation current either (Alf 2026-12-25, ABT
    // #4135): nothing on record says what current it carries, so the grade is capped at
    // major_review. IHDM1008BCEV3R3M30 (70 A) listed four chips stating no current at all as
    // minor_review, above SPM12565VT-3R3M-D, major_review for the Isat it does state. An Isat
    // read off the record's own L(I) curve counts as stated. Magnetics only, as above.
    bool magnetic_no_current_data = false;
    // A magnetic's saturation current stated by NEITHER record (see the PARAM_SPECS loop): the
    // axis the match turns on was never compared, so 'upgrade' / 'equivalent' would be a claim
    // about a comparison not made — the direction is 'unknown' (owner, 2026-11-13).
    bool isat_unstated_both = false;
    // The trr of an ultrafast / fast-recovery / switching diode, missing from the substitute's
    // record (ABT #3442): demoted, and the direction 'unknown'.
    bool diode_trr_unweighed = false;
    auto note_direction = [&](Dir dir, std::optional<double> o, std::optional<double> s) {
        if (!o || !s || *o <= 0 || *s <= 0) return;
        const double ratio = *s / *o;
        if (ratio > 1.05) (dir == Dir::Higher ? better : worse)++;
        else if (ratio < 0.95) (dir == Dir::Higher ? worse : better)++;
    };

    // `unverifiable`: the candidate is rejected because a datum the match needs is ABSENT
    // (no land pattern on record, a hard-gate parameter missing), not because a compared
    // parameter came out worse. Its direction is then 'unknown': 'downgrade' claimed a
    // regression nobody measured (Qarlos r17 27173223: AISC-0402HP-21NJ-T -> AC2218SQ-23NG,
    // rejected for no dimensions, read 'downgrade' though its every compared parameter was
    // equal or better).
    auto reject = [&](const std::string& reason, bool unverifiable = false) {
        out["status"] = "no_substitute";
        out["reason"] = reason;
        out["penalty"] = 1e9;
        out["params"] = params;
        if (!notes.empty()) out["notes"] = notes;
        // A rejected candidate still carries grade/direction so every row in the
        // result has the same shape — a consumer should never have to special-case
        // the rejects to render a table.
        out["grade"] = "no_substitute";
        out["direction"] = unverifiable ? "unknown" : "downgrade";
        return out;
    };
    auto demote = [&] {
        if (status == "recommended") status = "partial";
    };

    // ── primary value ────────────────────────────────────────────────────────
    const auto o_val = num(original, "value_si"), s_val = num(cand, "value_si");
    const auto o_tol = num(original, "tolerance_pct"), s_tol = num(cand, "tolerance_pct");
    bool has_pv = false;
    // The original's tolerance bounds the pass window where the tolerance IS the
    // value's guarantee (resistors): a 0.25 % part cannot have a 0.93 % shift
    // called a drop-in on the strength of a catalogue-wide +/-1 % band.
    // Magnetics (owner 2026-11-13, R1): the original's STATED inductance band — the record's
    // inductance minimum / maximum, as percent below / above the nominal, possibly asymmetric —
    // bounds the PASS window the way a resistor's tolerance does. No band stated: the
    // category's +/-15 % window stands.
    const auto o_band_minus = num(original, "tolerance_minus_pct"),
               o_band_plus = num(original, "tolerance_plus_pct");
    const bool magnetic_band =
        cat == "magnetic" && tolerance_band_stated(o_band_minus, o_band_plus);
    // Capacitors (owner 2026-11-13, Z4): the original's STATED capacitance band (the row's
    // capacitance minimum / maximum in farads, as percent below / above its nominal) bounds the
    // PASS window the same way. Narrowed here, not in primary_value_spec("capacitor"), whose
    // 0.90-1.50 window the golden table pins; it only ever narrows, so a -20/+80 % part keeps
    // the 1.50 top. No band stated: the 0.90-1.50 window stands.
    std::optional<double> cap_band_minus, cap_band_plus;
    if (cat == "capacitor" && o_val && *o_val > 0) {
        const auto lo = num(original, "capacitance_min"), hi = num(original, "capacitance_max");
        if (lo && hi) {
            cap_band_minus = (1.0 - *lo / *o_val) * 100.0;
            cap_band_plus = (*hi / *o_val - 1.0) * 100.0;
        }
    }
    const bool capacitor_band =
        cat == "capacitor" && tolerance_band_stated(cap_band_minus, cap_band_plus);
    auto pv = magnetic_band
                  ? score_primary_value(cat, o_val, s_val, has_pv, o_band_minus, o_band_plus)
                  : score_primary_value(cat, o_val, s_val, has_pv, o_tol);
    if (capacitor_band) {
        PrimaryValueSpec cs{};
        has_pv = primary_value_spec(cat, cs);
        cs.tight_lo = std::max(cs.tight_lo, 1.0 - *cap_band_minus / 100.0);
        cs.tight_hi = std::min(cs.tight_hi, 1.0 + *cap_band_plus / 100.0);
        pv = score_range(o_val, s_val, cs.tight_lo, cs.tight_hi, cs.accept_lo, cs.accept_hi);
    }
    // A capacitance outside the original's stated band (inside the accept window): WARN with a
    // note, ranked after the in-tolerance candidates (the "value_differs" tier), as for an
    // inductance.
    bool capacitance_off_band = false;
    if (capacitor_band && has_pv && pv.verdict != FAIL && o_val && s_val && *s_val > 0 &&
        outside_band(*s_val / *o_val, *cap_band_minus, *cap_band_plus)) {
        capacitance_off_band = true;
        pv.verdict = WARN;
    }
    // An inductance outside the original's stated band (but inside the accept window) is a
    // different value: WARN (score_range already said so), ranked after every in-band and
    // exact-value candidate — the resistor near-value sort tier ("value_differs"). Grade and
    // direction are left to the WARN itself, as for an off-nominal zener.
    bool inductance_off_band = false;
    if (magnetic_band && has_pv && pv.verdict != FAIL && o_val && s_val && *o_val > 0 &&
        *s_val > 0 && outside_band(*s_val / *o_val, *o_band_minus, *o_band_plus)) {
        inductance_off_band = true;
        pv.verdict = WARN;
    }
    // Resistors: a different NOMINAL resistance is a different part, whatever the
    // tolerance bands say. The ±5 % pool window keeps near values on offer as
    // alternatives, but every one is a WARN on value, capped at major_review, never
    // read as upgrade/equivalent, and ranked after every exact-value candidate
    // (cross_reference sorts on "value_differs" before penalty — a tier, not a
    // penalty constant another term could outweigh). The shared primitive
    // primary_value_spec("resistor") is untouched: this is a Kelvin ranking rule.
    bool value_differs = false;
    if (has_pv && cat == "resistor" && pv.verdict != FAIL && o_val && s_val && *o_val > 0 &&
        std::fabs(*s_val / *o_val - 1.0) > kResistanceIdentityRelEps) {
        value_differs = true;
        pv.verdict = WARN;
    }
    if (has_pv) {
        params.push_back({{"name", "value"}, {"verdict", pv.verdict}});
        if (pv.verdict == FAIL) return reject("primary value out of range");
        // The original states its primary value and the substitute's record none (ABT #3934;
        // decision 2026-12-22): the consequence of any missing required datum — FAIL penalty,
        // capped at major_review, noted. It scored 0 and ranked above stated near values.
        // Not a chip bead: its primary value is |Z| (impedance_100mhz / impedance_peak), whose
        // absence its own rows already treat this way; a bead's inductance is no requirement.
        if (cat != "chipBead" && o_val && !s_val) {
            demote();
            missing_required_data = true;
            penalty += opt.gate_weight * kVerdictFailPenalty;
            const char* what = cat == "resistor"    ? "resistance"
                               : cat == "capacitor" ? "capacitance"
                               : cat == "magnetic"  ? "inductance"
                               : cat == "varistor"  ? "varistor voltage"
                                                    : "primary value";
            notes.push_back(std::string("substitute's record carries no ") + what +
                            " — the original states one, and it is the value the part is chosen "
                            "for, so the match is not established; confirm it from the datasheet "
                            "before this swap");
        }
        penalty += opt.primary_weight * pv.penalty;
        // Inside the accepted window the primary score is flat, so a 20 uH part
        // tied an exact 22 uH one and the footprint decided. For RANKING the
        // value always pulls, if gently (the shared primitive stays unchanged).
        if (o_val && s_val && *o_val > 0 && *s_val > 0)
            penalty += opt.primary_weight * kPrimaryProximity * std::fabs(std::log(*s_val / *o_val));
        // The capacitor window allows up to 1.5x on purpose (more bulk C is
        // usually fine), but "recommended" means a drop-in, and a +42 % value is
        // one only where the capacitance is bulk or decoupling — never in a
        // timing, filter or compensation role, which the ranker cannot see.
        if (cat == "capacitor" && pv.verdict == PASS && o_val && s_val && *o_val > 0 &&
            *s_val / *o_val > kCapDropInMaxRatio) {
            demote();
            notes.push_back(signed_pct((*s_val / *o_val - 1.0) * 100.0) +
                            " more capacitance than the original — fine for bulk or decoupling, "
                            "not where the value sets a timing, filter or compensation point");
        }
        if (pv.verdict == WARN) {
            demote();
            // Say WHAT moved and by how much. A bare "value: warn" left the row
            // silent about the one parameter the part exists for, so a shifted
            // value read exactly like an exact-value match (ABT #497).
            if (o_val && s_val && *o_val > 0) {
                const double shift = (*s_val / *o_val - 1.0) * 100.0;
                std::string note = signed_pct(shift) + " shift from the original's nominal value";
                if (o_tol && *o_tol > 0 && std::fabs(shift) > *o_tol) {
                    note += "; the original is a " + plain_pct(*o_tol) +
                            " part, so this sits outside the band it guarantees";
                    // The stronger claim — that no unit of either part can meet the
                    // other's spec — is about the GUARANTEED bands, so it is tested
                    // on the bands themselves rather than on the nominal shift.
                    if (s_tol && *s_tol >= 0 &&
                        (*s_val * (1.0 + *s_tol / 100.0) < *o_val * (1.0 - *o_tol / 100.0) ||
                         *s_val * (1.0 - *s_tol / 100.0) > *o_val * (1.0 + *o_tol / 100.0)))
                        note += " and the two guaranteed windows do not overlap";
                    note += " — not a drop-in anywhere the value sets a ratio or a reference";
                }
                notes.push_back(note);
            }
            if (inductance_off_band) {
                const double m = *o_band_minus, pl = *o_band_plus;
                const std::string band =
                    std::fabs(m - pl) < 0.005 ? "+/-" + plain_pct(m)
                                              : "+" + plain_pct(pl) + " / -" + plain_pct(m);
                char buf[160];
                std::snprintf(buf, sizeof buf, "inductance %.4g H against the original's %.4g H",
                              *s_val, *o_val);
                notes.push_back(std::string(buf) + " (" +
                                signed_pct((*s_val / *o_val - 1.0) * 100.0) +
                                "): outside the original's stated " + band +
                                " tolerance — a different inductance value, ranked after the "
                                "in-tolerance candidates; check the circuit tolerates it");
            }
            if (capacitance_off_band) {
                const double m = *cap_band_minus, pl = *cap_band_plus;
                const std::string band =
                    std::fabs(m - pl) < 0.005 ? "+/-" + plain_pct(m)
                                              : "+" + plain_pct(pl) + " / -" + plain_pct(m);
                char buf[160];
                std::snprintf(buf, sizeof buf, "capacitance %.4g F against the original's %.4g F",
                              *s_val, *o_val);
                notes.push_back(std::string(buf) + " (" +
                                signed_pct((*s_val / *o_val - 1.0) * 100.0) +
                                "): outside the original's stated " + band +
                                " tolerance — a different capacitance value, ranked after the "
                                "in-tolerance candidates; check the circuit tolerates it");
            }
            if (value_differs)
                notes.push_back("nominal resistance differs: " + ohms(*o_val) + " -> " +
                                ohms(*s_val) + " (" + signed_pct((*s_val / *o_val - 1.0) * 100.0) +
                                ") — a different value, an alternative only");
        }
    }

    // ── construction family (hard) ───────────────────────────────────────────
    // A parametric match across families is not a substitution: a 10 uF ceramic
    // and a 10 uF tantalum share every catalogue column and have different
    // failure modes, ESR, derating and bias behaviour.
    if (cat == "capacitor") {
        std::string conflict = cap_family_conflict(cap_family(str(original, "technology")),
                                                   cap_family(str(cand, "technology")));
        // A family of unstated sub-type ("ceramic" with no class) still has a
        // construction: ceramic against film or electrolytic is a different part
        // whatever the class. Compare the coarse groups when the fine families
        // could not be told apart.
        if (conflict.empty()) {
            const std::string og = cap_group(str(original, "technology")),
                              sg = cap_group(str(cand, "technology"));
            if (!og.empty() && !sg.empty() && og != sg)
                conflict = og + " replaced by " + sg + ": a different capacitor construction";
        }
        if (!conflict.empty()) {
            params.push_back({{"name", "family"}, {"verdict", FAIL}});
            notes.push_back(conflict);
            return reject("different capacitor construction family");
        }
    }
    // ── line-safety approval class (IEC 60384-14 X1/X2/X3, Y1/Y2/Y3/Y4) ──────
    // A capacitor across the mains is chosen for its APPROVAL, and the approval is
    // not a number the ranker can trade against another number: X1 -> X2 halves the
    // impulse the part must survive in the place where a shorted capacitor starts a
    // fire. So a declared downgrade is a rejection, not a penalty.
    //
    // The gate is self-selecting on the ORIGINAL: it engages only when the original's
    // own series names a class, which is the only case where a safety approval is a
    // stated requirement. An ordinary 100 nF X7R chip never reaches it.
    //
    // The third outcome is the honest one and the common one. The catalogue has no
    // safety-class field (ABT #677) and the class is readable only from a series
    // name, so a substitute whose series says nothing cannot be checked. That is
    // UNVERIFIED — nothing was compared — and it carries the disqualifying
    // consequence rather than a verdict: demoted out of 'recommended', the FAIL's
    // penalty, the grade capped at major_review, and a note saying which approval
    // went unchecked. Silence used to read as agreement: the six KEMET R46 offered
    // for a WIMA MKP-X1 R were 'recommended' / 'drop_in' / 'upgrade' with voltage
    // "pass" and notes null (ABT #557).
    //
    // v20 (Qarlos 2026-11-09, seed 20784754): CAS now has the field — part.safetyClass.class —
    // and the spec carries it as `safety_class`. Vishay's F339MX252231KIM2T0 states x2 there,
    // 310 VAC, and no series name, so this gate never engaged and non-safety DC film parts came
    // back 'recommended'. Each side's class is read from the stated field when the record has
    // one, else from its series name as before. Rule (owner decision to confirm):
    //   * the original states no class (or states "none")  -> nothing is compared;
    //   * same or stricter class on the original's axis     -> pass (X1 covers X2, Y1 covers
    //     Y2; X never covers Y and Y is not read as covering X);
    //   * a lower class on that axis                        -> FAIL, rejected (as before);
    //   * the substitute's record STATES its class and it holds nothing on that axis (a stated
    //     Y2 or "none" against an X2 original)              -> FAIL, rejected like an identity
    //     mismatch: the record says what the part is certified as;
    //   * the substitute states no class anywhere           -> UNVERIFIED with the FAIL's
    //     consequence (demoted, FAIL penalty, capped at major_review), as before. Rejecting
    //     this case outright is an open decision for the owner: it would overturn the ABT #557
    //     rule that an unstated class is an absence of evidence, not a mismatch.
    // The AC rating is part of the approval (IEC 60384-14 grants a class AT a rated AC
    // voltage), so for a class-stating original it is compared too: a substitute AC rating
    // below the original's is a FAIL and rejects; an unstated one is UNVERIFIED with the same
    // consequence as an unverified class. Equal or higher passes. The DC "voltage" row above
    // is not that rating and is never read as it.
    if (cat == "capacitor") {
        const std::string o_series = str(original, "family");
        const std::string o_token = str(original, "safety_class");
        const SafetyClass o_class =
            o_token.empty() ? safety_class(o_series) : safety_class_from_token(o_token);
        if (o_class.any()) {
            const std::string s_series = str(cand, "family");
            const std::string s_token = str(cand, "safety_class");
            const bool s_stated = !s_token.empty();
            const SafetyClass s_class =
                s_stated ? safety_class_from_token(s_token) : safety_class(s_series);
            struct AxisPair {
                char axis;
                std::optional<int> o, s;
            };
            const AxisPair axes[] = {{'X', o_class.x, s_class.x}, {'Y', o_class.y, s_class.y}};
            bool downgraded = false, unverified = false;
            for (const AxisPair& a : axes) {
                if (!a.o) continue;  // the original claims nothing on this axis
                if (!a.s && s_stated) {
                    downgraded = true;
                    notes.push_back(safety_class_not_held(a.axis, *a.o, s_token));
                } else if (!a.s) {
                    unverified = true;
                    notes.push_back(safety_class_unverified(a.axis, *a.o, s_series));
                } else if (*a.s < *a.o) {
                    downgraded = true;
                    notes.push_back(safety_class_downgrade(a.axis, *a.o, *a.s));
                }
            }
            params.push_back({{"name", "safety_class"},
                              {"verdict", downgraded ? FAIL : (unverified ? UNVERIFIED : PASS)}});
            if (downgraded) return reject("line-safety approval class downgrade");
            const auto o_ac = num(original, "voltage_ac"), s_ac = num(cand, "voltage_ac");
            bool ac_unverified = false;
            if (o_ac) {
                char buf[64];
                if (s_ac && *s_ac < *o_ac) {
                    params.push_back({{"name", "voltage_ac"}, {"verdict", FAIL}});
                    std::snprintf(buf, sizeof buf, "%g V AC vs the original's %g V AC", *s_ac,
                                  *o_ac);
                    notes.push_back(std::string("AC rating below the original's: ") + buf +
                                    " — the safety class is granted at its rated AC voltage, "
                                    "so the substitute is not approved for the original's mains");
                    return reject("AC voltage rating below a safety-class original's");
                }
                if (s_ac) {
                    params.push_back({{"name", "voltage_ac"}, {"verdict", PASS}});
                } else {
                    params.push_back({{"name", "voltage_ac"}, {"verdict", UNVERIFIED}});
                    ac_unverified = true;
                    std::snprintf(buf, sizeof buf, "%g V AC", *o_ac);
                    notes.push_back(std::string("the original is approved at ") + buf +
                                    "; the substitute's record states no AC rating, so its mains "
                                    "rating could not be compared (its DC rating is not that "
                                    "rating) — confirm it on the datasheet");
                }
            }
            if (unverified || ac_unverified) {
                demote();
                penalty += opt.gate_weight * kVerdictFailPenalty;
                missing_required_data = true;
            }
        } else if (const auto o_ac = num(original, "voltage_ac")) {
            // An original with no safety class that still states an AC rating (a film
            // capacitor rated 500 V DC / 250 V AC): the AC rating is a rating of its own, and
            // the DC one is not it. Qarlos r28 seed 33352234: Vishay MKP1847H61525JP4 (250 V
            // AC) took WIMA DC-LINK parts whose records state no AC rating, with no AC verdict
            // or note. Rule (owner 2026-11-14):
            //   * both stated -> compared like the rated voltage (the capacitor "voltage"
            //     critical rating: HigherBetter, WARN below 0.95x, FAIL below 0.9x rejects);
            //   * the substitute states none -> UNVERIFIED with a note, demoted and capped at
            //     minor_review like a missing primary rating (owner 2026-11-14), no penalty;
            //   * the original states none -> nothing is compared.
            const auto s_ac = num(cand, "voltage_ac");
            char buf[160];
            if (!s_ac) {
                params.push_back({{"name", "voltage_ac"}, {"verdict", UNVERIFIED}});
                ac_rating_unverified = true;
                demote();
                std::snprintf(buf, sizeof buf, "%g V AC", *o_ac);
                notes.push_back(std::string("the original is rated ") + buf +
                                "; the substitute's record states no AC rating, so its AC "
                                "rating could not be compared (its DC rating is not that "
                                "rating) — confirm it on the datasheet before an AC duty");
            } else {
                const auto v =
                    score_directional(o_ac, s_ac, Mode::HigherBetter, 0.95, 0.9);
                params.push_back({{"name", "voltage_ac"}, {"verdict", v.verdict}});
                if (v.verdict == FAIL || v.verdict == WARN) {
                    std::snprintf(buf, sizeof buf, "%g V AC against the original's %g V AC",
                                  *s_ac, *o_ac);
                    notes.push_back(std::string("AC rating below the original's: ") + buf +
                                    " — less margin to the circuit's AC voltage; confirm the "
                                    "application's worst-case AC voltage is covered");
                    if (v.verdict == FAIL)
                        return reject("AC voltage rating falls far below the original's");
                    demote();
                    penalty += opt.gate_weight * v.penalty;
                }
            }
        }
    }
    // A chip resistor ARRAY is not a discrete resistor: same body outline, a
    // different land pattern, and a rating that is per element rather than per
    // package. Surfaced rather than rejected — N discretes DO replace one array
    // once the board changes — so it lands as a FAIL on the device class, which
    // caps the grade at major_review and sinks the candidate below any genuine
    // array-for-array match.
    bool resistor_class_conflict = false;
    bool resistor_connection_unverified = false;
    bool resistor_count_one_sided = false;  // owner 2026-11-14: one-sided count caps minor_review
    if (cat == "resistor") {
        // Network structure (owner 2026-11-13, AA2; RAS 3ba21f6 electrical.numberOfElements /
        // elements[] / part.internalConnection). A STATED element count declares a network
        // and wins over the count a "0402x4" case string names; a record stating both, and
        // disagreeing, is a data defect: it is reported and its count is not chosen.
        struct NetCount {
            std::optional<double> n;  // the count, when the record settles one
            std::string defect;       // non-empty: the record contradicts itself
            bool stated = false;      // electrical.numberOfElements / elements[] on record
        };
        auto count_of = [](const json& p) {
            NetCount c;
            const auto stated = num(p, "number_of_elements");
            const auto from_case = case_resistor_element_count(str(p, "case_code"));
            c.stated = stated.has_value();
            if (stated && from_case && *stated != static_cast<double>(*from_case)) {
                char b[160];
                std::snprintf(b, sizeof b, "states %g elements but its case '%s' names %d",
                              *stated, str(p, "case_code").c_str(), *from_case);
                c.defect = b;
            } else if (stated) {
                c.n = stated;
            } else if (from_case) {
                c.n = static_cast<double>(*from_case);
            }
            return c;
        };
        const NetCount oc = count_of(original), sc = count_of(cand);
        const std::string conflict = resistor_network_conflict(
            oc.stated || declares_resistor_network(str(original, "family"), str(original, "mpn"),
                                                   str(original, "case_code")),
            sc.stated || declares_resistor_network(str(cand, "family"), str(cand, "mpn"),
                                                   str(cand, "case_code")));
        if (!conflict.empty()) {
            params.push_back({{"name", "configuration"}, {"verdict", FAIL}});
            demote();
            penalty += opt.gate_weight * kVerdictFailPenalty;
            notes.push_back(conflict);
            resistor_class_conflict = true;
        } else {
            // Both sides are networks (or neither declares one). Element count is an
            // identity: different -> rejected; one side unknown -> UNVERIFIED capped at
            // minor_review (owner 2026-11-14); a record whose stated count contradicts its own
            // case is a data defect and keeps the network cap (major_review).
            auto n_str = [](double v) {
                char b[32];
                std::snprintf(b, sizeof b, "%g", v);
                return std::string(b);
            };
            auto count_unverified = [&](const std::string& note, bool defect) {
                params.push_back({{"name", "number_of_elements"}, {"verdict", UNVERIFIED}});
                notes.push_back(note);
                demote();
                penalty += opt.gate_weight * kVerdictFailPenalty;
                if (defect)
                    missing_required_data = true;
                else
                    resistor_count_one_sided = true;
            };
            if (!oc.defect.empty() || !sc.defect.empty()) {
                std::string note = "data defect: ";
                if (!oc.defect.empty()) note += "the original's record " + oc.defect;
                if (!oc.defect.empty() && !sc.defect.empty()) note += "; ";
                if (!sc.defect.empty()) note += "the substitute's record " + sc.defect;
                count_unverified(note + " — the element count is not chosen between them; "
                                        "confirm it on the datasheet",
                                 true);
            } else if (oc.n && sc.n) {
                if (*oc.n == *sc.n) {
                    params.push_back({{"name", "number_of_elements"}, {"verdict", PASS}});
                } else {
                    params.push_back({{"name", "number_of_elements"}, {"verdict", FAIL}});
                    notes.push_back("number of resistor elements differs: the original holds " +
                                    n_str(*oc.n) + ", the substitute " + n_str(*sc.n) +
                                    " — a different land pattern and circuit, not a substitute");
                    return reject("a different number of resistor elements");
                }
            } else if (oc.n || sc.n) {
                count_unverified(
                    oc.n ? "the original's record states " + n_str(*oc.n) +
                               " resistor elements and the substitute's states no count — "
                               "confirm the substitute's element count and pinout from its "
                               "datasheet"
                         : "the substitute's record states " + n_str(*sc.n) +
                               " resistor elements and the original's states no count — "
                               "confirm the original's element count and pinout match",
                    false);
            }
            // Internal connection: the MOSFET / diode internal_connection rule, field for
            // field — both stated and different -> rejected; one-sided -> UNVERIFIED, capped
            // below drop_in (minor_review); neither -> silent.
            const std::string o = str(original, "internal_connection"),
                              s = str(cand, "internal_connection");
            if (!o.empty() && !s.empty()) {
                if (o == s) {
                    params.push_back({{"name", "internal_connection"}, {"verdict", PASS}});
                } else {
                    params.push_back({{"name", "internal_connection"}, {"verdict", FAIL}});
                    notes.push_back("internal connection differs: the original is '" + o +
                                    "', the substitute '" + s +
                                    "' — a different network circuit and pinout, not a "
                                    "substitute");
                    return reject("a different resistor network internal connection");
                }
            } else if (!o.empty() || !s.empty()) {
                params.push_back({{"name", "internal_connection"}, {"verdict", UNVERIFIED}});
                notes.push_back(o.empty()
                                    ? "the substitute's record states internal connection '" + s +
                                          "' and the original's states none — confirm the "
                                          "original's network circuit and pinout match"
                                    : "the original's record states internal connection '" + o +
                                          "' and the substitute's states none — confirm the "
                                          "substitute's network circuit and pinout from its "
                                          "datasheet");
                demote();
                penalty += opt.gate_weight * kVerdictWarnPenalty;
                resistor_connection_unverified = true;
            }
        }
    }
    // Anti-sulfuration is a CONSTRUCTION class, not a parameter. An ERJ-S and the
    // ordinary ERJ beside it share every catalogue column and both read
    // "thickFilm", so silence about it read as agreement and a plain chip came
    // back drop_in / recommended for an anti-sulfurated original (ABT #518). The
    // part still FITS — this is a reliability class, not a land pattern — so it
    // stays out of the footprint conflict above and caps the grade on its own.
    if (cat == "resistor" &&
        sulfur_resistant_by_design(str(original, "family"), str(original, "mpn"))) {
        const bool declared = declares_sulfur_resistance(str(cand, "family"), str(cand, "mpn"));
        params.push_back({{"name", "sulfur_resistance"}, {"verdict", declared ? PASS : FAIL}});
        if (!declared) {
            demote();
            penalty += opt.gate_weight * kVerdictFailPenalty;
            notes.push_back(sulfur_resistance_conflict(str(cand, "family")));
        }
    }
    // ── resistive element and stated function (Qarlos 2026-11-08) ────────────
    // R, P and tolerance are the same columns on a thin film, a thick film, a metal film and
    // a wirewound, and on a current-sense shunt or an anti-surge chip and the general-purpose
    // chip beside it — so silence about the class read as agreement: ERJ6DQJ1R5V (current
    // sensing) took SR0805JR-471R5L as drop_in, SG731JTTD4R7M (anti pulse) took AA0603 chips
    // as drop_in. Only what the RECORDS state is used (RAS part.technology; the function the
    // extractor read from technology/family/series/description), never the MPN.
    //   * Technology class differs (both stated): WARN + note — a different TCR, noise,
    //     stability and pulse behaviour, never a drop-in; the WARN counts as worse in the
    //     direction like any other (decision 2026-12-22, ABT #3935).
    //     Two exceptions, both because the enum value does not name an element: melf is a
    //     package, so it is not compared; and currentSenseShunt against a record whose
    //     function is ALSO current sensing (ERJ6DQ "Current Sensing Resistors Thick Film
    //     Type" against a thickFilm record whose series says current sensing) is the same
    //     class written two ways, so the function check below decides it alone.
    //   * The original states a function the substitute's record does not: FAIL + note,
    //     like the anti-sulfuration class above (major_review). A sense resistor's value is a
    //     measurement and a surge resistor's rating is its reason to exist; a substitute that
    //     does not claim either has not been shown to do the job, and a general-purpose chip
    //     under the original's surge fails open.
    if (cat == "resistor") {
        const std::string o_tech = str(original, "technology"), s_tech = str(cand, "technology");
        const bool both_sense = flag(original, "current_sense") && flag(cand, "current_sense");
        const bool comparable = !o_tech.empty() && !s_tech.empty() && o_tech != "melf" &&
                                s_tech != "melf" &&
                                !(both_sense && (o_tech == "currentSenseShunt" ||
                                                 s_tech == "currentSenseShunt"));
        // metalFilm and thinFilm are two labels for ONE construction (ABT #2653): a metal-film
        // resistor's element is a sputtered / evaporated metal (NiCr) thin film, and vendors file
        // the same leaded part under either word (YAGEO's MF0207 metal films read "thinFilm"
        // against SEI Stackpole's "metalFilm" RNMF). Calling the pair a different construction
        // class claimed TCR, noise and stability differences the labels do not carry; the
        // comparison is a PASS, with a note naming both labels. TCR, tolerance and the rest
        // are still graded on their own rows.
        auto film = [](const std::string& t) { return t == "metalFilm" || t == "thinFilm"; };
        if (comparable && o_tech != s_tech && film(o_tech) && film(s_tech)) {
            params.push_back({{"name", "technology"}, {"verdict", PASS}});
            notes.push_back("resistor technology labelled " + o_tech + " on the original and " +
                            s_tech + " on the substitute — the same metal thin-film "
                            "construction under two vendor labels");
        } else if (comparable && o_tech != s_tech) {
            params.push_back({{"name", "technology"}, {"verdict", WARN}});
            demote();
            penalty += opt.gate_weight * kVerdictWarnPenalty;
            notes.push_back("resistor technology differs: " + o_tech + " -> " + s_tech +
                            " — a different construction class, with different TCR, noise, "
                            "long-term stability and pulse behaviour; not a drop-in where the "
                            "original's construction was chosen for them");
        }
        struct Function {
            const char* key;
            const char* what;
        };
        for (const Function& f : {Function{"current_sense", "a current-sense resistor"},
                                  Function{"pulse_withstanding", "a pulse/surge-withstanding "
                                                                 "(anti-surge) resistor"}}) {
            if (!flag(original, f.key)) continue;
            const bool kept = flag(cand, f.key);
            params.push_back({{"name", f.key}, {"verdict", kept ? PASS : FAIL}});
            if (kept) continue;
            demote();
            penalty += opt.gate_weight * kVerdictFailPenalty;
            ++worse;  // a lost function is a regression, whatever the numbers say
            notes.push_back(std::string("the original is ") + f.what +
                            " by its record; the substitute's record states no such class (" +
                            (s_tech.empty() ? std::string("technology unstated") : s_tech) +
                            ") — confirm it from the datasheet before using it in that role");
        }
    }
    // A single-phase bridge rectifier is not a discrete diode: four dies on four
    // terminals (AC, AC, +, -), a Vf quoted per element against a path that runs
    // through two of them, and an If(AV) that is the bridge's OUTPUT current. It
    // takes the same treatment as the resistor array above — a FAIL on the device
    // class, which caps the grade at major_review — rather than a rejection, because
    // four discretes DO replace a bridge once the board changes (ABT #521).
    //
    // A RECORD-STATED bridge (part.internalConnection "bridge", ABT #2768, owner 2026-12-03)
    // is graded bridge-against-bridge only: its current rating is the rectified output
    // current Io, which has no per-diode meaning. A stated bridge against a non-bridge diode
    // (SAS: an unstated configuration is one die) is rejected either way round, never graded
    // per diode against a single die. Two stated bridges skip the case/MPN heuristic below.
    bool diode_class_conflict = false;
    bool diode_bridge_pair = false;
    if (cat == "diode") {
        const DiodeBridgeClass ob = diode_bridge_class(str(original, "internal_connection"));
        const DiodeBridgeClass sb = diode_bridge_class(str(cand, "internal_connection"));
        if (ob != sb) {
            params.push_back({{"name", "configuration"}, {"verdict", FAIL}});
            notes.push_back(
                ob == DiodeBridgeClass::Bridge
                    ? "the original is a single-phase BRIDGE RECTIFIER (four dies, AC-AC-+-- "
                      "terminals, rated by its rectified output current Io); this is not a "
                      "bridge, so it is not a substitute"
                    : "this is a single-phase BRIDGE RECTIFIER (four dies, AC-AC-+-- "
                      "terminals, rated by its rectified output current Io); the original is "
                      "not a bridge, so it is not a substitute");
            return reject("a bridge rectifier and a non-bridge diode are not substitutes");
        }
        diode_bridge_pair = (ob == DiodeBridgeClass::Bridge);
    }
    if (cat == "diode" && !diode_bridge_pair) {
        const std::string conflict =
            diode_configuration_conflict(str(original, "case_code"), str(original, "mpn"),
                                         str(cand, "case_code"), str(cand, "mpn"));
        if (!conflict.empty()) {
            params.push_back({{"name", "configuration"}, {"verdict", FAIL}});
            demote();
            penalty += opt.gate_weight * kVerdictFailPenalty;
            notes.push_back(conflict);
            diode_class_conflict = true;
        }
    }
    // An IGBT power module is not a discrete IGBT (declares_igbt_module, CrossRefClasses.hpp):
    // the bridge-rectifier treatment, field for field — a FAIL on the device class, the grade
    // capped at major_review, the footprint a different land pattern (Qarlos 2026-11-20,
    // NGTB35N65FL2WG -> DF100R07W1H5FPB53BPSA2).
    // One side a declared module, the other's case neither a module nor a discrete outline
    // (ABT #2672, igbt_configuration_unverified): the diode / MOSFET die-configuration rule for
    // a configuration stated on one side only — UNVERIFIED, a note, the warn penalty, and the
    // grade capped below drop_in (minor_review).
    bool igbt_class_conflict = false;
    bool igbt_config_unverified = false;
    if (cat == "igbt") {
        const std::string o_case = str(original, "case_code"), s_case = str(cand, "case_code");
        const std::string conflict = igbt_configuration_conflict(o_case, s_case);
        if (!conflict.empty()) {
            params.push_back({{"name", "configuration"}, {"verdict", FAIL}});
            demote();
            penalty += opt.gate_weight * kVerdictFailPenalty;
            notes.push_back(conflict);
            igbt_class_conflict = true;
        } else if (const std::string gap = igbt_configuration_unverified(o_case, s_case);
                   !gap.empty()) {
            params.push_back({{"name", "configuration"}, {"verdict", UNVERIFIED}});
            demote();
            penalty += opt.gate_weight * kVerdictWarnPenalty;
            notes.push_back(gap);
            igbt_config_unverified = true;
        }
    }
    // A pre-biased ("digital", BRT / RET) transistor carries its base network inside: R1 in
    // series with the base, R2 from base to emitter (SAS bjt.json electrical.biasResistors,
    // ABT #2445). It is not a drop-in for a plain BJT (the board has no base resistor, or the
    // drive was designed around the missing one), nor for a pre-biased part with other
    // resistors (the base current, and so whether it saturates, follows R1 and R2). The
    // IGBT module / discrete treatment: a FAIL on the row (configuration for plain vs
    // pre-biased, bias_r1 / bias_r2 for a different resistor), capped at major_review, not a
    // rejection — external resistors or a changed drive do make it work once the board changes.
    // R1 / R2 are compared exactly on their resolved values: they are E-series type values
    // (10k / 22k / 47k), and the min / max a record states are the spread of ONE type, not a
    // window inside which another type matches. One side unstated is UNVERIFIED, noted and
    // capped below drop_in. An omitted R2 on a pre-biased part is OPEN (bias_r2_open), a stated
    // value that is compared like any other.
    bool bjt_bias_unverified = false;
    if (cat == "bjt") {
        auto prebiased = [](const json& j) -> std::optional<bool> {
            auto it = j.find("prebiased");
            if (it == j.end() || !it->is_boolean()) return std::nullopt;
            return it->get<bool>();
        };
        auto ohm = [](double v) {
            char b[32];
            if (v >= 1e6) std::snprintf(b, sizeof b, "%g MOhm", v / 1e6);
            else if (v >= 1e3) std::snprintf(b, sizeof b, "%g kOhm", v / 1e3);
            else std::snprintf(b, sizeof b, "%g Ohm", v);
            return std::string(b);
        };
        // R2 as the record states it: a resistance, "open", or nothing (unknown).
        auto r2_text = [&](const json& j) -> std::string {
            if (flag(j, "bias_r2_open")) return "open";
            if (auto v = num(j, "bias_r2")) return ohm(*v);
            return "";
        };
        auto network = [&](const json& j) {
            const auto r1 = num(j, "bias_r1");
            const std::string r2 = r2_text(j);
            return "R1 " + (r1 ? ohm(*r1) : std::string("not stated")) + ", R2 " +
                   (r2.empty() ? std::string("not stated") : r2);
        };
        const auto op = prebiased(original), sp = prebiased(cand);
        if (op && sp && *op != *sp) {
            params.push_back({{"name", "configuration"}, {"verdict", FAIL}});
            demote();
            penalty += opt.gate_weight * kVerdictFailPenalty;
            notes.push_back(
                *op ? "the original is a pre-biased (resistor-equipped, 'digital') transistor (" +
                          network(original) +
                          "); the substitute is a plain BJT — the base resistors the original "
                          "carries inside must be added on the board; not a drop-in"
                    : "the substitute is a pre-biased (resistor-equipped, 'digital') transistor (" +
                          network(cand) +
                          "); the original is a plain BJT — its built-in resistors sit in a base "
                          "drive designed without them; not a drop-in");
        } else if (op && sp && *op) {
            // R1
            const auto o1 = num(original, "bias_r1"), s1 = num(cand, "bias_r1");
            if (o1 && s1) {
                const bool same = *o1 == *s1;
                params.push_back({{"name", "bias_r1"}, {"verdict", same ? PASS : FAIL}});
                if (!same) {
                    demote();
                    penalty += opt.gate_weight * kVerdictFailPenalty;
                    notes.push_back("built-in base resistor R1 differs: the original's is " +
                                    ohm(*o1) + ", the substitute's " + ohm(*s1) +
                                    " — a different base current at the same drive; not a "
                                    "drop-in");
                }
            } else {
                bjt_bias_unverified = true;
                params.push_back({{"name", "bias_r1"}, {"verdict", UNVERIFIED}});
                notes.push_back(
                    o1 ? "the original's built-in base resistor R1 is " + ohm(*o1) +
                             "; the substitute's record states no R1 — confirm it from the "
                             "datasheet"
                    : s1 ? "the substitute's built-in base resistor R1 is " + ohm(*s1) +
                               "; the original's record states no R1 — confirm both are the "
                               "same type"
                         : "neither record states the built-in base resistor R1 — confirm both "
                           "are the same type from the datasheets");
            }
            // R2
            const std::string o2 = r2_text(original), s2 = r2_text(cand);
            if (!o2.empty() && !s2.empty()) {
                const auto ov = num(original, "bias_r2"), sv = num(cand, "bias_r2");
                const bool o_open = flag(original, "bias_r2_open"),
                           s_open = flag(cand, "bias_r2_open");
                const bool same = (o_open && s_open) || (!o_open && !s_open && *ov == *sv);
                params.push_back({{"name", "bias_r2"}, {"verdict", same ? PASS : FAIL}});
                if (!same) {
                    demote();
                    penalty += opt.gate_weight * kVerdictFailPenalty;
                    notes.push_back("built-in base-emitter resistor R2 differs: the original's "
                                    "is " + o2 + ", the substitute's " + s2 +
                                    " — a different turn-on threshold and base current; not a "
                                    "drop-in");
                }
            } else {
                bjt_bias_unverified = true;
                params.push_back({{"name", "bias_r2"}, {"verdict", UNVERIFIED}});
                notes.push_back(
                    !o2.empty() ? "the original's built-in base-emitter resistor R2 is " + o2 +
                                      "; the substitute's record states none — confirm it from "
                                      "the datasheet"
                    : !s2.empty() ? "the substitute's built-in base-emitter resistor R2 is " + s2 +
                                        "; the original's record states none — confirm both "
                                        "are the same type"
                                  : "neither record states the built-in base-emitter resistor "
                                    "R2 — confirm both are the same type from the datasheets");
            }
        } else if (op.has_value() != sp.has_value() && (op.value_or(false) || sp.value_or(false))) {
            // One spec says pre-biased, the other does not say either way (a spec built without
            // the v25 fields): unknown, never assumed plain.
            bjt_bias_unverified = true;
            params.push_back({{"name", "configuration"}, {"verdict", UNVERIFIED}});
            notes.push_back(op ? "the original is a pre-biased (resistor-equipped) transistor (" +
                                     network(original) +
                                     "); the substitute's record does not say whether it is "
                                     "— confirm from the datasheet"
                               : "the substitute is a pre-biased (resistor-equipped) "
                                 "transistor (" +
                                     network(cand) +
                                     "); the original's record does not say whether it is — "
                                     "confirm from the datasheet");
        }
    }
    // A Darlington pair presented as one transistor against a single transistor (SAS bjt.json
    // part.darlington; rule of 2026-12-06, ABT #3032): another device class — two base-emitter
    // drops to turn on, a saturation voltage near 1 V, a gain in the thousands. Stated
    // and different, either way round: FAIL and a note, as for the pre-biased parts above. Stated
    // by one record only: UNVERIFIED and a note, never inferred from the gain or the part
    // number; only a stated Darlington against an unknown is capped below drop_in (a single
    // transistor is the ordinary case, and most records state nothing). The gain and
    // saturation rows keep their own verdicts.
    bool bjt_darlington_unverified = false;
    // A TVS polarity that cannot be established on either side (ABT #3738, Qarlos r48 #93;
    // set in the TVS polarity block). Unverified on a primary identity axis: see there.
    bool tvs_polarity_unverified = false;
    if (cat == "bjt") {
        auto darlington = [](const json& j) -> std::optional<bool> {
            auto it = j.find("darlington");
            if (it == j.end() || !it->is_boolean()) return std::nullopt;
            return it->get<bool>();
        };
        // darlington:false says nothing about how many transistors the package holds, and the note
        // does not either (ABT #4027: BC857BDW1T1G holds two).
        auto kind = [](bool d) {
            return std::string(d ? "a Darlington transistor" : "not a Darlington");
        };
        const auto od = darlington(original), sd = darlington(cand);
        if (od && sd) {
            const bool same = *od == *sd;
            params.push_back({{"name", "darlington"}, {"verdict", same ? PASS : FAIL}});
            if (!same) {
                demote();
                penalty += opt.gate_weight * kVerdictFailPenalty;
                notes.push_back("the original is " + kind(*od) + "; the substitute is " +
                                kind(*sd) +
                                " — base-emitter voltage, saturation voltage and gain differ by "
                                "design; not a drop-in");
            }
        } else if (od || sd) {
            params.push_back({{"name", "darlington"}, {"verdict", UNVERIFIED}});
            if (od.value_or(false) || sd.value_or(false)) bjt_darlington_unverified = true;
            notes.push_back(
                od ? "the original is " + kind(*od) +
                         "; the substitute's record does not say whether it is a Darlington — "
                         "confirm from the datasheet"
                   : "the substitute is " + kind(*sd) +
                         "; the original's record does not say whether it is a Darlington — "
                         "confirm from the datasheet");
        }
    }
    // An IGBT's built-in anti-parallel diode (SAS igbt.json part.antiParallelDiode, SAS 89b88be:
    // a co-packed diode die or the monolithic diode of a reverse-conducting IGBT; rule R7, Alf
    // 2026-12-15; ABT #2850, #3074, #3089, #3168, #3208, #3261, #3413). IGBT-only parts were
    // graded drop_in for co-packed IGBT + diode originals with no word (IKW50N65RH5XKSA1 ->
    // RGS00TS65HRC11): nothing compared the diode. Decided on the row's stated boolean only,
    // never on an MPN suffix (D, D1, H1, K ...) or a series name (R6):
    //   * the original has one, the substitute states it has none: FAIL (demoted, fail penalty)
    //     — the circuit's freewheel / reverse current has no path;
    //   * the original states none, the substitute has one: PASS with a note (the extra reverse
    //     conduction path matters where the original blocks reverse current);
    //   * stated by one record only: UNVERIFIED with a note, status demoted like the #3199
    //     automotive rule (no penalty, no grade cap);
    //   * stated by neither: no row.
    if (cat == "igbt") {
        auto apd = [](const json& j) -> std::optional<bool> {
            auto it = j.find("anti_parallel_diode");
            if (it == j.end() || it->is_null()) return std::nullopt;
            if (!it->is_boolean())
                throw std::invalid_argument("cross_reference: '" + str(j, "mpn") +
                                            "' anti_parallel_diode is not a boolean or null");
            return it->get<bool>();
        };
        auto has = [](bool d) {
            return std::string(d ? "has a built-in anti-parallel diode"
                                 : "has no built-in anti-parallel diode");
        };
        const auto od = apd(original), sd = apd(cand);
        if (od && sd) {
            if (*od && !*sd) {
                params.push_back({{"name", "anti_parallel_diode"}, {"verdict", FAIL}});
                demote();
                penalty += opt.gate_weight * kVerdictFailPenalty;
                notes.push_back("the original " + has(true) + "; the substitute " + has(false) +
                                " — the circuit's freewheeling / reverse current has no path "
                                "through it; not a drop-in without an external diode");
            } else {
                params.push_back({{"name", "anti_parallel_diode"}, {"verdict", PASS}});
                if (!*od && *sd)
                    notes.push_back("the substitute " + has(true) + "; the original " +
                                    has(false) +
                                    " — check the circuit does not rely on the original "
                                    "blocking reverse collector-emitter current");
            }
        } else if (od || sd) {
            params.push_back({{"name", "anti_parallel_diode"}, {"verdict", UNVERIFIED}});
            demote();
            notes.push_back(od ? "the original " + has(*od) +
                                     "; the substitute's record does not say whether it has "
                                     "one — confirm from the datasheet before this swap"
                               : "the substitute " + has(*sd) +
                                     "; the original's record does not say whether it has "
                                     "one — confirm both from the datasheets before this swap");
        }
    }
    // An IGBT's isolated mounting tab / backside (SAS part.isolatedPackage and part
    // .isolationVoltage; ABT #3245: IXYF30N170CV1, an isolated i4-PAK, took the TO-247
    // IXYH10N170CV1 with no word on isolation; rule R1, 2026-12-08, on the insulation-class
    // pattern of ABT #4064). Decided on the stated flag only, never on the case name:
    //   * the original is isolated, the substitute states it is not: FAIL (demoted, fail
    //     penalty, major_review through the verdict) — the tab carries the collector potential;
    //   * stated by one record only, either value: UNVERIFIED with a note, demoted, capped at
    //     minor_review, the direction 'unknown' if it read 'upgrade' / 'equivalent';
    //   * both isolated, or the original not isolated: PASS. Both isolated also compares the
    //     isolation voltage: lower WARNs, one side only is UNVERIFIED (no cap), each with a note;
    //   * stated by neither: no row.
    bool igbt_isolation_one_sided = false;
    if (cat == "igbt") {
        auto iso = [](const json& j) -> std::optional<bool> {
            auto it = j.find("isolated_package");
            if (it == j.end() || it->is_null()) return std::nullopt;
            if (!it->is_boolean())
                throw std::invalid_argument("cross_reference: '" + str(j, "mpn") +
                                            "' isolated_package is not a boolean or null");
            return it->get<bool>();
        };
        const auto oi = iso(original), si = iso(cand);
        const auto ov = num(original, "isolation_voltage"), sv = num(cand, "isolation_voltage");
        auto volts = [](double v) {
            char b[48];
            std::snprintf(b, sizeof b, "%g Vrms", v);
            return std::string(b);
        };
        auto tab = [](bool i) {
            return std::string(i ? "has a mounting tab / backside isolated from the collector"
                                 : "has a mounting tab / backside connected to the collector");
        };
        if (oi && si) {
            if (*oi && !*si) {
                params.push_back({{"name", "isolated_package"}, {"verdict", FAIL}});
                demote();
                penalty += opt.gate_weight * kVerdictFailPenalty;
                notes.push_back("the original " + tab(true) +
                                (ov ? " (" + volts(*ov) + ")" : std::string()) +
                                "; the substitute " + tab(false) +
                                " — the heatsink would sit at the collector potential; not a "
                                "drop-in without an insulating pad rated for it");
            } else {
                params.push_back({{"name", "isolated_package"}, {"verdict", PASS}});
            }
            if (*oi && *si && (ov || sv)) {
                if (ov && sv) {
                    const bool lower = *sv < *ov && !same_stated_value(*sv, *ov);
                    params.push_back(
                        {{"name", "isolation_voltage"}, {"verdict", lower ? WARN : PASS}});
                    if (lower) {
                        demote();
                        penalty += opt.gate_weight * kVerdictWarnPenalty;
                        notes.push_back("lower isolation voltage of the mounting tab: " +
                                        volts(*sv) + " against the original's " + volts(*ov) +
                                        " — check it against the insulation the design needs");
                    }
                } else {
                    params.push_back({{"name", "isolation_voltage"}, {"verdict", UNVERIFIED}});
                    notes.push_back(std::string("isolation voltage of the mounting tab stated by ") +
                                    (ov ? "the original only (" : "the substitute only (") +
                                    volts(ov ? *ov : *sv) + ") — confirm it from the datasheet");
                }
            }
        } else if (oi || si) {
            params.push_back({{"name", "isolated_package"}, {"verdict", UNVERIFIED}});
            demote();
            igbt_isolation_one_sided = true;
            const auto v = oi ? ov : sv;
            const bool isolated = oi ? *oi : *si;
            notes.push_back(std::string(oi ? "the original " : "the substitute ") +
                            tab(isolated) +
                            (isolated && v ? " (" + volts(*v) + ")" : std::string()) + "; the " +
                            (oi ? "substitute's" : "original's") +
                            " record does not say whether its is isolated — confirm from the "
                            "datasheet before mounting it on a shared or grounded heatsink");
        }
    }
    // The built-in collector-emitter clamp of an ignition IGBT (SAS electrical
    // .collectorEmitterClampVoltage; ABT #3641: STGB18N40LZ-1, internally clamped, took the
    // unclamped AUIRGSL30B60K as a drop-in). The coil's energy is absorbed at that voltage, so it
    // is not a rating to exceed but a value to match (rule R1, 2026-12-08, conservative):
    //   * both state one: the same value PASSes, any other, higher or lower, WARNs with a note;
    //   * the original only: UNVERIFIED with a note, demoted, capped at minor_review, the
    //     direction 'unknown' if it read 'upgrade' / 'equivalent' (igbt_clamp_unverified): the
    //     part's defining function is not shown to be there;
    //   * the substitute only: UNVERIFIED with a note, demoted;
    //   * neither: no row. Never inferred from a part number or a series.
    bool igbt_clamp_unverified = false;
    if (cat == "igbt") {
        const auto oc = num(original, "clamp_voltage"), sc = num(cand, "clamp_voltage");
        char b[400];
        if (oc && sc) {
            const bool same = same_stated_value(*oc, *sc);
            params.push_back({{"name", "clamp_voltage"}, {"verdict", same ? PASS : WARN}});
            if (!same) {
                demote();
                penalty += opt.gate_weight * kVerdictWarnPenalty;
                std::snprintf(b, sizeof b,
                              "built-in collector-emitter clamp at %g V against the original's "
                              "%g V — the voltage at which the load's energy is absorbed "
                              "changes; check the coil, the clamp energy and the other parts "
                              "on that node",
                              *sc, *oc);
                notes.push_back(b);
            }
        } else if (oc || sc) {
            params.push_back({{"name", "clamp_voltage"}, {"verdict", UNVERIFIED}});
            demote();
            if (oc) {
                igbt_clamp_unverified = true;
                std::snprintf(b, sizeof b,
                              "the original clamps its own collector-emitter voltage at %g V; the "
                              "substitute's record states no built-in clamp — without one an "
                              "inductive load can drive it into avalanche; confirm it from the "
                              "datasheet before this swap",
                              *oc);
            } else {
                std::snprintf(b, sizeof b,
                              "the substitute clamps its own collector-emitter voltage at %g V; "
                              "the original's record states no built-in clamp — check that the "
                              "circuit never reaches that voltage in normal operation",
                              *sc);
            }
            notes.push_back(b);
        }
    }
    // Si / SiC / GaN differ in gate-drive requirements — a driver redesign, not
    // a drop-in, so it is surfaced loudly rather than scored away.
    if (cat == "mosfet" || cat == "igbt" || cat == "diode") {
        const std::string conflict =
            process_conflict(str(original, "technology"), str(cand, "technology"));
        if (!conflict.empty()) {
            params.push_back({{"name", "process"}, {"verdict", FAIL}});
            demote();
            penalty += opt.gate_weight * kVerdictFailPenalty;
            notes.push_back(conflict);
        }
    }

    // A connector's PITCH is its land pattern — the record carries no body outline,
    // so nothing else settles the fit. Captured from the PARAM_SPECS verdict below
    // (one tolerance, stated once) and reported as the footprint verdict, because a
    // "footprint": null next to a known pitch mismatch reads as "we could not check
    // the fit" when it has just been checked and failed (ABT #485).
    bool connector_pitch_conflict = false;
    // Whether the pin field lines up (connector_pitch_fit above): it decides the pitch_mm
    // verdict whenever both records state a pitch. An alignment nobody can establish is
    // an unverified land pattern and caps the grade like one.
    const ConnectorPitchFit connector_pitch =
        cat == "connector" ? connector_pitch_fit(original, cand) : ConnectorPitchFit{};
    bool connector_pitch_unverified = false;
    // The other two halves of "does it mate": the finish on the separable surface and the
    // way the wire attaches. Both are stated by the records and both were declared absent
    // from the catalogue by the family caveat, so neither was ever compared (ABT #487).
    // Captured the same way, for the same reason — a bare "contact_plating: fail" does not
    // tell the engineer that gold is about to be mated to tin.
    bool connector_plating_conflict = false;
    // A connector identity (gender, wire termination, contact pitch, row count) stated by
    // one record and not the other (the one-sided identity block after the PARAM_SPECS
    // loop): unverified, and never a drop-in.
    bool connector_identity_unverified = false;
    // Every connector identity axis that exactly ONE record states (owner, 2026-11-12): the
    // capped one-sided identities above, the board mount (mount block), and the family-variant
    // identities (actuator type, shell size, coding, coupling type). Each keeps its own
    // single-gap treatment; THREE OR MORE together cap the grade at major_review (grade site).
    std::vector<std::string> connector_identity_gaps;
    // A zener's breakdown WINDOW, captured from the PARAM_SPECS verdict below for the
    // same reason: a bare "vz_tolerance_pct: unverified" beside "vrrm: pass" leaves the
    // engineer with no idea that the original guarantees 3.56-3.64 V and the substitute's
    // record guarantees nothing at all (ABT #488).
    bool diode_vz_band_regression = false;
    bool diode_vz_band_unverified = false;
    // An active oscillator's supply range, captured from the PARAM_SPECS verdicts below so
    // the note can state both ranges in volts: a bare "supply_min_V: fail" does not say that
    // a 3.3 V-only part was offered for a 2.5 V rail. It was never compared at all (the
    // spec builder did not pass the range), so a 3.3 V and a 1.8 V XO were graded
    // minor_review / upgrade for a 2.5 V EPSON original. (A range that does not cover the
    // original's is rejected inside the loop, owner 2026-11-13; this flag is the one-sided
    // unstated case.)
    bool timebase_supply_unverified = false;
    // The original states its supply current and the substitute does not (secondary axis:
    // note only, no cap).
    bool timebase_current_unverified = false;
    // A timing part's control-pin function stated on one side only: UNVERIFIED, noted, and
    // the grade capped below drop_in — the pin function is the part's pinout, a primary axis,
    // and drop_in asserts the same pinout (Qarlos 2026-11-09). A frequency tolerance /
    // stability the original states and the substitute does not is UNVERIFIED and noted
    // too, but it is a secondary axis: no demotion, no cap (owner, 2026-11-09).
    bool timebase_pin_unverified = false;
    // An ADC's conversion architecture stated on one side only (Qarlos 2026-11-20): UNVERIFIED,
    // noted, and capped below drop_in like the timing control pin — it is the converter's kind.
    bool analog_architecture_unverified = false;
    // The switch / multiplexer configuration stated by one record only (Qarlos r32-33): capped
    // like the ADC architecture.
    bool analog_configuration_unverified = false;
    // Analog primary axes (owner 2026-11-21, B2): the supply range, an op-amp's rail-to-rail
    // input and a switch / multiplexer's on-resistance, stated by ONE record only: UNVERIFIED,
    // noted, demoted and capped at minor_review (analog_primary_axis below). Timing is not
    // touched by this rule.
    bool analog_primary_one_sided = false;
    bool isolation_class_lower = false;      // ABT #4064: established FAIL, cap major_review
    bool isolation_class_one_sided = false;  // ABT #4064: primary, cap minor_review
    bool spread_spectrum_wider = false;      // ABT #4143: established FAIL, cap major_review
    bool spread_spectrum_unverified = false;  // ABT #4143: primary, cap minor_review
    bool flexible_termination_lost = false;  // ABT #2783: established WARN, cap major_review
    bool digital_interface_differs = false;  // ABT #3145: established FAIL, cap major_review
    // A primary axis or identity compared outside the PARAM_SPECS loop, stated by one record only
    // (ABT #4107, #4108): what analog_primary_one_sided does, and the direction 'unknown'.
    bool analog_block_axis_one_sided = false;
    // Set when a stated identity differs; the rejection waits until every analog row and note is
    // written (the supply window's own rule).
    const char* analog_identity_reject = nullptr;
    bool modulator_unproven = false;  // ABT #3304: a bare modulator, no interface to match, cap major
    // The supply range among them (ABT #3347): the direction is then unproven too, see
    // out["direction"].
    bool analog_supply_unverified = false;
    // ABT #3638: an analog supply window that meets the original's at ONE end only. MCP6284
    // (2.2-6 V) was ranked top for LF347DT (at least 6 V, no maximum stated): the windows touch
    // at 6 V, so neither the "apart" rejection (strict) nor the "uncovered" note fired, and the
    // supply_max_V row read UNVERIFIED (the original states no maximum). Both records state the
    // two ends that meet: the substitute runs only on a rail at exactly that voltage, with no
    // margin to its own limit, so the row for the substitute's touching end is a FAIL (a primary
    // limit, R1), not a rejection (touching ends still overlap, owner 2026-12-05, ABT #2963).
    // An original stated at one voltage (both ends equal) is covered by that point and is not
    // this case.
    enum class SupplyTouch { None, SubstituteMaxAtOriginalMin, SubstituteMinAtOriginalMax };
    const SupplyTouch analog_supply_touch = [&] {
        if (cat != "analog") return SupplyTouch::None;
        const auto o_lo = num(original, "supply_min_V"), o_hi = num(original, "supply_max_V"),
                   s_lo = num(cand, "supply_min_V"), s_hi = num(cand, "supply_max_V");
        const bool o_single = o_lo && o_hi && same_stated_value(*o_lo, *o_hi);
        if (o_single) return SupplyTouch::None;
        if (s_hi && o_lo && same_stated_value(*s_hi, *o_lo))
            return SupplyTouch::SubstituteMaxAtOriginalMin;
        if (s_lo && o_hi && same_stated_value(*s_lo, *o_hi))
            return SupplyTouch::SubstituteMinAtOriginalMax;
        return SupplyTouch::None;
    }();
    std::vector<std::string> analog_primary_noted;
    // An instrumentation amplifier's gain range not covered (owner 2026-11-21, B5): one note
    // for the two rows.
    bool analog_gain_short_noted = false;
    // The footprint is UNVERIFIED because NEITHER record states a land: both name only the
    // same generic package string (generic_package_names_no_land) and no dimensions, or
    // neither states any land dimension nor any package / case code at all. Reported, not
    // capped (owner, 2026-11-12: missing data on both sides is not capped).
    bool footprint_unstated_both = false;
    // A connector orientation that could not be established (see the orientation block
    // after the PARAM_SPECS loop): not a drop-in.
    bool connector_orientation_unverified = false;
    // Pluggable vs fixed terminal block stated on one side only (see the pluggable block).
    bool connector_pluggable_unverified = false;
    // A passive resonator (quartz crystal, ceramic resonator) has no supply: it is driven
    // by the MCU's oscillator stage. The supply keys mean nothing there and are not
    // compared even if a record happened to carry one.
    // The technology pair, for the two owner-approved crossings (timing_technology_cross):
    // a MEMS <-> quartz XO pair is capped at major_review after the grade is computed.
    const TimingTechCross timebase_tech_cross =
        cat == "timeBase" ? timing_technology_cross(str(original, "technology"),
                                                    str(cand, "technology"))
                          : TimingTechCross::Same;
    bool timebase_tech_major = false;
    // A chip bead's impedance at its rated frequency (100 MHz), owner 2026-12-03 (ABT #2774:
    // BLM03AG700SN1D, 70 ohm, took 1000 ohm MPZ2012S102A as a silent pass). The ratio
    // substitute / original decides, both ways:
    //   0.5x - 2x  -> PASS;
    //   2x - 4x    -> PASS with a note;
    //   > 4x or < 0.5x -> WARN with a note, capped at major_review (bead_impedance_far).
    // Both records must state it; one side unstated keeps the table rule (exclude_missing_sub).
    // A chip-bead original only: CMCs and cable cores ranked by this model keep the table band.
    enum class BeadZBand { NotApplied, Pass, PassNoted, Far };
    const auto bead_o_z = num(original, "impedance_100mhz"), bead_s_z = num(cand, "impedance_100mhz");
    const BeadZBand bead_z_band = [&] {
        if (cat != "chipBead" || str(original, "device_type") != "chipBead" || !bead_o_z ||
            !bead_s_z)
            return BeadZBand::NotApplied;
        const double r = *bead_s_z / *bead_o_z;
        if (r < kBeadImpedanceLowRatio || r > kBeadImpedanceFarRatio) return BeadZBand::Far;
        if (r > kBeadImpedanceHighRatio) return BeadZBand::PassNoted;
        return BeadZBand::Pass;
    }();
    bool bead_impedance_far = false;
    const ProgrammableFrequencyFit prog_freq =
        cat == "timeBase" ? programmable_frequency_fit(original, cand) : ProgrammableFrequencyFit{};
    // Set when prog_freq admits a blank for a fixed-frequency original (M0): caps minor_review.
    bool timebase_prog_order = false;
    const bool timebase_passive =
        cat == "timeBase" && (str(original, "technology") == "quartzCrystal" ||
                              str(original, "technology") == "ceramicResonator");
    // A resistor's power is compared at the original's rating temperature (see
    // power_at_rating_temperature). Computed once, consumed by the power_rating spec below.
    const PowerAtTemperature power_t =
        cat == "resistor" ? power_at_rating_temperature(original, cand) : PowerAtTemperature{};
    // A resistor's working voltage is compared as min(maxVoltage, sqrt(P x R)) on both sides
    // when both records state all three (resistor_working_voltage).
    const WorkingVoltage work_v =
        cat == "resistor" ? resistor_working_voltage(original, cand) : WorkingVoltage{};
    // ── capacitor ripple-current basis ──────────────────────────────────────
    // A ripple rating is stated AT a frequency, and the same can is rated very differently at
    // 100 Hz and at 20 kHz: 380LX151M450K022 is 1.2 A at 120 Hz and 1.7 A at 20 kHz. Its
    // 1.7 A @ 20 kHz was failed against a candidate's 1.36 A @ 100 Hz with no caveat (Qarlos
    // 2026-11-09, seed 20365838). Rule — compare like with like, the treatment the resistor
    // power basis gets (power_at_rating_temperature):
    //   * both records state the frequency and it is the same -> compared as stated;
    //   * both state it and it DIFFERS -> UNVERIFIED, with a note giving both values and both
    //     frequencies — with ONE exception, the owner's rule (2026-11-09): 100 Hz and 120 Hz
    //     are the same basis, the low-frequency ripple rating quoted at twice the 50 Hz or the
    //     60 Hz mains frequency (the region a datasheet names, not a property of the part), so
    //     a 100 Hz and a 120 Hz rating are compared directly. Rubycon VXH 1.63 A @ 120 Hz
    //     against Vishay 1.75 A @ 100 Hz was left unverified (Qarlos round 4). Every other
    //     difference, however small, stays UNVERIFIED;
    //   * the original states it, the substitute does not -> UNVERIFIED, noted;
    //   * the original states none -> compared as stated, exactly as before (no basis exists
    //     for any candidate, so none is skewed against another).
    // An UNVERIFIED ripple basis is demoted and capped at minor_review (drop_in asserts no
    // current rating regressed, which nobody has shown) and counts in neither direction.
    // No conversion is attempted: never a "typical" frequency multiplier, and not the record's own
    // multiplier table either (a candidate's table rarely reaches the original's frequency — 198
    // PHR-SI's stops at 10 kHz — and an extrapolated multiplier is a guess).
    //
    // ESR is stated AT a frequency in exactly the same way, and gets exactly the same rule
    // through the same check (Qarlos 2026-11-09, seed 20365838): 380LX151M450K022 states
    // 0.44 ohm at 20 kHz, MAL219857151E3 0.637 ohm at 100 Hz, and the ESR verdict read
    // 'warn' and counted as a downgrade although the original's own curve gives 1.1 ohm at
    // 120 Hz. An ESR basis that is not common is UNVERIFIED (the esr_basis row), the ESR
    // verdict with it and it counts in neither direction; ESR is a secondary axis, so it no
    // longer demotes or caps the grade (owner, 2026-11-09). The decade-wide tolerance the
    // old ESR check allowed (any two frequencies within 10x compared as bare numbers) is gone: 100
    // Hz and 120 Hz are the only two different frequencies treated as one basis, for ESR as for
    // ripple.
    // `primary`: ripple current is a current rating (primary — demoted and capped); ESR is a
    // secondary electrical, so an unverified ESR basis keeps its verdict, note and lack of
    // direction but neither demotes nor caps (owner, 2026-11-09; table at the grade site).
    auto basis_unverified = [&](const char* value_key, const char* freq_key, const char* what,
                                const char* unit, bool primary) {
        const auto o_v = num(original, value_key), s_v = num(cand, value_key);
        const auto o_f = num(original, freq_key), s_f = num(cand, freq_key);
        if (!o_v || !s_v || !o_f) return false;
        char buf[320];
        auto same_f = [](double a, double b) { return std::fabs(a - b) <= 1e-9 * std::max(a, b); };
        auto mains_basis = [&](double f) { return same_f(f, 100.0) || same_f(f, 120.0); };
        const bool same_basis =
            s_f && (same_f(*o_f, *s_f) || (mains_basis(*o_f) && mains_basis(*s_f)));
        if (same_basis) return false;
        if (s_f)
            std::snprintf(buf, sizeof buf,
                          "%s quoted at different frequencies (original %g %s at %g Hz, "
                          "substitute %g %s at %g Hz) — not directly comparable; confirm the "
                          "substitute's %s at the original's frequency from its datasheet",
                          what, *o_v, unit, *o_f, *s_v, unit, *s_f, what);
        else
            std::snprintf(buf, sizeof buf,
                          "the original's %s is %g %s at %g Hz; the substitute's record states "
                          "%g %s at no frequency — not directly comparable; confirm its %s at "
                          "the original's frequency from the datasheet",
                          what, *o_v, unit, *o_f, *s_v, unit, what);
        notes.push_back(buf);
        if (primary) demote();
        return true;
    };
    // ── ripple rating moved to a common basis on a record's own table (owner 2026-11-14) ──
    // When the two ripple ratings are stated at different frequencies and/or temperatures, a
    // record's own ripple-current table (ripple_f_curve: frequency, read log-log; ripple_t_curve:
    // temperature, read linearly — both as Views.cpp read_ripple_table keeps them: labelled
    // ripple-current tables, or unlabelled ones anchored at the rating's own basis, no
    // case-temperature table, no table stated under another condition) moves a rating to the
    // other side's basis: I x y(target) / y(stated), only inside the table's measured range,
    // never extrapolated. Per differing axis, the substitute is moved to the original's basis
    // first; when its table does not cover both points, the original is moved to the
    // substitute's. The two axes are independent factors (each table is stated at the rating's
    // own basis on the other axis). Every differing axis must be resolved; otherwise nothing is
    // converted and the basis rules below (ripple_basis_unverified /
    // ripple_temp_basis_unverified) apply exactly as before. A side stating no basis on a
    // differing axis cannot be moved (there is no point to read its table from).
    struct RippleConv {
        double o = 0, s = 0;
        std::string note;
    };
    const std::optional<RippleConv> ripple_conv = [&]() -> std::optional<RippleConv> {
        if (cat != "capacitor") return std::nullopt;
        const auto o_v = num(original, "ripple_current"), s_v = num(cand, "ripple_current");
        if (!o_v || !s_v) return std::nullopt;
        const auto o_f = num(original, "ripple_current_frequency"),
                   s_f = num(cand, "ripple_current_frequency");
        const auto o_t = num(original, "ripple_current_temperature"),
                   s_t = num(cand, "ripple_current_temperature");
        auto same = [](double a, double b) {
            return std::fabs(a - b) <= 1e-9 * std::max({std::fabs(a), std::fabs(b), 1.0});
        };
        auto mains = [&](double f) { return same(f, 100.0) || same(f, 120.0); };
        const bool f_differs = o_f && !(s_f && (same(*o_f, *s_f) || (mains(*o_f) && mains(*s_f))));
        const bool t_differs = o_t && !(s_t && same(*o_t, *s_t));
        if (!f_differs && !t_differs) return std::nullopt;
        RippleConv out;
        double mo = 1.0, ms = 1.0;
        std::string how, basis;
        auto fmt = [](double v, const char* unit) {
            char b[48];
            std::snprintf(b, sizeof b, "%g %s", v, unit);
            return std::string(b);
        };
        // One axis; false when it cannot be resolved.
        auto axis = [&](bool differs, const std::optional<double>& ob,
                        const std::optional<double>& sb, const char* key, Interp interp,
                        const char* table, const char* unit) -> bool {
            if (!differs) return true;
            if (!sb) return false;
            char b[256];
            if (const auto st = curve_from_spec(cand, key)) {
                const auto a = curve_at(st->curve, *ob, interp), z = curve_at(st->curve, *sb, interp);
                if (a && z) {
                    ms *= *a / *z;
                    std::snprintf(b, sizeof b, "%sthe substitute's own %s table x%.4g (%s -> %s)",
                                  how.empty() ? "" : "; ", table, *a / *z, fmt(*sb, unit).c_str(),
                                  fmt(*ob, unit).c_str());
                    how += b;
                    basis += (basis.empty() ? "" : ", ") + fmt(*ob, unit);
                    return true;
                }
            }
            if (const auto ot = curve_from_spec(original, key)) {
                const auto a = curve_at(ot->curve, *sb, interp), z = curve_at(ot->curve, *ob, interp);
                if (a && z) {
                    mo *= *a / *z;
                    std::snprintf(b, sizeof b, "%sthe original's own %s table x%.4g (%s -> %s)",
                                  how.empty() ? "" : "; ", table, *a / *z, fmt(*ob, unit).c_str(),
                                  fmt(*sb, unit).c_str());
                    how += b;
                    basis += (basis.empty() ? "" : ", ") + fmt(*sb, unit);
                    return true;
                }
            }
            return false;
        };
        if (!axis(f_differs, o_f, s_f, "ripple_f_curve", Interp::LogLog,
                  "ripple-current frequency", "Hz"))
            return std::nullopt;
        if (!axis(t_differs, o_t, s_t, "ripple_t_curve", Interp::Linear,
                  "ripple-current temperature", "degC"))
            return std::nullopt;
        out.o = *o_v * mo;
        out.s = *s_v * ms;
        char buf[640];
        std::snprintf(buf, sizeof buf,
                      "ripple current compared on a common basis (%s): substitute %.4g A "
                      "(stated %g A) vs original %.4g A (stated %g A), moved by %s "
                      "(frequency log-log, temperature linear, inside each table's range)",
                      basis.c_str(), out.s, *s_v, out.o, *o_v, how.c_str());
        out.note = buf;
        return out;
    }();
    const bool ripple_basis_unverified =
        cat == "capacitor" && !ripple_conv &&
        basis_unverified("ripple_current", "ripple_current_frequency", "ripple current", "A",
                         /*primary=*/true);
    // The ripple rating's TEMPERATURE basis (v22, Qarlos r26 32304944): an 85 degC rating
    // and a 105 degC rating of the same can are not the same number — 600MXH270MEFCSN35X50
    // (1.67 A @ 105 degC) passed against B43541A8277M060 (2.25 A @ 85 degC). The Cj / Coss
    // basis rule: both state a ripple value and the original states its temperature -> a
    // substitute at the same temperature is compared as stated; one at a different
    // temperature or at none is UNVERIFIED, noted and counts in neither direction. Owner
    // 2026-11-13, Z3: it is also demoted and capped at minor_review, as the ripple FREQUENCY
    // basis rule above is (it was note-only, the Cj / Coss treatment). The original stating no
    // temperature -> compared as stated. No conversion between temperatures is attempted.
    //
    // A SHORTFALL the stated numbers already prove (ABT #3648, Qarlos r45-47 seed 42358928) is
    // not "not comparable": a capacitor's permitted ripple current falls as its ambient rises
    // (the ripple heating budget is the core limit minus the ambient), so a substitute rating
    // stated at a temperature no hotter than the original's is an UPPER bound on what the
    // substitute carries at the original's temperature. When that bound is already below the
    // original's rating, the shortfall is established and compared with the ripple spec like a
    // stated value (WARN / FAIL), the note saying the figure is an upper bound. "No hotter" is
    // either a stated rating temperature below the original's, or no stated rating temperature
    // and a stated maximum operating temperature at or below the original's rating temperature
    // (a part is never rated above its own maximum). Only on a common frequency basis (the
    // frequency rule above, 100 Hz = 120 Hz). Vishay MAL250019272E3 (9.64 A at 100 Hz, no
    // temperature, max +85 degC) against Nichicon LNC2H272MSEHBB (15.8 A at 120 Hz / +85 degC)
    // read "not directly comparable"; at most 9.64 A at +85 degC is a 39 % shortfall. The
    // opposite bound (a hotter rating at or above the original's proves a pass) is not applied:
    // a shortfall is what this rule reports.
    const std::optional<RippleConv> ripple_temp_bound = [&]() -> std::optional<RippleConv> {
        if (cat != "capacitor" || ripple_conv) return std::nullopt;
        const auto o_v = num(original, "ripple_current"), s_v = num(cand, "ripple_current");
        const auto o_t = num(original, "ripple_current_temperature"),
                   s_t = num(cand, "ripple_current_temperature");
        if (!o_v || !s_v || !o_t || !(*s_v < *o_v)) return std::nullopt;
        const auto o_f = num(original, "ripple_current_frequency"),
                   s_f = num(cand, "ripple_current_frequency");
        auto same = [](double a, double b) {
            return std::fabs(a - b) <= 1e-9 * std::max({std::fabs(a), std::fabs(b), 1.0});
        };
        auto mains = [&](double f) { return same(f, 100.0) || same(f, 120.0); };
        if (o_f && !(s_f && (same(*o_f, *s_f) || (mains(*o_f) && mains(*s_f)))))
            return std::nullopt;
        const ParamSpec* rs = nullptr;
        for (const ParamSpec& p : params_for(cat))
            if (p.key == "ripple_current") rs = &p;
        if (!rs) throw std::logic_error("no ParamSpec 'ripple_current' for capacitor");
        if (compare_numeric(*rs, o_v, s_v).verdict == std::string(PASS)) return std::nullopt;
        char buf[400];
        if (s_t) {
            if (same(*s_t, *o_t) || !(*s_t < *o_t)) return std::nullopt;
            std::snprintf(buf, sizeof buf,
                          "the substitute's ripple current is %g A at %s degC, cooler than the "
                          "original's %g A at %s degC; ripple capability falls as the ambient "
                          "rises, so at %s degC it carries at most %g A — short of the original",
                          *s_v, degc(*s_t).c_str(), *o_v, degc(*o_t).c_str(),
                          degc(*o_t).c_str(), *s_v);
        } else {
            const auto s_hi = num(cand, "temp_max_C");
            if (!s_hi || *s_hi > *o_t) return std::nullopt;
            std::snprintf(buf, sizeof buf,
                          "the substitute's ripple current is %g A at no stated temperature, and "
                          "its maximum operating temperature is %s degC, so the rating is at or "
                          "below %s degC; ripple capability falls as the ambient rises, so at "
                          "the original's %s degC it carries at most %g A — short of the "
                          "original's %g A",
                          *s_v, degc(*s_hi).c_str(), degc(*s_hi).c_str(), degc(*o_t).c_str(),
                          *s_v, *o_v);
        }
        return RippleConv{*o_v, *s_v, buf};
    }();
    const bool ripple_temp_basis_unverified = [&] {
        if (cat != "capacitor" || ripple_conv) return false;  // resolved on a table (above)
        if (ripple_temp_bound) return false;  // a shortfall the numbers prove (above)
        const auto o_v = num(original, "ripple_current"), s_v = num(cand, "ripple_current");
        const auto o_t = num(original, "ripple_current_temperature"),
                   s_t = num(cand, "ripple_current_temperature");
        if (!o_v || !s_v || !o_t) return false;
        if (s_t && std::fabs(*o_t - *s_t) <= 1e-9 * std::max(std::fabs(*o_t), 1.0)) return false;
        char buf[320];
        if (s_t)
            std::snprintf(buf, sizeof buf,
                          "ripple current quoted at different temperatures (original %g A at "
                          "%s degC, substitute %g A at %s degC) — not directly comparable; "
                          "confirm the substitute's ripple current at the original's "
                          "temperature from its datasheet",
                          *o_v, degc(*o_t).c_str(), *s_v, degc(*s_t).c_str());
        else
            std::snprintf(buf, sizeof buf,
                          "the original's ripple current is %g A at %s degC; the substitute's "
                          "record states %g A at no temperature — not directly comparable; "
                          "confirm its ripple current at the original's temperature from the "
                          "datasheet",
                          *o_v, degc(*o_t).c_str(), *s_v);
        notes.push_back(buf);
        demote();
        return true;
    }();
    // ── capacitor curves (owner 2026-11-14: "compare ALL existing graphs") ──────
    // A curve's verdict replaces the scalar comparison of its quantity (curve_override, read
    // in the parameter loop below): the outcome, and the two values it was decided on (they
    // carry the direction and the over-dimensioning tie-breaker like stated scalars do).
    struct CurveOverride {
        ParamOutcome outcome{UNVERIFIED};
        std::optional<double> o, s;
    };
    std::map<std::string, CurveOverride> curve_override;
    auto spec_for = [&](const char* key) -> const ParamSpec& {
        for (const ParamSpec& p : params_for(cat))
            if (p.key == key) return p;
        throw std::logic_error(std::string("no ParamSpec '") + key + "' for " + cat);
    };
    // The ripple ratings moved to a common basis on a record's own table (ripple_conv above):
    // compared there with the ripple spec, the converted values carrying the direction.
    if (ripple_conv) {
        notes.push_back(ripple_conv->note);
        curve_override["ripple_current"] = {
            compare_numeric(spec_for("ripple_current"), ripple_conv->o, ripple_conv->s),
            ripple_conv->o, ripple_conv->s};
    }
    // A ripple shortfall proven by a rating at a temperature no hotter than the original's
    // (ripple_temp_bound above, ABT #3648): the stated value is an upper bound, compared with
    // the ripple spec as stated.
    if (ripple_temp_bound) {
        notes.push_back(ripple_temp_bound->note);
        curve_override["ripple_current"] = {
            compare_numeric(spec_for("ripple_current"), ripple_temp_bound->o, ripple_temp_bound->s),
            ripple_temp_bound->o, ripple_temp_bound->s};
    }
    // A resistor's maximum operating temperature read from its derating curve where its record
    // states none (resistor_max_temperature; owner 2026-12-03, ABT #2790): compared with the
    // temp_max_C spec like a stated one, and the note says where the figure came from.
    if (cat == "resistor") {
        const ResistorMaxTemperature o_hi = resistor_max_temperature(original),
                                     s_hi = resistor_max_temperature(cand);
        if ((o_hi.from_curve || s_hi.from_curve) && o_hi.t && s_hi.t) {
            curve_override["temp_max_C"] = {
                compare_numeric(spec_for("temp_max_C"), o_hi.t, s_hi.t), o_hi.t, s_hi.t};
            auto read = [](const char* who, double t) {
                return std::string(who) + " record states no maximum operating temperature; its "
                       "derating curve reaches 0 W at " + degc(t) +
                       " degC, read as its maximum";
            };
            std::string note;
            if (o_hi.from_curve) note = read("the original's", *o_hi.t);
            if (s_hi.from_curve) note += (note.empty() ? "" : "; ") + read("the substitute's", *s_hi.t);
            if (*s_hi.t < *o_hi.t - 1e-9)
                note += " — the substitute carries no load from " + degc(*s_hi.t) +
                        " degC up to the original's " + degc(*o_hi.t) + " degC";
            notes.push_back(note);
        }
    }
    // A magnetic's rated current at a common temperature rise (owner 2026-11-14,
    // magcurve::rated_at_common_rise): with rated-current points on both records it replaces
    // the largest-current scalar comparison, the currents at the deciding rise carrying the
    // direction; different ambients or no common rise -> UNVERIFIED + note (no cap).
    if (cat == "magnetic" || cat == "chipBead") {
        const auto rb =
            magcurve::rated_at_common_rise(original, cand, spec_for("rated_current"));
        if (rb.applies) {
            if (!rb.note.empty()) notes.push_back(rb.note);
            curve_override["rated_current"] = {rb.outcome, rb.orig_at, rb.sub_at};
        } else if (cat == "magnetic") {
            // One record states the temperature rise of its rated current, the other a rated
            // current with none (Alf 2026-12-25, ABT #4137): compared as stated, with a note.
            // CDRH30D14RNP-2R2NC (1.62 A at 40 K) took VLS3010CX-2R2M-1 (2.43 A) with no word.
            const auto op = magcurve::read_rated_points(original),
                       sp = magcurve::read_rated_points(cand);
            const auto oi = num(original, "rated_current"), si = num(cand, "rated_current");
            if (op.has_value() != sp.has_value() && oi && si) {
                const auto& p = op ? *op : *sp;
                std::string at;
                for (std::size_t i = 0; i < p.rise.size(); ++i)
                    at += (at.empty() ? "" : ", ") + magcurve::fmt(p.current[i], "A") + " at " +
                          magcurve::fmt(p.rise[i], "K");
                notes.push_back(std::string("the ") + (op ? "original's" : "substitute's") +
                                " rated current is stated at a temperature rise (" + at +
                                "); the " + (op ? "substitute's" : "original's") +
                                " record states none for its " +
                                magcurve::fmt(op ? *si : *oi, "A") +
                                " — the two may not be rated on the same basis; confirm the "
                                "rise from the datasheet");
            }
        }
        // DCR on the kind of value both records state (Alf 2026-12-24, ABT #2779, dcr::
        // like_for_like): the verdict, the direction, the penalties and the 'also behind' note
        // all read this pair.
        const auto dc = dcr::like_for_like(original, cand);
        if (dc.basis == dcr::Basis::Typical) {
            curve_override["dcr"] = {compare_numeric(spec_for("dcr"), dc.orig, dc.sub), dc.orig,
                                     dc.sub};
            if (dc.shown_is_maximum) notes.push_back(dcr::typical_basis_note(dc));
        } else if (dc.basis == dcr::Basis::Different)
            notes.push_back(dcr::different_basis_note(dc));
    }
    auto hz = [](double f) {
        char b[32];
        std::snprintf(b, sizeof b, "%g Hz", f);
        return std::string(b);
    };
    // ── the useful bands of a capacitor's impedance-type curves (owner 2026-11-14) ─────
    // |Z|(f) and ESR(f) are judged only BELOW the original's self-resonance: from its stated
    // rating frequency (its ESR test frequency, esrFrequency, when the record states one;
    // 1 MHz when it does not — an ESR Kelvin itself read off the curve at 100 kHz,
    // esr_from_curve, is not a stated frequency) up to the original's self-resonance: the
    // minimum of its |Z| curve. When that minimum is the curve's last sample, |Z| is still
    // falling where the measurement stops and the resonance lies above it, so the band ends at
    // the curve's end (all that is known to be below resonance). No |Z| curve on the original
    // -> its self-resonance is unknown: the ESR curve is then graded from the band start up to
    // the end of the common range, with a note saying so (owner decision 2026-11-14, 1).
    // ESL(f) is extracted from the INDUCTIVE region, so it gets its own band: from 3x the
    // original's self-resonance upward to the end of the common range (owner decisions
    // 2026-11-14, 2, and 2026-11-14 follow-up: at k = f/f_res the reactance over omega reads
    // L(1 - 1/k^2), so right above resonance the extracted ESL is far below the true L; from
    // k = 3 it is within about 11 %). Self-resonance unknown (no |Z| curve, or |Z| still falling at the end
    // of its curve so the resonance lies somewhere above the measured range) -> no ESL band,
    // ESL is not graded (UNVERIFIED + note). (The catalogue states no SRF field for
    // capacitors, and every record with a C(f) curve also carries |Z|, so |Z| is the source.)
    // Points outside a band are not graded; the note names the band.
    struct CurveBand {
        std::optional<std::pair<double, double>> band;
        std::string why;  // the band in words, or why there is none
    };
    struct UsefulBands {
        CurveBand below;  // |Z| and ESR: rating frequency .. self-resonance
        CurveBand esl;    // ESL: self-resonance .. end of the common range
    };
    const UsefulBands useful_band = [&]() -> UsefulBands {
        UsefulBands u;
        if (cat != "capacitor") return u;
        char buf[320];
        const auto o_f = num(original, "esr_frequency");
        const auto derived = original.find("esr_from_curve");
        const bool from_curve =
            derived != original.end() && derived->is_boolean() && derived->get<bool>();
        const bool stated_f = o_f && !from_curve;
        const double lo = stated_f ? *o_f : 1e6;
        const std::string lo_what = stated_f ? "the original's rating (ESR test) frequency " + hz(lo)
                                             : std::string("1 MHz (the original states no rating frequency)");
        const auto oz = curve_from_spec(original, "impedance_curve");
        if (!oz) {
            // Open-topped: compare_curves clips the band to the two curves' common range.
            u.below.band = std::make_pair(lo, HUGE_VAL);
            u.below.why = "useful band from " + lo_what +
                          " up to the end of the common range; the original carries no |Z| "
                          "curve, so its self-resonance is unknown and the band's top is not "
                          "on record; points below the band are not graded";
            u.esl.why = "the original carries no |Z| curve, so its self-resonance (where the "
                        "inductive region the ESL is extracted from begins) is unknown";
            return u;
        }
        const auto& zy = oz->curve.y;
        const std::size_t imin =
            static_cast<std::size_t>(std::min_element(zy.begin(), zy.end()) - zy.begin());
        const double hi = oz->curve.x[imin];
        const bool at_end = imin + 1 == zy.size();
        const std::string hi_what =
            at_end ? "the end of the original's |Z| curve at " + hz(hi) +
                         " (|Z| still falling there; its self-resonance lies above)"
                   : "the original's self-resonance (|Z| minimum) at " + hz(hi);
        if (at_end) {
            u.esl.why = "the original's |Z| is still falling at the end of its curve at " +
                        hz(hi) +
                        ", so its self-resonance (where the inductive region the ESL is "
                        "extracted from begins) lies above the measured range and is unknown";
        } else {
            u.esl.band = std::make_pair(kEslBandOfResonance * hi, HUGE_VAL);
            u.esl.why = "ESL band from 3x the original's self-resonance (|Z| minimum at " +
                        hz(hi) + "), " + hz(kEslBandOfResonance * hi) +
                        ", up to the end of the common range (ESL is extracted from the "
                        "inductive region; just above resonance X/w reads L(1 - 1/k^2), within "
                        "about 11 % from 3x); points below it are not graded";
        }
        if (lo > hi) {
            std::snprintf(buf, sizeof buf,
                          "no useful band: %s lies below %s",
                          hi_what.c_str(), lo_what.c_str());
            u.below.why = buf;
            return u;
        }
        u.below.band = std::make_pair(lo, hi);
        u.below.why = "useful band from " + lo_what + " to " + hi_what +
                      "; points outside it are not graded";
        return u;
    }();
    // ESR (a): both records carry an ESR-vs-frequency curve -> compared on the overlap of the
    // two measured ranges inside the original's useful band, log-log (ESR curves are plotted on
    // log axes), with the ESR spec's bands at each point; the worst point decides. Owner
    // 2026-11-14: the curve verdict does NOT replace the scalar ESR verdict — it is its own
    // row (esr_curve), booked like every curve (a WARN demotes and costs its depth-scaled
    // warn, a FAIL demotes and costs the FAIL penalty), and the scalar ESR row is judged on
    // its own; both penalise. Different stated conditions, no band or no overlap -> an
    // UNVERIFIED esr_curve row and a note (no penalty, no cap).
    // ESR (b), the scalar: when the two scalars are quoted at different frequencies, a curve
    // resolves the basis: the substitute's ESR is read from its curve at the original's
    // frequency (or the original's from its curve at the substitute's), inside the measured
    // range only.
    if (cat == "capacitor") {
        const auto oc = curve_from_spec(original, "esr_curve"),
                   sc = curve_from_spec(cand, "esr_curve");
        const ParamSpec& esr_spec = spec_for("esr");
        if (oc && sc) {
            const std::string cond = conditions_differ(*oc, *sc);
            auto row = [&](const char* v) { params.push_back({{"name", "esr_curve"}, {"verdict", v}}); };
            if (!cond.empty()) row(UNVERIFIED);
            else if (!useful_band.below.band) row(UNVERIFIED);
            if (!cond.empty()) {
                notes.push_back("ESR curves measured under different conditions (" + cond +
                                ") — the curves were not compared");
            } else if (!useful_band.below.band) {
                notes.push_back("ESR curves not compared: " + useful_band.below.why);
            } else {
                const CurveVerdict v = compare_curves(oc->curve, sc->curve, esr_spec,
                                                      Interp::LogLog, useful_band.below.band);
                row(v.verdict);
                if (v.verdict == std::string(UNVERIFIED)) {
                    notes.push_back("ESR curves do not meet inside the useful band (original " +
                                    hz(oc->curve.x.front()) + " to " + hz(oc->curve.x.back()) +
                                    ", substitute " + hz(sc->curve.x.front()) + " to " +
                                    hz(sc->curve.x.back()) + "; " + useful_band.below.why +
                                    ") — the curves were not compared");
                } else {
                    char buf[640];
                    std::snprintf(buf, sizeof buf,
                                  "ESR compared on both curves from %g to %g Hz (%zu points, "
                                  "log-log): %s at %g Hz, substitute %.4g ohm vs original "
                                  "%.4g ohm (%s)",
                                  v.range->first, v.range->second, v.points,
                                  v.verdict == std::string(PASS) ? "passes everywhere, tightest" : "worst",
                                  v.worst_x, v.sub_y, v.orig_y, useful_band.below.why.c_str());
                    notes.push_back(buf);
                    if (v.verdict == std::string(FAIL)) {
                        demote();
                        penalty += opt.gate_weight * kVerdictFailPenalty;
                        ++worse;
                    } else if (v.verdict == std::string(WARN)) {
                        demote();
                        penalty += opt.gate_weight * warn_penalty(v.warn_depth);
                        ++worse;
                    } else {
                        note_direction(esr_spec.dir, v.orig_y, v.sub_y);
                    }
                }
            }
        }
        const auto o_v = num(original, "esr"), s_v = num(cand, "esr");
        const auto o_f = num(original, "esr_frequency"), s_f = num(cand, "esr_frequency");
        auto same_f = [](double a, double b) { return std::fabs(a - b) <= 1e-9 * std::max(a, b); };
        auto mains = [&](double f) { return same_f(f, 100.0) || same_f(f, 120.0); };
        // One record's only ESR figure is a measured curve that does not reach 100 kHz (so no
        // scalar was read off it) and the other states no ESR at all (ABT #3217:
        // GJM0335C2A3R9WB01W, curve from 100 MHz, against 0603J2003P90HUT): the axis was silent.
        // Rule R1: UNVERIFIED with a note; ESR is a secondary axis, so no demotion and no cap.
        if (!o_v && !s_v && static_cast<bool>(oc) != static_cast<bool>(sc)) {
            params.push_back({{"name", "esr_curve"}, {"verdict", UNVERIFIED}});
            const auto& stated = oc ? oc : sc;
            notes.push_back(std::string("only the ") + (oc ? "original's" : "substitute's") +
                            " record states an ESR, as a curve from " +
                            hz(stated->curve.x.front()) + " to " + hz(stated->curve.x.back()) +
                            "; the " + (oc ? "substitute's" : "original's") +
                            " states none, so ESR was not compared — confirm it from the "
                            "datasheet");
        }
        const bool basis_differs =
            o_v && s_v && o_f && !(s_f && (same_f(*o_f, *s_f) || (mains(*o_f) && mains(*s_f))));
        if (basis_differs) {
            char buf[400];
            // The owner's mains rule (100 Hz and 120 Hz are one basis, see the ripple basis
            // above) holds for a curve read too: a 100 Hz figure is read off the other side's
            // curve at its 120 Hz point when the curve starts there, and the reverse — inside
            // the measured range only, never extrapolated. 330R123U016HS2's curve starts at
            // 120 Hz (0.0176 ohm), so MAL215815123E3's 0.056 ohm at 100 Hz was left
            // UNVERIFIED although it is 3.2x the original's (ABT #2776).
            struct Read { std::optional<double> v; double f = 0.0; };
            auto read_at_basis = [&](const auto& curve, double f) {
                if (auto v = curve_at(curve, f, Interp::LogLog)) return Read{v, f};
                if (mains(f)) {
                    const double g = same_f(f, 100.0) ? 120.0 : 100.0;
                    if (auto v = curve_at(curve, g, Interp::LogLog)) return Read{v, g};
                }
                return Read{std::nullopt, f};
            };
            auto mains_point = [&](const Read& r, double f) {
                return same_f(r.f, f) ? std::string()
                                      : " (at its " + hz(r.f) + " point, the same mains basis)";
            };
            // Said only of an ESR the record states: one Kelvin read off the curve itself
            // (esr_from_curve) is no quote of the record's (ABT #4167).
            auto quoted = [&](const json& rec, double esr, const std::string& at) {
                if (flag(rec, "esr_from_curve")) return std::string();
                char q[96];
                std::snprintf(q, sizeof q, " (its record quotes %g ohm at %s)", esr, at.c_str());
                return std::string(q);
            };
            const Read s_read = sc ? read_at_basis(sc->curve, *o_f) : Read{};
            const auto s_at = s_read.v;
            const Read o_read = !s_at && oc && s_f ? read_at_basis(oc->curve, *s_f) : Read{};
            const auto o_at = o_read.v;
            if (s_at) {
                std::snprintf(buf, sizeof buf,
                              "ESR compared at the original's %g Hz: the substitute's curve "
                              "reads %.4g ohm there%s%s against the original's %g ohm",
                              *o_f, *s_at, mains_point(s_read, *o_f).c_str(),
                              quoted(cand, *s_v, s_f ? hz(*s_f) : "no frequency").c_str(), *o_v);
                notes.push_back(buf);
                curve_override["esr"] = {compare_numeric(esr_spec, o_v, s_at), o_v, s_at};
            } else if (o_at) {
                std::snprintf(buf, sizeof buf,
                              "ESR compared at the substitute's %g Hz: the original's curve "
                              "reads %.4g ohm there%s%s against the substitute's %g ohm",
                              *s_f, *o_at, mains_point(o_read, *s_f).c_str(),
                              quoted(original, *o_v, hz(*o_f)).c_str(), *s_v);
                notes.push_back(buf);
                curve_override["esr"] = {compare_numeric(esr_spec, o_at, s_v), o_at, s_v};
            }
        }
    }
    const bool esr_basis_unverified =
        cat == "capacitor" && !curve_override.count("esr") &&
        basis_unverified("esr", "esr_frequency", "ESR", "ohm", /*primary=*/false);
    if (esr_basis_unverified) params.push_back({{"name", "esr_basis"}, {"verdict", UNVERIFIED}});
    // The dissipation factor (tan delta) takes the ESR's frequency basis rule (ABT #3217): both
    // stated, the original stating its test frequency and the substitute a different one (the
    // owner's mains rule: 100 Hz and 120 Hz are one basis) or none -> the dissipation_factor row
    // is UNVERIFIED with a note naming both values and frequencies; an original stating no
    // frequency is compared as stated, as the ESR is (no basis exists for any candidate).
    const bool df_basis_unverified = [&] {
        if (cat != "capacitor") return false;
        const auto o_v = num(original, "dissipation_factor"),
                   s_v = num(cand, "dissipation_factor");
        const auto o_f = num(original, "dissipation_factor_frequency"),
                   s_f = num(cand, "dissipation_factor_frequency");
        if (!o_v || !s_v || !o_f) return false;
        auto same_f = [](double a, double b) { return std::fabs(a - b) <= 1e-9 * std::max(a, b); };
        auto mains = [&](double f) { return same_f(f, 100.0) || same_f(f, 120.0); };
        if (s_f && (same_f(*o_f, *s_f) || (mains(*o_f) && mains(*s_f)))) return false;
        char buf[400];
        std::snprintf(buf, sizeof buf,
                      "dissipation factor (tan delta) quoted on different bases (original %g at "
                      "%s, substitute %g at %s) — not directly comparable; confirm the "
                      "substitute's tan delta at the original's frequency from its datasheet",
                      *o_v, hz(*o_f).c_str(), *s_v,
                      s_f ? hz(*s_f).c_str() : "no stated frequency");
        notes.push_back(buf);
        return true;
    }();
    // The KIND of each stated dissipation factor (Alf ruling 193, 2026-12-21): CAS
    // electrical.dissipationFactor is a dimensionWithTolerance, and a record printing only a
    // limit stores it as `maximum` alone (the row's dissipation_factor_is_maximum), a typical
    // value as `nominal`. A maximum is compared with a maximum and a nominal with a nominal,
    // exactly as before. When the kinds differ (one side a printed limit, the other a typical
    // value) the comparison cannot be concluded: the dissipation_factor row is UNVERIFIED, a
    // dissipation_factor_kind row (UNVERIFIED) says why, and a note names both values and their
    // kinds. No demotion, no cap (a secondary axis). A side stating a dissipation factor must
    // state its kind: a spec without the flag throws rather than being read as a nominal.
    const bool df_kind_mismatch = [&] {
        if (cat != "capacitor") return false;
        const auto o_v = num(original, "dissipation_factor"),
                   s_v = num(cand, "dissipation_factor");
        if (!o_v || !s_v) return false;
        auto is_max = [](const json& r, const char* side) {
            auto it = r.find("dissipation_factor_is_maximum");
            if (it == r.end() || !it->is_boolean())
                throw std::invalid_argument(
                    std::string("cross_reference: the ") + side + " capacitor " +
                    r.value("mpn", std::string("(no mpn)")) +
                    " states a dissipation_factor but no boolean dissipation_factor_is_maximum "
                    "(whether it is a printed maximum or a typical value)");
            return it->get<bool>();
        };
        const bool o_max = is_max(original, "original"), s_max = is_max(cand, "substitute");
        if (o_max == s_max) return false;
        auto kind = [](bool m) { return m ? "a printed maximum" : "a typical (nominal) value"; };
        char buf[400];
        std::snprintf(buf, sizeof buf,
                      "dissipation factor (tan delta) not comparable: the original's %g is %s, "
                      "the substitute's %g is %s — a limit and a typical value are different "
                      "figures; confirm both of the same kind from the datasheets",
                      *o_v, kind(o_max), *s_v, kind(s_max));
        notes.push_back(buf);
        params.push_back({{"name", "dissipation_factor_kind"}, {"verdict", UNVERIFIED}});
        return true;
    }();

    // ── MOSFET Qg basis (the Vgs the total gate charge is stated at) ─────────
    // Qg grows with the gate voltage the gate is charged to, so two Qg figures compare only at a
    // common Vgs (electrical.totalGateChargeVgs). ABT #3100: TK100E06N1 (Qg at no stated Vgs)
    // passed IRLB3036's 91 nC, a 4.5 V figure; ABT #3221: IRF7749L1 (183 nC at 10 V) passed
    // SiDR626LDP's 41 nC, stated at no Vgs. Rule (lead, 2026-12-08: unverified when the bases
    // differ or are unstated):
    //  * both state Qg and the same Vgs -> compared as stated;
    //  * both state Qg and either states a Vgs the other does not match (a different Vgs, or
    //    none) -> UNVERIFIED (qg and a qg_basis row), a note giving both values and voltages,
    //    no direction, no penalty (Qg is a secondary electrical: no demotion, no cap);
    //  * neither states a Vgs -> compared as stated, exactly as before (no basis is on record
    //    for either side, so none is skewed against another), with a note saying that neither
    //    does (ABT #3382: IPP011N03LF2S -> SiR532DP, #3459: CSD16556Q5B -> IQEH84NE2LM7UCG were
    //    graded on Qg with no word about its basis). No demotion, no cap.
    //    A substitute whose stated figure is the higher one may be far behind on it
    //    (SiHP186N60EF 32 nC at no stated Vgs -> IPP60R125C6 96 nC at 10 V, "upgrade"), so an
    //    'upgrade' then reads 'mixed' (decision 2026-12-25, ABT #4127).
    bool qg_basis_unverified = false;
    bool qg_higher_unverified = false;
    if (cat == "mosfet") {
        const auto oq = num(original, "qg"), sq = num(cand, "qg");
        const auto ov = num(original, "qg_vgs"), sv = num(cand, "qg_vgs");
        const bool same_basis = ov && sv && same_stated_value(*ov, *sv);
        if (oq && sq && (ov || sv) && !same_basis) {
            qg_basis_unverified = true;
            qg_higher_unverified = *sq > *oq && !same_stated_value(*sq, *oq);
            params.push_back({{"name", "qg_basis"}, {"verdict", UNVERIFIED}});
            char ob[48] = "no stated Vgs", sb[48] = "no stated Vgs", buf[480];
            if (ov) std::snprintf(ob, sizeof ob, "Vgs %g V", *ov);
            if (sv) std::snprintf(sb, sizeof sb, "Vgs %g V", *sv);
            std::snprintf(buf, sizeof buf,
                          "total gate charge quoted on different gate-voltage bases (original "
                          "%.3g nC at %s, substitute %.3g nC at %s) — not directly comparable, "
                          "Qg grows with the gate voltage it is charged to; confirm the "
                          "substitute's Qg at the original's drive from the datasheets",
                          *oq * 1e9, ob, *sq * 1e9, sb);
            notes.push_back(buf);
        } else if (oq && sq && !ov && !sv) {
            char vals[96];
            std::snprintf(vals, sizeof vals, "original %.3g nC, substitute %.3g nC", *oq * 1e9,
                          *sq * 1e9);
            notes.push_back(
                compared_as_stated_note("total gate charge", vals, "Vgs", "Qg", "grows with"));
        }
    }

    // ── MOSFET Rds(on) specified above the original's gate rating ────────────
    // A circuit built around the original never drives the gate above the original's maximum
    // Vgs, so a substitute's Rds(on) specified at a higher Vgs is a figure that circuit cannot
    // reach, and Rds(on) only rises as Vgs falls (ABT #3395: SiA923AEDJ, Vgs max 8 V ->
    // AONS21113, Rds(on) at 10 V, read rds_on 'pass' with no note). A verdict that would PASS is
    // then UNVERIFIED, noted, demoted and capped at minor_review; a WARN / FAIL stands, the
    // lower drive can only make it worse. Exempt: a common basis, i.e. the original's own
    // Rds(on) stated at that Vgs or higher (GaN parts quote it above their continuous rating).
    bool rds_on_over_gate_rating = false;
    if (cat == "mosfet") {
        const auto o_r = num(original, "rds_on"), s_r = num(cand, "rds_on");
        const auto o_gm = num(original, "vgs_max"), s_at = num(cand, "rds_on_vgs"),
                   o_at = num(original, "rds_on_vgs");
        const bool common_basis =
            o_at && s_at && (*s_at <= *o_at || same_stated_value(*o_at, *s_at));
        if (o_r && s_r && o_gm && s_at && *s_at > *o_gm && !same_stated_value(*s_at, *o_gm) &&
            !common_basis &&
            compare_numeric(spec_for("rds_on"), *o_r, *s_r).verdict == std::string(PASS)) {
            rds_on_over_gate_rating = true;
            // With the original's Rds(on) Vgs stated, the gate-drive block below pushes the
            // rds_on_basis row (a WARN); one row per name.
            if (!o_at) params.push_back({{"name", "rds_on_basis"}, {"verdict", UNVERIFIED}});
            demote();
            char buf[400];
            std::snprintf(buf, sizeof buf,
                          "the substitute's Rds(on) is specified at Vgs = %g V, above the "
                          "original's maximum gate-source voltage of %g V — a gate drive within "
                          "the original's rating does not reach it and Rds(on) is higher at a "
                          "lower Vgs, so Rds(on) is UNVERIFIED; confirm it at the circuit's "
                          "gate drive from the substitute's datasheet",
                          *s_at, *o_gm);
            notes.push_back(buf);
        }
    }

    // ── MOSFET Coss basis (the Vds the capacitances are stated at) ───────────
    // Coss falls by orders of magnitude with Vds, so two Coss figures compare only at a common
    // drain-source voltage — the diode Cj bias rule, applied to Vds (Qarlos r11 seed 24240811:
    // IPD95R2K0P7's 5 pF, stated at no Vds and close to its own curve near 400 V, passed
    // against AOD4N60's 53 pF at 25 V). Rule:
    //  * both state Coss and the original states its Vds: a substitute stating the same Vds is
    //    compared as stated; one stating a different Vds or none -> UNVERIFIED (coss and a
    //    coss_basis row), a note giving both values and voltages, no direction, no penalty.
    //    Coss is a secondary electrical, so no demotion and no cap (owner's secondary-axis
    //    rule, 2026-11-09);
    //  * the original states no Vds: see the ABT #3762 branch at the end of this block (the
    //    Qg basis rule mirrored).
    // A stated Coss(Vds) curve resolves the mismatch (owner curve rule 2026-11-14): the
    // substitute's curve read at the original's Vds, else the original's curve read at the
    // substitute's stated Vds — inside the curve's measured range only, never extrapolated,
    // linear in Vds (curve_checks). The scalar comparison is then made on that common basis
    // (the Coss spec, through curve_override["coss"]) and the note names the reading. With no curve
    // covering the other side's Vds, the rule above stands.
    bool coss_basis_unverified = false;
    if (cat == "mosfet") {
        const auto oc = num(original, "coss"), sc = num(cand, "coss");
        const auto ov = num(original, "coss_vds"), sv = num(cand, "coss_vds");
        if (oc && sc && ov &&
            !(sv && std::fabs(*ov - *sv) <= 1e-9 * std::max(std::fabs(*ov), std::fabs(*sv)))) {
            using curve_checks::read_at;
            const auto s_curve = curve_checks::view_curve(cand, "coss_curve");
            const auto o_curve = curve_checks::view_curve(original, "coss_curve");
            const auto s_at = s_curve ? read_at(*s_curve, *ov, Interp::Linear) : std::nullopt;
            const auto o_at =
                !s_at && sv && o_curve ? read_at(*o_curve, *sv, Interp::Linear) : std::nullopt;
            char rb[400], sv_txt[48] = "no stated Vds";
            if (sv) std::snprintf(sv_txt, sizeof sv_txt, "%g V", *sv);
            if (s_at) {
                curve_override["coss"] = {compare_numeric(spec_for("coss"), oc, s_at), oc, s_at};
                std::snprintf(rb, sizeof rb,
                              "output capacitance compared at the original's %g V: the "
                              "substitute's Coss(Vds) curve reads %.4g pF there (its record "
                              "states %g pF at %s) against the original's %g pF",
                              *ov, *s_at * 1e12, *sc * 1e12, sv_txt, *oc * 1e12);
                notes.push_back(rb + curve_checks::inferred_units(cand, "coss_curve", "substitute's"));
            } else if (o_at) {
                curve_override["coss"] = {compare_numeric(spec_for("coss"), o_at, sc), o_at, sc};
                std::snprintf(rb, sizeof rb,
                              "output capacitance compared at the substitute's %g V: the "
                              "original's Coss(Vds) curve reads %.4g pF there (its record "
                              "states %g pF at %g V) against the substitute's %g pF",
                              *sv, *o_at * 1e12, *oc * 1e12, *ov, *sc * 1e12);
                notes.push_back(rb + curve_checks::inferred_units(original, "coss_curve", "original's"));
            }
        }
        if (oc && sc && ov && !curve_override.count("coss") &&
            !(sv && std::fabs(*ov - *sv) <= 1e-9 * std::max(std::fabs(*ov), std::fabs(*sv)))) {
            coss_basis_unverified = true;
            params.push_back({{"name", "coss_basis"}, {"verdict", UNVERIFIED}});
            char buf[400];
            if (sv)
                std::snprintf(buf, sizeof buf,
                              "output capacitance quoted at different drain-source voltages "
                              "(original %g pF at %g V, substitute %g pF at %g V) — not "
                              "directly comparable, Coss falls steeply with Vds; confirm the "
                              "substitute's Coss at the original's Vds from its datasheet",
                              *oc * 1e12, *ov, *sc * 1e12, *sv);
            else
                std::snprintf(buf, sizeof buf,
                              "the original's output capacitance is %g pF at %g V; the "
                              "substitute's record states %g pF at no drain-source voltage — "
                              "not directly comparable, Coss falls steeply with Vds; confirm "
                              "its Coss at the original's Vds from the datasheet",
                              *oc * 1e12, *ov, *sc * 1e12);
            notes.push_back(buf);
        }
        // The original states no Vds (ABT #3762, the Qg basis rule mirrored; Qarlos r49 #36:
        // IPDQ60T017S7 -> SiHG018N60E FAILed Coss +190 % with no word about its basis):
        //  * only the substitute states one -> the original's Coss(Vds) curve read at it settles
        //    the comparison (inside its measured range, as above); with no such curve,
        //    UNVERIFIED (coss and a coss_basis row) and a note giving both values, no direction,
        //    no penalty, no demotion, no cap (a secondary electrical);
        //  * neither states one -> compared as stated, with the Qg rule's note saying so.
        if (oc && sc && !ov && sv) {
            const auto o_curve = curve_checks::view_curve(original, "coss_curve");
            const auto o_at = o_curve ? curve_checks::read_at(*o_curve, *sv, Interp::Linear)
                                      : std::nullopt;
            char rb[400];
            if (o_at) {
                curve_override["coss"] = {compare_numeric(spec_for("coss"), o_at, sc), o_at, sc};
                std::snprintf(rb, sizeof rb,
                              "output capacitance compared at the substitute's %g V: the "
                              "original's Coss(Vds) curve reads %.4g pF there (its record "
                              "states %g pF at no stated Vds) against the substitute's %g pF",
                              *sv, *o_at * 1e12, *oc * 1e12, *sc * 1e12);
                notes.push_back(rb + curve_checks::inferred_units(original, "coss_curve",
                                                                  "original's"));
            } else {
                coss_basis_unverified = true;
                params.push_back({{"name", "coss_basis"}, {"verdict", UNVERIFIED}});
                std::snprintf(rb, sizeof rb,
                              "the substitute's output capacitance is %g pF at %g V; the "
                              "original's record states %g pF at no drain-source voltage — "
                              "not directly comparable, Coss falls steeply with Vds; confirm "
                              "both at the same Vds from the datasheets",
                              *sc * 1e12, *sv, *oc * 1e12);
                notes.push_back(rb);
            }
        } else if (oc && sc && !ov && !sv) {
            char vals[96];
            std::snprintf(vals, sizeof vals, "original %g pF, substitute %g pF", *oc * 1e12,
                          *sc * 1e12);
            notes.push_back(compared_as_stated_note("output capacitance", vals, "Vds", "Coss",
                                                    "falls steeply with"));
        }
    }

    // ── diode Vf basis (the forward current the forward voltage is stated at) ─
    // Owner 2026-11-13 (Y5): Vf rises with forward current, so two forward voltages compare only
    // at a common test current — the Cj / Coss basis rule, applied to the current:
    //  * both state Vf and the original states its test current: a substitute stating the same
    //    current is compared as stated; one stating a different current or none -> UNVERIFIED
    //    (vf and a vf_basis row), a note giving both values and currents, no direction, no
    //    penalty, no demotion and no cap (Vf is a secondary electrical);
    //  * the original states no test current -> compared as stated, exactly as before.
    // A stated Vf(If) curve resolves the mismatch (owner curve rule 2026-11-14): the substitute's
    // curve read at the original's test current, else the original's curve read at the
    // substitute's stated current — inside the curve's measured range only, never extrapolated,
    // log-log in If (curve_checks). Only a curve stated at room temperature (25 degC, or 20 degC:
    // the same condition, owner 2026-11-14, is_room_temperature) is read: a scalar Vf states
    // no temperature on record, and the owner's decision (2026-11-14) takes it as 25 degC; a
    // curve at another temperature, or at none stated, is not on the scalar's basis. The scalar
    // comparison is then made on that common basis (the Vf spec, through curve_override["vf"])
    // and the note names the reading.
    bool vf_basis_unverified = false;
    if (cat == "diode") {
        const auto ov = num(original, "vf"), sv = num(cand, "vf");
        const auto oi = num(original, "vf_test_current"), si = num(cand, "vf_test_current");
        const bool vf_basis_differs =
            ov && sv && oi &&
            !(si && std::fabs(*oi - *si) <= 1e-9 * std::max(std::fabs(*oi), std::fabs(*si)));
        if (vf_basis_differs) {
            using curve_checks::read_at;
            // A family (owner 2026-12-07): its one member at room temperature, the scalar's basis.
            auto at_25 = [](const json& v) -> std::optional<SpecCurve> {
                if (curve_checks::is_family(v, "vf_curve"))
                    return curve_checks::view_room_member(v, "vf_curve");
                auto c = curve_checks::view_curve(v, "vf_curve");
                if (!c || !c->temperature || !is_room_temperature(*c->temperature))
                    return std::nullopt;
                return c;
            };
            const auto s_curve = at_25(cand), o_curve = at_25(original);
            const auto s_at = s_curve ? read_at(*s_curve, *oi, Interp::LogLog) : std::nullopt;
            const auto o_at =
                !s_at && si && o_curve ? read_at(*o_curve, *si, Interp::LogLog) : std::nullopt;
            char rb[560], si_txt[48] = "no stated current";
            if (si) std::snprintf(si_txt, sizeof si_txt, "%g A", *si);
            if (s_at) {
                curve_override["vf"] = {compare_numeric(spec_for("vf"), ov, s_at), ov, s_at};
                std::snprintf(rb, sizeof rb,
                              "forward voltage compared at the original's %g A: the "
                              "substitute's %g degC Vf(If) curve reads %.4g V there (its record "
                              "states %g V at %s) against the original's %g V (the scalar Vf "
                              "states no temperature and is taken as 25 degC; 20 and 25 degC "
                              "are both room temperature)",
                              *oi, *s_curve->temperature, *s_at, *sv, si_txt, *ov);
                notes.push_back(rb + curve_checks::inferred_units(cand, "vf_curve", "substitute's"));
            } else if (o_at) {
                curve_override["vf"] = {compare_numeric(spec_for("vf"), o_at, sv), o_at, sv};
                std::snprintf(rb, sizeof rb,
                              "forward voltage compared at the substitute's %g A: the "
                              "original's %g degC Vf(If) curve reads %.4g V there (its record "
                              "states %g V at %g A) against the substitute's %g V (the scalar "
                              "Vf states no temperature and is taken as 25 degC; 20 and 25 degC "
                              "are both room temperature)",
                              *si, *o_curve->temperature, *o_at, *ov, *oi, *sv);
                notes.push_back(rb + curve_checks::inferred_units(original, "vf_curve", "original's"));
            }
        }
        if (vf_basis_differs && !curve_override.count("vf")) {
            vf_basis_unverified = true;
            params.push_back({{"name", "vf_basis"}, {"verdict", UNVERIFIED}});
            char buf[400];
            if (si)
                std::snprintf(buf, sizeof buf,
                              "forward voltage quoted at different forward currents (original "
                              "%g V at %g A, substitute %g V at %g A) — not directly comparable, "
                              "Vf rises with current; confirm the substitute's Vf at the "
                              "original's current from its datasheet",
                              *ov, *oi, *sv, *si);
            else
                std::snprintf(buf, sizeof buf,
                              "the original's forward voltage is %g V at %g A; the substitute's "
                              "record states %g V with no test current stated — not directly "
                              "comparable, Vf rises with current; confirm its Vf at the "
                              "original's current from the datasheet",
                              *ov, *oi, *sv);
            notes.push_back(buf);
        }
    }

    // ── IGBT / BJT Vce(sat) basis (owner 2026-12-03, ABT #2611) ──────────────
    // Vce(sat) rises with the collector current, so two values are compared only when both
    // records state the same current (within the representation epsilon). When the stated
    // currents differ, only one side states one, or NEITHER does, the vce_sat row is
    // UNVERIFIED, with a vce_sat_basis row and a note asking to confirm the substitute's
    // Vce(sat) at the original's current, and no penalty. Same for IGBTs and BJTs.
    // BJT: electrical.saturationVoltageIc (SAS dd9d6e2).
    bool vce_sat_basis_unverified = false;
    if (cat == "igbt" || cat == "bjt") {
        const auto ov = num(original, "vce_sat"), sv = num(cand, "vce_sat");
        const auto oi = num(original, "vce_sat_ic"), si = num(cand, "vce_sat_ic");
        const bool same_basis =
            oi && si && std::fabs(*oi - *si) <= 1e-9 * std::max(std::fabs(*oi), std::fabs(*si));
        if (ov && sv && !same_basis) {
            vce_sat_basis_unverified = true;
            params.push_back({{"name", "vce_sat_basis"}, {"verdict", UNVERIFIED}});
            char si_o[48] = "no stated collector current", si_s[48] = "no stated collector current";
            if (oi) std::snprintf(si_o, sizeof si_o, "%g A", *oi);
            if (si) std::snprintf(si_s, sizeof si_s, "%g A", *si);
            char buf[400];
            std::snprintf(buf, sizeof buf,
                          "collector-emitter saturation voltage not on a common basis "
                          "(original %g V at %s, substitute %g V at %s) — Vce(sat) rises with "
                          "the collector current; confirm the substitute's Vce(sat) at the "
                          "original's current from its datasheet",
                          *ov, si_o, *sv, si_s);
            notes.push_back(buf);
            // A BJT: say so when the two points already order the parts, as Vce(sat) only rises
            // with the current: MMBTA28, 1.5 V at 0.1 A, against DSS4160T, 0.28 V at 1 A. A note
            // only, the row stays UNVERIFIED (decision 2026-12-24, ABT #4028): each figure is
            // stated at its own base current, which no record gives.
            if (cat == "bjt" && oi && si) {
                const bool behind = *si < *oi && *sv >= *ov, ahead = *si > *oi && *sv <= *ov;
                if (behind || ahead) {
                    std::snprintf(buf, sizeof buf,
                                  "the substitute's Vce(sat) is already %s at a %s collector "
                                  "current (%g V at %g A against %g V at %g A): expect it %s at "
                                  "the original's current, unless the two base currents, which "
                                  "the records do not state, say otherwise",
                                  behind ? "no lower" : "no higher", behind ? "lower" : "higher",
                                  *sv, *si, *ov, *oi, behind ? "higher" : "lower");
                    notes.push_back(buf);
                }
            }
        } else if (cat == "bjt" && ov && !sv) {
            // The substitute states none (ABT #4145: NSS12501UW3T2G, 35 mV at 1 A, took
            // PHPT60415NY-Q, and TTA2097 took PBSS5560PA, with no word on it): the table row is
            // UNVERIFIED; name the original's figure and its current. A note only, no cap.
            char at_o[48] = "at no stated collector current";
            if (oi) std::snprintf(at_o, sizeof at_o, "at %g A", *oi);
            char buf[320];
            std::snprintf(buf, sizeof buf,
                          "the original's collector-emitter saturation voltage is %g V %s; the "
                          "substitute's record states none — its conduction loss is unknown; "
                          "confirm its Vce(sat) at that current from the datasheet",
                          *ov, at_o);
            notes.push_back(buf);
        }
    }

    // ── BJT hFE basis (ABT #2615, the owner 2026-11-15 Vce(sat) rule) ────────
    // hFE falls off with the collector current at both ends. The same rule: two hFE(min) figures
    // are compared when both records state the same test current (electrical.dcCurrentGainIc)
    // or neither states one; otherwise the hfe_min row is UNVERIFIED, with an hfe_basis row and
    // a note, and no penalty (NSVPZTA92T1G -> CZTA92 failed a 1 mA figure against one at an
    // unstated current, Qarlos seed 95939696). Such a candidate is capped at minor_review
    // (decision 2026-12-22, ABT #3889); two minimums at no stated current on either side are
    // compared as stated, as before.
    //
    // A gap no test current explains (ABT #3323): FZTA14 (a Darlington, hFE >= 20000) took
    // NJT4031NT1G (hFE >= 200) as a drop_in 'upgrade', its gain row merely UNVERIFIED because
    // FZTA14 states no test current. Beyond kHfeGapRatio the two minimums are graded on the
    // stated figures, whatever their currents: below 1/10 of the original's the hfe_min row
    // FAILs; above 10x it WARNs (a part of another gain class, never a drop_in), on a common
    // basis too. The line was checked on the catalogue: of the 115 BJTs with two or more
    // records stating hFE, the widest spread between their records is 5.0x (BCV47, 10000 at
    // 0.1 A and 2000 at 1 mA).
    //
    // The original states a minimum and the substitute none (decision 2026-12-25, ABT #4145:
    // NSVMUN5131T1G, hFE >= 8 at 5 mA, took PDTA123EU as a drop_in with no word on the gain): a
    // note giving the original's figure and current, and the same cap at minor_review.
    bool hfe_basis_unverified = false;
    bool hfe_min_absent = false;
    HfeGap hfe_gap = HfeGap::None;
    // The substitute's MINIMUM gain is above the original's MAXIMUM, on a common basis, with no
    // maximum on the substitute's record (decision 2026-12-24, ABT #4028: BC556ABU, hFE 110-220,
    // took ZXTP722MA, hFE >= 300, as unverified). Its maximum is at least its minimum, so the
    // hfe_max row is proven higher: the WARN two stated maximums get. The other proven direction,
    // a substitute maximum below the original's minimum, needs nothing here: a record that states
    // a gain states its minimum, which is lower still, and the hfe_min row grades it.
    bool hfe_max_proven_higher = false;
    if (cat == "bjt") {
        const auto ov = num(original, "hfe_min"), sv = num(cand, "hfe_min");
        const auto oi = num(original, "hfe_ic"), si = num(cand, "hfe_ic");
        const bool same_basis =
            (!oi && !si) ||
            (oi && si && std::fabs(*oi - *si) <= 1e-9 * std::max(std::fabs(*oi), std::fabs(*si)));
        if (ov && sv && !same_basis) {
            hfe_basis_unverified = true;
            params.push_back({{"name", "hfe_basis"}, {"verdict", UNVERIFIED}});
            char si_o[48] = "no stated collector current", si_s[48] = "no stated collector current";
            if (oi) std::snprintf(si_o, sizeof si_o, "%g A", *oi);
            if (si) std::snprintf(si_s, sizeof si_s, "%g A", *si);
            char buf[400];
            std::snprintf(buf, sizeof buf,
                          "DC current gain not on a common basis (original hFE >= %g at %s, "
                          "substitute hFE >= %g at %s) — hFE varies with the collector current; "
                          "confirm the substitute's gain at the original's current from its "
                          "datasheet",
                          *ov, si_o, *sv, si_s);
            notes.push_back(buf);
        } else if (ov && !sv) {
            hfe_min_absent = true;
            char at_o[48] = "at no stated collector current";
            if (oi) std::snprintf(at_o, sizeof at_o, "at %g A", *oi);
            char buf[320];
            std::snprintf(buf, sizeof buf,
                          "the original guarantees a DC current gain hFE >= %g %s; the substitute's "
                          "record states no minimum — whether the base drive suffices is unknown; "
                          "confirm it from the datasheet",
                          *ov, at_o);
            notes.push_back(buf);
        }
        if (ov && sv && *ov > 0.0 && *sv > 0.0) {
            if (*sv > *ov * kHfeGapRatio)
                hfe_gap = HfeGap::FarAbove;
            else if (!same_basis && *sv < *ov / kHfeGapRatio)
                hfe_gap = HfeGap::FarBelow;  // a common basis already FAILs it (the table band)
        }
        const auto o_max = num(original, "hfe_max");
        hfe_max_proven_higher =
            same_basis && sv && o_max && !num(cand, "hfe_max") && *sv > *o_max;
        if (hfe_gap != HfeGap::None) {
            const bool above = hfe_gap == HfeGap::FarAbove;
            char buf[320];
            std::snprintf(buf, sizeof buf,
                          "minimum DC current gain %.3gx %s than the original's (hFE >= %g "
                          "against >= %g), more than a test-current difference is taken to "
                          "explain — %s",
                          above ? *sv / *ov : *ov / *sv, above ? "higher" : "lower", *sv, *ov,
                          above ? "check the base drive and bias network against the higher gain"
                                : "check that the base drive can supply the extra base current");
            notes.push_back(buf);
        }
    }

    // ── varistor surge / clamping basis (Qarlos r32/r33) ─────────────────────
    // A varistor's peak surge current is a rating AT an impulse (RAS surgeWaveform) and its
    // clamping voltage a point on the V-I curve AT a test current (RAS clampingCurrent). Two
    // figures stated at different conditions are not one quantity: ZOVA385K40E's 5 kA is a
    // 10/350 us lightning rating and V14E385P's 6 kA an 8/20 us one (r32 seed 35132627), and
    // 820522511's Vc and V250LA20CP's were measured at currents 2x apart (r32 seed 35342085,
    // r33 seed 35761001), yet both were graded "pass". The diode Vf / IGBT Vce(sat) basis rule
    // (owner 2026-11-13 / 2026-11-15): compared when both records state the same condition or
    // neither states one; a different condition, or one stated on one side only, leaves the
    // row UNVERIFIED with a basis row and a note giving both values and conditions. The
    // currents agree within the TVS clamping band (kVaristorClampCurrentBand = 1.1, the
    // diode's kClampCurrentBand). No scaling between waveforms or currents: neither the
    // pulse-derating nor the V-I curve is on record. As for the TVS ratings (Alf 2026-10-25):
    // an unweighed SURGE rating caps the grade as missing required data; an unweighed
    // clamping voltage is noted without a cap.
    bool varistor_surge_basis_unverified = false, varistor_clamp_basis_unverified = false;
    // Two clamping points at different stated currents can still settle the row (decision
    // 2026-12-24, ABT #4028, option 1): the V-I curve only rises with the current, so
    //   * the substitute at no more than the original's voltage at a HIGHER current clamps no
    //     higher at the original's current: PASS (NotWorse; 820556001, 175 V at 5 A, ->
    //     ERZV07D101, 165 V at 10 A);
    //   * the substitute already above the original's voltage at a LOWER current clamps higher at
    //     the original's current: WARN (Worse), never FAIL, because by how much is not on record.
    // No scaling. Every other pair stays UNVERIFIED, and so does, for now, the SAME voltage at a
    // lower current (ZOVS420K40E, 1120 V at 300 A, -> V680ZA05PX2855, 1120 V at 5 A): the
    // decision reads it as proven too, but an existing test pins such a pair as unverified
    // (820522511 -> V250LA20CP, test_crossref_classes.cpp) and changing it needs Alf's yes.
    enum class ClampProof { None, NotWorse, Worse };
    ClampProof varistor_clamp_proof = ClampProof::None;
    // Both varistor surge ratings stated, with the waveform unstated on at least one side
    // (owner 2026-11-21, A8 for neither side; one side only treated the same way, owner
    // 2026-11-21): UNVERIFIED, capped at minor_review.
    bool varistor_surge_waveform_unstated = false;
    // ... and in that tier, the substitute's stated figure below the original's (owner
    // 2026-12-08, ABT #3090): a tie-break for cross_reference's order, nothing else.
    bool varistor_surge_below_unweighed = false;
    if (cat == "varistor") {
        auto g = [](double v) {
            char b[40];
            std::snprintf(b, sizeof b, "%g", v);
            return std::string(b);
        };
        {
            const auto o = num(original, "peak_surge_current"), s = num(cand, "peak_surge_current");
            const std::string ow = str(original, "surge_waveform"), sw = str(cand, "surge_waveform");
            // Neither side naming its impulse is no common basis either (owner 2026-11-21, A3):
            // two "8 kA" figures may be an 8/20 us and a 10/350 us rating. UNVERIFIED, and
            // capped at minor_review (owner 2026-11-21, A8), not at the major_review of the
            // TVS rule below. A waveform stated on ONE side only is treated the same way
            // (owner 2026-11-21): nothing is known to differ, only one basis is unstated.
            // The TVS rule stays for two different STATED waveforms.
            if (o && s && (ow.empty() || ow != sw)) {
                varistor_surge_basis_unverified = true;
                params.push_back({{"name", "peak_surge_current_basis"}, {"verdict", UNVERIFIED}});
                // The TVS surge-rating rule (Alf 2026-10-25): a surge rating not weighed on a
                // common impulse caps the grade as missing required data, not a rejection.
                demote();
                // A waveform unstated on either side (or both) costs the WARN penalty, not
                // FAIL (owner 2026-11-21, A12 and the one-sided extension): nothing is known
                // to differ, only a basis is unstated. Two different stated waveforms keep
                // the TVS rule's FAIL penalty and major_review cap.
                if (ow.empty() || sw.empty()) {
                    penalty += opt.gate_weight * kVerdictWarnPenalty;
                    varistor_surge_waveform_unstated = true;
                    varistor_surge_below_unweighed = *s < *o;
                } else {
                    penalty += opt.gate_weight * kVerdictFailPenalty;
                    missing_required_data = true;
                }
                auto at = [](const std::string& w) {
                    return w.empty() ? std::string("at no stated waveform") : "at " + w + " us";
                };
                notes.push_back("peak surge current stated at different or unstated impulses (" +
                                g(*o) + " A " + at(ow) + " on the original, " + g(*s) + " A " +
                                at(sw) + " on the substitute) — not comparable; confirm the "
                                "substitute's surge rating at the original's waveform from its "
                                "datasheet");
            }
        }
        {
            constexpr double kVaristorClampCurrentBand = 1.1;
            const auto o = num(original, "clamping_voltage"), s = num(cand, "clamping_voltage");
            const auto oi = num(original, "clamping_current"), si = num(cand, "clamping_current");
            // Neither record stating its test current is no common basis either (owner
            // 2026-12-05, ABT #2975): a varistor's clamping voltage is quoted at a current that
            // scales with the disc (Littelfuse V07E510P, 7 mm, against the 10 mm 821KD10J), so
            // two bare figures say nothing about each other. UNVERIFIED with a note, no grade
            // cap (the note-only rule above, as for Vce(sat), ABT #2611).
            const bool same_basis =
                oi && si && std::max(*oi, *si) <= kVaristorClampCurrentBand * std::min(*oi, *si);
            if (o && s && oi && si && !same_basis) {
                if (*si > *oi && *s <= *o)
                    varistor_clamp_proof = ClampProof::NotWorse;
                else if (*si < *oi && *s > *o && !same_stated_value(*s, *o))
                    varistor_clamp_proof = ClampProof::Worse;
            }
            if (varistor_clamp_proof != ClampProof::None) {
                const bool worse_proven = varistor_clamp_proof == ClampProof::Worse;
                notes.push_back("clamping voltage stated at different test currents: " + g(*o) +
                                " V at " + g(*oi) + " A on the original, " + g(*s) + " V at " +
                                g(*si) + " A on the substitute — " +
                                (worse_proven
                                     ? "already higher at a lower current, so the substitute "
                                       "clamps higher at the original's current; confirm by how "
                                       "much from its datasheet"
                                     : "no higher at a higher current, so the substitute clamps "
                                       "no higher at the original's current"));
            } else if (o && s && !same_basis) {
                varistor_clamp_basis_unverified = true;
                params.push_back({{"name", "clamping_voltage_basis"}, {"verdict", UNVERIFIED}});
                auto at = [&](const std::optional<double>& i) {
                    return i ? "at " + g(*i) + " A" : std::string("at no stated test current");
                };
                notes.push_back(std::string(!oi && !si ? "clamping voltage stated with no test "
                                                         "current on either record ("
                                                       : "clamping voltage stated at different "
                                                         "test currents (") +
                                g(*o) + " V " + at(oi) + " on the original, " + g(*s) + " V " +
                                at(si) +
                                " on the substitute) — not comparable, the clamping voltage "
                                "rises with the current; confirm the substitute's clamping "
                                "voltage at the original's current from its datasheet");
            }
        }
    }

    // ── capacitance tolerance (the band each record guarantees) ─────────────
    // A capacitor's tolerance is the band the circuit was designed around, exactly as a
    // resistor's is: a +/-5 % C0G is not a drop-in for a +/-1 % one in a filter or timing
    // network. Kelvin never compared it — the capacitor spec carried no tolerance — so
    // CDR31BP470BFYSAB (47 pF +/-1 %) took +/-5 % GRM21A5 parts at the same grade and
    // penalty as its +/-1 % equivalent, and MCARQ167SCG0R3ATRA1J (0.3 pF +/-0.05 pF) took a
    // +/-0.1 pF GQM part as drop_in (Qarlos 2026-11-09, seeds 20365838 / 21727315).
    // Rule (DECISION for the owner to confirm): each record's band is its stated minimum and
    // maximum, in farads, as deviations below and above its own nominal (asymmetric bands
    // such as -20/+80 % stay asymmetric):
    //   * equal nominals -> the deviations are compared in FARADS, the unit the records state,
    //     so an absolute small-part tolerance (+/-0.05 pF) is never turned into a percentage;
    //   * different nominals (the value window allows them) -> each deviation is taken as a
    //     fraction of that record's OWN stated nominal; nothing is assumed about either part;
    //   * the substitute's band wider on either side -> FAIL, a note quoting both bands — the
    //     timing-tolerance rule (no warn band), since a looser guarantee is a regression
    //     however small; tighter or equal -> PASS;
    //   * the original states a band and the substitute does not -> UNVERIFIED and noted; a
    //     secondary axis, so no demotion and no grade cap (owner, 2026-11-09);
    //   * the original states none -> not compared (no basis exists for any candidate).
    // One fact, one verdict: where this ran, the shared table's tolerance_pct row is skipped.
    bool cap_tol_judged = false;
    if (cat == "capacitor") {
        const auto o_n = num(original, "value_si"), s_n = num(cand, "value_si");
        const auto o_lo = num(original, "capacitance_min"), o_hi = num(original, "capacitance_max");
        const auto s_lo = num(cand, "capacitance_min"), s_hi = num(cand, "capacitance_max");
        auto farads = [](double f) {
            const char* u = "F";
            double v = f;
            if (f < 1e-9) { v = f * 1e12; u = "pF"; }
            else if (f < 1e-6) { v = f * 1e9; u = "nF"; }
            else if (f < 1e-3) { v = f * 1e6; u = "uF"; }
            else { v = f * 1e3; u = "mF"; }
            char b[48];
            std::snprintf(b, sizeof b, "%.4g %s", v, u);
            return std::string(b);
        };
        auto band = [&](double n, double lo, double hi) {
            const double dn = n - lo, up = hi - n;
            const double rel = 1e-9 * n;
            std::string s = std::fabs(dn - up) <= rel
                                ? "+/-" + farads(up)
                                : "-" + farads(dn) + "/+" + farads(up);
            s += " (" + (std::fabs(dn - up) <= rel ? "+/-" + plain_pct(100.0 * up / n)
                                                     : "-" + plain_pct(100.0 * dn / n) + "/+" +
                                                           plain_pct(100.0 * up / n)) + ")";
            return s;
        };
        if (o_n && *o_n > 0 && o_lo && o_hi) {
            cap_tol_judged = true;
            if (s_n && *s_n > 0 && s_lo && s_hi) {
                const bool same_nominal = std::fabs(*o_n - *s_n) <= 1e-9 * std::max(*o_n, *s_n);
                // Owner 2026-11-21 (C2): when BOTH bands are absolute (pF) bands, the absolute
                // widths are compared in farads whatever the nominals: VJ1111D2R4CLGAT (2.4 pF
                // +/-0.25 pF) and C0805C229CDGACTU (2.2 pF +/-0.25 pF) guarantee the same band,
                // which the percentages (10.4 % vs 11.4 %) called looser (Qarlos r34, seed
                // 36284646). The records state farads only, so "absolute" is read from the band
                // itself: each record's deviations below and above its nominal both equal one
                // of the EIA-198 absolute tolerance steps (A 0.05, B 0.1, C 0.25, D 0.5 pF),
                // within 1e-6 relative (decimal renderings), on a nominal below 10 pF, the
                // range those pF letters are printed for. Percentage bands keep the rule below.
                auto absolute_band = [](double n, double lo, double hi) {
                    if (!(n < 10e-12)) return false;
                    auto step = [](double d) {
                        for (double a : {0.05e-12, 0.1e-12, 0.25e-12, 0.5e-12})
                            if (std::fabs(d - a) <= 1e-6 * a) return true;
                        return false;
                    };
                    return step(n - lo) && step(hi - n);
                };
                const bool absolute = absolute_band(*o_n, *o_lo, *o_hi) &&
                                      absolute_band(*s_n, *s_lo, *s_hi);
                // Deviations below / above nominal, in farads (equal nominals, or two absolute
                // bands) or as a fraction of each record's own nominal (different nominals).
                const bool in_farads = same_nominal || absolute;
                const double o_scale = in_farads ? 1.0 : *o_n, s_scale = in_farads ? 1.0 : *s_n;
                const double o_dn = (*o_n - *o_lo) / o_scale, o_up = (*o_hi - *o_n) / o_scale;
                const double s_dn = (*s_n - *s_lo) / s_scale, s_up = (*s_hi - *s_n) / s_scale;
                // 1e-6 relative slack: the records' farads are decimal renderings (4.465e-11
                // stored as 4.4649999999999996e-11), not a tolerance on the guarantee.
                auto wider = [](double s, double o) { return s > o * (1.0 + 1e-6) + 1e-30; };
                const bool looser = wider(s_dn, o_dn) || wider(s_up, o_up);
                params.push_back({{"name", "capacitance_tolerance"}, {"verdict", looser ? FAIL : PASS}});
                if (looser) {
                    demote();
                    ++worse;
                    penalty += opt.gate_weight * kVerdictFailPenalty;
                    notes.push_back("looser capacitance tolerance: the substitute guarantees " +
                                    band(*s_n, *s_lo, *s_hi) + " against the original's " +
                                    band(*o_n, *o_lo, *o_hi) +
                                    " — not a drop-in wherever the value sets a filter, timing "
                                    "or matching point");
                }
            } else {
                params.push_back({{"name", "capacitance_tolerance"}, {"verdict", UNVERIFIED}});
                notes.push_back("the original guarantees " + band(*o_n, *o_lo, *o_hi) +
                                "; the substitute's record states no capacitance band — confirm "
                                "its tolerance from the datasheet");
            }
        }
    }
    // A rating comparable only on a common basis (owner basis rule): two stated values are
    // compared when both records state the same basis or neither states one; a basis stated by
    // one record only, or two different ones, leaves the pair UNVERIFIED with a note, counted
    // in neither direction. No conversion between bases is attempted.
    auto basis_differs = [&](const char* key, const char* basis_key) {
        if (!num(original, key) || !num(cand, key)) return false;
        const auto ob = num(original, basis_key), sb = num(cand, basis_key);
        if (!ob && !sb) return false;
        return !(ob && sb && std::fabs(*ob - *sb) <= 1e-9 * std::max(std::fabs(*ob), 1.0));
    };
    // A converter's SNR on the input frequency it is specified at (ABT #2660).
    const bool snr_basis_unverified = cat == "analog" && basis_differs("snr_db", "snr_frequency");
    // A capacitor's rated endurance on the rated (upper category) temperature (ABT #2676).
    const bool endurance_basis_unverified =
        cat == "capacitor" && basis_differs("endurance_h", "temp_max_C");
    // A BJT's power rating on the thermal condition it is stated at (Alf 2026-12-21 and 2026-12-25,
    // ABT #3739: MJE722, 1.25 W in free air, took KSD1692YS, 15 W with the case held, as a pass).
    // Two ratings are compared only when both records state the SAME basis; different bases, or
    // one not stated by either record, leave the row UNVERIFIED with a note naming both ratings
    // (below), no penalty, no demotion and no cap. 'board' and 'ambient' are different bases.
    // Unlike basis_differs above, two unstated bases are NOT read as a common one. A spec without
    // the key is a basis not stated.
    auto power_basis = [](const json& j) -> PowerBasis {
        const auto it = j.find("power_dissipation_basis");
        if (it == j.end() || it->is_null()) return PowerBasis::Unstated;
        const auto b = it->is_string() ? power_basis_from(it->get<std::string>()) : std::nullopt;
        if (!b)
            throw std::invalid_argument("cross_reference: '" + str(j, "mpn") +
                                        "' power_dissipation_basis " + it->dump() +
                                        " is not case / ambient / board or null");
        return *b;
    };
    const PowerBasis o_power_basis = cat == "bjt" ? power_basis(original) : PowerBasis::Unstated;
    const PowerBasis s_power_basis = cat == "bjt" ? power_basis(cand) : PowerBasis::Unstated;
    const bool bjt_power_basis_unverified =
        cat == "bjt" && num(original, "power_dissipation") && num(cand, "power_dissipation") &&
        (o_power_basis == PowerBasis::Unstated || o_power_basis != s_power_basis);
    // ... and the substitute's figure is the lower one: whether it carries the power is open, so it
    // is no drop-in (decided 2026-12-26, ABT #3739: MJD45H11, 1.75 W at no stated basis, came back
    // drop_in for the 20 W CJD45H11). A higher or equal figure is not capped.
    const bool bjt_power_basis_lower =
        bjt_power_basis_unverified &&
        *num(cand, "power_dissipation") < *num(original, "power_dissipation") &&
        !same_stated_value(*num(cand, "power_dissipation"), *num(original, "power_dissipation"));
    // The original states a rated endurance and the substitute's record does not: no demotion
    // and no cap, but 'upgrade' / 'equivalent' would claim a life comparison that was never
    // made, so the direction reads 'unknown' (owner 2026-11-30, KEMET PEH536SCG3680M3).
    bool capacitor_life_unweighed = false;
    // Two stated dielectric codes that differ and have no known order (ABT #3354).
    bool dielectric_order_unknown = false;
    // A comparator at least kComparatorSpeedClassRatio times faster (ABT #2874).
    const bool comparator_speed_class_differs = [&] {
        if (cat != "analog" || str(original, "subtype") != "comparator") return false;
        const auto o = num(original, "propagation_delay"), s = num(cand, "propagation_delay");
        if (!o || !s || *o <= 0 || *s <= 0) return false;
        const double scaled = *s * kComparatorSpeedClassRatio;
        return scaled < *o || same_stated_value(scaled, *o);
    }();
    // ── PARAM_SPECS verdicts (the shared Heaviside table) ────────────────────
    for (const ParamSpec& spec : params_for(cat)) {
        // Where this row's notes start: a FAIL that reaches the end of the row with none of its
        // own gets the shortfall note (ABT #3733, fail_shortfall_note).
        const std::size_t notes_at_row = notes.size();
        // The supply current (current_consumption, v22) is a supply parameter like the range:
        // a passive crystal or resonator has none, so it is skipped for them too.
        const bool supply_key = spec.key == "supply_min_V" || spec.key == "supply_max_V" ||
                                spec.key == "current_consumption";
        if (cat == "timeBase" && supply_key && timebase_passive) continue;
        // The conversion architecture is an ADC identity only (kAnalog).
        if (cat == "analog" && spec.key == "architecture" && str(original, "subtype") != "adc")
            continue;
        // A digital isolator's isolation rating (owner 2026-11-21, B7) is compared for an
        // isolator original only. The operating range is compared for every analog subtype
        // (owner 2026-11-21, B11).
        if (cat == "analog" && spec.key == "isolation_voltage_V" &&
            str(original, "subtype") != "digitalIsolator")
            continue;
        // The input terminal and its limits exist on a pre-biased transistor only (ABT #4026).
        // Against a stated plain BJT the configuration row has already failed, and "the record
        // states no input limit" would ask for a rating that part cannot have.
        if (cat == "bjt" &&
            (spec.key == "input_voltage_max" || spec.key == "input_reverse_voltage_max")) {
            auto stated_plain = [](const json& j) {
                const auto it = j.find("prebiased");
                return it != j.end() && it->is_boolean() && !it->get<bool>();
            };
            if (stated_plain(original) || stated_plain(cand)) continue;
        }
        // A difference amplifier's fixed gain (owner 2026-11-21, B12) is compared for a
        // difference-amplifier original only.
        if (cat == "analog" && spec.key == "fixed_gain" &&
            str(original, "subtype") != "differenceAmplifier")
            continue;
        // The switch / multiplexer arrangement is an identity of those two subtypes only, and
        // the on-path bandwidth (ABT #2977) is compared for them only.
        if (cat == "analog" && (spec.key == "configuration" || spec.key == "bandwidth") &&
            str(original, "subtype") != "analogSwitch" && str(original, "subtype") != "multiplexer")
            continue;
        // A programmable original or blank substitute: the frequency verdict is the range
        // check (programmable_frequency_fit), which also runs when neither record states a
        // single frequency.
        if (cat == "timeBase" && spec.key == "frequency" && prog_freq.applies) {
            params.push_back({{"name", "frequency"}, {"verdict", prog_freq.pass ? PASS : FAIL}});
            notes.push_back(prog_freq.note);
            if (!prog_freq.pass) return reject(prog_freq.reject_reason, prog_freq.unverifiable);
            // A blank admitted for an original that states one fixed frequency is not a plain
            // drop-in: it must be ORDERED programmed to that frequency (owner, 2026-11-13, M0).
            // Capped at minor_review and demoted; the 'order it programmed to X Hz' note above
            // says what the step is. A blank covering a programmable original's range is not
            // capped here — that original was itself a blank.
            if (prog_freq.blank_for_fixed) {
                timebase_prog_order = true;
                demote();
            }
            continue;
        }
        if (cat == "capacitor" && spec.key == "tolerance_pct" && cap_tol_judged) continue;
        bool has_data = detail::present(original, spec.key) || detail::present(cand, spec.key);
        const auto curve_ov = curve_override.find(spec.key);
        if (curve_ov != curve_override.end()) has_data = true;
        if (spec.key == "saturation_current")
            has_data = has_data || detail::present(original, "saturation_points") ||
                       detail::present(cand, "saturation_points");
        // A magnetic's saturation current stated on NEITHER record (Qarlos bench 20269028
        // IHSM5832ER151L -> B82477G2154M000, r16 26859036 LSQCA201616T680M -> LQH2MCN680K02):
        // the axis was skipped without a row, so a part came back drop_in / 'upgrade' with
        // nothing saying Isat was never compared. Missing on both sides is not penalised, and
        // since 2026-11-14 (owner) it caps at minor_review like every primary axis stated by
        // neither record (both_unstated_primary); before that it was not capped (owner 2026-11-12: identical for every candidate, it cannot skew one against
        // another), but the gap is shown as an UNVERIFIED row with a note (owner, 2026-11-13;
        // test_crossref_ranking_golden ABT #545 was narrowed to "no footprint/package note"
        // with the owner's approval). The direction becomes 'unknown' for 'upgrade' and
        // 'equivalent' (owner 2026-11-13; see out["direction"] below).
        if (!has_data) both_unstated(spec.key);  // owner 2026-11-14
        if (!has_data && cat == "magnetic" && spec.key == "saturation_current") {
            params.push_back({{"name", spec.key}, {"verdict", UNVERIFIED}});
            isat_unstated_both = true;
            notes.push_back("saturation current stated by neither record — Isat was not "
                            "compared, so whether the substitute saturates before the original "
                            "is unknown; confirm both from the datasheets");
            continue;
        }
        if (!has_data) continue;
        const bool power_at_t = cat == "resistor" && spec.key == "power_rating" && power_t.applies;
        // With no basis for the substitute's power at T_ref, a nominal rating below the
        // original's is a FAIL, not merely unverified: whatever its derating, the substitute
        // delivers at most its nominal there, and that is already less than the original's.
        const bool power_nominal_short =
            power_at_t && !power_t.subst && *detail::jnum(cand, spec.key) < *power_t.orig;
        const bool pin_field = spec.key == "pitch_mm" && connector_pitch.verdict != nullptr;
        const bool ripple_blind =
            cat == "capacitor" && ((spec.key == "ripple_current" &&
                                    (ripple_basis_unverified || ripple_temp_basis_unverified)) ||
                                   (spec.key == "esr" && esr_basis_unverified));
        const bool coss_blind = (cat == "varistor" && spec.key == "peak_surge_current" &&
                                 varistor_surge_basis_unverified) ||
                                (cat == "varistor" && spec.key == "clamping_voltage" &&
                                 varistor_clamp_basis_unverified) ||
                                (cat == "mosfet" && spec.key == "coss" && coss_basis_unverified) ||
                                (cat == "mosfet" && spec.key == "qg" && qg_basis_unverified) ||
                                (cat == "mosfet" && spec.key == "rds_on" &&
                                 rds_on_over_gate_rating) ||
                                (cat == "diode" && spec.key == "vf" && vf_basis_unverified) ||
                                (spec.key == "vce_sat" && vce_sat_basis_unverified) ||
                                (spec.key == "hfe_min" && hfe_basis_unverified) ||
                                (spec.key == "hfe_max" && hfe_basis_unverified) ||
                                (cat == "bjt" && spec.key == "power_dissipation" &&
                                 bjt_power_basis_unverified) ||
                                (cat == "analog" && spec.key == "snr_db" &&
                                 snr_basis_unverified) ||
                                (cat == "capacitor" && spec.key == "endurance_h" &&
                                 endurance_basis_unverified) ||
                                (cat == "capacitor" && spec.key == "dissipation_factor" &&
                                 (df_basis_unverified || df_kind_mismatch));
        const bool work_v_basis = spec.key == "max_voltage_V" && work_v.applies;
        // An Rds(on) specified at a HIGHER gate drive than the original's is not shown to be
        // lower at the original's (the rds_on_basis WARN below): it never counts as a gain
        // (ABT #3935). A higher one is worse at either drive and still counts.
        const auto rds_o_vgs = num(original, "rds_on_vgs"), rds_s_vgs = num(cand, "rds_on_vgs");
        const bool rds_on_lead_unproven = cat == "mosfet" && spec.key == "rds_on" &&
                                          curve_ov == curve_override.end() && rds_o_vgs &&
                                          rds_s_vgs && *rds_s_vgs > *rds_o_vgs + 1e-9;
        // A diode's breakdown grade is DERIVED, (Vz max - Vz min) / (Vz max + Vz min), from two
        // window figures the datasheet states to 0.1 V. Two 5 % TVS grades therefore come out
        // 4.99419 % (43 V class, 40.9-45.2 V) and 4.99469 % (47 V class, 44.7-49.4 V), and the
        // strict compare called the second "looser" and warned while its own note printed
        // "4.99 %" for both (Qarlos r9 seed 23088792, P6KE43CA-B -> P6KE47CA-E3/54). A
        // difference below the note's 0.01 % print resolution is rounding in the derivation,
        // not a wider guarantee: the verdict may not claim what its note cannot show.
        const bool vz_grade_same = [&] {
            if (cat != "diode" || spec.key != "vz_tolerance_pct") return false;
            const auto o = detail::jnum(original, spec.key), s = detail::jnum(cand, spec.key);
            if (o && s && std::fabs(*s - *o) < kVzGradePrintResolutionPct / 2.0) return true;
            // TVS / zener grades derived from two printed band edges (ABT #3117, #3139,
            // #3141, #3244): the #3023 rounding rule extended to the derived grade (lead
            // 2026-12-08, R3). An edge moved by datasheet rounding of up to 0.5 % of the
            // nominal moves the half-width-over-midpoint grade by up to 0.5 percentage
            // points, so a substitute grade at most that much above the original's is the
            // same grade: 1.5KE51CA 48.5-53.6 V (5.00 %) against LCE45A 50.0-55.3 V
            // (5.03 %), SMF22A 24.4-26.9 V (4.87 %) against PTVS24VS1UTR-QX 26.7-29.5 V
            // (4.98 %). A 5 % against a 10 % grade still differs by 5 points.
            if (o && s && *s - *o <= 100.0 * kZenerRoundingFracOfNominal) return true;
            // A zener whose band edges differ from the original's by datasheet rounding
            // only (ABT #3023) carries the same grade.
            return zener_band_same_by_rounding(original, cand);
        }();
        // vz_grade_same also passes ANY tighter grade; only one inside the rounding slack is
        // level with the original's, a clearly tighter one stays a gain (ABT #3935).
        const bool vz_grade_level = [&] {
            if (!vz_grade_same) return false;
            const auto o = detail::jnum(original, spec.key), s = detail::jnum(cand, spec.key);
            return (o && s && std::fabs(*s - *o) <= 100.0 * kZenerRoundingFracOfNominal) ||
                   zener_band_same_by_rounding(original, cand);
        }();
        // Two withstand isolation voltages tested for different durations (a 60 s UL 1577
        // rating against a 1 s production test) are not the same figure (owner 2026-11-21, B7).
        const bool iso_duration_differs = [&] {
            if (cat != "analog" || spec.key != "isolation_voltage_V") return false;
            const auto o = num(original, "isolation_duration_s"),
                       s = num(cand, "isolation_duration_s");
            return o && s && std::fabs(*o - *s) > 1e-9 && num(original, spec.key.c_str()) &&
                   num(cand, spec.key.c_str());
        }();
        const bool bead_z_row =
            spec.key == "impedance_100mhz" && bead_z_band != BeadZBand::NotApplied;
        const bool hfe_gap_row = spec.key == "hfe_min" && hfe_gap != HfeGap::None;
        // ABT #3638: the substitute's end that only touches the original's window.
        const bool supply_touch_row =
            (analog_supply_touch == SupplyTouch::SubstituteMaxAtOriginalMin &&
             spec.key == "supply_max_V") ||
            (analog_supply_touch == SupplyTouch::SubstituteMinAtOriginalMax &&
             spec.key == "supply_min_V");
        const ParamOutcome outcome =
            supply_touch_row      ? ParamOutcome(FAIL)
            : iso_duration_differs ? ParamOutcome(UNVERIFIED)
            : bead_z_row          ? ParamOutcome(bead_z_band == BeadZBand::Far ? WARN : PASS)
            : pin_field           ? ParamOutcome(connector_pitch.verdict)
            : curve_ov != curve_override.end() ? curve_ov->second.outcome
            : vz_grade_same       ? ParamOutcome(PASS)
            : ripple_blind        ? ParamOutcome(UNVERIFIED)
            : hfe_gap_row         ? ParamOutcome(hfe_gap == HfeGap::FarAbove ? WARN : FAIL)
            : hfe_max_proven_higher && spec.key == "hfe_max" ? ParamOutcome(WARN)  // #4028
            : coss_blind          ? ParamOutcome(UNVERIFIED)
            // Proven above the original's by the two stated points, the size unknown (#4028).
            : cat == "varistor" && spec.key == "clamping_voltage" &&
                      varistor_clamp_proof == ClampProof::Worse
                ? ParamOutcome(WARN)
            : work_v_basis        ? compare_numeric(spec, work_v.orig, work_v.subst)
            : !power_at_t         ? compare_param(spec, original, cand)
            : power_t.subst       ? compare_numeric(spec, power_t.orig, power_t.subst)
            : power_nominal_short ? ParamOutcome(FAIL)
                                  : ParamOutcome(UNVERIFIED);
        // A technology difference the owner allows (timing_technology_cross): an established
        // difference, so a WARN — not the identity FAIL that would reject it below.
        const bool timebase_tech_allowed =
            cat == "timeBase" && spec.key == "technology" &&
            (timebase_tech_cross == TimingTechCross::MemsQuartz ||
             timebase_tech_cross == TimingTechCross::TcxoUpgrade);
        const std::string verdict = timebase_tech_allowed && outcome.verdict == std::string(FAIL)
                                        ? std::string(WARN)
                                        : outcome.verdict;
        params.push_back({{"name", spec.key}, {"verdict", verdict}});
        // A BJT's hFE(min) is a primary rating (owner 2026-12-05, ABT #2939): one the original
        // states and the substitute is not verified against (a different test current, or no
        // figure) leaves the candidate 'partial', never 'recommended'; the #1945 tiers sort it
        // below the candidates whose hFE passes. Two stated minimums on a different or
        // one-sided test-current basis also cap the grade at minor_review (decision 2026-12-22,
        // ABT #3889: MJE18004G, hFE >= 14 at 0.3 A, stayed drop_in at rank 1 for BUL742C,
        // hFE >= 25 at 0.8 A; hfe_basis_unverified in the grade table), and so does a minimum the
        // substitute does not state (ABT #4145; hfe_min_absent).
        if (cat == "bjt" && spec.key == "hfe_min" && verdict == UNVERIFIED &&
            detail::present(original, "hfe_min"))
            demote();
        // IGBT Rth(j-c) (owner 2026-11-21, A9): stated by one record only -> UNVERIFIED with a
        // note (a secondary axis: no cap).
        if (cat == "igbt" && spec.key == "rth_jc" && verdict == UNVERIFIED) {
            const bool o_has = detail::present(original, spec.key);
            notes.push_back(std::string("junction-to-case thermal resistance Rth(j-c) stated by ") +
                            (o_has ? "the original only" : "the substitute only") +
                            " — whether the substitute runs its junction hotter at the same "
                            "loss is unknown; confirm it from both datasheets");
        }
        // MOSFET Rth(j-c) (lead rule R1, 2026-12-08; ABT #3069, #3190): a higher value WARNs,
        // one stated by one record only is UNVERIFIED; both say so in a note naming the values.
        if (cat == "mosfet" && spec.key == "rth_jc" && (verdict == UNVERIFIED || verdict == WARN)) {
            const auto o_r = num(original, "rth_jc"), s_r = num(cand, "rth_jc");
            char buf[400];
            if (verdict == WARN && o_r && s_r)
                std::snprintf(buf, sizeof buf,
                              "junction-to-case thermal resistance Rth(j-c) %.3g K/W against the "
                              "original's %.3g K/W (%.2gx) — the junction runs hotter at the same "
                              "loss and heatsink; check the thermal budget against the "
                              "substitute's datasheet",
                              *s_r, *o_r, *s_r / *o_r);
            else if (o_r)
                std::snprintf(buf, sizeof buf,
                              "junction-to-case thermal resistance Rth(j-c) stated by the original "
                              "only (%.3g K/W) — whether the substitute runs its junction hotter "
                              "at the same loss is unknown; confirm it from its datasheet",
                              *o_r);
            else
                std::snprintf(buf, sizeof buf,
                              "junction-to-case thermal resistance Rth(j-c) stated by the "
                              "substitute only (%.3g K/W) — the original's is not in its record, "
                              "so the two cannot be compared; confirm both from the datasheets",
                              *s_r);
            notes.push_back(buf);
        }
        // MOSFET body-diode reverse recovery (lead rule R1, 2026-12-08; ABT #3133, #3250): a
        // higher Qrr / trr WARNs, one stated by one record only is UNVERIFIED; both say so in a
        // note naming the values.
        if (cat == "mosfet" && (spec.key == "qrr" || spec.key == "trr") &&
            (verdict == UNVERIFIED || verdict == WARN)) {
            const bool q = spec.key == "qrr";
            const double scale = 1e9;  // C -> nC, s -> ns
            const char* what = q ? "body-diode reverse-recovery charge Qrr"
                                 : "body-diode reverse-recovery time trr";
            const char* unit = q ? "nC" : "ns";
            const auto o_v = num(original, spec.key.c_str()), s_v = num(cand, spec.key.c_str());
            char buf[480];
            if (verdict == WARN && o_v && s_v)
                std::snprintf(buf, sizeof buf,
                              "%s %.4g %s against the original's %.4g %s — a slower body diode: "
                              "more recovery loss and stress in a hard-commutated bridge "
                              "(the records state no test di/dt or current); confirm it from "
                              "both datasheets",
                              what, *s_v * scale, unit, *o_v * scale, unit);
            else if (o_v)
                std::snprintf(buf, sizeof buf,
                              "%s stated by the original only (%.4g %s) — the substitute's body "
                              "diode recovery is unknown; confirm it from its datasheet if the "
                              "body diode conducts in the circuit",
                              what, *o_v * scale, unit);
            else
                std::snprintf(buf, sizeof buf,
                              "%s stated by the substitute only (%.4g %s) — the original's is not "
                              "in its record; confirm both from the datasheets",
                              what, *s_v * scale, unit);
            notes.push_back(buf);
        }
        // IGBT turn-off energy (owner 2026-12-05, ABT #2958): a higher Eoff WARNs, one stated
        // by one record only is UNVERIFIED; both say so in a note that names the stated values.
        if (cat == "igbt" && spec.key == "eoff" && (verdict == UNVERIFIED || verdict == WARN)) {
            const auto o_e = num(original, "eoff"), s_e = num(cand, "eoff");
            char buf[400];
            if (verdict == WARN && o_e && s_e)
                std::snprintf(buf, sizeof buf,
                              "turn-off energy Eoff %.3g mJ against the original's %.3g mJ "
                              "(%+.0f %%) — more switching loss at the same frequency; confirm "
                              "the converter's loss and thermal budget, and that both figures "
                              "are at the same test conditions (Vce, Ic, Rg, Tj), from the "
                              "datasheets",
                              *s_e * 1e3, *o_e * 1e3, (*s_e / *o_e - 1.0) * 100.0);
            else if (o_e)
                std::snprintf(buf, sizeof buf,
                              "turn-off energy Eoff stated by the original only (%.3g mJ) — the "
                              "substitute's switching loss is unknown; confirm its Eoff at the "
                              "original's test conditions from its datasheet",
                              *o_e * 1e3);
            else
                std::snprintf(buf, sizeof buf,
                              "turn-off energy Eoff stated by the substitute only (%.3g mJ) — "
                              "the original's is not in its record; confirm both from the "
                              "datasheets",
                              *s_e * 1e3);
            notes.push_back(buf);
        }
        // IGBT gate voltage rating, gate charge and turn-on energy (ABT #4011, rule R1
        // 2026-12-08): AOB15B65M1 (30 V) took IXYA15N65C3D1 (20 V), and STGP20NC60V (0.22 mJ,
        // 100 nC) IGP50N60T (1.2 mJ, 310 nC), as drop-ins with no word. A worse value WARNs, one
        // stated by one record only is UNVERIFIED; both say so in a note.
        if (cat == "igbt" &&
            (spec.key == "gate_voltage_max" || spec.key == "qg" || spec.key == "eon") &&
            (verdict == UNVERIFIED || verdict == WARN)) {
            const bool vge = spec.key == "gate_voltage_max", q = spec.key == "qg";
            const char* what = vge ? "maximum gate-emitter voltage"
                               : q ? "total gate charge Qg"
                                   : "turn-on energy Eon";
            const char* unit = vge ? "V" : q ? "nC" : "mJ";
            const double scale = vge ? 1.0 : q ? 1e9 : 1e3;
            const auto o_v = num(original, spec.key.c_str()), s_v = num(cand, spec.key.c_str());
            char buf[480];
            if (verdict == WARN && o_v && s_v)
                std::snprintf(
                    buf, sizeof buf, "%s %s %.4g %s against the original's %.4g %s — %s",
                    vge ? "lower" : "higher", what, *s_v * scale, unit, *o_v * scale, unit,
                    vge ? "check that the gate drive, with its overshoot, stays within the "
                          "substitute's rating"
                    : q ? "the driver supplies more charge each cycle and the device switches "
                          "slower at the same gate current; check the driver, and that both "
                          "figures are at the same test conditions (Vge, Ic, Vce), from the "
                          "datasheets"
                        : "more switching loss at the same frequency; confirm the converter's "
                          "loss and thermal budget, and that both figures are at the same test "
                          "conditions (Vce, Ic, Rg, Tj), from the datasheets");
            else if (o_v)
                std::snprintf(buf, sizeof buf,
                              "%s stated by the original only (%.4g %s) — the substitute's "
                              "record states none; confirm it from its datasheet",
                              what, *o_v * scale, unit);
            else if (s_v)
                std::snprintf(buf, sizeof buf,
                              "%s stated by the substitute only (%.4g %s) — the original's is "
                              "not in its record; confirm both from the datasheets",
                              what, *s_v * scale, unit);
            else
                throw std::logic_error("cross_reference: igbt '" + spec.key +
                                       "' graded with no stated value on either record");
            notes.push_back(buf);
        }
        // IGBT short-circuit withstand time (ABT #3285, rule R1 2026-12-08): AFGY120T65SPD-B4's
        // 6 us was read by nothing, so no substitute was ever checked for it. A shorter time
        // WARNs, one stated by one record only is UNVERIFIED; both say so in a note.
        if (cat == "igbt" && spec.key == "short_circuit_time" &&
            (verdict == UNVERIFIED || verdict == WARN)) {
            const auto o_t = num(original, "short_circuit_time"),
                       s_t = num(cand, "short_circuit_time");
            char buf[400];
            if (verdict == WARN && o_t && s_t)
                std::snprintf(buf, sizeof buf,
                              "shorter short-circuit withstand time: %g us against the original's "
                              "%g us — check that the driver's short-circuit protection turns the "
                              "device off within it, and that both times are at the same test "
                              "conditions (Vce, Vge, Tj), from the datasheets",
                              *s_t * 1e6, *o_t * 1e6);
            else if (o_t)
                std::snprintf(buf, sizeof buf,
                              "the original's short-circuit withstand time is %g us; the "
                              "substitute's record states none — confirm it from the datasheet",
                              *o_t * 1e6);
            else
                std::snprintf(buf, sizeof buf,
                              "short-circuit withstand time stated by the substitute only (%g "
                              "us); the original's record states none — confirm both from the "
                              "datasheets",
                              *s_t * 1e6);
            notes.push_back(buf);
        }
        // Diode reverse leakage (lead 2026-12-08, R1; ABT #3166): a higher Ir WARNs, one stated
        // by one record only is UNVERIFIED; both say so in a note that names the stated values.
        if (cat == "diode" && spec.key == "reverse_leakage" &&
            (verdict == UNVERIFIED || verdict == WARN)) {
            const auto o_i = num(original, "reverse_leakage"), s_i = num(cand, "reverse_leakage");
            char buf[400];
            if (verdict == WARN && o_i && s_i)
                std::snprintf(buf, sizeof buf,
                              "higher reverse leakage: %g uA against the original's %g uA "
                              "(%.3gx) — more off-state current and loss, and a hotter "
                              "junction draws more; confirm the circuit's budget, and that "
                              "both figures are at the same reverse voltage and temperature, "
                              "from the datasheets",
                              *s_i * 1e6, *o_i * 1e6, *s_i / *o_i);
            else if (o_i)
                std::snprintf(buf, sizeof buf,
                              "reverse leakage stated by the original only (%g uA) — the "
                              "substitute's is unknown; confirm it at the original's reverse "
                              "voltage and temperature from its datasheet",
                              *o_i * 1e6);
            else
                std::snprintf(buf, sizeof buf,
                              "reverse leakage stated by the substitute only (%g uA) — the "
                              "original's is not in its record; confirm both from the "
                              "datasheets",
                              *s_i * 1e6);
            notes.push_back(buf);
        }
        // Diode reverse recovery (ABT #3442: UF101G, trr 50 ns -> MRF121G, no trr, was
        // 'recommended' with no note): a trr or Qrr stated by one record only says so in a note
        // naming the value (a stated 0 is a real figure). Missing on the substitute of a
        // fast-switching original, by its typed technology, the trr is the axis the part was
        // chosen for: never 'recommended', and no 'upgrade' / 'equivalent' claim. No grade cap
        // (precedent: BJT hFE(min), ABT #2939).
        if (cat == "diode" && (spec.key == "trr" || spec.key == "qrr") && verdict == UNVERIFIED) {
            const bool q = spec.key == "qrr";
            const char* what = q ? "reverse-recovery charge Qrr" : "reverse-recovery time trr";
            const char* unit = q ? "nC" : "ns";
            const auto o_v = num(original, spec.key.c_str()), s_v = num(cand, spec.key.c_str());
            char buf[400];
            if (o_v && !s_v) {
                std::snprintf(buf, sizeof buf,
                              "%s stated by the original only (%.4g %s) — the substitute's is "
                              "unknown, so whether it recovers more slowly is not established; "
                              "confirm it from its datasheet",
                              what, *o_v * 1e9, unit);
                notes.push_back(buf);
                static const std::set<std::string> kFastSwitching{"ultrafast", "fastRecovery",
                                                                  "switching"};
                if (!q && kFastSwitching.count(str(original, "technology"))) {
                    diode_trr_unweighed = true;
                    demote();
                }
            } else if (s_v && !o_v) {
                std::snprintf(buf, sizeof buf,
                              "%s stated by the substitute only (%.4g %s) — the original's is not "
                              "in its record; confirm both from the datasheets",
                              what, *s_v * 1e9, unit);
                notes.push_back(buf);
            }
        }
        // A capacitor's dissipation factor (ABT #3217): a higher tan delta WARNs (no FAIL band,
        // a secondary loss axis), one stated by one record only is UNVERIFIED; both say so in a
        // note naming the stated values and frequencies. A basis mismatch is noted above.
        if (cat == "capacitor" && spec.key == "dissipation_factor" &&
            (verdict == WARN ||
             (verdict == UNVERIFIED && !df_basis_unverified && !df_kind_mismatch))) {
            const auto o_d = num(original, "dissipation_factor"),
                       s_d = num(cand, "dissipation_factor");
            auto at = [&](const json& r) {
                const auto f = num(r, "dissipation_factor_frequency");
                return f ? " at " + hz(*f) : std::string(" at no stated frequency");
            };
            char buf[400];
            if (verdict == WARN && o_d && s_d)
                std::snprintf(buf, sizeof buf,
                              "higher dissipation factor (tan delta): %g%s against the "
                              "original's %g%s — more loss (a higher ESR) at the same "
                              "capacitance; confirm the ripple heating from the datasheet",
                              *s_d, at(cand).c_str(), *o_d, at(original).c_str());
            else if (o_d)
                std::snprintf(buf, sizeof buf,
                              "the original states a dissipation factor (tan delta) of %g%s; the "
                              "substitute's record states none — confirm its loss from the "
                              "datasheet",
                              *o_d, at(original).c_str());
            else
                std::snprintf(buf, sizeof buf,
                              "the substitute states a dissipation factor (tan delta) of %g%s; "
                              "the original's record states none — confirm the original's from "
                              "its datasheet",
                              *s_d, at(cand).c_str());
            notes.push_back(buf);
        }
        if (timebase_tech_allowed && verdict == WARN) {
            const std::string o_t = str(original, "technology"), s_t = str(cand, "technology");
            auto name = [](const std::string& t) {
                return t == "mems" ? std::string("a MEMS oscillator")
                       : t == "tcxo" ? std::string("a TCXO")
                                     : std::string("a quartz crystal oscillator (XO)");
            };
            if (timebase_tech_cross == TimingTechCross::MemsQuartz) {
                // Owner 2026-11-13: allowed, at most major_review. The WARN below costs a warn
                // step; the rest of a FAIL's penalty is added here so a cross-technology part
                // ranks with the regressions, below every same-technology one.
                timebase_tech_major = true;
                penalty += opt.gate_weight * (kVerdictFailPenalty - kVerdictWarnPenalty);
                notes.push_back("technology differs: the original is " + name(o_t) +
                                ", the substitute " + name(s_t) +
                                " — jitter / phase noise, shock and vibration tolerance, aging and "
                                "start-up behaviour differ between MEMS and quartz; verify it "
                                "against the application");
            } else {
                // Owner 2026-11-13: a TCXO for a plain XO is an upgrade, at most minor_review
                // (the WARN). The technology step itself is the improvement, so it counts toward
                // the direction; stability keeps its own comparison and a regression there
                // still turns the direction to 'mixed'.
                ++better;
                // No claim about the supply current: "at a higher supply current and cost" was
                // printed for every TCXO, including ASDAIG-48.000MHZ-X-K-T (13 mA) ->
                // 7N48071001 (10 mA) (Qarlos r22 30000906). Neither current nor cost was on the
                // timing row then, so the note asks for the check instead of asserting its
                // outcome. Since v22 the row carries the supply current (owner 2026-11-13, S3):
                // when both records state it, the current_consumption row compares it and the
                // note says no more; when either does not, the note still asks for the check.
                const bool current_compared = num(original, "current_consumption").has_value() &&
                                              num(cand, "current_consumption").has_value();
                notes.push_back("technology differs: " + name(s_t) + " offered for " + name(o_t) +
                                (current_compared
                                     ? std::string(" — a temperature-compensated upgrade; its "
                                                   "supply current is compared on its own row")
                                     : std::string(" — a temperature-compensated upgrade; its "
                                                   "supply current is not compared here, so "
                                                   "confirm the rail's current budget")));
            }
        }
        if (bead_z_row && bead_z_band != BeadZBand::Pass) {
            char buf[200];
            std::snprintf(buf, sizeof buf,
                          "bead impedance at 100 MHz is %.3gx the original's (%s against %s)",
                          *bead_s_z / *bead_o_z, ohms(*bead_s_z).c_str(),
                          ohms(*bead_o_z).c_str());
            if (bead_z_band == BeadZBand::Far) {
                bead_impedance_far = true;
                notes.push_back(std::string(buf) +
                                " — above 4x or below 0.5x: it filters the line very "
                                "differently (signal edges, filter corner); not a "
                                "drop-in, check the signal integrity and the intended filtering");
            } else {
                notes.push_back(std::string(buf) +
                                " — more than twice the original's: check the signal integrity "
                                "and the intended filtering");
            }
        }
        if (pin_field && verdict == UNVERIFIED) {
            connector_pitch_unverified = true;
            notes.push_back(connector_pitch.note);
        }
        if (cat == "connector" && verdict == FAIL) {
            if (spec.key == "pitch_mm") connector_pitch_conflict = true;
            // A card-edge connector takes the edge of a printed card: its contact pitch is the
            // pitch of the fingers on the card the original mates with, not only a land pattern
            // on the board. A different pitch (the pin-field rule above already FAILed it, so the
            // difference is real over the row) cannot accept that card at all, so it rejects like
            // a different interface (ABT #3071 / #3165: TE 1-5530843-0,
            // 2.54 mm, came back 'partial' for EDAC 357-086-422-202 and 337-086-559-201, 3.96 mm).
            // A row-count difference alone (both pitches the same) keeps the land-pattern rule.
            if (spec.key == "pitch_mm" && str(original, "family") == "cardEdge") {
                const auto o_p = num(original, "pitch_mm"), s_p = num(cand, "pitch_mm");
                if (o_p && s_p && !same_stated_value(*o_p, *s_p)) {
                    notes.push_back("card-edge contact pitch differs: " + mm(*o_p * 1e-3) +
                                    " -> " + mm(*s_p * 1e-3) +
                                    " mm — the card the original mates with has its edge "
                                    "fingers at the original's pitch and does not fit this "
                                    "connector; not a substitute");
                    return reject("card-edge contact pitch differs (the mating card does not fit)");
                }
            }
            if (spec.key == "contact_plating") connector_plating_conflict = true;
            // Gender and wire termination are identities that reject (is_hard_param), so
            // their note is written HERE, before the reject below returns — a bare "an
            // identity parameter differs" does not say a plug was offered for a socket.
            if (spec.key == "termination")
                notes.push_back("wire termination differs: " + str(original, "termination") +
                                " -> " + str(cand, "termination") +
                                " — a different wire-attach method, not a drop-in for a built "
                                "harness");
            // The family-variant identities reject like interface_standard (is_hard_param);
            // their note names the CONAS field and both stated values (owner 2026-11-12).
            if (const char* what = connector_variant_axis_label(spec.key))
                notes.push_back(std::string(what) + " differs: " +
                                str(original, spec.key.c_str()) + " -> " +
                                str(cand, spec.key.c_str()) +
                                " — the counterpart the original mates with does not fit, "
                                "lock or key into it; not a substitute");
            if (spec.key == "polarity")
                notes.push_back("mating gender differs: " + str(original, "polarity") + " -> " +
                                str(cand, "polarity") +
                                " — it does not mate with the counterpart the original mates "
                                "with");
        }
        if (cat == "timeBase" && supply_key) {
            // A supply range that does not cover the original's is REJECTED, a hard key like
            // output_type (owner 2026-11-13): the part will not run, or is overstressed, on
            // the rail the board provides — a 3.3 V-only ECX-P35BN offered for a 2.5-3.3 V
            // AK2F3PBQ1 came back major_review (Qarlos r16 26859036). The note names both
            // ranges so the rejection says why. One side unstated stays UNVERIFIED (below).
            // Only the two ends of the range reject (ABT #4022). A supply current past the table's
            // fail limit is a FAIL row with its own note below: ASA2-26.000MHZ-L-T (1.8 V, 5 mA)
            // -> 7XL-26.000MDD-T (1.8 V, 30 mA) was rejected as "supply range does not cover".
            if (verdict == FAIL && spec.key != "current_consumption") {
                // ABT #3233 (R4: a note states only what the records support). The records give
                // the original's specified WINDOW, not the rail the design uses. A substitute
                // window that overlaps it runs on the rails inside the overlap and not on the
                // rest, so "will not run from the original's rail" claimed a rail nobody stated
                // (ECS-TXO-2520MV-500-AN-TR, 1.7-3.6 V, against the 3.3 V-only
                // AST3TQ-V-50.000MHZ-50-C). Only a window entirely outside the original's cannot
                // run on any rail the original ran on. The verdict (a rejection, owner
                // 2026-11-13) is unchanged. A side stating one end only decides nothing about
                // the other end.
                const auto o_lo = num(original, "supply_min_V"),
                           o_hi = num(original, "supply_max_V"), s_lo = num(cand, "supply_min_V"),
                           s_hi = num(cand, "supply_max_V");
                const bool apart =
                    (s_hi && o_lo && *s_hi < *o_lo) || (s_lo && o_hi && *s_lo > *o_hi);
                notes.push_back(
                    "supply range does not cover the original's: the original runs from " +
                    supply_range(original) + ", the substitute from " + supply_range(cand) +
                    (apart ? " — it will not run correctly from any rail the original runs on"
                           : " — it runs only if the design's rail lies inside the substitute's "
                             "range, and the records do not state which rail inside the "
                             "original's range the design uses; it cannot cover every rail the "
                             "original is specified for"));
                return reject("supply range does not cover the original's rail");
            }
            // A higher supply current is a verdict, so it says so (Qarlos r34, seed 36389375:
            // SG-8018CG 16.0000M-TJHSA0, 3.5 mA against AMPMAFB-16.0000T's 1.3 mA, carried a bare
            // 'warn' current_consumption row and no word). Verdict and penalty are the table's.
            if (spec.key == "current_consumption" && (verdict == WARN || verdict == FAIL)) {
                const auto oi = num(original, "current_consumption"),
                           si = num(cand, "current_consumption");
                if (oi && si) {
                    char cb[240];
                    std::snprintf(cb, sizeof cb,
                                  "higher supply current: the substitute draws %g mA against the "
                                  "original's %g mA — check the rail's current budget",
                                  *si * 1000.0, *oi * 1000.0);
                    notes.push_back(cb);
                }
            }
            // The supply current shares the supply_key gate but is not the range: a
            // substitute that states its 1.8 V rail but no current was told "states no supply
            // range" (Qarlos r26 32095486, ASDMB-50.000MHZ-C-40-T -> 831056223). Each gap
            // gets the note for the field that is actually missing.
            if (verdict == UNVERIFIED && detail::present(original, spec.key)) {
                if (spec.key == "current_consumption") timebase_current_unverified = true;
                else timebase_supply_unverified = true;
            }
        }
        if (cat == "timeBase" && spec.key == "frequency" && verdict == FAIL) {
            // Say how far off it is: the reject reason alone ("an identity parameter
            // differs") does not tell the engineer that 25.00125 MHz was offered for 25 MHz.
            const auto o_f = detail::jnum(original, "frequency"), s_f = detail::jnum(cand, "frequency");
            if (o_f && s_f && *o_f > 0) {
                char buf[256];
                std::snprintf(buf, sizeof buf,
                              "nominal frequency differs: the original is %.10g Hz, the "
                              "substitute %.10g Hz (%+.1f ppm)",
                              *o_f, *s_f, (*s_f / *o_f - 1.0) * 1e6);
                notes.push_back(std::string(buf) +
                                " — a timing part's frequency is its identity; a different "
                                "nominal is not a substitute, whatever its stability");
            }
        }
        if (cat == "analog" && spec.key == "architecture") {
            const std::string o_a = str(original, "architecture"), s_a = str(cand, "architecture");
            if (verdict == FAIL) {
                // Written before the hard-key reject below returns, so the rejection says why.
                notes.push_back("ADC conversion architecture differs: the original is " + o_a +
                                ", the substitute " + s_a +
                                " — a different converter (latency, input structure, clocking "
                                "and interface timing), not a substitute");
            } else if (verdict == UNVERIFIED && (!o_a.empty() || !s_a.empty())) {
                analog_architecture_unverified = true;
                notes.push_back(
                    !o_a.empty()
                        ? "the original is a " + o_a +
                              " ADC; the substitute's record states no conversion architecture "
                              "— confirm it from the datasheet"
                        : "the substitute is a " + s_a +
                              " ADC; the original's record states no conversion architecture — "
                              "confirm both are the same kind of converter");
            }
        }
        if (cat == "analog" && spec.key == "configuration") {
            const std::string what = str(original, "subtype") == "multiplexer"
                                         ? "multiplexer configuration"
                                         : "switch configuration";
            const std::string o_c = str(original, "configuration"),
                              s_c = str(cand, "configuration");
            if (verdict == FAIL) {
                // Written before the hard-key reject below returns, so the rejection says why.
                notes.push_back(what + " differs: the original is " + o_c + ", the substitute " +
                                s_c + " — a different switching function and pinout, not a "
                                      "substitute");
            } else if (verdict == UNVERIFIED && (!o_c.empty() || !s_c.empty())) {
                analog_configuration_unverified = true;
                notes.push_back(!o_c.empty()
                                    ? "the original's " + what + " is " + o_c +
                                          "; the substitute's record states none — confirm it "
                                          "from the datasheet"
                                    : "the substitute's " + what + " is " + s_c +
                                          "; the original's record states none — confirm both "
                                          "are the same arrangement");
            }
        }
        // A difference amplifier's fixed gain differs (owner 2026-11-21, B12): name both. Written
        // before the hard-key reject below returns, so the rejection says why.
        if (cat == "analog" && spec.key == "fixed_gain" && verdict == FAIL) {
            char b[160];
            std::snprintf(b, sizeof b,
                          "fixed gain differs: the original is G = %g V/V, the substitute "
                          "G = %g V/V",
                          *num(original, "fixed_gain"), *num(cand, "fixed_gain"));
            notes.push_back(std::string(b) +
                            " — the gain is set by on-chip resistors, not a substitute");
        }
        // A digital isolator's withstand isolation voltage (owner 2026-11-21, B7): name both.
        if (cat == "analog" && spec.key == "isolation_voltage_V") {
            const auto o_v = num(original, "isolation_voltage_V"),
                       s_v = num(cand, "isolation_voltage_V");
            char b[256];
            if (iso_duration_differs) {
                std::snprintf(b, sizeof b,
                              "withstand isolation voltages tested for different durations: the "
                              "original %g Vrms for %g s, the substitute %g Vrms for %g s",
                              *o_v, *num(original, "isolation_duration_s"), *s_v,
                              *num(cand, "isolation_duration_s"));
                notes.push_back(std::string(b) +
                                " — not the same rating; confirm the isolation from the "
                                "datasheets");
                // A primary axis not weighed: capped at minor_review as when one record states
                // no isolation voltage (B10; decision 2026-12-22, ABT #3935).
                demote();
                analog_primary_one_sided = true;
            } else if (verdict == FAIL && o_v && s_v) {
                std::snprintf(b, sizeof b,
                              "lower withstand isolation voltage: the substitute is rated %g "
                              "Vrms against the original's %g Vrms",
                              *s_v, *o_v);
                notes.push_back(std::string(b) +
                                " — a lower safety isolation rating, not a substitute where the "
                                "original's rating is required");
            }
            // The test duration on one record only (decision 2026-12-22, ABT #3935): the
            // voltages are compared as stated, with a note and no cap.
            const auto o_d = num(original, "isolation_duration_s"),
                       s_d = num(cand, "isolation_duration_s");
            if (o_v && s_v && o_d.has_value() != s_d.has_value()) {
                std::snprintf(b, sizeof b,
                              "the %s withstand isolation voltage is tested for %g s; the %s "
                              "record states no test duration",
                              o_d ? "original's" : "substitute's", o_d ? *o_d : *s_d,
                              o_d ? "substitute's" : "original's");
                notes.push_back(std::string(b) +
                                " — the two are compared as stated; confirm the duration from "
                                "the datasheet");
            }
            // Stated by one record only: a primary axis (owner 2026-11-21, B10), noted and capped
            // by the analog primary-axis block below.
        }
        // The gain range not covered (owner 2026-11-21, B5): the FAIL is the table's; the note
        // names both ranges, once for the two rows.
        if (cat == "analog" && (spec.key == "gain_min" || spec.key == "gain_max") &&
            verdict == FAIL && !analog_gain_short_noted) {
            analog_gain_short_noted = true;
            auto range = [&](const json& p) {
                char b[96];
                const auto lo = num(p, "gain_min"), hi = num(p, "gain_max");
                if (lo && hi) std::snprintf(b, sizeof b, "%g-%g V/V", *lo, *hi);
                else if (lo) std::snprintf(b, sizeof b, "from %g V/V", *lo);
                else if (hi) std::snprintf(b, sizeof b, "up to %g V/V", *hi);
                else std::snprintf(b, sizeof b, "none stated");
                return std::string(b);
            };
            notes.push_back("gain range not covered: the original is specified over " +
                            range(original) + ", the substitute over " + range(cand) +
                            " — a gain the design may use is outside the substitute's "
                            "specified range");
        }
        // Analog primary axes stated by one record only (owner 2026-11-21, B2).
        if (cat == "analog" && verdict == UNVERIFIED &&
            detail::present(original, spec.key) != detail::present(cand, spec.key)) {
            if (const char* axis = analog_primary_axis(spec.key, str(original, "subtype"))) {
                const bool first = std::find(analog_primary_noted.begin(),
                                             analog_primary_noted.end(),
                                             axis) == analog_primary_noted.end();
                analog_primary_one_sided = true;
                if (spec.key == "supply_min_V" || spec.key == "supply_max_V")
                    analog_supply_unverified = true;
                if (first) {
                    analog_primary_noted.push_back(axis);
                    auto stated = [&](const json& p) -> std::string {
                        if (spec.key == "supply_min_V" || spec.key == "supply_max_V")
                            return num(p, "supply_min_V") || num(p, "supply_max_V")
                                       ? supply_range(p)
                                       : std::string("none");
                        if (spec.key == "gain_min" || spec.key == "gain_max") {
                            const auto lo = num(p, "gain_min"), hi = num(p, "gain_max");
                            if (!lo && !hi) return "none";
                            auto g = [](const std::optional<double>& v) {
                                if (!v) return std::string("?");
                                char b[32];
                                std::snprintf(b, sizeof b, "%g", *v);
                                return std::string(b);
                            };
                            return g(lo) + "-" + g(hi) + " V/V";
                        }
                        if (spec.key == "fixed_gain") {
                            const auto g = num(p, "fixed_gain");
                            if (!g) return "none";
                            char b[48];
                            std::snprintf(b, sizeof b, "G = %g V/V", *g);
                            return b;
                        }
                        if (spec.key == "isolation_voltage_V") {
                            const auto v = num(p, "isolation_voltage_V");
                            if (!v) return "none";
                            char b[48];
                            std::snprintf(b, sizeof b, "%g Vrms", *v);
                            return b;
                        }
                        if (spec.key == "on_resistance") {
                            const auto r = num(p, "on_resistance");
                            if (!r) return "none";
                            char b[48];
                            std::snprintf(b, sizeof b, "%g ohm", *r);
                            return b;
                        }
                        const std::string v = str(p, spec.key.c_str());
                        return v.empty() ? std::string("none") : v;
                    };
                    notes.push_back(std::string(axis) + " stated by one record only: the "
                                    "original's record states " + stated(original) +
                                    ", the substitute's " + stated(cand) +
                                    " — a primary axis, UNVERIFIED, so the swap cannot be a "
                                    "drop-in; confirm it from the datasheets");
                }
            }
        }
        if (cat == "timeBase" && spec.key == "enable_function") {
            const std::string o_en = str(original, "enable_function"),
                              s_en = str(cand, "enable_function");
            if (verdict == FAIL) {
                // ABT #3152 (R4: a note states only what the records support). Two control
                // functions (outputEnable / triState / standby) are the SAME pin used two ways:
                // the records establish a different function, not a different pinout
                // (XLH530133.330000I outputEnable -> ASFL1-133.330MHZ-EC-T standby was told "a
                // different pinout"). Only "none" — no control pin on record — against a control
                // function is a pin present on one part and absent on the other.
                const bool pin_absent_one_side = o_en == "none" || s_en == "none";
                notes.push_back(
                    "control-pin function differs: the original's is '" + o_en +
                    "', the substitute's '" + s_en + "' — " +
                    (pin_absent_one_side
                         ? std::string("one part has a control pin where the other states "
                                       "none, so this is a different pinout, not a drop-in")
                         : std::string("the same control pin with a different function (an "
                                       "output enable keeps the oscillator running and gates "
                                       "the output, a standby pin powers it down and costs the "
                                       "start-up time to restart); the board drives pin 1 for "
                                       "the original's function, so this is not a drop-in")));
            } else if (verdict == UNVERIFIED && (!o_en.empty() || !s_en.empty())) {
                timebase_pin_unverified = true;
                notes.push_back(
                    !o_en.empty()
                        ? "the original's control pin is '" + o_en +
                              "'; the substitute's record states no control-pin function — "
                              "confirm its pin 1 from the datasheet"
                        : "the substitute's control pin is '" + s_en +
                              "'; the original's record states no control-pin function — "
                              "confirm both pin 1 functions match from the datasheets");
            }
        }
        // An oscillator's output type (LVPECL / LVDS / HCSL / CMOS ...) stated by one record only
        // (ABT #3734: ECX-P35CM-50.000, LVPECL, took 8NJ-50.000MBE-T, whose record states none,
        // with an UNVERIFIED row and no word). A hard identity (is_hard_param): the termination
        // network is on the board, so the note says what to confirm. Note only: the verdict,
        // penalty and grade are the ones the table and the hard-key rules already give.
        if (cat == "timeBase" && spec.key == "output_type" && verdict == UNVERIFIED) {
            const std::string o_t = str(original, "output_type"), s_t = str(cand, "output_type");
            if (!o_t.empty() && s_t.empty())
                notes.push_back("the original's output type is '" + o_t +
                                "'; the substitute's record states no output type — confirm "
                                "its output and termination from the datasheet");
            else if (o_t.empty() && !s_t.empty())
                notes.push_back("the substitute's output type is '" + s_t +
                                "'; the original's record states no output type — confirm "
                                "both outputs and their termination match from the datasheets");
        }
        if (cat == "timeBase" && (spec.key == "tolerance_ppm" || spec.key == "stability_ppm")) {
            const char* what = spec.key == "tolerance_ppm" ? "frequency tolerance"
                                                           : "frequency stability";
            const auto o_p = detail::jnum(original, spec.key), s_p = detail::jnum(cand, spec.key);
            char buf[256];
            if (verdict == FAIL && o_p && s_p) {
                std::snprintf(buf, sizeof buf,
                              "looser %s: the substitute is +/-%g ppm against the original's "
                              "+/-%g ppm",
                              what, *s_p, *o_p);
                notes.push_back(std::string(buf) +
                                " — the design's timing budget was built on the original's");
            } else if (verdict == UNVERIFIED && o_p && !s_p) {
                timing_accuracy_unweighed = true;
                std::snprintf(buf, sizeof buf,
                              "the original's %s is +/-%g ppm; the substitute's record states "
                              "none",
                              what, *o_p);
                notes.push_back(std::string(buf) + " — confirm it from the datasheet");
                // Owner 2026-11-13 (S2): a TCXO exists for its frequency stability, so for a
                // TCXO original that states it, stability is a PRIMARY axis: a TCXO substitute
                // that does not state it is capped at major_review (missing_required_data),
                // not note-only. AVTX-13-E-40.000MHZ-E05 (+/-0.5 ppm) took
                // ECS-TXO-25CSMV-400-AN-TR (no stability on record) at minor_review. Only
                // the TCXO class: the code groups no other compensated technology with it (an
                // OCXO is its own identity, timing_technology_cross), and plain XOs keep the
                // secondary-axis rule.
                if (spec.key == "stability_ppm" && str(original, "technology") == "tcxo" &&
                    str(cand, "technology") == "tcxo") {
                    demote();
                    penalty += opt.gate_weight * kVerdictFailPenalty;
                    missing_required_data = true;
                }
            }
        }
        // A crystal's ESR (its maximum motional resistance) is what the original's oscillator
        // stage must overcome to start: a higher one eats the negative-resistance margin the
        // board was designed with. The WARN / FAIL verdict was printed with no note, so the
        // engineer saw a demotion and no reason (Qarlos bench 20284866,
        // ABMM-14.7456MHZ-D2X-T 50 ohm -> ECS-147.4-18-23A-JGN-TR 80 ohm).
        if (cat == "timeBase" && spec.key == "esr" && (verdict == WARN || verdict == FAIL)) {
            const auto o_r = detail::jnum(original, "esr"), s_r = detail::jnum(cand, "esr");
            if (o_r && s_r) {
                char buf[256];
                std::snprintf(buf, sizeof buf,
                              "higher ESR: the substitute's maximum is %g ohm against the "
                              "original's %g ohm",
                              *s_r, *o_r);
                notes.push_back(std::string(buf) +
                                " — less start-up (negative-resistance) margin in the original's "
                                "oscillator circuit; confirm the margin with the substitute");
            }
        }
        // A ceramic resonator's resonant impedance (ABT #3426, R1): a higher figure WARNs
        // (kTimeBase), one stated by one record only is UNVERIFIED (no cap, no demotion); both
        // say so in a note naming the stated values.
        if (cat == "timeBase" && spec.key == "resonant_impedance" &&
            (verdict == WARN || verdict == UNVERIFIED)) {
            const auto o_z = num(original, "resonant_impedance"),
                       s_z = num(cand, "resonant_impedance");
            char buf[320];
            if (verdict == WARN && o_z && s_z) {
                std::snprintf(buf, sizeof buf,
                              "higher resonant impedance: the substitute's maximum is %g ohm "
                              "against the original's %g ohm — less start-up margin in the "
                              "original's oscillator circuit; confirm the margin with the "
                              "substitute",
                              *s_z, *o_z);
                notes.push_back(buf);
            } else if (o_z && !s_z) {
                std::snprintf(buf, sizeof buf,
                              "the original's maximum resonant impedance is %g ohm; the "
                              "substitute's record states none — whether the oscillator keeps its "
                              "start-up margin is unknown; confirm it from the datasheet",
                              *o_z);
                notes.push_back(buf);
                timing_impedance_unweighed = true;
            } else if (s_z && !o_z) {
                std::snprintf(buf, sizeof buf,
                              "the substitute's maximum resonant impedance is %g ohm; the "
                              "original's record states none — confirm the original's from its "
                              "datasheet",
                              *s_z);
                notes.push_back(buf);
            }
        }
        // An oscillator's RMS phase jitter (ABT #3115): a higher figure WARNs (kTimeBase), and the
        // note names both. Verdict, penalty and grade come from the table row.
        if (cat == "timeBase" && spec.key == "rms_phase_jitter" && verdict == WARN) {
            const auto o_j = num(original, "rms_phase_jitter"), s_j = num(cand, "rms_phase_jitter");
            if (o_j && s_j) {
                char buf[320];
                std::snprintf(buf, sizeof buf,
                              "higher RMS phase jitter: the substitute's %g fs against the "
                              "original's %g fs — more phase noise on the clock; confirm the "
                              "design's jitter budget, and that both figures are integrated over "
                              "the same band, from the datasheets",
                              *s_j * 1e15, *o_j * 1e15);
                notes.push_back(buf);
            }
        }
        // Stated by one record only (ABT #3243: AX7DAF1-408.0000T states 125 fs, XLL736408.000000I
        // none, and the swap came back 'equivalent' with no word about jitter): UNVERIFIED, and
        // the note names the figure that is on record. No cap, no demotion (R1).
        if (cat == "timeBase" && spec.key == "rms_phase_jitter" && verdict == UNVERIFIED) {
            const auto o_j = num(original, "rms_phase_jitter"), s_j = num(cand, "rms_phase_jitter");
            char buf[320];
            if (o_j && !s_j) {
                std::snprintf(buf, sizeof buf,
                              "the original's RMS phase jitter is %g fs; the substitute's record "
                              "states none — whether it meets the design's jitter budget is "
                              "unknown; confirm it from the datasheet",
                              *o_j * 1e15);
                notes.push_back(buf);
                timing_jitter_unweighed = true;
            } else if (s_j && !o_j) {
                std::snprintf(buf, sizeof buf,
                              "the substitute's RMS phase jitter is %g fs; the original's record "
                              "states none — confirm the design's jitter budget from the "
                              "datasheets",
                              *s_j * 1e15);
                notes.push_back(buf);
            }
        }
        // A controlled oscillator's pull range (ABT #3652): a lower one WARNs (kTimeBase), one
        // stated by one record only is UNVERIFIED (no cap, no demotion); both name the stated
        // figures. Not established against the original's, the direction cannot reassure.
        if (cat == "timeBase" && spec.key == "pull_range" &&
            (verdict == WARN || verdict == UNVERIFIED)) {
            const auto o_p = num(original, "pull_range"), s_p = num(cand, "pull_range");
            char buf[320];
            if (verdict == WARN && o_p && s_p) {
                std::snprintf(buf, sizeof buf,
                              "narrower pull range: the substitute's +/-%g ppm against the "
                              "original's +/-%g ppm — the control loop reaches less far from the "
                              "nominal frequency; confirm the pull the design needs",
                              *s_p * 1e6, *o_p * 1e6);
                notes.push_back(buf);
            } else if (o_p && !s_p) {
                std::snprintf(buf, sizeof buf,
                              "the original's pull range is +/-%g ppm; the substitute's record "
                              "states none — whether it can be pulled as far, or at all, is "
                              "unknown; confirm it from the datasheet",
                              *o_p * 1e6);
                notes.push_back(buf);
                timing_pull_unweighed = true;
            } else if (s_p && !o_p) {
                std::snprintf(buf, sizeof buf,
                              "the substitute's pull range is +/-%g ppm; the original's record "
                              "states none — confirm the pull the design needs from the "
                              "original's datasheet",
                              *s_p * 1e6);
                notes.push_back(buf);
            }
        }
        if (cat == "connector" && spec.key == "rated_voltage_V" && verdict == UNVERIFIED) {
            const auto o_v = num(original, "rated_voltage_V"), s_v = num(cand, "rated_voltage_V");
            if (o_v && !s_v) {
                char buf[320];
                std::snprintf(buf, sizeof buf,
                              "the original is rated %g V; the substitute's record states no "
                              "rated voltage — whether it withstands the original's working "
                              "voltage is unknown; confirm its rating from the datasheet before "
                              "this swap",
                              *o_v);
                notes.push_back(buf);
                connector_voltage_unweighed = true;
            }
        }
        if (cat == "diode" && spec.key == "vz_tolerance_pct") {
            if (verdict == WARN || verdict == FAIL) diode_vz_band_regression = true;
            // Only when the ORIGINAL states a window: that is the case where a real
            // guarantee is on the table and the substitute's record answers nothing.
            if (verdict == UNVERIFIED && detail::present(original, spec.key))
                diode_vz_band_unverified = true;
        }

        const bool numeric = (spec.dir == Dir::Lower || spec.dir == Dir::Higher);
        if ((cat == "magnetic" || cat == "chipBead") && numeric && verdict == UNVERIFIED &&
            (spec.key == "rated_current" || spec.key == "dcr" || spec.key == "srf") &&
            detail::present(original, spec.key) && !detail::present(cand, spec.key)) {
            if (cat == "magnetic" && spec.key == "rated_current") {
                // See magnetic_rated_absent: penalty + note, no demotion, no cap, unless the
                // substitute states no saturation current either (magnetic_no_current_data).
                magnetic_rated_absent = true;
                penalty += opt.gate_weight * kVerdictFailPenalty;
                const auto o_ir = detail::jnum(original, spec.key);
                char buf[96] = "";
                if (o_ir) std::snprintf(buf, sizeof buf, " (%g A)", *o_ir);
                notes.push_back("substitute's record carries no rated current — the original "
                                "states one" + std::string(buf) +
                                ", so this comparison could not be made and whether the "
                                "substitute is ahead or behind is unknown; ranked below "
                                "candidates that state it — confirm it from the datasheet "
                                "before this swap");
                if (!detail::present(cand, "rated_current_points") &&
                    !detail::present(cand, "saturation_current") &&
                    !detail::present(cand, "saturation_points")) {
                    magnetic_no_current_data = true;
                    demote();
                    notes.push_back("the substitute's record states neither a rated nor a "
                                    "saturation current, so nothing on record shows it carries "
                                    "the original's current; capped at major review");
                }
            } else {
                magnetic_unweighed.push_back(param_label(spec.key));
            }
        }
        // Two ratings on different bases have no direction between them (ripple basis above).
        auto o = numeric && !ripple_blind && !coss_blind ? detail::jnum(original, spec.key)
                                                         : std::nullopt;
        auto s = numeric && !ripple_blind && !coss_blind ? detail::jnum(cand, spec.key)
                                                         : std::nullopt;
        if (curve_ov != curve_override.end()) {  // decided on a curve: its two values
            o = curve_ov->second.o;
            s = curve_ov->second.s;
        }
        if (power_at_t) {
            using power_detail::celsius;
            using power_detail::watts;
            const double s_nominal = *s;
            // Penalty and direction are about the power at T_ref too, not the nominal.
            o = power_t.orig;
            s = power_t.subst;
            // At 70 degC from both curves (owner 2026-12-03, ABT #2862): a substitute delivering
            // less than the original there is reported first, with both powers and the share —
            // the verdict stays the one taken above (the worst temperature on both curves). The
            // rating-temperature note below already says it when that IS 70 degC and the
            // substitute derates before it.
            const bool short_at_70 = power_t.subst && power_t.orig_at_70 &&
                                     power_t.subst_at_70 && *power_t.orig_at_70 > 0.0 &&
                                     *power_t.subst_at_70 < *power_t.orig_at_70 * (1.0 - 1e-9);
            const bool said_at_rating =
                power_t.at_rating_temperature &&
                std::fabs(power_t.t_ref - kPowerCompareTemperatureC) < 1e-9 &&
                *power_t.subst != s_nominal;
            if (short_at_70 && !said_at_rating) {
                char pct[32];
                std::snprintf(pct, sizeof pct, "%.0f %%",
                              100.0 * *power_t.subst_at_70 / *power_t.orig_at_70);
                notes.push_back("power rating below the original's at " +
                                celsius(kPowerCompareTemperatureC) + ": the substitute delivers " +
                                watts(*power_t.subst_at_70) + " against the original's " +
                                watts(*power_t.orig_at_70) + " (" + pct +
                                ") there, read from both records' derating curves");
            }
            if (power_nominal_short) {
                // The nominal is the most the substitute can deliver at T_ref, so the
                // downgrade is counted on it (the FAIL above does the demotion).
                s = s_nominal;
                notes.push_back("power rating below the original's: the substitute is rated " +
                                watts(s_nominal) + " against the original's " +
                                watts(*power_t.orig) + " at " + celsius(power_t.t_ref) +
                                ", and " + power_t.how);
            } else if (!power_t.subst) {
                // Not on record is not a pass: the original's rating is stated at a
                // temperature, and nothing says what the substitute delivers there. Capped
                // the way an unverified footprint is (power_basis_unverified below).
                demote();
                power_basis_unverified = true;
                notes.push_back("power rating not comparable at the original's rating "
                                "temperature: the original is rated " + watts(*power_t.orig) +
                                " at " + celsius(power_t.t_ref) + ", and " + power_t.how +
                                " — confirm the substitute's derating from its datasheet");
            } else if (!power_t.at_rating_temperature && short_at_70) {
                // Already behind at 70 degC (the note above); a worse point elsewhere on the
                // curves is named too.
                if (std::fabs(power_t.t_ref - kPowerCompareTemperatureC) > 1e-9)
                    notes.push_back("it also derates to " + watts(*power_t.subst) + " at " +
                                    celsius(power_t.t_ref) +
                                    ", where the original still delivers " +
                                    watts(*power_t.orig));
            } else if (!power_t.at_rating_temperature) {
                // The derating curves cross above the knee: name the temperature, both
                // powers there, and the rating temperature they were level or ahead at.
                notes.push_back("power compared along both derating curves: at " +
                                celsius(power_t.t_ref) + " the substitute delivers " +
                                watts(*power_t.subst) + " against the original's " +
                                watts(*power_t.orig) + " (rated " + watts(*num(original, "power_rating")) +
                                " at " + celsius(power_t.rating_temperature) +
                                ") — it derates more steeply above the original's knee");
            } else if (*power_t.subst != s_nominal) {
                notes.push_back("power compared at the original's rating temperature (" +
                                celsius(power_t.t_ref) + "): the substitute's " + watts(s_nominal) +
                                " rating delivers " + watts(*power_t.subst) + " there (" +
                                power_t.how + ") against the original's " +
                                watts(*power_t.orig));
            }
        }
        // The direction and the penalties read the values the verdict was decided on (ABT #3935):
        // the working voltage as limited by the power rating, not the stated maximum.
        if (work_v_basis) {
            o = work_v.orig;
            s = work_v.subst;
        }
        // Two isolation voltages tested for different durations, or two breakdown grades ruled
        // the same, have no direction between them.
        if (iso_duration_differs || vz_grade_level) {
            o = std::nullopt;
            s = std::nullopt;
        }
        const bool hard_gate =
            is_hard_param(cat, spec.key) && (o || detail::present(original, spec.key));
        // Isat on a like-for-like basis (ABT #3761, Alf 2026-12-22): the two L(I) curves, one
        // record's curve read at the other's stated criterion, or the drop criterion both
        // records state. Read once here: the over-rating tie-breakers below (penalty and the Y4
        // note) and the direction further down use the same pair the verdict was decided on.
        // CSBA1050-100M (4.2 A at 10 %, 8.4 A at 30 %) against SPM10065VC-100M-D (23.5 A at
        // 30 %) was graded at 30 % (2.8x) but told "5.6x the original's 4.2 A" and penalised
        // for it (Qarlos r49, seed 44034592). With no common basis the raw figures are used as
        // before (unchanged).
        const auto isat_curves = spec.key == "saturation_current" && numeric
                                     ? isat::compare_curves(original, cand, spec.tol_factor)
                                     : isat::CurveCompare{};
        const auto isat_one = spec.key == "saturation_current" && numeric && !isat_curves.applies
                                  ? isat::compare_one_curve(original, cand, spec.tol_factor)
                                  : isat::OneCurveCompare{};
        // The stated figures, read at a temperature both records state (ABT #3937), when no curve
        // decided: the selection compare_saturation_current graded.
        const auto isat_stated = spec.key == "saturation_current" && numeric &&
                                         !isat_curves.applies && !isat_one.applies
                                     ? isat::stated_pair(original, cand)
                                     : isat::StatedPair{};
        std::optional<std::pair<std::optional<double>, std::optional<double>>> isat_common;
        if (spec.key == "saturation_current" && numeric) {
            if (isat_curves.applies) {
                if (isat_curves.decisive)
                    isat_common.emplace(isat_curves.rows[*isat_curves.decisive].orig_at,
                                        isat_curves.rows[*isat_curves.decisive].sub_at);
            } else if (isat_one.applies) {
                if (isat_one.decisive)
                    isat_common.emplace(isat_one.rows[*isat_one.decisive].orig_at,
                                        isat_one.rows[*isat_one.decisive].sub_at);
            } else if (isat_stated.like) {
                isat_common.emplace(isat_stated.like->first, isat_stated.like->second);
            }
        }

        if (outcome.missing_required_sub) {
            // The substitute's record carries no value for this parameter at all,
            // so nothing was compared: the verdict stays UNVERIFIED rather than
            // claiming a regression that had no substitute-side operand. The
            // consequence is still the FAIL's — same penalty, same demotion, and
            // a grade capped at major_review — so a part we cannot check never
            // outranks one we could. Say so in a note, or the engineer reads an
            // unexplained downgrade (ABT #496).
            notes.push_back("substitute's record carries no " + param_label(spec.key) +
                            " — the original states one, so this comparison could not be made; "
                            "confirm it from the datasheet before this swap");
            // A magnetic is rejected here on its first table row, so the rows below it were never
            // shown: LQP15MN1N5W02D (0.28 A) for AIMC-Q0603-1N5S-T (1 A) named only the absent
            // saturation current (ABT #3379). The remaining rows are graded by the same table
            // and disclosed, with one note for the shortfalls both records establish. Disclosure
            // only: the rejection, its reason, the penalty and the direction are unchanged.
            if (hard_gate && cat == "magnetic") {
                const auto& specs = params_for(cat);
                std::string behind;
                for (size_t i = static_cast<size_t>(&spec - specs.data()) + 1; i < specs.size();
                     ++i) {
                    const ParamSpec& rest = specs[i];
                    const auto ov = curve_override.find(rest.key);
                    if (ov == curve_override.end() && !detail::present(original, rest.key) &&
                        !detail::present(cand, rest.key))
                        continue;
                    const std::string v = ov != curve_override.end()
                                              ? ov->second.outcome.verdict
                                              : compare_param(rest, original, cand).verdict;
                    params.push_back({{"name", rest.key}, {"verdict", v}});
                    if (v != WARN && v != FAIL) continue;
                    auto ro = detail::jnum(original, rest.key), rs = detail::jnum(cand, rest.key);
                    if (ov != curve_override.end()) {
                        ro = ov->second.o;
                        rs = ov->second.s;
                    }
                    behind += (behind.empty() ? "" : "; ") + param_label(rest.key);
                    if (ro && rs) {
                        const char* unit = rest.key == "dcr"             ? " ohm"
                                           : rest.key == "rated_current" ? " A"
                                           : rest.key == "srf"           ? " Hz"
                                                                         : " degC";
                        char buf[96];
                        std::snprintf(buf, sizeof buf, " (%g%s against %g%s)", *rs, unit, *ro,
                                      unit);
                        behind += buf;
                    }
                }
                if (!behind.empty())
                    notes.push_back("the substitute is also behind the original on what both "
                                    "records state: " + behind);
            }
            if (hard_gate) return reject("a parameter the match turns on is absent from the "
                                         "substitute's record — cannot be verified", true);
            penalty += opt.gate_weight * kVerdictFailPenalty;
            // Only a PRIMARY rating's absence is missing required data (owner, 2026-11-09).
            // The one secondary axis the shared table marks exclude_missing_sub is a
            // capacitor's ESR: it keeps the FAIL penalty (ranking still prefers a part that
            // states it) and the note, but neither demotes nor caps the grade.
            const bool secondary_axis = cat == "capacitor" && spec.key == "esr";
            if (!secondary_axis) {
                demote();
                missing_required_data = true;
            }
        } else if (verdict == FAIL) {
            if (hard_gate && spec.key == "saturation_current")
                if (auto n = isat::temperature_note(isat_stated); !n.empty()) notes.push_back(n);
            // A rejection read off one L(I) curve says which reading rejected it.
            if (hard_gate && spec.key == "saturation_current")
                if (const auto one = isat::compare_one_curve(original, cand, spec.tol_factor);
                    one.applies)
                    notes.push_back(isat::one_curve_note(one));
            // So does one resting on the end of the original's curve against the substitute's.
            if (hard_gate && isat::decided_past_curve_end(isat_curves))
                notes.push_back(isat::two_curve_note(isat_curves));
            if (hard_gate) {
                if (spec.dir == Dir::ExactMatch)
                    return reject("an identity parameter differs from the original");
                // A curve reading can decide against the stated figures: its note gives the values.
                if (o && s && *s < *o)
                    return reject(rating_shortfall_reason(param_label(spec.key),
                                                          param_unit(spec.key), *o, *s));
                return reject("a critical rating does not cover the original's — " +
                              param_label(spec.key));
            }
            demote();
            // A primary rating's FAIL grows with log(shortfall) beyond the fail limit (ABT #3888,
            // primary_fail_scale); every other FAIL keeps the flat penalty.
            penalty += opt.gate_weight * kVerdictFailPenalty *
                       (is_primary_rating(cat, spec.key) ? primary_fail_scale(spec, o, s) : 1.0);
            // A FAIL that is not a rejection must say so, with both values (ABT #3733: connector
            // rated current 0.5 A against 3 A per contact was a bare 'fail' row). Only when this
            // row has said nothing yet and no rule after the loop names it (fail_noted_later).
            if (notes.size() == notes_at_row && !fail_noted_later(cat, spec.key))
                if (auto n = fail_shortfall_note(spec, original, cand, o, s)) notes.push_back(*n);
        } else if (verdict == WARN) {
            demote();
            // A WARN the comparison produced carries its depth; one rewritten to WARN above
            // (an allowed timing-technology cross) or taken from the connector pitch rule has
            // none and costs the flat warn.
            penalty += opt.gate_weight *
                       warn_penalty(verdict == outcome.verdict ? outcome.warn_depth : std::nullopt);
            // A MOSFET's higher Rds(on) says so (ABT #4126: IPDQ65R017CFD7A, 17 mohm ->
            // IXTK120N65X2, 23 mohm, was a bare 'warn' row; the FAIL has its note, ABT #3733).
            if (cat == "mosfet" && spec.key == "rds_on" && o && s && *s > *o) {
                char b[280];
                std::snprintf(b, sizeof b,
                              "higher on-resistance: %.4g mohm against the original's %.4g mohm "
                              "(%s) — conduction loss rises in the same proportion at the same "
                              "current; re-check the losses and the junction temperature",
                              *s * 1e3, *o * 1e3, signed_pct(100.0 * (*s / *o - 1.0)).c_str());
                notes.push_back(b);
            }
        } else if (verdict == PASS && numeric && o && s) {
            // Isat: the like-for-like pair (isat_common above), else the raw figures.
            const auto ro = isat_common ? isat_common->first : o;
            const auto rs = isat_common ? isat_common->second : s;
            // Right-sizing tie-breaker: a rating that vastly exceeds the
            // original's costs a little, with diminishing returns.
            if (ro && rs)
                penalty += opt.overdim_weight * (spec.dir == Dir::Higher
                                                     ? overdim_penalty(ro, rs)
                                                     : overdim_penalty(rs, ro));
            if (spec.dir == Dir::Higher &&
                (spec.key == "saturation_current" || spec.key == "rated_current" ||
                 spec.key == "rated_current_A" || spec.key == "rated_voltage_V"))
                gross_over_rating(spec.key, ro, rs);
            // Resistor power (owner 2026-11-14): the NOMINAL ratings, whatever basis (rating
            // temperature, derating curve) the PASS was decided on.
            if (cat == "resistor" && spec.key == "power_rating")
                gross_over_rating(spec.key, num(original, "power_rating"),
                                  num(cand, "power_rating"));
        }
        if (numeric) {
            // Isat is compared at a common inductance-drop criterion, so its direction is too:
            // the raw scalars may be quoted at 10 % and 30 % drop and say nothing about which
            // part saturates first. With no common criterion there is no direction to count,
            // and the note names both bases (ABT #2042).
            std::optional<double> od = o, sd = s;
            bool basis_mismatch = false;
            const auto& curves = isat_curves;
            if (!curves.not_applied_note.empty()) notes.push_back(curves.not_applied_note);
            // One record's L(I) curve read at the other's stated criterion; when the curve's
            // record states its own Isat there, the curve is a reference note (ABT #3127).
            const auto& one = isat_one;
            if (!one.not_applied_note.empty()) notes.push_back(one.not_applied_note);
            if (curves.applies) {
                // Owner 2026-11-13, Z5: the two L(I) curves decided (compare_saturation_current).
                // Direction from the worst criterion read on both; none read -> blind.
                notes.push_back(isat::two_curve_note(curves));
                if (curves.decisive && verdict != UNVERIFIED) {
                    od = curves.rows[*curves.decisive].orig_at;
                    sd = curves.rows[*curves.decisive].sub_at;
                } else {
                    basis_mismatch = true;
                }
            } else if (one.applies) {
                // One record's L(I) curve read at the other's stated criterion (Qarlos r33,
                // seed 35761001; compare_saturation_current).
                notes.push_back(isat::one_curve_note(one));
                if (one.decisive && verdict != UNVERIFIED) {
                    od = one.rows[*one.decisive].orig_at;
                    sd = one.rows[*one.decisive].sub_at;
                } else {
                    basis_mismatch = true;
                }
            } else if (spec.key == "saturation_current") {
                const auto &op = isat_stated.orig, &sp = isat_stated.sub;
                if (auto n = isat::temperature_note(isat_stated); !n.empty()) notes.push_back(n);
                if (isat_stated.basis == isat::TemperatureBasis::NoneShared) {
                    basis_mismatch = true;  // not weighed at all
                } else if (isat_stated.like) {
                    od = isat_stated.like->first;
                    sd = isat_stated.like->second;
                } else if (!op.empty() && !sp.empty() &&
                           (isat::has_basis(op) || isat::has_basis(sp))) {
                    if (verdict == FAIL) {
                        // A proven shortfall across criteria (ABT #3648, isat::compare): the
                        // axis WAS weighed and came out behind, so it counts as worse below.
                        notes.push_back("saturation current quoted at different criteria (" +
                                        isat_basis(op) + " on the original, " + isat_basis(sp) +
                                        " on the substitute), but the substitute's figure at "
                                        "the looser criterion is already below the original's "
                                        "at the stricter one — it saturates first");
                    } else {
                        basis_mismatch = true;
                        notes.push_back("saturation current quoted at different criteria (" +
                                        isat_basis(op) + " on the original, " + isat_basis(sp) +
                                        " on the substitute) — not directly comparable; confirm "
                                        "the substitute's Isat at the original's criterion");
                    }
                }
            }
            // A WARN or FAIL on a directional parameter IS a regression on it, whatever the
            // ratio: a 34.9 A Isat against 36 A warned, sat inside the +/-5 % neutral band
            // and the row came back 'upgrade' beside its own warn (ABT #2039).
            if (basis_mismatch) {
                // The hard axis could not be weighed, exactly the direction_blind situation:
                // a reassuring direction would be a claim about a comparison not made.
                if (is_hard_param(cat, spec.key)) isat_basis_blind = true;
            } else if (verdict == WARN || verdict == FAIL) {
                ++worse;
            } else if (!(rds_on_lead_unproven && od && sd && *sd < *od) &&
                       !(comparator_speed_class_differs && spec.key == "propagation_delay")) {
                note_direction(spec.dir, od, sd);
            }
        }
        // The original states only a rated current and the substitute saturates below it
        // (compare_saturation_current). That axis WAS weighed — and came out behind — so it
        // is not reported as blind; say which two figures were set against each other.
        const bool isat_vs_rating = spec.key == "saturation_current" &&
                                    (verdict == WARN || verdict == FAIL) &&
                                    isat_below_original_rating(original, cand);
        if (isat_vs_rating)
            notes.push_back("the original's record states no saturation current, but the "
                            "substitute saturates below the original's rated current — it "
                            "cannot carry the current the original is rated for without "
                            "losing inductance");
        // Weighed against the end of the original's curve, and behind (ABT #4040): not blind.
        const bool isat_past_end = isat::decided_past_curve_end(isat_curves) ||
                                   isat::decided_past_curve_end(isat_one);
        if (numeric && is_hard_param(cat, spec.key) && !o && s && !isat_vs_rating &&
            !isat_past_end) {
            direction_blind = true;
            blind_axes.push_back(param_label(spec.key));
        }
        if (numeric && is_primary_rating(cat, spec.key) && !detail::jnum(original, spec.key) &&
            detail::jnum(cand, spec.key) && !isat_past_end) {
            // Capacitor ripple current (decision 2026-12-22, ABT #3890): this cap and the
            // both-unknown cap use ONE table (both_unknown_cap_applies), so for one original
            // either every candidate is capped or none is. Y2 capped a film / MLCC substitute
            // that states a ripple current while one that states none kept drop_in: the part
            // with more data ranked lower (Qarlos r49 #68, R76PW433050H3J below R71).
            if (cat == "capacitor" && spec.key == "ripple_current" &&
                !both_unknown_cap_applies(cat, spec.key, str(original, "technology")))
                notes.push_back("the original's record states no " +
                                primary_rating_label(spec.key) +
                                "; the substitute's does, so the two were not compared — "
                                "confirm the original's requirement from its datasheet");
            else
                orig_unstated(spec.key);
        }
    }

    // ── analog: no electrical verified (owner 2026-11-21, B1) ─────────────────
    // Every non-identity electrical row of kAnalog that was compared came out UNVERIFIED (or
    // none came out at all): nothing electrical was weighed, so drop_in would rest on the
    // identities (subtype, channel count, ...) alone. Capped at minor_review with a note; no
    // demotion and no penalty of its own (the one-sided rows keep theirs).
    bool analog_electricals_unverified = false;
    // The same, where the records DO state electricals and every one came out UNVERIFIED (ABT
    // #2976): the direction was drawn on nothing. 'upgrade' / 'equivalent' both claim that the
    // substitute is not behind, so either reads 'unknown', as for direction_blind; ADG1234 came
    // back 'equivalent' for SN74CBT3257C with its supply range and on-resistance unstated
    // (Qarlos r38 seed 38483955). Two records stating no electrical at all are not this case:
    // nothing was left unweighed, and a part against its own copy stays 'equivalent'.
    bool analog_electricals_unweighed = false;
    // An amplifier's speed stated by the original and not by the substitute (ABT #3076:
    // ADA4857-2, 410 MHz / 2800 V/us, took TL103W, whose record states neither, as 'minor_review
    // / upgrade' with no word on either). Rule R1: one side unstated is UNVERIFIED with a note
    // naming the original's figure — no demotion; the gain-bandwidth product caps at minor_review
    // (analog_gbw_unverified, ABT #3432), the slew rate does not. Rule R4: 'upgrade' / 'equivalent' would
    // claim the substitute is not behind on the very axes it was never weighed on, so either
    // reads 'unknown', as for the magnetic rated current the substitute does not state.
    // A BJT's power dissipation rating, stated by the original and not by the substitute (ABT
    // #3294): whether the substitute carries the heat is not known, so 'upgrade' and
    // 'equivalent' read 'unknown', as for direction_blind. No cap.
    // The package total of a dual likewise (ABT #3652).
    // Two ratings not on a common stated basis likewise (ABT #3739), with one limit: the SAME
    // figure at no stated basis on either record leaves the direction alone. That is a part
    // against its own copy, which the fuzz invariant holds to 'equivalent'.
    const bool bjt_power_unweighed =
        cat == "bjt" &&
        ((bjt_power_basis_unverified &&
          !(o_power_basis == s_power_basis &&
            same_stated_value(*num(original, "power_dissipation"),
                              *num(cand, "power_dissipation")))) ||
         (num(original, "power_dissipation") && !num(cand, "power_dissipation")) ||
         (num(original, "package_power_dissipation") && !num(cand, "package_power_dissipation")));
    bool analog_speed_unweighed = false;
    // The original's gain-bandwidth product is not on the substitute's record (ABT #3432:
    // LM224PT, 1.3 MHz, took ADA4084-4S and OP484S as drop_in): an amplifier is chosen on it, so
    // the swap is not shown to be a drop-in. Capped at minor_review.
    bool analog_gbw_unverified = false;
    if (cat == "analog") {
        for (const auto& p : params) {
            const std::string name = p.value("name", "");
            if ((name != "gbw" && name != "slew_rate") || p.value("verdict", "") != UNVERIFIED)
                continue;
            const auto o = num(original, name.c_str());
            if (!o || num(cand, name.c_str())) continue;
            analog_speed_unweighed = true;
            if (name == "gbw") analog_gbw_unverified = true;
            char b[200];
            if (name == "gbw")
                std::snprintf(b, sizeof b,
                              "the original's gain-bandwidth product is %g MHz; the substitute's "
                              "record states none",
                              *o / 1e6);
            else
                std::snprintf(b, sizeof b,
                              "the original's slew rate is %g V/us; the substitute's record "
                              "states none",
                              *o / 1e6);
            notes.push_back(std::string(b) + " — whether it keeps up is unknown; confirm it "
                                             "from the datasheet before calling this swap an "
                                             "upgrade");
        }
    }
    // An op-amp's architecture (AAS operationalAmplifier electrical.architecture: zeroDrift /
    // currentFeedback, stated by 148 of 3,500 records, 2026-12-13) is not a compared identity
    // as an ADC's is: a record without it says nothing. But what IS stated is disclosed when the
    // other record does not state the same (ABT #3391: zero-drift OPA2188-Q1 for AD706, no
    // word). Note only: no row, no demotion, no cap.
    // Except a fully differential amplifier (ABT #3649: ADA4941-1, architecture
    // fullyDifferential, ranked first for TLE2071A, whose record states no architecture): it has
    // a differential output pair and an output common-mode input, a different pin function and
    // circuit, not a characteristic of the same device. Stated as fullyDifferential by one record
    // only (the other states none, or another architecture, which does not say whether its
    // output is single-ended; R4), it is an UNVERIFIED 'architecture' row (R1), noted, capped below
    // drop_in like an ADC's architecture stated by one side, and the direction reads 'unknown':
    // the parts were never shown to be the same kind of amplifier. Both fullyDifferential: no row.
    bool analog_fda_one_sided = false;
    if (cat == "analog" && str(original, "subtype") == "operationalAmplifier") {
        auto label = [](const std::string& a) {
            return a == "zeroDrift" ? std::string("zero-drift")
                   : a == "currentFeedback" ? std::string("current-feedback")
                                            : a;
        };
        const std::string o_a = str(original, "architecture"), s_a = str(cand, "architecture");
        analog_fda_one_sided = (o_a == "fullyDifferential") != (s_a == "fullyDifferential");
        if (analog_fda_one_sided) {
            params.push_back({{"name", "architecture"}, {"verdict", UNVERIFIED}});
            analog_architecture_unverified = true;
            notes.push_back(std::string(o_a == "fullyDifferential" ? "the original" : "the substitute") +
                            " is stated a fully differential amplifier (differential output pair, "
                            "output common-mode pin); the " +
                            (o_a == "fullyDifferential" ? "substitute's" : "original's") +
                            " record does not state one — a different output stage and pinout "
                            "unless both are; confirm from the datasheets");
        } else if (o_a != s_a)
            notes.push_back(
                (o_a.empty() ? "the substitute's record states a " + label(s_a) +
                                   " amplifier; the original's states no architecture"
                 : s_a.empty() ? "the original's record states a " + label(o_a) +
                                     " amplifier; the substitute's states no architecture"
                               : "amplifier architecture differs: the original is " + label(o_a) +
                                     ", the substitute " + label(s_a)) +
                " — check the noise, recovery and feedback network against the datasheets");
    }
    // An output stage nobody compared (ABT #3347 / #3364 / #3377 / #3418; rule R1): a push-pull
    // output cannot share a line with others or pull up to another rail, an open-collector one
    // needs its pull-up, and an ECL / CML one drives neither. Stated by one record only, the
    // UNVERIFIED row had no word; stated by neither, there is no row at all, so a comparator
    // original (the subtype whose output stage is the interface; 394 of 814 state it,
    // 2026-12-13) is told so. Note only: no demotion, no cap.
    if (cat == "analog") {
        const std::string o_os = str(original, "output_stage"), s_os = str(cand, "output_stage");
        if (o_os.empty() != s_os.empty())
            notes.push_back(
                (!o_os.empty() ? "the original's output stage is " + o_os +
                                     "; the substitute's record states none"
                               : "the substitute's output stage is " + s_os +
                                     "; the original's record states none") +
                " — whether the output drives the design's logic the same way is unknown; "
                "confirm it from the datasheets");
        else if (o_os.empty() && str(original, "subtype") == "comparator")
            notes.push_back("neither record states its comparator's output stage (push-pull, "
                            "open-drain, ECL ...) — confirm from the datasheets that the output "
                            "levels suit the logic it drives");
    }
    if (cat == "analog") {
        bool any_established = false;
        int compared = 0;
        // The operating range counts as an isolator electrical (B7) only; on the other
        // subtypes it is compared (B11) but is not an electrical that lifts this cap.
        const bool iso_orig = str(original, "subtype") == "digitalIsolator";
        for (const auto& p : params) {
            const std::string name = p["name"];
            if (is_hard_param(cat, name)) continue;
            if (!iso_orig && (name == "temp_min_C" || name == "temp_max_C")) continue;
            const bool in_table =
                std::any_of(params_for(cat).begin(), params_for(cat).end(),
                            [&](const ParamSpec& s) { return s.key == name; });
            if (!in_table) continue;
            ++compared;
            if (p["verdict"] != UNVERIFIED) any_established = true;
        }
        if (!any_established) {
            analog_electricals_unverified = true;
            analog_electricals_unweighed = compared > 0;
            notes.push_back(std::string(compared > 0
                                            ? "no electrical parameter could be compared: each "
                                              "one the records state is unverified"
                                            : "neither record states an electrical parameter "
                                              "beyond the identities") +
                            " — the match rests on the identities alone, so it cannot be a "
                            "drop-in; confirm the electricals from the datasheets");
        }
    }

    // ── magnetic curves, curve vs curve (owner 2026-11-14) ───────────────────
    // Every curve BOTH records carry (CrossRefMagneticCurves.hpp): judged at every point
    // inside both measured ranges with a scalar spec's bands, the worst point deciding. A WARN
    // or FAIL is a measured regression (demoted and penalised like the scalar row it extends);
    // UNVERIFIED (no overlap, different measurement conditions) is a note only, no cap.
    if (cat == "magnetic" || cat == "chipBead") {
        for (const magcurve::Result& r : magcurve::compare_all(original, cand)) {
            params.push_back({{"name", r.name}, {"verdict", r.verdict}});
            notes.push_back(r.note);
            const std::string v = r.verdict;
            if (v == FAIL) {
                demote();
                penalty += opt.gate_weight * kVerdictFailPenalty;
                ++worse;
            } else if (v == WARN) {
                demote();
                penalty += opt.gate_weight * warn_penalty(r.warn_depth);
                ++worse;
            } else if (v == PASS) {
                note_direction(r.dir, r.orig_y, r.sub_y);
            }
        }
    }

    // ── capacitor curves with no scalar of their own (owner 2026-11-14) ─────────
    // Each is compared on the overlap of the two measured ranges with the bands and direction of
    // the closest scalar spec (named in its note), the worst point deciding. Booked exactly like
    // a table parameter: a WARN demotes and costs its depth-scaled warn, a FAIL demotes and
    // costs the FAIL penalty (any_warn / any_fail then set the grade), both count as a
    // regression. Both records stating the curve under different conditions, or no overlap ->
    // UNVERIFIED with a note: no penalty, no cap, no direction. A curve on one side only is not
    // a comparison and adds nothing.
    auto curve_param = [&](const char* key, const char* name, const char* what, const char* unit,
                           const char* x_what, const char* x_unit, const ParamSpec& spec,
                           const char* spec_named, Interp interp,
                           const CurveBand* banded = nullptr) {
        const auto oc = curve_from_spec(original, key), sc = curve_from_spec(cand, key);
        if (!oc || !sc) return;
        char buf[800];
        const std::string cond = conditions_differ(*oc, *sc);
        if (!cond.empty()) {
            params.push_back({{"name", name}, {"verdict", UNVERIFIED}});
            notes.push_back(std::string(what) + " curves measured under different conditions (" +
                            cond + ") — not compared");
            return;
        }
        // `banded`: an impedance-type curve, graded only inside that band of the original's.
        if (banded && !banded->band) {
            params.push_back({{"name", name}, {"verdict", UNVERIFIED}});
            notes.push_back(std::string(what) + " curves not compared: " + banded->why);
            return;
        }
        const CurveVerdict v = compare_curves(oc->curve, sc->curve, spec, interp,
                                              banded ? banded->band : std::nullopt);
        params.push_back({{"name", name}, {"verdict", v.verdict}});
        if (v.verdict == std::string(UNVERIFIED)) {
            std::snprintf(buf, sizeof buf,
                          "%s curves do not %s (original %g to %g %s, substitute %g to %g "
                          "%s%s%s) — not compared",
                          what, banded ? "meet inside the useful band" : "overlap",
                          oc->curve.x.front(), oc->curve.x.back(), x_unit,
                          sc->curve.x.front(), sc->curve.x.back(), x_unit, banded ? "; " : "",
                          banded ? banded->why.c_str() : "");
            notes.push_back(buf);
            return;
        }
        const bool ok = v.verdict == std::string(PASS);
        std::snprintf(buf, sizeof buf,
                      "%s compared on both curves over %s %g to %g %s (%zu points, %s, bands of "
                      "the %s): %s at %g %s, substitute %.4g %s vs original %.4g %s%s%s%s",
                      what, x_what, v.range->first, v.range->second, x_unit, v.points,
                      interp == Interp::LogLog ? "log-log" : "linear", spec_named,
                      ok ? "passes everywhere, tightest" : "worst", v.worst_x, x_unit, v.sub_y, unit, v.orig_y,
                      unit, banded ? " (" : "", banded ? banded->why.c_str() : "",
                      banded ? ")" : "");
        notes.push_back(buf);
        if (v.verdict == std::string(FAIL)) {
            demote();
            penalty += opt.gate_weight * kVerdictFailPenalty;
            ++worse;
        } else if (v.verdict == std::string(WARN)) {
            demote();
            penalty += opt.gate_weight * warn_penalty(v.warn_depth);
            ++worse;
        } else {
            note_direction(spec.dir, v.orig_y, v.sub_y);
        }
    };
    if (cat == "capacitor") {
        // (b) DC bias (owner 2026-11-14, "compare when both state curves"): effective
        // capacitance at each common bias voltage, absolute farads as the records state them,
        // linear in V (the bias axis is linear and starts at 0 V). Bands from the capacitance
        // spec's lower side (primary_value_spec("capacitor"): PASS down to 0.90x, accept down
        // to 0.80x): PASS >= 0.90x the original's C_eff, WARN down to 0.80x, FAIL below. More
        // capacitance is never a regression here; the nominal window still bounds the top.
        static const ParamSpec kBiasSpec{"capacitance_bias", Dir::Higher, 0.80, std::nullopt,
                                         false, false, nullptr, 0.90};
        curve_param("capacitance_bias_curve", "capacitance_bias",
                    "effective capacitance under DC bias", "F", "DC bias", "V", kBiasSpec,
                    "capacitance spec", Interp::Linear);
        // (c) The frequency curves, log-log (all three are plotted on log axes), each with the
        // closest scalar spec, named in its note:
        //  |Z|(f): the ESR spec (lower is better, PASS <= 1x, WARN to 1.5x, FAIL beyond) — the
        //          impedance a decoupling or filter capacitor presents is what it is used for;
        //  C(f):   the capacitance spec's lower bands, as for DC bias (read only below the first
        //          non-positive sample, see Views.cpp leading_positive);
        //  ESL(f): the ESR spec's bands (lower is better), the only lower-is-better impedance
        //          spec the capacitor table has; ESL itself has no scalar spec.
        static const ParamSpec kImpedanceSpec{"impedance", Dir::Lower, 1.5, std::nullopt,
                                              false, false, nullptr};
        static const ParamSpec kCapFreqSpec{"capacitance_frequency", Dir::Higher, 0.80,
                                            std::nullopt, false, false, nullptr, 0.90};
        static const ParamSpec kEslSpec{"esl", Dir::Lower, 1.5, std::nullopt, false, false,
                                        nullptr};
        // |Z| is graded only below the original's self-resonance, ESL only above it
        // (useful_band above);
        // C(f) is read only below self-resonance already (leading_positive), DC bias unchanged.
        curve_param("impedance_curve", "impedance_curve", "|Z|", "ohm", "frequency", "Hz",
                    kImpedanceSpec, "ESR spec", Interp::LogLog, &useful_band.below);
        curve_param("capacitance_frequency_curve", "capacitance_frequency_curve",
                    "capacitance vs frequency", "F", "frequency", "Hz", kCapFreqSpec,
                    "capacitance spec", Interp::LogLog);
        curve_param("esl_curve", "esl_curve", "ESL", "H", "frequency", "Hz", kEslSpec,
                    "ESR spec", Interp::LogLog, &useful_band.esl);
    }

    // ── rated current far above the original's (Alf 2026-12-21, ABT #3736) ──
    // Qarlos r48 #36: TDK B86305L0035R000 (a 35 A EMC power reactor) came back minor_review for
    // Vanguard XT27059 (a 16 mA SMT chip inductor): the rated_current row PASSES (higher is
    // better) and the Y4 over-rating step (kGrossOverRatingPenalty) only orders. A substitute
    // whose rated current is more than kRatedCurrentFarAboveRatio (100x) the original's is a part
    // made for a different job: its own WARN row (rated_current_far_above), demoted with the warn
    // penalty, a note, and the grade capped at major_review, the cap of the other "different job"
    // WARNs (bead_impedance_far); applied after the grade is computed (end of score_candidate).
    // Magnetic and chipBead. Both rated currents must be stated (and positive); either one
    // unstated: no row, the rated_current row's own rules apply. The WARN counts as worse in the
    // direction like any other (decision 2026-12-22, ABT #3935).
    bool magnetic_rated_current_far = false;
    if (cat == "magnetic" || cat == "chipBead") {
        const auto o_ir = num(original, "rated_current"), s_ir = num(cand, "rated_current");
        if (o_ir && s_ir && *o_ir > 0.0 && *s_ir > kRatedCurrentFarAboveRatio * *o_ir) {
            params.push_back({{"name", "rated_current_far_above"}, {"verdict", WARN}});
            demote();
            penalty += opt.gate_weight * kVerdictWarnPenalty;
            magnetic_rated_current_far = true;
            char b[400];
            std::snprintf(b, sizeof b,
                          "rated current %g A is %.3gx the original's %g A — more than %gx: a "
                          "part made for a different job (body size, parasitics and "
                          "self-resonant frequency differ from the original's); not a drop-in, "
                          "review it against the circuit",
                          *s_ir, *s_ir / *o_ir, *o_ir, kRatedCurrentFarAboveRatio);
            notes.push_back(b);
        }
    }

    // ── shielding (owner 2026-11-30, ABT #2665 follow-up) ────────────────────
    // MAS part.shielded, carried tri-state ("yes" / "no"; absent or anything else = unstated).
    // A shielded original against an unshielded substitute is a WARN: the open magnetic path
    // radiates a stray field the original's layout never had to tolerate — EMI on nearby
    // traces, coupling into neighbouring magnetics, flux into a metal can or shield. Demoted with
    // the warn penalty and a note. Substitute shielded where the original is not, or both the
    // same: PASS. Either side unstated: no row, no cap.
    if (cat == "magnetic") {
        const std::string o_sh = str(original, "shielded"), s_sh = str(cand, "shielded");
        auto stated = [](const std::string& v) { return v == "yes" || v == "no"; };
        if (stated(o_sh) && stated(s_sh)) {
            if (o_sh == "yes" && s_sh == "no") {
                params.push_back({{"name", "shielded"}, {"verdict", WARN}});
                demote();
                penalty += opt.gate_weight * kVerdictWarnPenalty;
                notes.push_back(
                    "the original is a SHIELDED magnetic and the substitute's record states it is "
                    "unshielded — its open magnetic path radiates a stray field: EMI into nearby "
                    "traces and coupling into neighbouring magnetics or metal; check the layout "
                    "clearances before this swap");
            } else {
                params.push_back({{"name", "shielded"}, {"verdict", PASS}});
            }
        }
    }

    // ── application (owner 2026-12-21, ABT #3649) ─────────────────────────────
    // MAS magneticDatasheetPart.application (power / signalProcessing / interferenceSuppression,
    // MAS 41f5ddc), carried as the schema's enum string and decided on MagneticApplication.
    // Coilcraft LPS5010-471MRC (a power inductor) came back for Vanguard WW0805-470RKS (an 0805 RF
    // wirewound chip inductor) with no device-class word. Alf's decisions 2026-12-21:
    //   * both records state an application and they differ: the candidate stays listed (not a
    //     hard gate), WARN, demoted with the warn penalty, a note naming both applications, and
    //     the grade capped at major_review (magnetic_application_differs; the bead_impedance_far
    //     cap);
    //   * one record states it: UNVERIFIED with a note, demoted (at most 'partial') and capped
    //     below drop_in, the direction 'unknown' if it read 'upgrade' / 'equivalent' — the
    //     one-sided convention of the fully differential op amp (ABT #3649.6);
    //   * the same application: PASS; neither: no row.
    // Nothing is read from a series name, a part number or a device type.
    bool magnetic_application_differs = false;
    bool magnetic_application_one_sided = false;
    if (cat == "magnetic" || cat == "chipBead") {
        auto app = [](const json& j) -> MagneticApplication {
            const auto it = j.find("application");
            if (it == j.end() || it->is_null()) return MagneticApplication::Unstated;
            const std::string a = it->is_string() ? it->get<std::string>() : std::string();
            if (a == "power") return MagneticApplication::Power;
            if (a == "signalProcessing") return MagneticApplication::SignalProcessing;
            if (a == "interferenceSuppression") return MagneticApplication::InterferenceSuppression;
            throw std::invalid_argument("cross_reference: '" + str(j, "mpn") + "' application " +
                                        it->dump() +
                                        " is not power / signalProcessing / "
                                        "interferenceSuppression or null");
        };
        auto label = [](MagneticApplication a) {
            switch (a) {
                case MagneticApplication::Power: return std::string("power");
                case MagneticApplication::SignalProcessing:
                    return std::string("signal processing (RF / signal)");
                case MagneticApplication::InterferenceSuppression:
                    return std::string("interference suppression (EMI)");
                case MagneticApplication::Unstated: break;
            }
            throw std::logic_error("cross_reference: application label asked for an unstated one");
        };
        const MagneticApplication oa = app(original), sa = app(cand);
        const bool o_st = oa != MagneticApplication::Unstated;
        const bool s_st = sa != MagneticApplication::Unstated;
        if (o_st && s_st) {
            if (oa != sa) {
                params.push_back({{"name", "application"}, {"verdict", WARN}});
                demote();
                penalty += opt.gate_weight * kVerdictWarnPenalty;
                magnetic_application_differs = true;
                notes.push_back("application differs: the original is stated a " + label(oa) +
                                " part, the substitute a " + label(sa) +
                                " part — a different class of magnetic (core, winding, Q and "
                                "rating basis are made for another job); not a drop-in, review "
                                "it against the circuit");
            } else {
                params.push_back({{"name", "application"}, {"verdict", PASS}});
            }
        } else if (o_st || s_st) {
            params.push_back({{"name", "application"}, {"verdict", UNVERIFIED}});
            demote();
            magnetic_application_one_sided = true;
            notes.push_back(std::string("application stated by one record only: the ") +
                            (o_st ? "original" : "substitute") + " is stated a " +
                            label(o_st ? oa : sa) + " part; the " +
                            (o_st ? "substitute's" : "original's") +
                            " record states no application — confirm both are the same class "
                            "of magnetic from the datasheets");
        }
    }

    // ── inductance tolerance (owner 2026-11-21, C1) ──────────────────────────
    // The band each record guarantees, compared by the resistor table rule (tolerance_pct,
    // Lower, 2x): the substitute's band equal or tighter -> PASS, up to 2x the original's ->
    // WARN, wider -> FAIL. An asymmetric band counts by its WIDER side (owner, C1), on both
    // records. The bands are the row's stated inductance minimum / maximum as percent below /
    // above the nominal (tolerance_minus_pct / tolerance_plus_pct, v22); nothing is read from
    // a part-number letter. The original states a band and the substitute none -> UNVERIFIED
    // with a note, no cap (a secondary axis, as the capacitance band). The original states
    // none -> not compared; if the substitute states one, a note (Alf 2026-12-25, ABT #4137).
    if (cat == "magnetic") {
        auto wider_side = [&](const json& p) -> std::optional<double> {
            const auto m = num(p, "tolerance_minus_pct"), pl = num(p, "tolerance_plus_pct");
            if (!tolerance_band_stated(m, pl)) return std::nullopt;
            return std::max(*m, *pl);
        };
        auto band_text = [&](const json& p) {
            const double m = *num(p, "tolerance_minus_pct"), pl = *num(p, "tolerance_plus_pct");
            return std::fabs(m - pl) < 0.005 ? "+/-" + plain_pct(m)
                                             : "+" + plain_pct(pl) + " / -" + plain_pct(m);
        };
        const auto ot = wider_side(original), st = wider_side(cand);
        if (ot && *ot > 0) {
            if (st) {
                // 1e-6 relative slack: the percentages are derived from decimal renderings of
                // the stated henries (7.344e-09 / 7.2e-09), not a looser guarantee.
                const double ratio = *st / *ot;
                const char* v = ratio <= 1.0 + 1e-6 ? PASS : ratio <= 2.0 + 1e-6 ? WARN : FAIL;
                params.push_back({{"name", "inductance_tolerance"}, {"verdict", v}});
                if (v != PASS) {
                    demote();
                    ++worse;
                    penalty += opt.gate_weight *
                               (v == FAIL ? kVerdictFailPenalty : kVerdictWarnPenalty);
                    notes.push_back(std::string("looser inductance tolerance: the substitute "
                                                "guarantees ") +
                                    band_text(cand) + " against the original's " +
                                    band_text(original) +
                                    (v == FAIL ? " — more than twice as wide, not a drop-in "
                                                 "wherever the inductance sets a filter, "
                                                 "resonance or ripple"
                                               : " — up to twice as wide; check the circuit "
                                                 "tolerates the wider spread"));
                } else {
                    note_direction(Dir::Lower, ot, st);
                }
            } else {
                params.push_back({{"name", "inductance_tolerance"}, {"verdict", UNVERIFIED}});
                notes.push_back("the original guarantees its inductance to " +
                                band_text(original) +
                                "; the substitute's record states no inductance band — "
                                "confirm its tolerance from the datasheet");
            }
        } else if (!ot && st) {
            notes.push_back("the substitute guarantees its inductance to " + band_text(cand) +
                            "; the original's record states no inductance band, so the two were "
                            "not compared — confirm the original's tolerance from its datasheet");
        }
    }

    // ── winding count (Alf 2026-12-25, transformers 2026-12-26, ABT #4134; coupled inductors
    // 2026-12-27, ABT #4210) ───
    // MAS part.numberOfWindings as the records state it. A two-winding choke has no path for the
    // third conductor of a three-phase one: 744253200 (3) took 744252220 (2) as a drop_in.
    //   both stated and different  -> rejected, reason given;  equal -> PASS
    //   stated on one side only    -> UNVERIFIED + note, no demotion and no cap
    //   stated on neither          -> a common-mode choke gets a note, the others nothing
    // Common-mode chokes (on either ranking model), transformers and coupled inductors.
    const bool cmc_windings = (cat == "magnetic" || cat == "chipBead") &&
                              str(original, "device_type") == "commonModeChoke";
    const bool transformer_windings =
        cat == "magnetic" && str(original, "device_type") == "transformer";
    const bool coupled_windings =
        cat == "magnetic" && str(original, "device_type") == "coupledInductor";
    if (cmc_windings || transformer_windings || coupled_windings) {
        const std::string kind = cmc_windings           ? "common-mode choke"
                                 : transformer_windings ? "transformer"
                                                        : "coupled inductor";
        const std::string same_what =
            cmc_windings ? "the same number of conductors" : "the same windings";
        const auto on = num(original, "number_of_windings"), sn = num(cand, "number_of_windings");
        auto count = [](double n) {
            char b[32];
            std::snprintf(b, sizeof b, "%g winding%s", n, n == 1.0 ? "" : "s");
            return std::string(b);
        };
        if (on && sn) {
            const bool same = *on == *sn;
            params.push_back({{"name", "number_of_windings"}, {"verdict", same ? PASS : FAIL}});
            if (!same) {
                notes.push_back("the substitute is a " + kind + " with " + count(*sn) +
                                ", the original has " + count(*on) + " — it does not carry " +
                                same_what);
                return reject(cmc_windings
                                  ? "a different number of windings: the choke does not carry the "
                                    "original's conductors"
                              : transformer_windings
                                  ? "a different number of windings: another transformer"
                                  : "a different number of windings: another coupled inductor");
            }
        } else if (on || sn) {
            params.push_back({{"name", "number_of_windings"}, {"verdict", UNVERIFIED}});
            notes.push_back(std::string("the ") + (on ? "original" : "substitute") +
                            " is a " + kind + " with " + count(on ? *on : *sn) + "; the " +
                            (on ? "substitute's" : "original's") +
                            " record states no winding count — confirm from the datasheet that "
                            "both carry " +
                            same_what);
        } else if (cmc_windings) {
            notes.push_back("neither record states how many windings the common-mode choke has — "
                            "confirm from both datasheets that they carry the same number of "
                            "conductors (single-phase or three-phase)");
        }
    }

    // ── transformer turns ratio (owner 2026-11-13, R2; W4) ───────────────────
    // MagneticRow carried the ratio but the ranker never compared it, so a 1:1.2 part and a
    // 1:2 part were the same candidate. Owner: "turns ratio can be +-15%, but with care".
    //   both stated, every ratio within 1 % (print rounding)      -> PASS
    //   worst ratio off by more than 1 %, up to 15 %              -> WARN + note
    //   worst ratio off by more than 15 %                         -> rejected (W4), reason given
    //   different number of ratios (a different winding structure) -> rejected (W4), reason given
    //   stated on one side only                                   -> UNVERIFIED + note, no cap
    // Each array is one electrical[] wiring configuration's turnsRatios in record order
    // (primary:secondary for each secondary), compared element-wise; the deviation is
    // |sub/orig - 1| per element. A record may list several configurations (Würth's "all
    // windings" and "auxiliary windings open"): every configuration of the original is set
    // against every configuration of the substitute and the best pair decides (owner
    // 2026-11-13, W4) — the pair of equal size with the smallest worst deviation. A row without
    // turns_ratio_configs (an older caller) is read as its one turns_ratios configuration.
    if (cat == "magnetic") {
        using Cfg = std::vector<double>;
        auto one = [](const json& a) {
            Cfg v;
            if (!a.is_array()) return v;
            for (const auto& x : a) {
                if (!x.is_number() || !(x.get<double>() > 0)) return Cfg{};  // all-or-nothing
                v.push_back(x.get<double>());
            }
            return v;
        };
        auto configs = [&](const json& p) {
            std::vector<Cfg> out;
            if (!p.is_object()) return out;
            if (auto it = p.find("turns_ratio_configs"); it != p.end() && it->is_array())
                for (const auto& c : *it)
                    if (Cfg v = one(c); !v.empty()) out.push_back(std::move(v));
            if (out.empty())
                if (auto it = p.find("turns_ratios"); it != p.end())
                    if (Cfg v = one(*it); !v.empty()) out.push_back(std::move(v));
            return out;
        };
        const std::vector<Cfg> o_cf = configs(original), s_cf = configs(cand);
        auto list = [](const Cfg& v) {
            std::string out;
            char buf[32];
            for (size_t i = 0; i < v.size(); ++i) {
                std::snprintf(buf, sizeof buf, "%.4g", v[i]);
                out += (i ? ", " : "") + std::string(buf);
            }
            return v.size() > 1 ? "[" + out + "]" : out;
        };
        auto lists = [&](const std::vector<Cfg>& cf) {
            std::string out;
            for (size_t i = 0; i < cf.size(); ++i) out += (i ? " or " : "") + list(cf[i]);
            return out;
        };
        auto which = [](size_t i, size_t n) {
            return "wiring configuration " + std::to_string(i + 1) + " of " + std::to_string(n);
        };
        if (!o_cf.empty() && !s_cf.empty()) {
            // Best pair: equal size, smallest worst deviation.
            bool any_pair = false;
            double best = 0.0;
            size_t bo = 0, bs = 0, bw = 0;
            for (size_t i = 0; i < o_cf.size(); ++i)
                for (size_t j = 0; j < s_cf.size(); ++j) {
                    if (o_cf[i].size() != s_cf[j].size()) continue;
                    double worst = 0.0;
                    size_t wi = 0;
                    for (size_t k = 0; k < o_cf[i].size(); ++k) {
                        const double d = std::fabs(s_cf[j][k] / o_cf[i][k] - 1.0);
                        if (d > worst) { worst = d; wi = k; }
                    }
                    if (!any_pair || worst < best) {
                        any_pair = true;
                        best = worst;
                        bo = i;
                        bs = j;
                        bw = wi;
                    }
                }
            if (!any_pair) {
                params.push_back({{"name", "turns_ratio"}, {"verdict", FAIL}});
                notes.push_back("winding structure differs: the original states turns ratio(s) " +
                                lists(o_cf) + ", the substitute " + lists(s_cf) +
                                " — a different number of secondaries in every listed wiring "
                                "configuration, not a substitute");
                return reject("transformer winding structure differs (a different number of "
                              "turns ratios)");
            }
            const Cfg& o_tr = o_cf[bo];
            const Cfg& s_tr = s_cf[bs];
            // Which configurations the verdict was taken on, when either record lists several.
            std::string on;
            if (o_cf.size() > 1 || s_cf.size() > 1) {
                if (o_cf.size() > 1) on += "the original's " + which(bo, o_cf.size());
                if (s_cf.size() > 1)
                    on += (on.empty() ? "" : " against ") + std::string("the substitute's ") +
                          which(bs, s_cf.size());
            }
            const char* v = PASS;
            if (best > kTurnsRatioPassRel + kEdgeEps) {
                v = best > kTurnsRatioWarnRel + kEdgeEps ? FAIL : WARN;
                char buf[200];
                std::snprintf(buf, sizeof buf, "turns ratio %.4g vs the original's %.4g",
                              s_tr[bw], o_tr[bw]);
                std::string note = std::string(buf);
                if (o_tr.size() > 1)
                    note += " (secondary " + std::to_string(bw + 1) + " of " +
                            std::to_string(o_tr.size()) + ")";
                note += " (" + signed_pct((s_tr[bw] / o_tr[bw] - 1.0) * 100.0) + ")";
                if (!on.empty()) note += ", closest pair: " + on;
                note += v == WARN ? " — check the circuit tolerates it"
                                  : " — beyond the 15 % a transformer swap can absorb; a "
                                    "different ratio, not a substitute without a redesign";
                notes.push_back(note);
            } else if (!on.empty() && (bo != 0 || bs != 0)) {
                notes.push_back("turns ratio " + list(s_tr) + " matches the original's " +
                                list(o_tr) + " on " + on +
                                " — confirm the circuit wires it that way");
            }
            params.push_back({{"name", "turns_ratio"}, {"verdict", v}});
            if (v == FAIL)
                return reject("transformer turns ratio more than 15 % from the original's");
            if (v == WARN) {
                demote();
                penalty += opt.gate_weight * kVerdictWarnPenalty;
                ++worse;
            }
        } else if (!o_cf.empty() || !s_cf.empty()) {
            // Secondary-axis missing data: note only, no cap, no penalty (owner policy).
            params.push_back({{"name", "turns_ratio"}, {"verdict", UNVERIFIED}});
            notes.push_back(!o_cf.empty()
                                ? "the original's turns ratio is " + lists(o_cf) +
                                      "; the substitute's record states none — confirm it "
                                      "from the datasheet"
                                : "the substitute's turns ratio is " + lists(s_cf) +
                                      "; the original's record states none — confirm both "
                                      "ratios match from the datasheets");
        } else if (str(original, "device_type") == "transformer") {
            // Stated by neither record (owner 2026-11-21, C4): the ratio a transformer exists
            // for was never compared, so the row says so and the grade is capped at
            // minor_review (turns_ratio_unstated_both in primary_unverified).
            params.push_back({{"name", "turns_ratio"}, {"verdict", UNVERIFIED}});
            turns_ratio_unstated_both = true;
            demote();
            notes.push_back("neither record states a turns ratio — the ratio this transformer "
                            "exists for was not compared; confirm from both datasheets that the "
                            "substitute's ratio matches the original's before this swap");
        }
    }

    // ── cable cores: cable fit and pass count (owner 2026-11-14) ─────────────
    // A cable core (MAS subtype cableCore) is chosen for the cable it must pass and is rated
    // per pass count; ranked by the impedance model (chipBead), two of its axes are its own:
    //   cable_max_diameter (maximumCableOuterDiameter, m): the substitute must accept at least
    //     the original's largest cable — smaller -> REJECTED (no substitute: the cable does not
    //     pass through, owner 2026-11-14); equal or larger -> PASS, and more than
    //     1.5x the original's opening -> PASS with a note that the cable fits loosely;
    //   number_turns (numberTurns, the cable passes its |Z| is stated for): must match -> FAIL.
    // Not stated by the substitute while the original states it -> UNVERIFIED + note, capped
    // at minor_review. Stated by the substitute only -> UNVERIFIED + note, no cap (the owner's
    // rule covers the substitute-missing case only). Stated by neither -> nothing (no cap).
    //   mounting_form (mountingForm; Alf 2026-12-25, ABT #4138): a closed ring is threaded on
    //     before the connector is fitted, a snap-on / split / screwable core goes on a finished
    //     cable. Both stated and different -> WARN, demoted, warn penalty, a note (at most
    //     minor_review); equal -> PASS; stated on one side only -> a note, no row and no cap.
    if ((cat == "chipBead" || cat == "magnetic") && str(original, "device_type") == "cableCore") {
        auto mm = [](double m) {
            char b[32];
            std::snprintf(b, sizeof b, "%.3g mm", m * 1e3);
            return std::string(b);
        };
        auto passes = [](double n) {
            char b[32];
            std::snprintf(b, sizeof b, "%g", n);
            return std::string(b) + (n == 1.0 ? " pass" : " passes");
        };
        auto one_sided = [&](const char* key, const char* what, const std::optional<double>& o,
                             const std::string& shown) {
            params.push_back({{"name", key}, {"verdict", UNVERIFIED}});
            if (o) {
                cable_core_unverified = true;
                demote();
                notes.push_back(std::string("the original's ") + what + " is " + shown +
                                "; the substitute's record states none — confirm it from the "
                                "datasheet before this swap");
            } else {
                notes.push_back(std::string("the substitute's ") + what + " is " + shown +
                                "; the original's record states none — confirm the original's "
                                "from its datasheet");
            }
        };
        const auto od = num(original, "cable_max_diameter_m"), sd = num(cand, "cable_max_diameter_m");
        if (od && sd) {
            const char* v = PASS;
            if (*sd < *od && !same_stated_value(*sd, *od)) {
                notes.push_back("cable opening " + mm(*sd) + " against the original's " + mm(*od) +
                                " — the original's largest cable does not pass through the "
                                "substitute");
                params.push_back({{"name", "cable_max_diameter_m"}, {"verdict", FAIL}});
                return reject("cable core opening smaller than the original's: the original's "
                              "cable does not pass through");
            } else if (*sd > kCableLooseFitRatio * *od) {
                notes.push_back("cable opening " + mm(*sd) + " against the original's " + mm(*od) +
                                " — more than 1.5x larger, so the original's cable fits loosely "
                                "(less of the core's impedance couples to a thin cable; check "
                                "the fit)");
            }
            params.push_back({{"name", "cable_max_diameter_m"}, {"verdict", v}});
        } else if (od || sd) {
            one_sided("cable_max_diameter_m", "maximum cable outer diameter", od, mm(od ? *od : *sd));
        }
        const auto on = num(original, "number_turns"), sn = num(cand, "number_turns");
        if (on && sn) {
            const bool same = same_stated_value(*on, *sn);
            params.push_back({{"name", "number_turns"}, {"verdict", same ? PASS : FAIL}});
            if (!same) {
                notes.push_back("impedance stated for " + passes(*sn) + " of the cable against "
                                "the original's " + passes(*on) +
                                " — a different configuration, its |Z| is not the original's");
                demote();
                penalty += opt.gate_weight * kVerdictFailPenalty;
                ++worse;
            }
        } else if (on || sn) {
            one_sided("number_turns", "number of cable passes", on, passes(on ? *on : *sn));
        }
        auto form = [](const json& j) {
            const auto it = j.find("mounting_form");
            if (it == j.end() || it->is_null()) return CableCoreMountingForm::Unstated;
            const auto f = it->is_string() ? cable_core_mounting_form(it->get<std::string>())
                                           : std::nullopt;
            if (!f)
                throw std::invalid_argument("cross_reference: '" + str(j, "mpn") +
                                            "' mounting_form " + it->dump() +
                                            " is not solidRing / snapOn / split / screwable or "
                                            "null");
            return *f;
        };
        auto form_label = [](CableCoreMountingForm f) {
            switch (f) {
                case CableCoreMountingForm::SolidRing: return std::string("closed ring");
                case CableCoreMountingForm::SnapOn: return std::string("snap-on core");
                case CableCoreMountingForm::Split: return std::string("split core");
                case CableCoreMountingForm::Screwable: return std::string("screw-mounted core");
                case CableCoreMountingForm::Unstated: break;
            }
            throw std::logic_error("cross_reference: mounting form label asked for an unstated one");
        };
        const CableCoreMountingForm of = form(original), sf = form(cand);
        const bool of_st = of != CableCoreMountingForm::Unstated;
        const bool sf_st = sf != CableCoreMountingForm::Unstated;
        if (of_st && sf_st) {
            params.push_back({{"name", "mounting_form"}, {"verdict", of == sf ? PASS : WARN}});
            if (of != sf) {
                demote();
                penalty += opt.gate_weight * kVerdictWarnPenalty;
                notes.push_back("mounting form differs: the original is a " + form_label(of) +
                                ", the substitute a " + form_label(sf) +
                                " — it goes on the cable, and is held there, differently (a closed "
                                "ring only fits before the connector is on); check the assembly");
            }
        } else if (of_st || sf_st) {
            notes.push_back(std::string("mounting form stated by one record only: the ") +
                            (of_st ? "original" : "substitute") + " is a " +
                            form_label(of_st ? of : sf) + "; the " +
                            (of_st ? "substitute's" : "original's") +
                            " record states none — confirm from the datasheet that both go on the "
                            "cable the same way");
        }
    }

    // ── connector identities stated on one side only ─────────────────────────
    // Gender (part.matingPolarity), wire termination (familyDetails.termination / clampType),
    // contact pitch (mechanical.pitch, the land pattern) and row count (mechanical.rows) are
    // identities of a connector, judged by the rule the orientation and pluggable axes use
    // (Qarlos 2026-11-09):
    //   both stated, different -> reject (gender, termination: is_hard_param) or a different
    //                             land pattern (pitch, rows: connector_pitch_fit);
    //   stated on ONE side     -> unverified with a note naming both sides, capped below
    //                             drop_in like an unverified footprint — drop_in asserts the
    //                             part mates, attaches and lands like the original, and nobody
    //                             has shown that. HIF3B-10D-2.54R(63) (IDC) took card-edge
    //                             parts with no termination as drop_in; 713492023 (no pitch on
    //                             record) took a TE header stating 2.54 mm as a clean drop_in
    //                             while better-documented parts were capped; 54202-G0804-B02LF
    //                             (2 rows) never compared rows against candidates stating none;
    //   stated on neither side -> silent (nothing to compare, the same for every candidate).
    // The PARAM_SPECS loop above has already pushed the gender / termination / pitch verdict
    // (UNVERIFIED for one side); this block adds the note, the cap, and the rows verdict.
    // A pitch that only appears in a description ("6.35mm Pitch") is NOT read here: Kelvin
    // compares structured fields, and the description gap is the catalogue's (TAS #2337).
    if (cat == "connector") {
        const auto stated = [](const json& rec, const char* k) {
            auto it = rec.find(k);
            if (it == rec.end() || it->is_null()) return false;
            if (it->is_string()) return !it->get<std::string>().empty();
            return true;
        };
        const auto said = [&](const json& rec, const char* k) -> std::string {
            if (!stated(rec, k)) return "not stated";
            const json& v = rec.at(k);
            if (v.is_string()) return v.get<std::string>();
            if (!v.is_number())
                throw std::invalid_argument(std::string("cross_reference: connector '") + k +
                                            "' must be a string or a number");
            const double x = v.get<double>();
            if (std::string(k) == "pitch_mm") return mm(x * 1e-3) + " mm";
            return std::to_string(static_cast<long>(std::lround(x)));
        };
        struct Axis { const char* key; const char* what; const char* confirm; };
        static const Axis kAxes[] = {
            {"polarity", "mating gender", "confirm it mates with the original's counterpart"},
            {"termination", "wire termination", "confirm the same wire-attach method"},
            {"pitch_mm", "contact pitch", "confirm the pin field lines up"},
            {"rows", "contact rows", "confirm the pin field lines up"},
        };
        for (const Axis& a : kAxes) {
            const bool os = stated(original, a.key), ss = stated(cand, a.key);
            if (os == ss) continue;
            // rows is not a PARAM_SPECS key, so its verdict is pushed here.
            if (std::string(a.key) == "rows")
                params.push_back({{"name", "rows"}, {"verdict", UNVERIFIED}});
            connector_identity_unverified = true;
            // Only an axis the ORIGINAL states and the substitute does not is a gap toward the
            // several-gaps cap (owner 2026-11-13, W1): stating extra data never hurts a candidate.
            if (os) connector_identity_gaps.push_back(a.what);
            // The ORIGINAL states its pitch and the substitute does not (owner 2026-12-03,
            // ABT #2857): capped at minor_review above, and never 'recommended' — the status
            // is demoted. Samtec TW-32-09-F-S-235-090 (2 mm) took TE 6600330-9 (no pitch on
            // record) as the top 'recommended' candidate. Related: ABT #558.
            // It also costs the unverified-land rung (ABT #530): a connector's pitch is its land
            // pattern, and with no cost 1718523520 (no pitch on record) ranked first, penalty 0,
            // for the 2.54 mm card-edge 392-020-541-108. Below a pitch known to differ.
            if (os && std::string(a.key) == "pitch_mm") {
                demote();
                penalty += opt.footprint_weight * kUnknownDimPenalty;
            }
            notes.push_back(std::string(a.what) + " not established (original: " +
                            said(original, a.key) + ", substitute: " + said(cand, a.key) +
                            ") — " + a.confirm + " from the datasheets");
        }
        // Position count stated by the SUBSTITUTE only (Qarlos r15 26440120: 05FHJ-SM1-TB, whose
        // record states no positions, took the 20-position Molex 2250190200 as a clean drop_in,
        // 'equivalent', no note). Positions is an identity (is_hard_param): stated on both
        // sides and different it rejects, and a substitute that omits it while the original
        // states it is rejected in the PARAM_SPECS loop (missing required data on a hard
        // axis), so only this direction reaches here. It takes the one-sided identity
        // treatment of gender / termination / pitch / rows: the UNVERIFIED verdict the loop
        // pushed, a note naming both sides, and the cap below drop_in. It does NOT count toward
        // the several-gaps major_review cap below: only axes the original states count (owner
        // 2026-11-13 W1, reversing the earlier I4 choice that counted it).
        if (!stated(original, "positions") && stated(cand, "positions")) {
            connector_identity_unverified = true;
            notes.push_back("contact positions not established (original: " +
                            said(original, "positions") + ", substitute: " +
                            said(cand, "positions") +
                            ") — confirm the position count from the datasheets");
        }
        // Family-variant identities stated on one side only (owner 2026-11-12, "Identity when
        // stated"): the PARAM_SPECS loop has pushed UNVERIFIED; this adds the note naming the
        // field and the stated value. No cap and no demotion: that is interface_standard's
        // one-sided treatment (UNVERIFIED verdict, no note, no penalty, no cap), mirrored
        // exactly except for the note the owner asked for.
        for (const char* k : {"actuator_type", "coupling_type", "coding", "shell_size"}) {
            const bool os = stated(original, k), ss = stated(cand, k);
            if (os == ss) continue;
            // Counted toward the several-gaps cap (grade site) although a single one
            // stays uncapped: these are identities when stated (owner, 2026-11-12), and
            // DECISION for the owner: whether they should count is recorded at the cap.
            // Only when the original states it (owner 2026-11-13, W1).
            if (os) connector_identity_gaps.push_back(connector_variant_axis_label(k));
            notes.push_back(std::string(connector_variant_axis_label(k)) +
                            " not established (original: " + said(original, k) +
                            ", substitute: " + said(cand, k) +
                            ") — confirm it from the datasheets");
        }
    }

    // ── connector mating-axis orientation (CONAS mechanical.orientation) ─────
    // vertical / rightAngle / horizontal / mezzanine / edge / cable is the direction the
    // counterpart (cable, FPC, daughter board) arrives from: a vertical FPC connector
    // for a right-angle one is a different mechanical design — the flex leaves the board
    // the other way — not a substitution (F32Q-1A7H1-11024 vs 2-2492142-4, Qarlos
    // 2026-11-08 seed 20269028). Rule:
    //   both stated and equal                -> pass;
    //   both stated, different               -> fail, rejected like any connector identity;
    //   horizontal against rightAngle        -> unverified with a note (DECISION for the
    //     owner: both describe a mating axis parallel to the board and vendors use the two
    //     words for the same body, but the schema keeps them apart, so neither "same" nor
    //     "different" can be asserted from the record);
    //   stated on one side only              -> unverified with a note, capped like an
    //     unverified footprint (never a drop-in on an orientation nobody checked);
    //   stated on neither side               -> not compared (silent, as every axis is).
    if (cat == "connector") {
        const std::string oo = str(original, "orientation"), so = str(cand, "orientation");
        if (!oo.empty() || !so.empty()) {
            const auto said = [](const std::string& v) {
                return v.empty() ? std::string("not stated") : v;
            };
            const bool parallel_pair = (oo == "horizontal" && so == "rightAngle") ||
                                       (oo == "rightAngle" && so == "horizontal");
            if (!oo.empty() && !so.empty() && oo == so) {
                params.push_back({{"name", "orientation"}, {"verdict", PASS}});
            } else if (!oo.empty() && !so.empty() && !parallel_pair) {
                params.push_back({{"name", "orientation"}, {"verdict", FAIL}});
                notes.push_back("orientation differs: " + oo + " -> " + so +
                                " — the counterpart mates along a different axis; a different "
                                "mechanical design, not a drop-in");
                return reject("connector orientation differs (a different mating axis)");
            } else {
                params.push_back({{"name", "orientation"}, {"verdict", UNVERIFIED}});
                connector_orientation_unverified = true;
                if (parallel_pair)
                    notes.push_back("orientation: the original is " + oo +
                                    " and the substitute " + so +
                                    " — vendors use both words for a mating axis parallel to the "
                                    "board; confirm from the drawings that the counterpart "
                                    "arrives the same way");
                else {
                    // One-sided orientation is one of the identity gaps counted towards the
                    // 3+ cap (owner decision 2026-11-13); the horizontal/rightAngle pair is
                    // stated on both sides and is not a gap. Only the original's stated
                    // orientation is a gap (owner 2026-11-13, W1).
                    if (!oo.empty()) connector_identity_gaps.push_back("orientation");
                    notes.push_back("orientation not established (original: " + said(oo) +
                                    ", substitute: " + said(so) +
                                    ") — confirm vertical / right-angle from the datasheets");
                }
            }
        }
        // ── pluggable vs fixed terminal block (CONAS familyTerminalBlock.pluggable) ──
        // A pluggable terminal-block plug is the loose half that mates onto a board header;
        // a fixed PCB terminal block is soldered to the board and takes the wire itself. One
        // is not a drop-in for the other: Molex's 395337424 Eurostyle plug took WAGO 739-124
        // fixed strips (Qarlos 2026-11-08). Tri-state, never defaulted:
        //   both stated, different -> reject (a plug is not a fixed block);
        //   both stated, same      -> pass;
        //   stated on one side     -> unverified with a note, capped like an unverified footprint;
        //   stated on neither      -> not compared (silent).
        const auto pluggable_of = [](const json& rec) -> std::optional<bool> {
            auto it = rec.find("pluggable");
            if (it == rec.end() || it->is_null()) return std::nullopt;
            if (!it->is_boolean())
                throw std::invalid_argument("cross_reference: connector 'pluggable' must be "
                                            "true, false or null");
            return it->get<bool>();
        };
        const auto op = pluggable_of(original), sp = pluggable_of(cand);
        if (op || sp) {
            const auto said = [](const std::optional<bool>& v) {
                return !v ? std::string("not stated")
                          : *v ? std::string("pluggable") : std::string("fixed");
            };
            if (op && sp && *op == *sp) {
                params.push_back({{"name", "pluggable"}, {"verdict", PASS}});
            } else if (op && sp) {
                params.push_back({{"name", "pluggable"}, {"verdict", FAIL}});
                notes.push_back("terminal block form differs: " + said(op) + " -> " + said(sp) +
                                " — a pluggable plug mates onto a header, a fixed block is "
                                "soldered to the board; not a drop-in");
                return reject("pluggable vs fixed terminal block (a different form factor)");
            } else {
                params.push_back({{"name", "pluggable"}, {"verdict", UNVERIFIED}});
                connector_pluggable_unverified = true;
                notes.push_back("pluggable vs fixed not established (original: " + said(op) +
                                ", substitute: " + said(sp) +
                                ") — confirm both are the same form (pluggable plug or fixed "
                                "PCB block) from the datasheets");
            }
        }
        // ── board-fit figures the catalogue states as numbers (Qarlos r40-42) ──
        // Each is a figure the assembly is built around, so a different one is a change in
        // either direction, not a better or worse rating. The rule for a field the catalogue
        // states (lead decision 2026-12-08, R1):
        //   both stated, the same -> pass;
        //   both stated, different -> WARN with a note naming both figures (not a primary
        //                             limit, so never a FAIL and never a reject);
        //   stated on one side    -> unverified with a note naming both sides, no cap;
        //   stated on neither     -> no row.
        // "The same" for a length (tail, stack height) is the datasheet-rounding rule of
        // ABT #3023 (R3, lead decision 2026-12-08): a difference of at most 0.5 % of the
        // original's figure is the same value. A count (levels) is the same stated number.
        //   tail_length_m (familyDetails.tailLength, ABT #3070): the solder tail must pass
        //     through the board and form its joint, and a long tail is chosen for a thick
        //     board, a spacer or a wrap post — 2.79 mm tails came back for a 20.57 mm one with
        //     nothing said.
        //   levels (familyDetails.levels, ABT #3101): a terminal block's wiring decks — a
        //     multi-level block puts its clamps in two or more tiers over one footprint, so the
        //     wiring and the space above the board change; Eurostyle Multi-Level blocks came
        //     back for a single-level one with nothing said.
        //   stack_height_m (familyDetails.stackHeight, ABT #3102): the mated board-to-board
        //     stack height sets the spacing between the two boards; substitutes came back for
        //     a 10 mm stack with nothing said about it.
        struct FitAxis {
            const char* key;
            const char* what;
            double to_unit;     // record unit -> printed unit
            const char* unit;   // printed unit ("" for a count)
            const char* why;    // what a different figure does to the assembly
            double same_frac;   // |s - o| <= same_frac * |o| is rounding; 0 = exact
        };
        constexpr double kFitRoundingFrac = 0.005;  // the #3023 rule (R3)
        static const FitAxis kFitAxes[] = {
            {"tail_length_m", "solder-tail length", 1e3, " mm",
             "a shorter tail may not pass through the board, a longer one stands further "
             "out under it; check the board thickness and the clearance below it",
             kFitRoundingFrac},
            {"levels", "number of wiring levels", 1.0, "",
             "a different number of clamp tiers changes the wiring and the height above the "
             "board; not a drop-in for a built harness",
             0.0},
            {"stack_height_m", "board-to-board stack height", 1e3, " mm",
             "the two boards sit at a different spacing; check the standoffs, the enclosure "
             "and the parts between the boards",
             kFitRoundingFrac},
        };
        const auto fig = [](double v, const FitAxis& a) {
            char b[64];
            std::snprintf(b, sizeof b, "%g", v * a.to_unit);
            return std::string(b) + a.unit;
        };
        // ── mated height with the counterpart (mating.matesWith[].matedHeight, ABT #3284) ──
        // How far apart the two boards sit once mated, one figure per counterpart series. Unlike
        // the figures above it is a primary fit axis (coordinator decision for #3284): the
        // boards, the standoffs and everything between them are built to it. Molex 5024306012
        // (1.0 mm) took other plugs as 'recommended' with nothing said. A side that states no
        // counterpart height but a familyDetails.stackHeight states the same quantity there.
        //   every height of the original is one of the substitute's -> pass;
        //   no height in common                                     -> FAIL with a note;
        //   some in common (which counterpart the design uses is not on record), or one side
        //   states none                                             -> unverified with a note.
        // "The same" is the 0.5 % rounding rule (R3). When this row is judged it replaces
        // stack_height_m: one quantity, one verdict. Two records that both state only a
        // stackHeight keep the #3102 rule.
        const auto mated_of = [](const json& rec) {
            std::vector<double> out;
            const auto it = rec.find("mated_heights_m");
            if (it == rec.end() || it->is_null()) return out;
            if (!it->is_array() || it->empty())
                throw std::invalid_argument("cross_reference: connector 'mated_heights_m' must be "
                                            "a non-empty array or null");
            for (const auto& h : *it) {
                if (!h.is_number() || !(h.get<double>() > 0))
                    throw std::invalid_argument("cross_reference: connector 'mated_heights_m' "
                                                "holds a value that is not a positive number");
                out.push_back(h.get<double>());
            }
            return out;
        };
        std::vector<double> o_mated = mated_of(original), s_mated = mated_of(cand);
        // An FFC/FPC connector joins a cable to ONE board: there is no board spacing (ABT #4039).
        // Its figure is its own height above the board, compared by the height rule (the
        // physical-fit block below); no board-to-board row or note.
        if (str(original, "family") == "fpcFfc") {
            o_mated.clear();
            s_mated.clear();
        }
        const bool mated_judged = !o_mated.empty() || !s_mated.empty();
        if (mated_judged) {
            if (const auto h = num(original, "stack_height_m"); h && o_mated.empty())
                o_mated.push_back(*h);
            if (const auto h = num(cand, "stack_height_m"); h && s_mated.empty())
                s_mated.push_back(*h);
            const auto listed = [](const std::vector<double>& hs) {
                std::string t;
                for (double h : hs) t += (t.empty() ? "" : " / ") + mm(h);
                return t.empty() ? std::string("not stated") : t + " mm";
            };
            size_t shared = 0;
            for (double o : o_mated)
                for (double s : s_mated)
                    if (std::fabs(s - o) <= kFitRoundingFrac * o) {
                        ++shared;
                        break;
                    }
            if (o_mated.empty() || s_mated.empty()) {
                params.push_back({{"name", "mated_height_m"}, {"verdict", UNVERIFIED}});
                notes.push_back("mated board-to-board height not established (original: " +
                                listed(o_mated) + ", substitute: " + listed(s_mated) +
                                ") — confirm the board spacing with the counterpart from the "
                                "datasheets");
            } else if (shared == 0) {
                params.push_back({{"name", "mated_height_m"}, {"verdict", FAIL}});
                demote();
                penalty += opt.gate_weight * kVerdictFailPenalty;
                notes.push_back("mated board-to-board height differs: " + listed(o_mated) +
                                " -> " + listed(s_mated) +
                                " — the two boards sit at a different spacing; not a drop-in "
                                "(standoffs, enclosure and the parts between the boards)");
            } else if (shared == o_mated.size()) {
                params.push_back({{"name", "mated_height_m"}, {"verdict", PASS}});
            } else {
                params.push_back({{"name", "mated_height_m"}, {"verdict", UNVERIFIED}});
                notes.push_back("mated board-to-board height depends on the counterpart "
                                "(original: " + listed(o_mated) + ", substitute: " +
                                listed(s_mated) +
                                ") — only some of the original's heights are the substitute's; "
                                "confirm the one the design uses");
            }
        }
        for (const FitAxis& a : kFitAxes) {
            if (mated_judged && std::string(a.key) == "stack_height_m") continue;
            const auto o = num(original, a.key), s = num(cand, a.key);
            if (!o && !s) continue;
            const bool same = o && s &&
                              (same_stated_value(*o, *s) ||
                               std::fabs(*s - *o) <= a.same_frac * std::fabs(*o));
            if (same) {
                params.push_back({{"name", a.key}, {"verdict", PASS}});
            } else if (o && s) {
                params.push_back({{"name", a.key}, {"verdict", WARN}});
                demote();
                penalty += opt.gate_weight * warn_penalty(std::nullopt);
                notes.push_back(std::string(a.what) + " differs: " + fig(*o, a) + " -> " +
                                fig(*s, a) + " — " + a.why);
            } else {
                params.push_back({{"name", a.key}, {"verdict", UNVERIFIED}});
                notes.push_back(std::string(a.what) + " not established (original: " +
                                (o ? fig(*o, a) : std::string("not stated")) +
                                ", substitute: " +
                                (s ? fig(*s, a) : std::string("not stated")) +
                                ") — confirm it from the datasheets");
            }
        }
        // ── the wire range (familyDetails.wireGaugeRange, ABT #3652) ──
        // The harness keeps its wires, and which size inside the original's range it uses is not
        // on record, so the substitute must take every wire the original takes: WAGO 2636-1355
        // (0.75-16 mm2) took Molex 399200305 (10-35 mm2), which cannot clamp the thin ones, with
        // nothing said. Areas are compared with areas and AWG numbers with AWG numbers, never
        // converted. One row, whatever the units:
        //   an end of the original's range outside the substitute's, in either unit -> WARN
        //     with a note naming both ranges (never a FAIL, as the figures above);
        //   both ends covered in one unit, and no unit short       -> pass;
        //   an end stated by one record only, or no common unit    -> unverified with a note,
        //                                                             no cap;
        //   stated by neither                                      -> no row.
        // An end neither record states (Phoenix states maxima only) is not compared. "Covered"
        // allows the 0.5 % rounding rule (R3) for an area; an AWG number is exact.
        {
            struct WireRange {
                std::optional<double> lo, hi;
                bool stated() const { return lo || hi; }
            };
            const auto wire_num = [](const json& rec, const char* k) -> std::optional<double> {
                const auto it = rec.find(k);  // not num(): AWG 0 (1/0) and below are sizes
                if (it == rec.end() || it->is_null()) return std::nullopt;
                if (!it->is_number())
                    throw std::invalid_argument(std::string("cross_reference: connector '") + k +
                                                "' must be a number or null");
                return it->get<double>();
            };
            const auto range_of = [&](const json& rec, const char* lo, const char* hi) {
                return WireRange{wire_num(rec, lo), wire_num(rec, hi)};
            };
            const WireRange o_area = range_of(original, "wire_area_min", "wire_area_max"),
                            s_area = range_of(cand, "wire_area_min", "wire_area_max"),
                            o_awg = range_of(original, "wire_awg_min", "wire_awg_max"),
                            s_awg = range_of(cand, "wire_awg_min", "wire_awg_max");
            enum class WireFit { NotCompared, EndUnstated, Covered, Short };
            const auto fit_of = [](const WireRange& o, const WireRange& s, double same_frac) {
                if (!o.stated() || !s.stated()) return WireFit::NotCompared;
                const auto same = [&](double a, double b) {
                    return same_stated_value(a, b) || std::fabs(a - b) <= same_frac * std::fabs(a);
                };
                if (o.lo && s.lo && *s.lo > *o.lo && !same(*o.lo, *s.lo)) return WireFit::Short;
                if (o.hi && s.hi && *s.hi < *o.hi && !same(*o.hi, *s.hi)) return WireFit::Short;
                if (o.lo.has_value() != s.lo.has_value() || o.hi.has_value() != s.hi.has_value())
                    return WireFit::EndUnstated;
                return WireFit::Covered;
            };
            const WireFit area = fit_of(o_area, s_area, kFitRoundingFrac),
                          awg = fit_of(o_awg, s_awg, 0.0);
            const auto said = [](const WireRange& a, const WireRange& g) {
                std::string t;
                const auto one = [&](const WireRange& r, double k, const char* pre,
                                     const char* post) {
                    if (!r.stated()) return;
                    const auto f = [&](double v) {
                        char b[48];
                        std::snprintf(b, sizeof b, "%g", v * k);
                        return std::string(b);
                    };
                    if (!t.empty()) t += " / ";
                    t += pre;
                    if (r.lo && r.hi) t += f(*r.lo) + " to " + f(*r.hi);
                    else if (r.hi) t += "up to " + f(*r.hi);
                    else t += "from " + f(*r.lo);
                    t += post;
                };
                one(a, 1e6, "", " mm2");
                one(g, 1.0, "AWG ", "");
                return t.empty() ? std::string("not stated") : t;
            };
            const std::string o_said = said(o_area, o_awg), s_said = said(s_area, s_awg);
            if (area == WireFit::Short || awg == WireFit::Short) {
                params.push_back({{"name", "wire_range"}, {"verdict", WARN}});
                demote();
                penalty += opt.gate_weight * warn_penalty(std::nullopt);
                notes.push_back("wire range does not cover the original's: " + o_said + " -> " +
                                s_said +
                                " — wires the original takes may not be held or may not fit; "
                                "check the wire size the design uses");
            } else if (area == WireFit::Covered || awg == WireFit::Covered) {
                params.push_back({{"name", "wire_range"}, {"verdict", PASS}});
            } else if (o_area.stated() || o_awg.stated() || s_area.stated() || s_awg.stated()) {
                params.push_back({{"name", "wire_range"}, {"verdict", UNVERIFIED}});
                notes.push_back("wire range not established (original: " + o_said +
                                ", substitute: " + s_said +
                                ") — confirm from the datasheets that the substitute takes the "
                                "wire size the design uses");
            }
            // A range the record states but no wire can have (reversed, or AWG 2178) was read as
            // unstated: say whose, so the 'not stated' above is not taken for a silent record.
            const auto unusable = [&](const json& rec, const char* k, const char* whose,
                                      const char* what) {
                const auto it = rec.find(k);
                if (it == rec.end() || it->is_null()) return;
                if (!it->is_boolean())
                    throw std::invalid_argument(std::string("cross_reference: connector '") + k +
                                                "' must be true, false or null");
                if (it->get<bool>())
                    notes.push_back(std::string("the ") + whose + "'s record states " + what +
                                    " wire range that is reversed or impossible; it is treated "
                                    "as not stated — confirm the wire range from the datasheet");
            };
            unusable(original, "wire_area_unusable", "original", "a cross-section");
            unusable(original, "wire_awg_unusable", "original", "an AWG");
            unusable(cand, "wire_area_unusable", "substitute", "a cross-section");
            unusable(cand, "wire_awg_unusable", "substitute", "an AWG");
        }
        // The dielectric withstanding (proof) voltage (dielectric_withstanding_V in kConnector;
        // ABT #3085). The table loop has graded it (a lower one WARNs, penalised there); this
        // names both figures, or, stated on one side only, both sides. Where the original states
        // only a rated working voltage and the substitute only a proof voltage below it, the
        // two records say exactly that, and the note says so — no verdict is drawn from it:
        // the two are different quantities (Molex WTB100PR7SY-16, 1000 V rated, against TE
        // 5-826632-0, 750 V proof).
        {
            std::string v;
            for (const auto& p : params)
                if (p.value("name", "") == "dielectric_withstanding_V") v = p.value("verdict", "");
            const auto o_d = num(original, "dielectric_withstanding_V"),
                       s_d = num(cand, "dielectric_withstanding_V");
            const auto volts = [](std::optional<double> x) {
                if (!x) return std::string("not stated");
                char b[48];
                std::snprintf(b, sizeof b, "%g V", *x);
                return std::string(b);
            };
            if (v == WARN && o_d && s_d) {
                notes.push_back("lower dielectric withstanding voltage: " + volts(s_d) +
                                " against the original's " + volts(o_d) +
                                " — check it against the insulation test the assembly must pass");
            } else if (v == UNVERIFIED && (o_d || s_d)) {
                notes.push_back("dielectric withstanding voltage not established (original: " +
                                volts(o_d) + ", substitute: " + volts(s_d) +
                                ") — confirm it from the datasheets");
                const auto o_rated = num(original, "rated_voltage_V");
                if (!o_d && s_d && o_rated && *s_d < *o_rated)
                    notes.push_back("the substitute's dielectric withstanding voltage, " +
                                    volts(s_d) + ", is below the original's rated working "
                                    "voltage, " + volts(o_rated) +
                                    " — confirm the substitute's working-voltage rating from "
                                    "its datasheet");
            }
        }
    }
    // ── resistor TCR and operating range: say it, and say what is unknown ──
    // TNPW0805680RDETA (25 ppm/K thin film) took ERJS06D6800V (100 ppm/K) with nothing said
    // (Qarlos 2026-11-08): the TCR verdict alone does not tell the engineer how far apart the
    // two are. And an operating range the original states but the substitute's record does
    // not is UNVERIFIED, with a note naming the end that went unchecked.
    // The same operating-range rule holds for a magnetic (Qarlos 2026-11-09, seed 20680025):
    // its PARAM_SPECS carry temp_min_C / temp_max_C with no warn band.
    // Operating range, TCR and diode Tj max are SECONDARY axes (owner, 2026-11-09): stated on
    // the original only, they are UNVERIFIED and noted but neither demote nor cap the grade
    // (they used to cap at minor_review; see the table at the grade site). A stated shortfall
    // is still a FAIL from the table loop.
    // An analog operating range (owner 2026-11-21, B7 / B11: every subtype) and a varistor's
    // (Qarlos r32/r33) take the same notes. A MOSFET's Tj max takes the diode's (ABT #2679).
    // IGBTs and BJTs grade tj_max in their tables too, and the Tj-max note below always named
    // them, but this block never admitted them, so their verdict came back with no word (found
    // during ABT #2679). Their tables carry no other row the notes here read.
    if (cat == "resistor" || cat == "magnetic" || cat == "chipBead" || cat == "diode" ||
        cat == "varistor" || cat == "analog" || cat == "mosfet" || cat == "igbt" ||
        cat == "bjt") {
        auto verdict_of = [&](const char* name) -> std::string {
            for (const auto& p : params)
                if (p.value("name", "") == name) return p.value("verdict", "");
            return "";
        };
        const std::string tv = verdict_of("tcr");
        const auto o_tcr = num(original, "tcr"), s_tcr = num(cand, "tcr");
        if (cat == "resistor" && (tv == WARN || tv == FAIL) && o_tcr && s_tcr) {
            char b[160];
            std::snprintf(b, sizeof b,
                          "TCR +/-%g ppm/K vs the original's +/-%g ppm/K (%.3gx worse)",
                          std::fabs(*s_tcr), std::fabs(*o_tcr),
                          std::fabs(*o_tcr) > 0 ? std::fabs(*s_tcr) / std::fabs(*o_tcr) : 0.0);
            notes.push_back(std::string(b) +
                            " — the resistance drifts that much more over temperature; verify "
                            "anywhere the value sets a ratio, a reference or a gain");
        }
        // A TCR the original states and the substitute's record does not is UNVERIFIED and
        // noted — the operating-range rule below (secondary: no demotion, no cap).
        // CRCW080530R0JNTA (200 ppm/K) took three YAGEO AC0805 parts, whose records state no
        // TCR, as drop_in with no note (Qarlos 2026-11-09, seed 22146231). When NEITHER record
        // states one, the gap is the same for every candidate and nothing is said.
        if (cat == "resistor" && tv == UNVERIFIED && o_tcr && !s_tcr) {
            char b[96];
            std::snprintf(b, sizeof b, "the original states a TCR of +/-%g ppm/K",
                          std::fabs(*o_tcr));
            notes.push_back(std::string(b) +
                            "; the substitute's record states none — its drift over temperature "
                            "is unknown; confirm it from the datasheet");
        }
        // A resistor's maximum working voltage (max_voltage_V in kResistor, the power-rating
        // band): a WARN / FAIL is already counted worse by the table loop; name both voltages,
        // because the verdict alone does not say how much headroom went. One the original
        // states and the substitute's record does not is UNVERIFIED and noted, no demotion and
        // no cap (Qarlos r10 seed 23612437, r8 seed 22565147).
        if (cat == "resistor") {
            const auto o_v = num(original, "max_voltage_V"), s_v = num(cand, "max_voltage_V");
            const std::string v = verdict_of("max_voltage_V");
            // On the working-voltage basis (resistor_working_voltage) the note says so, with
            // the voltages the verdict was taken on.
            auto basis = [&] {
                return "the working voltage, min(maximum voltage, sqrt(P x R)), is " +
                       volts(work_v.subst) + " V against the original's " +
                       volts(work_v.orig) + " V";
            };
            if ((v == WARN || v == FAIL) && o_v && s_v && work_v.applies && *s_v >= *o_v) {
                // The stated maximum voltages are not lower: the shortfall is the power-limited
                // sqrt(P x R) alone. Said so, rather than "lower maximum working voltage ...
                // 150 V against 150 V" (ABT #2807, RN73R2ATTE2431B50 against
                // RT0805BRB072K43L), with the powers it was taken from: both read off their
                // derating curves at the original's rating temperature, or else the nameplate
                // ratings, each at its own rating temperature.
                std::string from;
                if (work_v.at_temperature) {
                    char pb[200];
                    std::snprintf(pb, sizeof pb,
                                  ", from each part's derating curve at the original's %s degC "
                                  "rating temperature (the substitute carries %.3g W there, the "
                                  "original %.3g W)",
                                  degc(work_v.t_ref).c_str(), work_v.subst_p, work_v.orig_p);
                    from = pb;
                } else {
                    from = ", from the nameplate power ratings";
                    const auto o_t = num(original, "power_rating_temperature"),
                               s_t = num(cand, "power_rating_temperature");
                    if (o_t && s_t)
                        from += " (the substitute's power rated at " + degc(*s_t) +
                                " degC, the original's at " + degc(*o_t) + " degC)";
                }
                notes.push_back("lower power-limited working voltage: the maximum voltage is " +
                                volts(*s_v) + " V against the original's " + volts(*o_v) +
                                " V, not lower, but " + basis() + from +
                                " — the lower power rating is the limit; check the voltage the "
                                "resistor actually sees in the design");
            } else if ((v == WARN || v == FAIL) && o_v && s_v) {
                notes.push_back("lower maximum working voltage: the substitute is rated " +
                                volts(*s_v) + " V against the original's " + volts(*o_v) +
                                " V" + (work_v.applies ? "; " + basis() : std::string()) +
                                " — check the voltage the resistor actually sees in the "
                                "design");
            } else if (v == PASS && work_v.applies && o_v && s_v && *s_v < *o_v) {
                notes.push_back("maximum voltage stated as " + volts(*s_v) +
                                " V against the original's " + volts(*o_v) + " V, but at " +
                                "these resistances and power ratings " + basis() +
                                " — the power rating, not the stated voltage, is the limit");
            } else if (v == UNVERIFIED && o_v && !s_v) {
                notes.push_back("the original's maximum working voltage is " + volts(*o_v) +
                                " V; the substitute's record states none — confirm it from the "
                                "datasheet");
            } else if (v == UNVERIFIED && !o_v && s_v) {
                // The mirror (ABT #4166), as for the overload voltage below: noted, no cap.
                notes.push_back("the substitute's maximum working voltage is " + volts(*s_v) +
                                " V; the original's record states none — confirm from the "
                                "original's datasheet that it does not need more");
            }
            // The maximum overload voltage (max_overload_voltage_V in kResistor; ABT #3737,
            // Qarlos r48 #63), compared as stated beside the working voltage above. A WARN /
            // FAIL names both voltages; one side only is UNVERIFIED with a note naming the
            // side that states it. No demotion, no cap.
            const auto o_ov = num(original, "max_overload_voltage_V"),
                       s_ov = num(cand, "max_overload_voltage_V");
            const std::string vo = verdict_of("max_overload_voltage_V");
            if ((vo == WARN || vo == FAIL) && o_ov && s_ov) {
                notes.push_back("lower maximum overload voltage: the substitute is rated " +
                                volts(*s_ov) + " V against the original's " + volts(*o_ov) +
                                " V — check the surge / pulse voltage the resistor sees in the "
                                "design");
            } else if (vo == UNVERIFIED && o_ov && !s_ov) {
                notes.push_back("the original's maximum overload voltage is " + volts(*o_ov) +
                                " V; the substitute's record states none — confirm it from the "
                                "datasheet");
            } else if (vo == UNVERIFIED && !o_ov && s_ov) {
                notes.push_back("the substitute's maximum overload voltage is " + volts(*s_ov) +
                                " V; the original's record states none — confirm from the "
                                "original's datasheet that it does not need more");
            }
        }
        for (const char* k : {"temp_min_C", "temp_max_C"}) {
            if (verdict_of(k) == UNVERIFIED && num(original, k) && !num(cand, k)) {
                notes.push_back(std::string("the original states its operating range to ") +
                                degc(*num(original, k)) +
                                " degC; the substitute's record states no " +
                                (std::string(k) == "temp_min_C" ? "minimum" : "maximum") +
                                " operating temperature — confirm it from the datasheet");
            }
        }
        // A diode's maximum junction temperature (tj_max in kDiode, no band): a lower one is
        // already a FAIL counted worse by the table loop; name both temperatures, because the
        // verdict alone does not say how much thermal margin went. One the original states
        // and the substitute's record does not is UNVERIFIED and noted like the operating
        // range above, with no demotion and no cap (Qarlos 2026-11-09, seeds 20575296 /
        // 20889483; secondary since the owner's rule of the same day).
        // MOSFETs take the same rule (ABT #2679).
        if (cat == "diode" || cat == "igbt" || cat == "bjt" || cat == "mosfet") {
            const auto o_tj = num(original, "tj_max"), s_tj = num(cand, "tj_max");
            const std::string v = verdict_of("tj_max");
            if (v == FAIL && o_tj && s_tj) {
                notes.push_back("lower maximum junction temperature: the substitute is rated to " +
                                degc(*s_tj) + " degC against the original's " + degc(*o_tj) +
                                " degC — less thermal margin at the original's operating point; "
                                "re-check the junction temperature in the design");
            } else if (v == UNVERIFIED && o_tj && !s_tj) {
                notes.push_back("the original's maximum junction temperature is " +
                                degc(*o_tj) +
                                " degC; the substitute's record states none — confirm it from "
                                "the datasheet");
            }
        }
        // A diode's non-repetitive surge current I_FSM (surge_current in kDiode; owner
        // 2026-11-29, ABT #2609). A WARN / FAIL is already counted worse and penalised by the
        // table loop; name both currents and the size of the drop. One the original states and
        // the substitute's record does not is UNVERIFIED and noted, no demotion and no cap.
        if (cat == "diode") {
            const auto o_i = num(original, "surge_current"), s_i = num(cand, "surge_current");
            const std::string v = verdict_of("surge_current");
            if ((v == WARN || v == FAIL) && o_i && s_i) {
                const double ratio = *o_i / *s_i;
                char gap[48];
                if (ratio >= 2.0)
                    std::snprintf(gap, sizeof gap, "%.3gx lower", ratio);
                else
                    std::snprintf(gap, sizeof gap, "%s",
                                  signed_pct(100.0 * (*s_i / *o_i - 1.0)).c_str());
                char b[200];
                std::snprintf(b, sizeof b,
                              "non-repetitive surge current (IFSM) %g A against the original's "
                              "%g A (%s)",
                              *s_i, *o_i, gap);
                notes.push_back(std::string(b) +
                                " — less margin for power-up inrush, hot-plug into a bulk "
                                "capacitor and fault current; check them against the "
                                "substitute's rating");
            } else if (v == UNVERIFIED && o_i && !s_i) {
                char b[160];
                std::snprintf(b, sizeof b,
                              "the original's non-repetitive surge current (IFSM) is %g A; the "
                              "substitute's record states none",
                              *o_i);
                notes.push_back(std::string(b) + " — confirm it from the datasheet");
            }
        }
        // A diode's IEC 61000-4-2 ESD withstand ratings (esd_voltage_contact / esd_voltage_air
        // in kDiode; ABT #2855). A WARN / FAIL is already counted worse and penalised by the
        // table loop; name both ratings. One the original states and the substitute's record
        // does not is UNVERIFIED and noted, no demotion and no cap.
        if (cat == "diode") {
            for (const auto& [key, mode] :
                 {std::pair<const char*, const char*>{"esd_voltage_contact", "contact"},
                  std::pair<const char*, const char*>{"esd_voltage_air", "air"}}) {
                const auto o_e = num(original, key), s_e = num(cand, key);
                const std::string v = verdict_of(key);
                char b[200];
                if ((v == WARN || v == FAIL) && o_e && s_e) {
                    std::snprintf(b, sizeof b,
                                  "lower ESD withstand rating (IEC 61000-4-2 %s discharge): "
                                  "%g kV against the original's %g kV",
                                  mode, *s_e / 1e3, *o_e / 1e3);
                    notes.push_back(std::string(b) +
                                    " — check the ESD level the product must pass");
                } else if (v == UNVERIFIED && o_e && !s_e) {
                    std::snprintf(b, sizeof b,
                                  "the original is rated %g kV ESD (IEC 61000-4-2 %s "
                                  "discharge); the substitute's record states no %s rating",
                                  *o_e / 1e3, mode, mode);
                    notes.push_back(std::string(b) + " — confirm it from the datasheet");
                }
            }
        }
        // A MOSFET's continuous power-dissipation rating (power_dissipation in kMosfet; ABT
        // #2845). A WARN / FAIL is already counted worse and penalised by the table loop; name
        // both ratings and the size of the drop, because the verdict alone does not say how
        // much thermal capability went. One the original states and the substitute's record
        // does not is UNVERIFIED and noted, no demotion and no cap.
        // BJTs too (ABT #3294): 2SC5703 (a 2.9 x 2.8 mm SMD, no rating on record) was an
        // 'upgrade' for the 36 W BD437G with nothing said. A rating only the substitute's record
        // states is noted as well (rule R1), and a BJT whose original states one the substitute
        // does not is given no reassuring direction (bjt_power_unweighed, below).
        if (cat == "mosfet" || cat == "bjt") {
            const auto o_p = num(original, "power_dissipation"),
                       s_p = num(cand, "power_dissipation");
            const std::string v = verdict_of("power_dissipation");
            if ((v == WARN || v == FAIL) && o_p && s_p) {
                const double ratio = *o_p / *s_p;
                char gap[48];
                if (ratio >= 2.0)
                    std::snprintf(gap, sizeof gap, "%.3gx lower", ratio);
                else
                    std::snprintf(gap, sizeof gap, "%s",
                                  signed_pct(100.0 * (*s_p / *o_p - 1.0)).c_str());
                char b[200];
                std::snprintf(b, sizeof b,
                              "lower power dissipation rating: %g W against the original's %g W "
                              "(%s)",
                              *s_p, *o_p, gap);
                notes.push_back(std::string(b) +
                                " — re-verify the junction temperature and the heatsinking at "
                                "the original's operating point");
            } else if (bjt_power_basis_unverified) {
                // Both stated, not on one stated basis (ABT #3739).
                auto at = [](PowerBasis p) {
                    return p == PowerBasis::Unstated
                               ? std::string("basis not stated")
                               : "basis: " + std::string(power_basis_name(p));
                };
                char b[240];
                std::snprintf(b, sizeof b,
                              "power dissipation ratings not on a common stated basis: the "
                              "substitute's %g W (%s) against the original's %g W (%s)",
                              *s_p, at(s_power_basis).c_str(), *o_p, at(o_power_basis).c_str());
                notes.push_back(std::string(b) +
                                " — a rating with the case held at a temperature is far above one "
                                "in free air or on a board; confirm both from the datasheets");
            } else if (const std::string amb = cat == "mosfet" && v == UNVERIFIED &&
                                                       o_p.has_value() != s_p.has_value()
                                                   ? ambient_pd_text(o_p ? cand : original)
                                                   : std::string();
                       !amb.empty()) {
                // powerDissipation is case-referred and ambientRatings is not (SAS mosfet.json):
                // both are named, neither is compared (ABT #4046; BSL214N, 0.5 W at 25 degC
                // ambient, was said to state none).
                char b[200];
                std::snprintf(b, sizeof b,
                              "power dissipation not compared: the %s states a case-referred %g W, "
                              "the %s only an ambient-referred rating, ",
                              o_p ? "original" : "substitute", o_p ? *o_p : *s_p,
                              o_p ? "substitute" : "original");
                notes.push_back(b + amb +
                                " — not the same basis; confirm both at one basis from the "
                                "datasheets");
            } else if (v == UNVERIFIED && o_p && !s_p) {
                char b[160];
                std::snprintf(b, sizeof b,
                              "the original's power dissipation rating is %g W; the "
                              "substitute's record states none",
                              *o_p);
                notes.push_back(std::string(b) + " — confirm it from the datasheet");
            } else if (cat == "bjt" && v == UNVERIFIED && !o_p && s_p) {
                char b[160];
                std::snprintf(b, sizeof b,
                              "power dissipation rating stated by the substitute only (%g W); "
                              "the original's record states none",
                              *s_p);
                notes.push_back(std::string(b) + " — confirm it from the datasheet");
            }
        }
        // The total power of a dual BJT's package (package_power_dissipation in kBjt; ABT #3652,
        // rule R1 2026-12-08: PEMB13, 0.3 W, took MUN5133DW1T1G, 0.25 W, with no word). Named as
        // the ratings above; stated by one record only is UNVERIFIED and noted, no demotion and
        // no cap (the direction: bjt_power_unweighed); neither, no row.
        if (cat == "bjt") {
            const auto o_t = num(original, "package_power_dissipation"),
                       s_t = num(cand, "package_power_dissipation");
            const std::string v = verdict_of("package_power_dissipation");
            char b[240];
            if (v == WARN && o_t && s_t) {
                std::snprintf(b, sizeof b,
                              "lower package power dissipation rating (all transistors "
                              "conducting): %g W against the original's %g W (%s)",
                              *s_t, *o_t, signed_pct(100.0 * (*s_t / *o_t - 1.0)).c_str());
                notes.push_back(std::string(b) +
                                " — re-verify the junction temperature with every transistor "
                                "loaded");
            } else if (v == UNVERIFIED && o_t.has_value() != s_t.has_value()) {
                if (o_t)
                    std::snprintf(b, sizeof b,
                                  "the original's package power dissipation rating (all "
                                  "transistors conducting) is %g W; the substitute's record "
                                  "states none",
                                  *o_t);
                else
                    std::snprintf(b, sizeof b,
                                  "package power dissipation rating (all transistors conducting) "
                                  "stated by the substitute only (%g W); the original's record "
                                  "states none",
                                  *s_t);
                notes.push_back(std::string(b) + " — confirm it from the datasheets");
            }
        }
        // A BJT's collector-base voltage rating V_CBO (vcbo in kBjt; ABT #3093, rule R1
        // 2026-12-08). A WARN is already counted worse and penalised by the table loop; name
        // both ratings. One stated by one record only is UNVERIFIED and noted, naming the side
        // that states it; no demotion and no cap. Neither stated: no row, nothing said.
        if (cat == "bjt") {
            const auto o_v = num(original, "vcbo"), s_v = num(cand, "vcbo");
            const std::string v = verdict_of("vcbo");
            char b[240];
            if ((v == WARN || v == FAIL) && o_v && s_v) {
                std::snprintf(b, sizeof b,
                              "lower collector-base voltage rating (Vcbo): %g V against the "
                              "original's %g V",
                              *s_v, *o_v);
                notes.push_back(std::string(b) +
                                " — check the reverse collector-base voltage the circuit applies "
                                "(an inductive or emitter-open base drive) against it");
            } else if (v == UNVERIFIED && (o_v || s_v)) {
                if (o_v)
                    std::snprintf(b, sizeof b,
                                  "the original's collector-base voltage rating (Vcbo) is %g V; "
                                  "the substitute's record states none",
                                  *o_v);
                else
                    std::snprintf(b, sizeof b,
                                  "collector-base voltage rating (Vcbo) stated by the substitute "
                                  "only (%g V); the original's record states none",
                                  *s_v);
                notes.push_back(std::string(b) + " — confirm it from the datasheets");
            }
            // A pre-biased transistor's absolute maximum input voltages (input_voltage_max /
            // input_reverse_voltage_max in kBjt; ABT #4026, rule R1 2026-12-08: BCR553, 20 V, took
            // PDTB123ET, 12 V, with no word). As Vcbo above: a WARN is already counted worse and
            // penalised by the table loop, so only name both limits; one stated by one record
            // only is UNVERIFIED and noted, no demotion and no cap; neither, no row.
            for (const bool reverse : {false, true}) {
                const char* key = reverse ? "input_reverse_voltage_max" : "input_voltage_max";
                const char* what = reverse ? "maximum reverse input voltage"
                                           : "maximum input voltage";
                const auto o_i = num(original, key), s_i = num(cand, key);
                const std::string iv = verdict_of(key);
                char ib[240];
                if (iv == WARN && o_i && s_i) {
                    std::snprintf(ib, sizeof ib, "lower %s: %g V against the original's %g V",
                                  what, *s_i, *o_i);
                    notes.push_back(std::string(ib) +
                                    (reverse ? " — check the reverse voltage the drive can apply "
                                               "to the input against it"
                                             : " — check the highest level that drives the input "
                                               "against it"));
                } else if (iv == UNVERIFIED && o_i.has_value() != s_i.has_value()) {
                    if (o_i)
                        std::snprintf(ib, sizeof ib,
                                      "the original's %s is %g V; the substitute's record states "
                                      "none",
                                      what, *o_i);
                    else
                        std::snprintf(ib, sizeof ib,
                                      "%s stated by the substitute only (%g V); the original's "
                                      "record states none",
                                      what, *s_i);
                    notes.push_back(std::string(ib) + " — confirm it from the datasheets");
                }
            }
            // The stated maximum DC current gain (hfe_max in kBjt; ABT #3187, rule R1
            // 2026-12-08). A WARN is already counted worse and penalised by the table loop; name
            // both gain ranges. Stated by one record only: UNVERIFIED and noted, naming the side.
            // Both stated on different hFE bases: the hfe_basis note already says so.
            const auto o_h = num(original, "hfe_max"), s_h = num(cand, "hfe_max");
            const auto o_l = num(original, "hfe_min"), s_l = num(cand, "hfe_min");
            const std::string hv = verdict_of("hfe_max");
            auto range = [](std::optional<double> lo, double hi) {
                char r[64];
                if (lo)
                    std::snprintf(r, sizeof r, "%g-%g", *lo, hi);
                else
                    std::snprintf(r, sizeof r, "<= %g", hi);
                return std::string(r);
            };
            char hb[320];
            if (hv == WARN && o_h && s_h) {
                std::snprintf(hb, sizeof hb,
                              "higher maximum DC current gain: hFE %s against the original's %s "
                              "(a different gain group)",
                              range(s_l, *s_h).c_str(), range(o_l, *o_h).c_str());
                notes.push_back(std::string(hb) +
                                " — check any circuit that relies on the gain's upper bound "
                                "(bias point, base-current limiting, gain-set stages)");
            } else if (hv == WARN && o_h && s_l) {  // hfe_max_proven_higher (ABT #4028)
                std::snprintf(hb, sizeof hb,
                              "higher DC current gain group: hFE >= %g against the original's %s; "
                              "the substitute's record states no maximum, but its minimum is "
                              "already above the original's maximum",
                              *s_l, range(o_l, *o_h).c_str());
                notes.push_back(std::string(hb) +
                                " — check any circuit that relies on the gain's upper bound "
                                "(bias point, base-current limiting, gain-set stages)");
            } else if (hv == UNVERIFIED && (o_h.has_value() != s_h.has_value())) {
                if (o_h)
                    std::snprintf(hb, sizeof hb,
                                  "the original's maximum DC current gain is hFE %g; the "
                                  "substitute's record states no maximum",
                                  *o_h);
                else
                    std::snprintf(hb, sizeof hb,
                                  "maximum DC current gain stated by the substitute only (hFE "
                                  "%g); the original's record states none",
                                  *s_h);
                notes.push_back(std::string(hb) + " — confirm the gain group from the datasheets");
            }
            // The transition frequency fT stated by one record only (ABT #3188, rule R1
            // 2026-12-08): the row was UNVERIFIED with no word, so Nexperia PBSS4032NT (no fT on
            // record) came back for Diodes MMBTH10Q (fT 650 MHz, an RF transistor) with nothing
            // saying the frequency was never compared. Noted, naming the side that states it; no
            // demotion and no cap. Neither stated: no row, nothing said.
            const auto o_f = num(original, "transition_frequency"),
                       s_f = num(cand, "transition_frequency");
            if (verdict_of("transition_frequency") == UNVERIFIED &&
                o_f.has_value() != s_f.has_value()) {
                char fb[240];
                if (o_f)
                    std::snprintf(fb, sizeof fb,
                                  "the original's transition frequency (fT) is %g MHz; the "
                                  "substitute's record states none",
                                  *o_f / 1e6);
                else
                    std::snprintf(fb, sizeof fb,
                                  "transition frequency (fT) stated by the substitute only (%g "
                                  "MHz); the original's record states none",
                                  *s_f / 1e6);
                notes.push_back(std::string(fb) +
                                " — whether it switches or amplifies at the original's frequency "
                                "is unknown; confirm fT from the datasheets");
            }
        }
    }
    // A converter's signal-to-noise ratio (snr_db in kAnalog; ABT #2660). A WARN / FAIL is
    // already counted worse and penalised by the table loop; name both figures and the gap. Two
    // figures on different bases (snr_basis_unverified) are named with their frequencies; one
    // the original states and the substitute's record does not is UNVERIFIED and noted, with no
    // demotion and no cap.
    if (cat == "analog") {
        std::string v;
        for (const auto& p : params)
            if (p.value("name", "") == "snr_db") v = p.value("verdict", "");
        const auto o_snr = num(original, "snr_db"), s_snr = num(cand, "snr_db");
        auto at = [&](const json& p) {
            const auto f = num(p, "snr_frequency");
            if (!f) return std::string("at no stated input frequency");
            char b[48];
            std::snprintf(b, sizeof b, "at %g Hz", *f);
            return std::string(b);
        };
        char b[256];
        if (snr_basis_unverified) {
            std::snprintf(b, sizeof b,
                          "signal-to-noise ratio (SNR) stated on different bases: the original "
                          "%g dB %s, the substitute %g dB %s",
                          *o_snr, at(original).c_str(), *s_snr, at(cand).c_str());
            notes.push_back(std::string(b) +
                            " — not directly comparable; confirm the substitute's SNR at the "
                            "original's input frequency from its datasheet");
        } else if ((v == WARN || v == FAIL) && o_snr && s_snr) {
            std::snprintf(b, sizeof b,
                          "signal-to-noise ratio (SNR) %g dB against the original's %g dB "
                          "(%.3g dB lower)",
                          *s_snr, *o_snr, *o_snr - *s_snr);
            notes.push_back(std::string(b) +
                            " — a noisier conversion; check the design's noise and "
                            "dynamic-range budget against it");
        } else if (v == UNVERIFIED && o_snr && !s_snr) {
            std::snprintf(b, sizeof b,
                          "the original's signal-to-noise ratio (SNR) is %g dB; the substitute's "
                          "record states none",
                          *o_snr);
            notes.push_back(std::string(b) + " — confirm it from the datasheet");
        }
    }
    // A digital isolator's maximum data rate (data_rate in kAnalog; ABT #2933). A WARN / FAIL is
    // already counted worse and penalised by the table loop; name both figures. One the original
    // states and the substitute's record does not is UNVERIFIED and noted, with no demotion and
    // no cap.
    if (cat == "analog") {
        std::string v;
        for (const auto& p : params)
            if (p.value("name", "") == "data_rate") v = p.value("verdict", "");
        const auto o_r = num(original, "data_rate"), s_r = num(cand, "data_rate");
        char b[256];
        if ((v == WARN || v == FAIL) && o_r && s_r) {
            std::snprintf(b, sizeof b,
                          "lower maximum data rate: %g Mbit/s against the original's %g Mbit/s",
                          *s_r / 1e6, *o_r / 1e6);
            notes.push_back(std::string(b) +
                            " — check the signalling rate the link runs at against it");
        } else if (v == UNVERIFIED && o_r && !s_r) {
            std::snprintf(b, sizeof b,
                          "the original is specified to %g Mbit/s per channel; the substitute's "
                          "record states no maximum data rate",
                          *o_r / 1e6);
            notes.push_back(std::string(b) + " — confirm it from the datasheet");
        }
    }
    // An op-amp's rated output current (AAS electrical.outputCurrent, A; ABT #3731: THS4631, 95 mA,
    // and THS3061, 145 mA, came back 'upgrade' for the power current-feedback LT1210X with no word
    // on drive). Rule R1 (2026-12-08), as for CMTI: higher is better; a lower stated figure is a
    // WARN (demoted, the warn penalty, a regression) with a note naming both. One side unstated is
    // UNVERIFIED and noted; no cap. Only stated values are compared: none is assumed.
    if (cat == "analog") {
        const auto o_i = num(original, "output_current"), s_i = num(cand, "output_current");
        char b[256];
        if (o_i && s_i && *s_i < *o_i && !same_stated_value(*s_i, *o_i)) {
            params.push_back({{"name", "output_current"}, {"verdict", WARN}});
            demote();
            penalty += opt.gate_weight * kVerdictWarnPenalty;
            ++worse;
            std::snprintf(b, sizeof b,
                          "lower rated output current: %g mA against the original's %g mA",
                          *s_i * 1e3, *o_i * 1e3);
            notes.push_back(std::string(b) + " — check the load current the output must drive "
                                             "(peak, into the lowest load impedance) against it");
        } else if (o_i && s_i) {
            params.push_back({{"name", "output_current"}, {"verdict", PASS}});
            note_direction(Dir::Higher, o_i, s_i);
        } else if (o_i || s_i) {
            params.push_back({{"name", "output_current"}, {"verdict", UNVERIFIED}});
            std::snprintf(b, sizeof b,
                          o_i ? "the original's rated output current is %g mA; the substitute's "
                                "record states none"
                              : "the substitute's rated output current is %g mA; the original's "
                                "record states none",
                          (o_i ? *o_i : *s_i) * 1e3);
            notes.push_back(std::string(b) + " — confirm the drive current from the datasheet");
        }
    }
    // A switch / multiplexer's -3 dB on-path bandwidth (bandwidth in kAnalog; ABT #2977), the same
    // way: a WARN / FAIL names both figures, one the original states and the substitute's record
    // does not is UNVERIFIED and noted, with no demotion and no cap.
    if (cat == "analog") {
        std::string v;
        for (const auto& p : params)
            if (p.value("name", "") == "bandwidth") v = p.value("verdict", "");
        const auto o_bw = num(original, "bandwidth"), s_bw = num(cand, "bandwidth");
        char b[256];
        if ((v == WARN || v == FAIL) && o_bw && s_bw) {
            std::snprintf(b, sizeof b,
                          "lower -3 dB bandwidth: %g MHz against the original's %g MHz",
                          *s_bw / 1e6, *o_bw / 1e6);
            notes.push_back(std::string(b) +
                            " — check the signal frequencies the path carries against it");
        } else if (v == UNVERIFIED && o_bw && !s_bw) {
            std::snprintf(b, sizeof b,
                          "the original's -3 dB on-path bandwidth is %g MHz; the substitute's "
                          "record states none",
                          *o_bw / 1e6);
            notes.push_back(std::string(b) + " — confirm it from the datasheet");
        }
    }
    // A switch's / multiplexer's charge injection (ABT #2931: DG604E, -0.3 pC, took ADG5404F,
    // 680 pC, with no word). No rule grades it (no band has been set for it), so it is
    // DISCLOSED, never judged: stated by either record of a switch / multiplexer original, it
    // is an UNVERIFIED row outside kAnalog (no demotion, no penalty, no cap, and it does not
    // count toward the all-electricals-unverified cap), and a note names what each record
    // states. Compared as magnitudes in the note: the sign is the polarity of the charge.
    if (cat == "analog" &&
        (str(original, "subtype") == "analogSwitch" || str(original, "subtype") == "multiplexer")) {
        const auto o_q = num(original, "charge_injection"), s_q = num(cand, "charge_injection");
        if (o_q || s_q) {
            params.push_back({{"name", "charge_injection"}, {"verdict", UNVERIFIED}});
            char b[320];
            if (o_q && s_q) {
                const double ao = std::fabs(*o_q), as = std::fabs(*s_q);
                char ratio[64] = "";
                if (ao > 0.0)
                    std::snprintf(ratio, sizeof ratio,
                                  as / ao >= 1000.0 ? ", %.0fx the original's magnitude"
                                                    : ", %.3gx the original's magnitude",
                                  as / ao);
                std::snprintf(b, sizeof b,
                              "charge injection not graded (no rule is set for it): the original "
                              "states %g pC, the substitute %g pC%s",
                              *o_q * 1e12, *s_q * 1e12, ratio);
                notes.push_back(std::string(b) +
                                " — confirm the load (sample-and-hold, integrator, high-impedance "
                                "node) tolerates the substitute's");
            } else if (o_q) {
                std::snprintf(b, sizeof b,
                              "the original states a charge injection of %g pC; the substitute's "
                              "record states none",
                              *o_q * 1e12);
                notes.push_back(std::string(b) + " — not compared; confirm it from the datasheet");
            }
        }
    }
    // A digital isolator's default output state (ABT #2932: TD541S-41H5, default high, took
    // ISOW7741FDFMR, default low, with no word). Owner 2026-12-05: two different stated levels
    // are a WARN (demoted, the warn penalty) with a note naming both — the receiving side sees
    // the other level whenever side 1 is unpowered or its input open. A level stated by one
    // record only is an UNVERIFIED row and a note (no demotion, no penalty, no cap). The same
    // level on both records adds nothing.
    if (cat == "analog" && str(original, "subtype") == "digitalIsolator") {
        const std::string o_d = str(original, "default_output_state"),
                          s_d = str(cand, "default_output_state");
        if (!o_d.empty() && !s_d.empty() && o_d != s_d) {
            params.push_back({{"name", "default_output_state"}, {"verdict", WARN}});
            demote();
            penalty += opt.gate_weight * kVerdictWarnPenalty;
            notes.push_back("default output state differs: with its input side unpowered or open "
                            "the original's outputs go " + o_d + ", the substitute's " + s_d +
                            " — confirm the level the receiving side needs while side 1 is down");
        } else if (o_d.empty() != s_d.empty()) {
            params.push_back({{"name", "default_output_state"}, {"verdict", UNVERIFIED}});
            notes.push_back(!o_d.empty()
                                ? "with its input side unpowered or open the original's outputs "
                                  "go " + o_d + "; the substitute's record states no default "
                                  "output state — confirm it from the datasheet"
                                : "with its input side unpowered or open the substitute's outputs "
                                  "go " + s_d + "; the original's record states no default "
                                  "output state — confirm the level the design relies on");
        }
    }
    // The original's shutdown pins (ABT #2949: TLV2373, 1SHDN / 2SHDN, took MAX44242 with no
    // word that shutdown may be lost). Owner 2026-12-05: a FEATURE row (is_feature_row). A
    // substitute whose pinout has fewer shutdown pins loses the function: FAIL, demoted, the fail
    // penalty and a note, and the direction can never read 'upgrade' or 'equivalent' (ABT #2803).
    // As many or more: PASS. A substitute that states no pinout: UNVERIFIED and a note (no
    // demotion, no penalty, no cap) — whether it has the pins is unknown, not lost. An
    // amplifier's enable pins are in the count (ABT #3287; Views.cpp).
    if (cat == "analog") {
        const auto o_n = num(original, "shutdown_pins"), s_n = num(cand, "shutdown_pins");
        if (o_n && *o_n > 0) {
            char b[160];
            std::snprintf(b, sizeof b, "the original's pinout has %g shutdown pin%s; ", *o_n,
                          *o_n == 1.0 ? "" : "s");
            if (!s_n) {
                params.push_back({{"name", "shutdown_pins"}, {"verdict", UNVERIFIED}});
                notes.push_back(std::string(b) +
                                "the substitute's record states no pinout, so whether it has "
                                "them is unknown — confirm it from the datasheet if the design "
                                "uses shutdown (an amplifier's enable pin counts as one)");
            } else if (*s_n < *o_n) {
                params.push_back({{"name", "shutdown_pins"}, {"verdict", FAIL}});
                demote();
                penalty += opt.gate_weight * kVerdictFailPenalty;
                char c[96];
                std::snprintf(c, sizeof c, "the substitute's has %g", *s_n);
                notes.push_back(std::string(b) + c +
                                " — the shutdown function is lost; not a substitute where the "
                                "design drives shutdown (an amplifier's enable pin counts as "
                                "one)");
            } else {
                params.push_back({{"name", "shutdown_pins"}, {"verdict", PASS}});
            }
        }
    }
    // A comparator of another speed class (ABT #2874; comparator_speed_class_differs): the delay
    // row passes, the direction does not count it, and the note says why it matters. Note only:
    // no demotion, no cap.
    if (comparator_speed_class_differs) {
        const double o_d = *num(original, "propagation_delay"),
                     s_d = *num(cand, "propagation_delay");
        char b[256];
        std::snprintf(b, sizeof b,
                      "much faster comparator: %g ns propagation delay against the original's %g "
                      "ns (%.3gx)",
                      s_d * 1e9, o_d * 1e9, o_d / s_d);
        notes.push_back(std::string(b) +
                        " — a different speed class, not counted as better: confirm its supply, "
                        "output levels and input range, and that the layout and hysteresis keep "
                        "it from oscillating on slow or noisy inputs");
    }
    // The digital interface (ABT #3145: AD7933, parallel, took the serial ADS7863A, and MAX1204,
    // serial, took the I2C TLA2528, with no word; ABT #3304: ADS1203, a bare delta-sigma
    // modulator, offered as a 16-bit ADC). Each record states a set of the interfaces its part
    // offers, the schema's enum; every analog subtype that states one:
    //   * none of the original's is offered by the substitute: FAIL, demoted, the fail penalty,
    //     a regression, the grade capped at major_review (digital_interface_differs). A
    //     modulator's bitstream (kModulatorBitstreamMask) against a host interface is a
    //     different class of part, and the note says so;
    //   * the substitute offers all of the original's: PASS;
    //   * some of them only: which one the design uses is not known, UNVERIFIED and noted;
    //   * stated by one record only: UNVERIFIED and noted; no cap, except
    //   * a substitute stating nothing but a modulator's bitstream against an original that states
    //     no interface (decision 2026-12-25, ABT #3304: AD7701 took ADS1203 and ADS1202 as
    //     drop_in): still UNVERIFIED and noted, but demoted, capped at major_review, and the
    //     direction 'unknown' if it read 'upgrade' / 'equivalent' (modulator_unproven).
    // Neither: no row. No interface is ever read from a pin name or a part number.
    if (cat == "analog") {
        auto interfaces = [](const json& j) -> uint32_t {
            const auto it = j.find("digital_interface");
            if (it == j.end() || it->is_null()) return 0;
            uint32_t set = 0;
            if (it->is_array())
                for (const json& s : *it) {
                    const auto i = s.is_string() ? digital_interface_from(s.get<std::string>())
                                                 : std::nullopt;
                    if (!i) {
                        set = 0;
                        break;
                    }
                    set |= digital_interface_bit(*i);
                }
            if (set == 0)
                throw std::invalid_argument("cross_reference: '" + str(j, "mpn") +
                                            "' digital_interface " + it->dump() +
                                            " is not a non-empty list of AAS digital interfaces "
                                            "or null");
            return set;
        };
        auto names = [](uint32_t set) {
            std::string out;
            for (uint32_t i = 0; i < kDigitalInterfaceCount; ++i)
                if (set & digital_interface_bit(static_cast<DigitalInterface>(i)))
                    out += (out.empty() ? "" : " / ") +
                           std::string(digital_interface_name(static_cast<DigitalInterface>(i)));
            return out;
        };
        const uint32_t o_i = interfaces(original), s_i = interfaces(cand);
        const auto bare_modulator = [](uint32_t set) {
            return set != 0 && (set & ~kModulatorBitstreamMask) == 0;
        };
        if (o_i && s_i && (o_i & s_i) == 0) {
            params.push_back({{"name", "digital_interface"}, {"verdict", FAIL}});
            demote();
            penalty += opt.gate_weight * kVerdictFailPenalty;
            ++worse;
            digital_interface_differs = true;
            std::string note = "digital interface differs: the original's is " + names(o_i) +
                               ", the substitute's " + names(s_i);
            if (bare_modulator(o_i) != bare_modulator(s_i))
                note += std::string(" — the ") + (bare_modulator(s_i) ? "substitute" : "original") +
                        " outputs a delta-sigma modulator's bitstream, which needs a decimation "
                        "filter outside the part to become samples: a different class of part";
            else
                note += " — the host's connection and its driver must change";
            notes.push_back(note);
        } else if (o_i && s_i && (o_i & ~s_i) == 0) {
            params.push_back({{"name", "digital_interface"}, {"verdict", PASS}});
        } else if (o_i && s_i) {
            params.push_back({{"name", "digital_interface"}, {"verdict", UNVERIFIED}});
            notes.push_back("the original offers " + names(o_i) + ", the substitute only " +
                            names(s_i) + " — not a substitute where the design uses the "
                                         "original's " + names(o_i & ~s_i));
        } else if (o_i || s_i) {
            params.push_back({{"name", "digital_interface"}, {"verdict", UNVERIFIED}});
            notes.push_back(std::string("digital interface stated by one record only: the ") +
                            (o_i ? "original's" : "substitute's") + " is " + names(o_i | s_i) +
                            (bare_modulator(o_i | s_i)
                                 ? " (a delta-sigma modulator's bitstream, which needs a "
                                   "decimation filter outside the part)"
                                 : "") +
                            "; the " + (o_i ? "substitute's" : "original's") +
                            " record states none — confirm it from the datasheet");
            if (!o_i && bare_modulator(s_i)) {
                demote();
                modulator_unproven = true;
            }
        }
    }
    // The sample rate and the CMRR stated by one record only (ABT #4067: ADC3581, 10 MS/s, took
    // ADE9153B, no sample rate, and INA106, 86 dB, took LT6376, no CMRR, with no word on it). Rule
    // R1 (2026-12-08): the table's row is UNVERIFIED already; the note says which record states
    // it and the figure. Every subtype, a difference amplifier's CMRR included. No demotion, no
    // cap: whether CMRR (or bandwidth) is a primary axis of a difference amplifier is undecided.
    if (cat == "analog") {
        const auto one_sided = [&](const char* key, const char* what, auto print) {
            const auto o_v = num(original, key), s_v = num(cand, key);
            if (o_v.has_value() == s_v.has_value()) return;
            notes.push_back(std::string(o_v ? "the original's " : "the substitute's ") + what +
                            " is " + print(o_v ? *o_v : *s_v) + "; the " +
                            (o_v ? "substitute's" : "original's") +
                            " record states none — confirm it from the datasheet");
        };
        one_sided("sample_rate", "sample rate", [](double v) {
            char b[48];
            if (v >= 1e6) std::snprintf(b, sizeof b, "%g MS/s", v / 1e6);
            else if (v >= 1e3) std::snprintf(b, sizeof b, "%g kS/s", v / 1e3);
            else std::snprintf(b, sizeof b, "%g S/s", v);
            return std::string(b);
        });
        one_sided("cmrr_db", "common-mode rejection ratio (CMRR)", [](double v) {
            char b[48];
            std::snprintf(b, sizeof b, "%g dB", v);
            return std::string(b);
        });
    }
    // A converter's spurious-free dynamic range (ABT #3146: ADS42JB46, 100 dB, took AD9652, 94 dB,
    // with no word; the field was not extracted). Decided rule R1 (2026-12-08): a stated field is
    // compared in its natural direction, higher is better. Any lower figure is a WARN (demoted,
    // the warn penalty, a regression) with a note naming both — SFDR is not a limit the family
    // treats as FAIL. Two figures on different input-frequency bases (the measurementFrequency
    // the SNR shares) are UNVERIFIED and named; one side unstated is UNVERIFIED and noted. No cap.
    if (cat == "analog") {
        const auto o_v = num(original, "sfdr_db"), s_v = num(cand, "sfdr_db");
        char b[256];
        if (o_v && s_v && basis_differs("sfdr_db", "snr_frequency")) {
            params.push_back({{"name", "sfdr_db"}, {"verdict", UNVERIFIED}});
            std::snprintf(b, sizeof b,
                          "spurious-free dynamic range (SFDR) stated on different input-frequency "
                          "bases: the original %g dB, the substitute %g dB",
                          *o_v, *s_v);
            notes.push_back(std::string(b) + " — not directly comparable; confirm the "
                                             "substitute's SFDR at the original's input "
                                             "frequency from its datasheet");
        } else if (o_v && s_v && *s_v < *o_v && !same_stated_value(*s_v, *o_v)) {
            params.push_back({{"name", "sfdr_db"}, {"verdict", WARN}});
            demote();
            penalty += opt.gate_weight * kVerdictWarnPenalty;
            ++worse;
            std::snprintf(b, sizeof b,
                          "spurious-free dynamic range (SFDR) %g dB against the original's %g dB "
                          "(%.3g dB lower)",
                          *s_v, *o_v, *o_v - *s_v);
            notes.push_back(std::string(b) + " — larger spurs in the converted spectrum; check "
                                             "the design's spur budget against it");
        } else if (o_v && s_v) {
            params.push_back({{"name", "sfdr_db"}, {"verdict", PASS}});
            note_direction(Dir::Higher, o_v, s_v);
        } else if (o_v || s_v) {
            params.push_back({{"name", "sfdr_db"}, {"verdict", UNVERIFIED}});
            std::snprintf(b, sizeof b,
                          o_v ? "the original's spurious-free dynamic range (SFDR) is %g dB; the "
                                "substitute's record states none"
                              : "the substitute's spurious-free dynamic range (SFDR) is %g dB; the "
                                "original's record states none",
                          o_v ? *o_v : *s_v);
            notes.push_back(std::string(b) + " — confirm it from the datasheet");
        }
    }
    // A converter's integral nonlinearity (ABT #4065: AD7273, 0.5 LSB, took MAX11117, 1 LSB at the
    // same 10 bits, as 'recommended' / 'upgrade' with no word). Rule R1 (2026-12-08): lower is
    // better; a higher figure is a WARN (demoted, the warn penalty, a regression) with a note
    // naming both. An LSB is full scale / 2^resolution, so the two are compared as a fraction of
    // full scale: 4 LSB at 16 bits is a straighter converter than 1 LSB at 12. One side unstated,
    // or an INL whose record states no resolution, is UNVERIFIED and noted; no cap. ADC and DAC
    // originals, the two subtypes AAS defines it for, in the same unit.
    if (cat == "analog" &&
        (str(original, "subtype") == "adc" || str(original, "subtype") == "dac")) {
        const auto o_l = num(original, "integral_nonlinearity"),
                   s_l = num(cand, "integral_nonlinearity");
        const auto o_n = num(original, "resolution"), s_n = num(cand, "resolution");
        char b[320];
        if (o_l && s_l && o_n && s_n) {
            const double o_f = *o_l / std::pow(2.0, *o_n);
            const double s_f = *s_l / std::pow(2.0, *s_n);
            if (s_f > o_f && !same_stated_value(s_f, o_f)) {
                params.push_back({{"name", "integral_nonlinearity"}, {"verdict", WARN}});
                demote();
                penalty += opt.gate_weight * kVerdictWarnPenalty;
                ++worse;
                std::snprintf(b, sizeof b,
                              "higher integral nonlinearity (INL): %g LSB at %g bits (%.3g ppm of "
                              "full scale) against the original's %g LSB at %g bits (%.3g ppm)",
                              *s_l, *s_n, s_f * 1e6, *o_l, *o_n, o_f * 1e6);
                notes.push_back(std::string(b) + " — check the design's linearity budget "
                                                 "against it");
            } else {
                params.push_back({{"name", "integral_nonlinearity"}, {"verdict", PASS}});
                note_direction(Dir::Lower, o_f, s_f);
            }
        } else if (o_l && s_l) {
            params.push_back({{"name", "integral_nonlinearity"}, {"verdict", UNVERIFIED}});
            std::snprintf(b, sizeof b,
                          "integral nonlinearity (INL) %g LSB against the original's %g LSB, but "
                          "not both records state the resolution that sizes an LSB",
                          *s_l, *o_l);
            notes.push_back(std::string(b) + " — not comparable; confirm both from the "
                                             "datasheets");
        } else if (o_l || s_l) {
            params.push_back({{"name", "integral_nonlinearity"}, {"verdict", UNVERIFIED}});
            std::snprintf(b, sizeof b,
                          o_l ? "the original's integral nonlinearity (INL) is %g LSB; the "
                                "substitute's record states none"
                              : "the substitute's integral nonlinearity (INL) is %g LSB; the "
                                "original's record states none",
                          o_l ? *o_l : *s_l);
            notes.push_back(std::string(b) + " — confirm it from the datasheet");
        }
    }
    // A digital isolator's output enable (ABT #3170: SI86SM42EC-AS1, output enable, took
    // ISOW7842DWE, none, with no word). Rule R1: a lost output enable is the worse value — a WARN
    // (demoted, the warn penalty, a regression) with a note; the design may drive the outputs to
    // high impedance. A substitute that adds one loses nothing: PASS. One side unstated is
    // UNVERIFIED and noted; no cap.
    if (cat == "analog" && str(original, "subtype") == "digitalIsolator") {
        const std::string o_e = str(original, "output_enable"), s_e = str(cand, "output_enable");
        if (o_e == "yes" && s_e == "no") {
            params.push_back({{"name", "output_enable"}, {"verdict", WARN}});
            demote();
            penalty += opt.gate_weight * kVerdictWarnPenalty;
            ++worse;
            notes.push_back("the original has output-enable pins (outputs to high impedance); the "
                            "substitute states none — the enable function is lost; not a "
                            "substitute where the design drives output enable");
        } else if (!o_e.empty() && !s_e.empty()) {
            params.push_back({{"name", "output_enable"}, {"verdict", PASS}});
        } else if (o_e.empty() != s_e.empty()) {
            params.push_back({{"name", "output_enable"}, {"verdict", UNVERIFIED}});
            const std::string has = (o_e.empty() ? s_e : o_e) == "yes" ? "has" : "has no";
            notes.push_back(!o_e.empty()
                                ? "the original " + has + " output enable; the substitute's "
                                  "record does not state whether it has one — confirm it from "
                                  "the datasheet"
                                : "the substitute " + has + " output enable; the original's "
                                  "record does not state whether it has one — confirm the "
                                  "enable pins match from both datasheets");
        }
    }
    // A digital isolator's integrated isolated DC-DC (ABT #3169: ISOW7742QDFMRQ1, with isolated
    // power, offered for SI86SM42EC-AS1 with no word). AAS digitalIsolator states the block when
    // the part has one and has no way to state "none", so a record without it says nothing
    // either way: the block on one side only is UNVERIFIED with a note naming what the stated
    // side delivers (rule R1, one side unstated; no cap — R4: the note claims nothing the
    // records do not state). Both stating it: the output current is compared, higher is better,
    // a lower one a WARN (R1) with a note naming both.
    if (cat == "analog" && str(original, "subtype") == "digitalIsolator") {
        const auto o_i = num(original, "isolated_power_current"),
                   s_i = num(cand, "isolated_power_current");
        auto has_block = [&](const json& p) {
            return num(p, "isolated_power_current") || num(p, "isolated_power_vout_min") ||
                   num(p, "isolated_power_vout_max");
        };
        auto block = [&](const json& p) {
            const auto lo = num(p, "isolated_power_vout_min"), hi = num(p, "isolated_power_vout_max"),
                       i = num(p, "isolated_power_current");
            char b[160];
            std::string out;
            if (lo && hi && std::fabs(*lo - *hi) > 1e-9) std::snprintf(b, sizeof b, "%g-%g V", *lo, *hi);
            else if (lo || hi) std::snprintf(b, sizeof b, "%g V", lo ? *lo : *hi);
            else std::snprintf(b, sizeof b, "output voltage not stated");
            out = b;
            if (i) {
                std::snprintf(b, sizeof b, ", up to %g mA", *i * 1000.0);
                out += b;
            }
            return out;
        };
        const bool o_b = has_block(original), s_b = has_block(cand);
        if (o_b && s_b && o_i && s_i && *s_i < *o_i && !same_stated_value(*s_i, *o_i)) {
            params.push_back({{"name", "integrated_isolated_power"}, {"verdict", WARN}});
            demote();
            penalty += opt.gate_weight * kVerdictWarnPenalty;
            ++worse;
            char b[200];
            std::snprintf(b, sizeof b,
                          "less integrated isolated power: the substitute's DC-DC delivers up to "
                          "%g mA against the original's %g mA",
                          *s_i * 1000.0, *o_i * 1000.0);
            notes.push_back(std::string(b) + " — check the isolated side's load against it");
        } else if (o_b && s_b) {
            params.push_back({{"name", "integrated_isolated_power"}, {"verdict",
                                                                       o_i && s_i ? PASS
                                                                                  : UNVERIFIED}});
            if (!(o_i && s_i))
                notes.push_back("both integrate an isolated DC-DC (original: " + block(original) +
                                "; substitute: " + block(cand) +
                                ") but the output currents cannot be compared — confirm the "
                                "isolated side's load from the datasheets");
        } else if (o_b != s_b) {
            params.push_back({{"name", "integrated_isolated_power"}, {"verdict", UNVERIFIED}});
            notes.push_back(
                s_b ? "the substitute integrates an isolated DC-DC supply (" + block(cand) +
                          "); the original's record states none — if the original is a "
                          "signal-only isolator this is a different device with its own power "
                          "pins and layout; confirm from both datasheets"
                    : "the original integrates an isolated DC-DC supply (" + block(original) +
                          "); the substitute's record states none — confirm from its datasheet "
                          "that it powers the isolated side, or the design needs its own "
                          "isolated supply");
        }
    }
    // A digital isolator's common-mode transient immunity (ABT #3171: SI86SM42EC-AS1, 100 kV/us,
    // took ISOW7742QDFMRQ1, 85 kV/us, with no word). Rule R1: higher is better; a lower figure is a
    // WARN (demoted, the warn penalty, a regression) with a note naming both — not a limit the
    // family treats as FAIL. One side unstated is UNVERIFIED and noted; no cap.
    if (cat == "analog" && str(original, "subtype") == "digitalIsolator") {
        const auto o_c = num(original, "cmti"), s_c = num(cand, "cmti");
        char b[256];
        if (o_c && s_c && *s_c < *o_c && !same_stated_value(*s_c, *o_c)) {
            params.push_back({{"name", "cmti"}, {"verdict", WARN}});
            demote();
            penalty += opt.gate_weight * kVerdictWarnPenalty;
            ++worse;
            std::snprintf(b, sizeof b,
                          "lower common-mode transient immunity (CMTI): %g kV/us against the "
                          "original's %g kV/us",
                          *s_c / 1e9, *o_c / 1e9);
            notes.push_back(std::string(b) + " — check the fastest common-mode edge across the "
                                             "barrier (switching node dv/dt) against it");
        } else if (o_c && s_c) {
            params.push_back({{"name", "cmti"}, {"verdict", PASS}});
            note_direction(Dir::Higher, o_c, s_c);
        } else if (o_c || s_c) {
            params.push_back({{"name", "cmti"}, {"verdict", UNVERIFIED}});
            std::snprintf(b, sizeof b,
                          o_c ? "the original's common-mode transient immunity (CMTI) is %g "
                                "kV/us; the substitute's record states none"
                              : "the substitute's common-mode transient immunity (CMTI) is %g "
                                "kV/us; the original's record states none",
                          (o_c ? *o_c : *s_c) / 1e9);
            notes.push_back(std::string(b) + " — confirm it from the datasheet");
        }
    }
    // A digital isolator's surge isolation voltage, creepage and clearance (ABT #3652: ADUM6424A,
    // 8000 V and 8.3 mm, took ISOW7844DWE, 6250 V and 8 mm, with no word). Rule R1: higher is
    // better; a lower figure is a WARN (demoted, the warn penalty, a regression) with a note
    // naming both — the withstand voltage above is the FAIL of the barrier. One side unstated is
    // UNVERIFIED and noted; no cap. Isolator originals only, as for the CMTI and the withstand
    // voltage.
    if (cat == "analog" && str(original, "subtype") == "digitalIsolator") {
        struct BarrierAxis {
            const char *key, *what, *unit;
            double scale;
            const char* check;
        };
        for (const BarrierAxis& a :
             {BarrierAxis{"surge_isolation_voltage", "surge isolation voltage", "V", 1.0,
                          "check the surge the barrier must survive (the design's overvoltage "
                          "category and safety standard) against it"},
              BarrierAxis{"creepage_m", "creepage distance", "mm", 1e3,
                          "check the creepage the design's working voltage, pollution degree and "
                          "safety standard require against it"},
              BarrierAxis{"clearance_m", "clearance distance", "mm", 1e3,
                          "check the clearance the design's overvoltage category, altitude and "
                          "safety standard require against it"}}) {
            const auto o_v = num(original, a.key), s_v = num(cand, a.key);
            char b[256];
            if (o_v && s_v && *s_v < *o_v && !same_stated_value(*s_v, *o_v)) {
                params.push_back({{"name", a.key}, {"verdict", WARN}});
                demote();
                penalty += opt.gate_weight * kVerdictWarnPenalty;
                ++worse;
                std::snprintf(b, sizeof b, "lower %s: %g %s against the original's %g %s", a.what,
                              *s_v * a.scale, a.unit, *o_v * a.scale, a.unit);
                notes.push_back(std::string(b) + " — " + a.check);
            } else if (o_v && s_v) {
                params.push_back({{"name", a.key}, {"verdict", PASS}});
                note_direction(Dir::Higher, o_v, s_v);
            } else if (o_v || s_v) {
                params.push_back({{"name", a.key}, {"verdict", UNVERIFIED}});
                std::snprintf(b, sizeof b, "the %s %s is %g %s; the %s record states none",
                              o_v ? "original's" : "substitute's", a.what,
                              (o_v ? *o_v : *s_v) * a.scale, a.unit,
                              o_v ? "substitute's" : "original's");
                notes.push_back(std::string(b) + " — confirm it from the datasheet");
            }
        }
    }
    // The insulation class (Alf 2026-12-24, ABT #4064: ISOW7741DFMR, reinforced, took ISOW7741BDFMR,
    // basic, as a drop-in with no word). A safety certification level, on every analog subtype
    // that states one:
    //   * both state a class and the substitute's is lower (functional < basic < supplementary <
    //     double = reinforced): FAIL, demoted, the fail penalty, a note naming both, and the grade
    //     capped at major_review (isolation_class_lower);
    //   * stated by one record only: UNVERIFIED with a note, demoted, capped at minor_review, the
    //     direction 'unknown' if it read 'upgrade' / 'equivalent' (isolation_class_one_sided);
    //   * the same protection or higher: PASS; neither: no row. No class is ever assumed.
    if (cat == "analog") {
        auto cls = [](const json& j) -> IsolationClass {
            const auto it = j.find("isolation_class");
            if (it == j.end() || it->is_null()) return IsolationClass::Unstated;
            const auto c = it->is_string() ? isolation_class_from(it->get<std::string>())
                                           : std::nullopt;
            if (!c)
                throw std::invalid_argument("cross_reference: '" + str(j, "mpn") +
                                            "' isolation_class " + it->dump() +
                                            " is not functional / basic / supplementary / double "
                                            "/ reinforced or null");
            return *c;
        };
        const IsolationClass o_c = cls(original), s_c = cls(cand);
        const bool o_st = o_c != IsolationClass::Unstated, s_st = s_c != IsolationClass::Unstated;
        if (o_st && s_st) {
            const int o_l = isolation_class_level(o_c), s_l = isolation_class_level(s_c);
            if (s_l < o_l) {
                params.push_back({{"name", "isolation_class"}, {"verdict", FAIL}});
                demote();
                penalty += opt.gate_weight * kVerdictFailPenalty;
                ++worse;
                isolation_class_lower = true;
                notes.push_back(std::string("lower insulation class: the original's barrier is "
                                            "certified as ") +
                                isolation_class_name(o_c) + " insulation, the substitute's as " +
                                isolation_class_name(s_c) +
                                " — not a substitute where the design relies on the original's "
                                "class for safety");
            } else {
                params.push_back({{"name", "isolation_class"}, {"verdict", PASS}});
                if (s_l > o_l) ++better;
            }
        } else if (o_st || s_st) {
            params.push_back({{"name", "isolation_class"}, {"verdict", UNVERIFIED}});
            demote();
            isolation_class_one_sided = true;
            notes.push_back(std::string("insulation class stated by one record only: the ") +
                            (o_st ? "original's" : "substitute's") + " barrier is certified as " +
                            isolation_class_name(o_st ? o_c : s_c) + " insulation; the " +
                            (o_st ? "substitute's" : "original's") +
                            " record states no class — confirm it from the datasheet before "
                            "relying on the barrier for safety");
        }
    }
    // A spread-spectrum clock (ABT #4143: ASSVP-14.7456MHZ-R-C16, +/-2 %, 20,000 ppm, came back
    // first for EC2600ETTS-14.7456M TR, a fixed-frequency +/-100 ppm part, with no word on it).
    // Decision 2026-12-25; TDAS states spreadSpectrum on spread-spectrum parts only, so an
    // original without it is a fixed-frequency one:
    //   * the substitute's modulation reaches outside the band the original's covers (none, for an
    //     original that states none; [-b, 0] for downSpread, [-b, +b] for centerSpread): FAIL,
    //     demoted, a note giving the spread, at best major_review (spread_spectrum_wider);
    //   * both spread, the substitute's band inside the original's but not the same: WARN and
    //     noted, the clock stays where the design accepts it but its EMI is spread less;
    //   * the original spreads and the substitute's record states none: UNVERIFIED with a note,
    //     demoted, at best minor_review, the direction 'unknown' (spread_spectrum_unverified);
    //   * the same band: PASS; neither: no row.
    if (cat == "timeBase") {
        struct Spread {
            double bandwidth;
            SpreadMode mode;
            double below() const { return bandwidth; }
            double above() const { return mode == SpreadMode::CenterSpread ? bandwidth : 0.0; }
            std::string said() const {
                char b[64];
                std::snprintf(b, sizeof b,
                              mode == SpreadMode::CenterSpread ? "+/-%g %% around the nominal "
                                                                 "frequency"
                                                               : "%g %% below the nominal "
                                                                 "frequency",
                              bandwidth * 100.0);
                return b;
            }
        };
        const auto spread_of = [](const json& j) -> std::optional<Spread> {
            const auto bandwidth = num(j, "spread_bandwidth");
            const std::string mode = str(j, "spread_mode");
            if (!bandwidth && mode.empty()) return std::nullopt;
            const auto m = spread_mode_from(mode);
            if (!bandwidth || !m)
                throw std::invalid_argument("cross_reference: '" + str(j, "mpn") +
                                            "' states half of a spread-spectrum modulation: "
                                            "spread_bandwidth and spread_mode (downSpread / "
                                            "centerSpread) go together");
            return Spread{*bandwidth, *m};
        };
        const auto o_ss = spread_of(original), s_ss = spread_of(cand);
        const auto beyond = [](double s, double o) { return s > o && !same_stated_value(s, o); };
        if (s_ss && (!o_ss || beyond(s_ss->below(), o_ss->below()) ||
                     beyond(s_ss->above(), o_ss->above()))) {
            params.push_back({{"name", "spread_bandwidth"}, {"verdict", FAIL}});
            demote();
            penalty += opt.gate_weight * kVerdictFailPenalty;
            ++worse;
            spread_spectrum_wider = true;
            char ppm[48];
            std::snprintf(ppm, sizeof ppm, " (%.0f ppm)", s_ss->bandwidth * 1e6);
            notes.push_back("spread-spectrum clock: the substitute's output is modulated " +
                            s_ss->said() + ppm + "; the original's " +
                            (o_ss ? "is modulated " + o_ss->said()
                                  : std::string("record states no spread spectrum")) +
                            " — not a substitute where the design relies on the original's "
                            "frequency accuracy");
        } else if (s_ss && (beyond(o_ss->below(), s_ss->below()) ||
                            beyond(o_ss->above(), s_ss->above()))) {
            params.push_back({{"name", "spread_bandwidth"}, {"verdict", WARN}});
            demote();
            penalty += opt.gate_weight * kVerdictWarnPenalty;
            ++worse;
            notes.push_back("less spread-spectrum modulation: the substitute's output is modulated " +
                            s_ss->said() + ", the original's " + o_ss->said() +
                            " — it lowers the clock's EMI peaks less; confirm the design's EMI "
                            "margin");
        } else if (s_ss) {
            params.push_back({{"name", "spread_bandwidth"}, {"verdict", PASS}});
        } else if (o_ss) {
            params.push_back({{"name", "spread_bandwidth"}, {"verdict", UNVERIFIED}});
            demote();
            spread_spectrum_unverified = true;
            notes.push_back("the original is a spread-spectrum clock, modulated " + o_ss->said() +
                            "; the substitute's record states no spread spectrum — the design may "
                            "rely on it to meet its EMI limit; confirm it from the datasheet");
        }
    }
    // A digital potentiometer's own ratings (ABT #4107: AD5270BCPZ20RL7, 20 kohm, took the 100 kohm
    // and 50 kohm parts of its series as drop_in, and TPL0401A-10, 10 kohm +/-20 % with 128
    // positions, for its 1024). Decision 2026-12-25; a digital-potentiometer original only:
    //   * end-to-end resistance, the primary value: inside the original's stated tolerance PASS
    //     (a figure that is not the same is named), outside it FAIL and rejected; an original
    //     stating no tolerance passes only its own value;
    //   * wiper positions: fewer FAIL (major_review), more WARN and noted (another code scale);
    //   * a wider tolerance or a larger temperature coefficient (magnitude): WARN and noted;
    //   * potentiometer against rheostat: FAIL (major_review);
    //   * stated by one record only: UNVERIFIED and noted. The resistance is a primary axis, so
    //     it also takes their rule (owner 2026-11-21, B2): demoted, capped at minor_review.
    // Neither: no row.
    if (cat == "analog" && str(original, "subtype") == "digitalPotentiometer") {
        const auto row = [&](const char* name, const char* verdict) {
            params.push_back({{"name", name}, {"verdict", verdict}});
            if (verdict != WARN && verdict != FAIL) return;
            demote();
            penalty += opt.gate_weight *
                       (verdict == FAIL ? kVerdictFailPenalty : kVerdictWarnPenalty);
        };
        const auto one_side = [&](const char* name, const char* what, bool original_states,
                                  const std::string& figure) {
            row(name, UNVERIFIED);
            notes.push_back(std::string(original_states ? "the original's " : "the substitute's ") +
                            what + " is " + figure + "; the " +
                            (original_states ? "substitute's" : "original's") +
                            " record states none — confirm it from the datasheet");
        };
        const auto fmt = [](const char* f, double v) {
            char b[64];
            std::snprintf(b, sizeof b, f, v);
            return std::string(b);
        };

        const auto o_r = num(original, "total_resistance"), s_r = num(cand, "total_resistance");
        const auto o_t = num(original, "resistance_tolerance"),
                   s_t = num(cand, "resistance_tolerance");
        if (o_r && s_r) {
            const double off = std::fabs(*s_r - *o_r), allowed = o_t ? *o_r * *o_t : 0.0;
            const bool same = same_stated_value(*s_r, *o_r);
            const bool inside = same || off <= allowed || same_stated_value(off, allowed);
            const std::string both =
                "the original's is " + analog_si(*o_r, "ohm") +
                (o_t ? fmt(" +/-%g %%", *o_t * 100.0) : std::string(" (no tolerance stated)")) +
                ", the substitute's " + analog_si(*s_r, "ohm");
            row("total_resistance", inside ? PASS : FAIL);
            if (!inside) {
                ++worse;
                analog_identity_reject = "a different end-to-end resistance";
                notes.push_back("end-to-end resistance differs: " + both);
            } else if (!same) {
                notes.push_back("end-to-end resistance within the original's tolerance but not "
                                "the same value: " + both);
            }
        } else if (o_r || s_r) {
            one_side("total_resistance", "end-to-end resistance", o_r.has_value(),
                     analog_si(o_r ? *o_r : *s_r, "ohm"));
            demote();
            analog_block_axis_one_sided = true;
        }

        const auto o_p = num(original, "wiper_positions"), s_p = num(cand, "wiper_positions");
        if (o_p && s_p) {
            const std::string both = fmt("%g", *s_p) + " against the original's " + fmt("%g", *o_p);
            if (*s_p < *o_p) {
                row("wiper_positions", FAIL);
                ++worse;
                notes.push_back("fewer wiper positions: " + both +
                                " — a coarser setting, and the design's codes must be rescaled");
            } else if (*s_p > *o_p) {
                row("wiper_positions", WARN);
                notes.push_back("more wiper positions: " + both +
                                " — the design's codes must be rescaled");
            } else {
                row("wiper_positions", PASS);
            }
        } else if (o_p || s_p) {
            one_side("wiper_positions", "number of wiper positions", o_p.has_value(),
                     fmt("%g", o_p ? *o_p : *s_p));
        }

        if (o_t && s_t) {
            const bool worse_t = *s_t > *o_t && !same_stated_value(*s_t, *o_t);
            row("resistance_tolerance", worse_t ? WARN : PASS);
            if (worse_t) {
                ++worse;
                notes.push_back("wider end-to-end resistance tolerance: +/-" +
                                fmt("%g %%", *s_t * 100.0) + " against the original's +/-" +
                                fmt("%g %%", *o_t * 100.0));
            } else {
                note_direction(Dir::Lower, o_t, s_t);
            }
        } else if (o_t || s_t) {
            one_side("resistance_tolerance", "end-to-end resistance tolerance", o_t.has_value(),
                     "+/-" + fmt("%g %%", (o_t ? *o_t : *s_t) * 100.0));
        }

        const auto o_c = num(original, "temperature_coefficient"),
                   s_c = num(cand, "temperature_coefficient");
        if (o_c && s_c) {
            const double o_m = std::fabs(*o_c), s_m = std::fabs(*s_c);
            const bool worse_c = s_m > o_m && !same_stated_value(s_m, o_m);
            row("temperature_coefficient", worse_c ? WARN : PASS);
            if (worse_c) {
                ++worse;
                notes.push_back("larger resistance temperature coefficient: " +
                                fmt("%g ppm/K", *s_c) + " against the original's " +
                                fmt("%g ppm/K", *o_c));
            } else {
                note_direction(Dir::Lower, o_m, s_m);
            }
        } else if (o_c || s_c) {
            one_side("temperature_coefficient", "resistance temperature coefficient",
                     o_c.has_value(), fmt("%g ppm/K", o_c ? *o_c : *s_c));
        }

        const auto configuration = [](const json& j) {
            const auto it = j.find("potentiometer_configuration");
            if (it == j.end() || it->is_null()) return PotentiometerConfiguration::Unstated;
            const auto c = it->is_string()
                               ? potentiometer_configuration_from(it->get<std::string>())
                               : std::nullopt;
            if (!c)
                throw std::invalid_argument("cross_reference: '" + str(j, "mpn") +
                                            "' potentiometer_configuration " + it->dump() +
                                            " is not potentiometer / rheostat or null");
            return *c;
        };
        const PotentiometerConfiguration o_cfg = configuration(original),
                                         s_cfg = configuration(cand);
        const bool o_st = o_cfg != PotentiometerConfiguration::Unstated,
                   s_st = s_cfg != PotentiometerConfiguration::Unstated;
        if (o_st && s_st) {
            row("potentiometer_configuration", o_cfg == s_cfg ? PASS : FAIL);
            if (o_cfg != s_cfg)
                notes.push_back(std::string("configuration differs: the original is a ") +
                                potentiometer_configuration_name(o_cfg) + ", the substitute a " +
                                potentiometer_configuration_name(s_cfg) +
                                " — a potentiometer brings out both ends and the wiper, a "
                                "rheostat one end and the wiper");
        } else if (o_st || s_st) {
            one_side("potentiometer_configuration", "configuration", o_st,
                     potentiometer_configuration_name(o_st ? o_cfg : s_cfg));
        }
    }
    // A DAC's speed, output stage and architecture (ABT #4108: DAC5681, 1 GS/s and 10.4 ns, took
    // the SPI AD5666, 10 us, as drop_in; DAC70504, a buffered voltage output, took the current
    // steering DAC38RF82). Decision 2026-12-25; a DAC original only:
    //   * a lower update rate or a longer settling time: FAIL as a primary axis (major_review, not
    //     a rejection: many designs do not use the full rate);
    //   * a current output against a voltage one: FAIL and rejected. Buffered against unbuffered,
    //     both voltage outputs, is not that difference: WARN and noted;
    //   * another conversion architecture: WARN and noted, never the ADC's rejection;
    //   * stated by one record only: UNVERIFIED and noted. The two speeds are primary axes and the
    //     output type an identity, so each also takes their rule (owner 2026-11-21, B2): demoted,
    //     capped at minor_review. No output type is read from an architecture.
    // Neither: no row.
    if (cat == "analog" && str(original, "subtype") == "dac") {
        const auto row = [&](const char* name, const char* verdict) {
            params.push_back({{"name", name}, {"verdict", verdict}});
            if (verdict != WARN && verdict != FAIL) return;
            demote();
            penalty += opt.gate_weight *
                       (verdict == FAIL ? kVerdictFailPenalty : kVerdictWarnPenalty);
        };
        const auto one_side = [&](const char* name, const char* what, bool original_states,
                                  const std::string& figure) {
            row(name, UNVERIFIED);
            notes.push_back(std::string(original_states ? "the original's " : "the substitute's ") +
                            what + " is " + figure + "; the " +
                            (original_states ? "substitute's" : "original's") +
                            " record states none — confirm it from the datasheet");
        };
        struct Speed {
            const char *key, *what, *unit, *worse_word;
            Dir better_dir;
        };
        for (const Speed& a :
             {Speed{"update_rate", "update rate", "S/s", "lower", Dir::Higher},
              Speed{"settling_time", "settling time", "s", "longer", Dir::Lower}}) {
            const auto o_v = num(original, a.key), s_v = num(cand, a.key);
            if (o_v && s_v) {
                const bool behind = (a.better_dir == Dir::Higher ? *s_v < *o_v : *s_v > *o_v) &&
                                    !same_stated_value(*s_v, *o_v);
                row(a.key, behind ? FAIL : PASS);
                if (behind) {
                    ++worse;
                    notes.push_back(std::string(a.worse_word) + " " + a.what + ": " +
                                    analog_si(*s_v, a.unit) + " against the original's " +
                                    analog_si(*o_v, a.unit) +
                                    " — check it against the rate the design runs at");
                } else {
                    note_direction(a.better_dir, o_v, s_v);
                }
            } else if (o_v || s_v) {
                one_side(a.key, a.what, o_v.has_value(), analog_si(o_v ? *o_v : *s_v, a.unit));
                demote();
                analog_block_axis_one_sided = true;
            }
        }

        const auto output = [](const json& j) {
            const auto it = j.find("dac_output_type");
            if (it == j.end() || it->is_null()) return DacOutputType::Unstated;
            const auto t = it->is_string() ? dac_output_type_from(it->get<std::string>())
                                           : std::nullopt;
            if (!t)
                throw std::invalid_argument("cross_reference: '" + str(j, "mpn") +
                                            "' dac_output_type " + it->dump() +
                                            " is not an AAS DAC output type or null");
            return *t;
        };
        const auto words = [](DacOutputType t) {
            return t == DacOutputType::Current           ? "a current"
                   : t == DacOutputType::VoltageBuffered ? "a buffered voltage"
                                                         : "an unbuffered voltage";
        };
        const DacOutputType o_out = output(original), s_out = output(cand);
        const bool o_st = o_out != DacOutputType::Unstated, s_st = s_out != DacOutputType::Unstated;
        if (o_st && s_st) {
            const bool rejects =
                (o_out == DacOutputType::Current) != (s_out == DacOutputType::Current);
            row("dac_output_type", rejects ? FAIL : o_out != s_out ? WARN : PASS);
            if (o_out != s_out)
                notes.push_back(std::string("output type differs: the original has ") +
                                words(o_out) + " output, the substitute " + words(s_out) +
                                " output" +
                                (rejects ? "" : " — check the load the output drives"));
            if (rejects) analog_identity_reject = "a different DAC output type";
        } else if (o_st || s_st) {
            one_side("dac_output_type", "output", o_st, words(o_st ? o_out : s_out));
            demote();
            analog_block_axis_one_sided = true;
        }

        const std::string o_a = str(original, "architecture"), s_a = str(cand, "architecture");
        if (!o_a.empty() && !s_a.empty()) {
            row("architecture", o_a == s_a ? PASS : WARN);
            if (o_a != s_a)
                notes.push_back("DAC architecture differs: the original is " + o_a +
                                ", the substitute " + s_a +
                                " — compare their accuracy and output behaviour in the "
                                "datasheets");
        } else if (!o_a.empty() || !s_a.empty()) {
            one_side("architecture", "DAC architecture", !o_a.empty(), o_a.empty() ? s_a : o_a);
        }
    }
    // ── analog supply window (owner 2026-12-05, ABT #2963) ────────────────────
    // LT1125 (8-44 V) took OPA4397 / OPA4392 / OPA4328 (1.7-5.5 V) at major_review: the table's
    // supply rows only band each end. A substitute that does not cover the original's window
    // has a note naming both ranges; one whose window does not overlap the original's at all
    // cannot run on any rail the original ran on, and is REJECTED. Partial overlap keeps the
    // table's bands (the supply_min_V / supply_max_V rows). Touching ends overlap. A window end
    // unstated on either side decides nothing it does not state. Judged after every analog row
    // and note, so a rejected candidate still carries what it was graded on.
    if (cat == "analog") {
        const auto o_lo = num(original, "supply_min_V"), o_hi = num(original, "supply_max_V"),
                   s_lo = num(cand, "supply_min_V"), s_hi = num(cand, "supply_max_V");
        // Ends equal within the representation epsilon touch (ABT #3638), they are not apart.
        const bool apart = analog_supply_touch == SupplyTouch::None &&
                           ((s_hi && o_lo && *s_hi < *o_lo) || (s_lo && o_hi && *s_lo > *o_hi));
        const bool uncovered = (s_lo && o_lo && *s_lo > *o_lo) || (s_hi && o_hi && *s_hi < *o_hi);
        // ABT #3638: the windows meet at one voltage only (the FAIL row is the table loop's).
        if (analog_supply_touch != SupplyTouch::None) {
            const bool at_min = analog_supply_touch == SupplyTouch::SubstituteMaxAtOriginalMin;
            notes.push_back(
                "supply window meets the original's at one voltage only: the original runs from " +
                supply_range(original) + ", the substitute from " + supply_range(cand) + " — the " +
                (at_min ? "substitute's maximum supply is the original's minimum"
                        : "substitute's minimum supply is the original's maximum") +
                ", " + volts(at_min ? *s_hi : *s_lo) +
                " V, so it runs only if the design's rail is exactly that voltage, with no margin "
                "to the substitute's own limit");
        } else if (apart || uncovered)
            notes.push_back(std::string(apart ? "supply window does not overlap the original's"
                                              : "supply window does not cover the original's") +
                            ": the original runs from " + supply_range(original) +
                            ", the substitute from " + supply_range(cand) +
                            (apart ? " — it cannot run on any rail the original ran on"
                                   : " — confirm the substitute runs on the design's rail"));
        if (apart) return reject("supply window does not overlap the original's");
    }
    if (analog_identity_reject) return reject(analog_identity_reject);
    // A capacitor's rated endurance (endurance_h in kCapacitor; ABT #2676). A WARN / FAIL is
    // already counted worse and penalised by the table loop; name both figures, the share of the
    // original's life and the temperature they are rated at. Two figures at different rated
    // temperatures (endurance_basis_unverified) are named with them; one the original states and
    // the substitute's record does not is UNVERIFIED and noted, with no demotion and no cap.
    if (cat == "capacitor") {
        std::string v;
        for (const auto& p : params)
            if (p.value("name", "") == "endurance_h") v = p.value("verdict", "");
        const auto o_h = num(original, "endurance_h"), s_h = num(cand, "endurance_h");
        auto at = [&](const json& p) {
            const auto t = num(p, "temp_max_C");
            return t ? "at its " + degc(*t) + " degC rating"
                     : std::string("at no stated rated temperature");
        };
        char b[256];
        if (endurance_basis_unverified) {
            std::snprintf(b, sizeof b,
                          "rated endurance stated at different rated temperatures: the original "
                          "%g h %s, the substitute %g h %s",
                          *o_h, at(original).c_str(), *s_h, at(cand).c_str());
            notes.push_back(std::string(b) +
                            " — not directly comparable; confirm the substitute's life at the "
                            "original's temperature from its datasheet");
        } else if ((v == WARN || v == FAIL) && o_h && s_h) {
            std::snprintf(b, sizeof b,
                          "rated endurance %g h against the original's %g h (%.0f %% of its life",
                          *s_h, *o_h, 100.0 * *s_h / *o_h);
            const auto t = num(original, "temp_max_C");
            notes.push_back(std::string(b) +
                            (t ? ", both at " + degc(*t) + " degC)" : std::string(")")) +
                            " — it reaches end of life sooner at the same voltage and hot-spot "
                            "temperature; check the design's life target against it");
        } else if (v == UNVERIFIED && o_h && !s_h) {
            capacitor_life_unweighed = true;
            std::snprintf(b, sizeof b,
                          "the original's rated endurance is %g h; the substitute's record states "
                          "none",
                          *o_h);
            notes.push_back(std::string(b) + " — confirm its life from the datasheet");
        }
    }
    // A magnetic's SRF short of the original's (srf spec, CrossRefParams.hpp): name both
    // frequencies, so the engineer can set the gap against the circuit's working frequency.
    if (cat == "magnetic") {
        for (const auto& p : params) {
            if (p.value("name", "") != "srf") continue;
            const std::string v = p.value("verdict", "");
            const auto o_srf = num(original, "srf"), s_srf = num(cand, "srf");
            if ((v == WARN || v == FAIL) && o_srf && s_srf) {
                // The size of the gap as a ratio only where a ratio reads (2x and more): a
                // 2.00 vs 2.01 MHz gap printed "(1x lower)" through %.3g (Qarlos bench seed
                // 20470567, IHLP8787MZER101M5A -> SRP2313AA-101M). Below 2x it is a percentage.
                const double ratio = *o_srf / *s_srf;
                char gap[48];
                if (ratio >= 2.0)
                    std::snprintf(gap, sizeof gap, "%.3gx lower", ratio);
                else
                    std::snprintf(gap, sizeof gap, "%s", signed_pct(100.0 * (*s_srf / *o_srf - 1.0)).c_str());
                char b[200];
                std::snprintf(b, sizeof b, "self-resonant frequency %g MHz vs the original's %g MHz (%s)",
                              *s_srf / 1e6, *o_srf / 1e6, gap);
                notes.push_back(std::string(b) +
                                " — it stops behaving as the same inductor at a lower "
                                "frequency; verify against the circuit's working frequency");
            }
        }
    }
    // An SRF stated by the substitute only (owner 2026-12-21, ABT #3649 item 3): the row is
    // UNVERIFIED and, until now, nothing said so (the original-only case is named by the
    // magnetic_unweighed note). Note only: a secondary axis, no demotion, no cap.
    if (cat == "magnetic" || cat == "chipBead") {
        for (const auto& p : params) {
            if (p.value("name", "") != "srf" || p.value("verdict", "") != UNVERIFIED) continue;
            const auto o_srf = num(original, "srf"), s_srf = num(cand, "srf");
            if (!o_srf && s_srf) {
                char b[200];
                std::snprintf(b, sizeof b,
                              "self-resonant frequency stated by one record only: the substitute "
                              "states %g MHz, the original's record states none",
                              *s_srf / 1e6);
                notes.push_back(std::string(b) +
                                " — SRF unverified; confirm the original's from its datasheet");
            }
            break;
        }
    }

    // Say WHAT changed about the mating interface, not just that something did. The
    // counterpart is already on the board and is not being replaced, so the substitute
    // meets it on the substitute's finish, and the pairing is what decides.
    if (connector_plating_conflict)
        notes.push_back("contact plating differs: " + str(original, "contact_plating") + " -> " +
                        str(cand, "contact_plating") +
                        " — the substitute meets your existing counterpart on a different mating "
                        "surface; dissimilar finishes fret and corrode at a separable joint");

    if (timebase_pin_unverified) demote();
    if (analog_architecture_unverified) demote();
    if (analog_configuration_unverified) demote();
    if (analog_primary_one_sided) demote();
    if (bjt_bias_unverified) demote();
    if (bjt_darlington_unverified) demote();
    if (timebase_supply_unverified)
        notes.push_back("the original runs from " + supply_range(original) +
                        "; the substitute's record states no supply range, so the rail could "
                        "not be checked — confirm it from the datasheet");
    if (timebase_current_unverified) {
        // %g, not volts()'s three decimals: a 32 kHz oscillator draws microamps (1.5 uA would
        // print as "0.002 mA").
        char cur[32];
        std::snprintf(cur, sizeof cur, "%g mA", *num(original, "current_consumption") * 1000.0);
        notes.push_back("the original draws " + std::string(cur) +
                        " from its supply; the substitute's record states no supply current, so "
                        "the rail's current budget could not be checked — confirm it from the "
                        "datasheet");
    }

    // Say WHAT the two parts guarantee, in volts. The Vrrm verdict above compares the
    // MARKED voltage, which two grades of the same zener share; the window is what the
    // reference or the clamp was designed around, so a change in it — or an unknown —
    // has to be stated rather than left implied by a "pass" on the marking.
    if (diode_vz_band_unverified)
        notes.push_back("the original guarantees " + vz_band(original) +
                        "; the substitute's record states no breakdown-voltage band, so the "
                        "grades could not be compared — confirm the substitute's from its "
                        "datasheet before using it as a reference or a clamp");
    else if (diode_vz_band_regression)
        notes.push_back("looser breakdown grade: the substitute guarantees " + vz_band(cand) +
                        " against the original's " + vz_band(original) +
                        " — confirm the reference or clamp level tolerates the wider window");

    // ── transient protection (tvs / esd originals) ───────────────────────────
    // A protection diode is chosen for the surge it absorbs, the level it clamps to and the
    // capacitance it hangs on the line — none of which Vrrm (its standoff) says. Nothing of
    // it was compared: a 400 W SMAJ came back 'upgrade' for a 15 kW 15KP, a 90 pF part
    // 'recommended' for a 1.2 pF one, a unidirectional part for a bidirectional one
    // (ABT #2036, #2038, #2040, #2041, #2048-#2051). Rules, Alf 2026-10-25:
    //  * Ppk / Ipp / Vc are compared only between ratings stated at the SAME impulse; a
    //    different or unstated waveform leaves the parameter UNVERIFIED with a note, and for
    //    the surge ratings caps the grade as missing required data (not a rejection).
    //  * a breakdown window reaching above the original's raises the protection level: WARN.
    //  * uni-directional for a bi-directional original (decoded from the classic series
    //    order code) FAILS; an undecodable polarity is UNVERIFIED.
    const std::string o_tech = str(original, "technology");
    const bool protection = cat == "diode" && (o_tech == "tvs" || o_tech == "esd");
    // A surge-protection part offered for a diode that is not one (ABT #4124, decision 2026-12-25:
    // BAY73, a 125 V signal diode with no class on record, took nine TVS in ten, "equivalent"). The
    // substitute's stated class decides, never the original's part number:
    //  * its vrrm is a STANDOFF voltage, not a repetitive reverse rating: a vrrm PASS reads
    //    UNVERIFIED (critical-rating loop below), capped at minor_review; a shortfall stands;
    //  * the original states another class: FAIL on the class; it states none: the note only;
    //  * the direction never reads 'upgrade' or 'equivalent' ('unknown' instead).
    const std::string s_tech = str(cand, "technology");
    const bool protection_for_other =
        cat == "diode" && !protection && (s_tech == "tvs" || s_tech == "esd");
    if (protection_for_other) {
        demote();
        if (!o_tech.empty()) {
            params.push_back({{"name", "technology"}, {"verdict", FAIL}});
            penalty += opt.gate_weight * kVerdictFailPenalty;
        }
        const std::string kind = s_tech == "tvs" ? "TVS diode" : "ESD protection diode";
        notes.push_back("the substitute is a surge-protection part (" + kind + "); the original " +
                        (o_tech.empty() ? std::string("states no diode class")
                                        : "is a different class (" + o_tech + ")") +
                        ". Its voltage is a standoff voltage, not a repetitive reverse voltage "
                        "rating, and it is built to conduct above it; confirm the original's "
                        "function in the circuit before this swap");
    }
    bool surge_blind = false;
    // A varistor surge rating left unweighed by its impulse (the varistor basis block above)
    // blinds the direction the same way.
    if (varistor_surge_basis_unverified) surge_blind = true;
    if (protection) {
        auto fmt = [](double v, const char* unit) {
            char b[48];
            std::snprintf(b, sizeof b, "%g %s", v, unit);
            return std::string(b);
        };
        auto at_wf = [](const std::string& wf) {
            return wf.empty() ? std::string("at no stated waveform") : "at " + wf + " us";
        };
        // One waveform-bound rating. `cap` = its unknowns cap the grade (the surge ratings).
        auto waveform_rated = [&](const char* key, const char* wf_key, Dir dir, double tol,
                                  const char* label, const char* unit, bool cap,
                                  const char* consequence) {
            const auto o = num(original, key), s = num(cand, key);
            if (!o && !s) {
                both_unstated(key);  // owner 2026-11-14
                return;
            }
            const std::string ow = str(original, wf_key), sw = str(cand, wf_key);
            if (!o) {  // the original states nothing to hold the substitute to
                params.push_back({{"name", key}, {"verdict", UNVERIFIED}});
                if (is_primary_rating(cat, key)) orig_unstated(key);  // Y2
                return;
            }
            auto unverified = [&](const std::string& why) {
                params.push_back({{"name", key}, {"verdict", UNVERIFIED}});
                notes.push_back(why);
                if (cap) {
                    demote();
                    penalty += opt.gate_weight * kVerdictFailPenalty;
                    missing_required_data = true;
                    // The rating the protection match turns on went unweighed, so a
                    // reassuring direction would be a claim about a comparison not made.
                    surge_blind = true;
                }
            };
            if (!s) {
                unverified(std::string("substitute's record carries no ") + label +
                           " — the original states " + fmt(*o, unit) + " " + at_wf(ow) +
                           "; confirm it from the datasheet before this swap");
                return;
            }
            // Waveform dominance (Alf 2026-12-08, ABT #3259): a TVS's peak pulse rating only
            // falls as the impulse lengthens, so a substitute whose rating at a SHORTER impulse
            // (rise and decay times both no longer, one shorter: 8/20 against 10/1000) is
            // already below the original's at the LONGER one is below it at the original's
            // impulse too: an established FAIL. 15KP24A (369 A, 15 kW at 10/1000) was offered
            // MMBZ27VUA-QX (4.5 A at 8/20) with the rating unverified. Every other mismatched
            // or unstated waveform stays UNVERIFIED (2026-10-25 rule, below).
            if (cap && ow != sw) {
                const auto o_t = impulse_times(ow), s_t = impulse_times(sw);
                if (o_t && s_t && s_t->first <= o_t->first && s_t->second <= o_t->second &&
                    (s_t->first < o_t->first || s_t->second < o_t->second) && *s < *o) {
                    params.push_back({{"name", key}, {"verdict", FAIL}});
                    demote();
                    penalty += opt.gate_weight * kVerdictFailPenalty;
                    ++worse;
                    notes.push_back(std::string(label) + " " + fmt(*s, unit) + " " + at_wf(sw) +
                                    " against the original's " + fmt(*o, unit) + " " +
                                    at_wf(ow) + " — already below it at a shorter impulse, and "
                                    "a TVS rating only falls as the impulse lengthens: " +
                                    consequence);
                    return;
                }
            }
            if (ow.empty() || sw.empty() || ow != sw) {
                unverified(std::string(label) + " stated at different or unstated impulses (" +
                           fmt(*o, unit) + " " + at_wf(ow) + " on the original, " +
                           fmt(*s, unit) + " " + at_wf(sw) +
                           " on the substitute) — not comparable; confirm the substitute's " +
                           label + " at the original's waveform");
                return;
            }
            // Clamping voltage is a point on the V-I curve: the same waveform at a different
            // current is a different point (Qarlos 2026-11-09, seed 20784754: TPC20AHM3_A/H
            // clamps 27.7 V at 54.2 A, 15KPA018-SD-Q 28.4 V at 527.8 A, and the ranker warned
            // "higher clamp voltage" across a 10x current gap). Rule (DECISION for the owner:
            // the 1.1 band): both records state their test current and the larger is more
            // than 1.1x the smaller -> UNVERIFIED, with both (Vc, Ipp) pairs named. No scaling
            // to a common current — the dynamic resistance is not on record.
            if (std::string(key) == "clamping_voltage") {
                constexpr double kClampCurrentBand = 1.1;
                const auto oi = num(original, "clamping_current"),
                           si = num(cand, "clamping_current");
                if (oi && si && std::max(*oi, *si) > kClampCurrentBand * std::min(*oi, *si)) {
                    unverified("clamping voltage stated at different test currents (" +
                               fmt(*o, unit) + " at " + fmt(*oi, "A") + " on the original, " +
                               fmt(*s, unit) + " at " + fmt(*si, "A") +
                               " on the substitute) — not comparable; confirm the substitute's "
                               "clamping voltage at the original's current");
                    return;
                }
            }
            if (std::string(key) == "peak_pulse_current" &&
                tvs_ipp_same_by_rounding(original, cand)) {  // ABT #4048
                params.push_back({{"name", key}, {"verdict", PASS}});
                return;
            }
            const ParamSpec spec{key, dir, tol, std::nullopt, false, false, nullptr};
            const ParamOutcome cmp = compare_numeric(spec, o, s);
            const char* v = cmp.verdict;
            params.push_back({{"name", key}, {"verdict", v}});
            if (v == FAIL || v == WARN) {
                demote();
                // A primary rating's FAIL grows with its shortfall (ABT #3888).
                penalty += opt.gate_weight *
                           (v == FAIL ? kVerdictFailPenalty *
                                            (is_primary_rating(cat, key) ? primary_fail_scale(spec, o, s)
                                                                         : 1.0)
                                      : warn_penalty(cmp.warn_depth));
                ++worse;
                notes.push_back(std::string(label) + " " + fmt(*s, unit) + " against the original's " +
                                fmt(*o, unit) + " " + at_wf(ow) + " (" +
                                signed_pct(100.0 * (*s / *o - 1.0)) + ") — " + consequence);
            } else {
                note_direction(dir, o, s);
            }
        };
        waveform_rated("peak_pulse_power", "peak_pulse_power_waveform", Dir::Higher, 0.9,
                       "peak pulse power", "W", true,
                       "the substitute absorbs less surge energy than the original is rated for");
        waveform_rated("peak_pulse_current", "peak_pulse_current_waveform", Dir::Higher, 0.9,
                       "peak pulse current", "A", true,
                       "the substitute survives less surge current than the original is rated for");
        waveform_rated("clamping_voltage", "clamping_waveform", Dir::Lower, 1.05,
                       "clamping voltage", "V", false,
                       "the protected circuit sees a higher voltage during a surge; re-check its "
                       "rating");

        // Breakdown window: where the part begins to conduct. Upper ends when both state
        // one, else lower ends.
        // The original's UPPER end with none on the substitute (Qarlos bench 20575296:
        // 5.0SMDJ100A-QH 111-123 V against 15KP100A, 111 V minimum and no maximum): the
        // lower ends alone cannot show that the substitute's window stays under the
        // original's top, so equal lower ends are no PASS — the axis is UNVERIFIED, noted.
        // A substitute minimum already above the original's would still be the WARN below
        // (that much is established whatever its maximum).
        {
            const auto olo = num(original, "vz_min_V"), ohi = num(original, "vz_max_V");
            const auto slo = num(cand, "vz_min_V"), shi = num(cand, "vz_max_V");
            std::optional<double> oe, se;
            if (ohi && shi) oe = ohi, se = shi;
            else if (olo && slo) oe = olo, se = slo;
            const bool upper_unstated_sub = ohi && !shi;
            if (oe && se && upper_unstated_sub && !(*se > *oe * (1.0 + 1e-3))) {
                params.push_back({{"name", "breakdown_window"}, {"verdict", UNVERIFIED}});
                notes.push_back("the original's breakdown window tops out at " + volts(*ohi) +
                                " V; the substitute's record states only its minimum (" +
                                volts(*slo) +
                                " V), so whether its window reaches above the original's is "
                                "unknown — confirm its maximum breakdown voltage from the "
                                "datasheet");
            } else if (oe && se) {
                const bool above = *se > *oe * (1.0 + 1e-3);
                params.push_back({{"name", "breakdown_window"}, {"verdict", above ? WARN : PASS}});
                if (above) {
                    demote();
                    penalty += opt.gate_weight * kVerdictWarnPenalty;
                    ++worse;
                    auto band = [&](std::optional<double> lo, std::optional<double> hi) {
                        return (lo ? volts(*lo) : std::string("?")) + "-" +
                               (hi ? volts(*hi) : std::string("?")) + " V";
                    };
                    notes.push_back("breakdown window " + band(slo, shi) +
                                    " reaches above the original's " + band(olo, ohi) +
                                    " — the substitute starts to conduct later, so the protection "
                                    "level rises; re-check what the protected circuit tolerates");
                }
            } else if (olo || ohi || slo || shi) {  // one side states none: not comparable
                params.push_back({{"name", "breakdown_window"}, {"verdict", UNVERIFIED}});
            }
        }

        // Standoff band, two-sided (Alf 2026-10-25, ABT #2034): the standoff is the rail the
        // part guards, so one more than 10 % above the original's clamps too late for it —
        // a 12 V part on a 5.5 V line. WARN; for a TVS original, above kStandoffFailRatio a
        // FAIL (caps at major_review), owner 2026-11-13: a 13.6 V-standoff 1.5KE16CA for a
        // 6.5 V SA6.5CA (2.09x) came back a WARN like a 1.2x part (Qarlos bench 20575296).
        // Extended to ESD originals (owner, 2026-11-13): the same physics — a 12 V-standoff
        // part does not clamp a 5.5 V line.
        constexpr double kStandoffWarnRatio = 1.10;
        constexpr double kStandoffFailRatio = 1.50;
        if (const auto ov = num(original, "vrrm"), sv = num(cand, "vrrm");
            ov && sv && *sv > *ov * kStandoffWarnRatio) {
            const bool far_above = (o_tech == "tvs" || o_tech == "esd") && *sv > *ov * kStandoffFailRatio;
            params.push_back({{"name", "standoff_band"}, {"verdict", far_above ? FAIL : WARN}});
            demote();
            // The WARN band runs from 1.10x to the 1.50x FAIL limit for a TVS / ESD original,
            // so its penalty scales across it (warn_penalty). Any other original has no fail
            // limit on this axis, so its WARN keeps the flat warn.
            const bool has_fail_limit = o_tech == "tvs" || o_tech == "esd";
            penalty += opt.gate_weight *
                       (far_above ? kVerdictFailPenalty
                                  : warn_penalty(has_fail_limit
                                                     ? warn_depth_between(*sv / *ov,
                                                                          kStandoffWarnRatio,
                                                                          kStandoffFailRatio)
                                                     : std::nullopt));
            ++worse;
            notes.push_back("standoff " + volts(*sv) + " V against the original's " + volts(*ov) +
                            " V (" + signed_pct(100.0 * (*sv / *ov - 1.0)) +
                            ") — a protection part for a higher rail; it clamps later than the "
                            "protected circuit expects" +
                            (far_above ? std::string("; more than 1.5x the original's standoff, "
                                                     "so its clamping voltage is far above what "
                                                     "the protected circuit was designed to see")
                                       : std::string()));
        }
        // Standoff BELOW the original's (Qarlos 2026-11-08): the original's standoff is the
        // circuit's working voltage, and a part whose standoff is lower is outside its
        // rated off-state there. The vrrm rating below only WARNED inside its 0.9-0.95
        // band, so a 66 V 15KPA066C came back minor_review for a 70 V 15KP70. Rule
        // (conservative, for the owner to confirm):
        //  * substitute's breakdown MINIMUM at or below the original's standoff: it may be
        //    in breakdown — conducting — at the circuit's working voltage. REJECTED.
        //  * otherwise a standoff below the original's: FAIL (caps at major_review); its
        //    leakage is unspecified at the working voltage.
        if (const auto ov = num(original, "vrrm"), sv = num(cand, "vrrm");
            ov && sv && *sv < *ov * (1.0 - 1e-3)) {
            const auto s_vbr_min = num(cand, "vz_min_V");
            params.push_back({{"name", "standoff_band"}, {"verdict", FAIL}});
            if (s_vbr_min && *s_vbr_min <= *ov) {
                notes.push_back("standoff " + volts(*sv) + " V and breakdown minimum " +
                                volts(*s_vbr_min) + " V against the original's " + volts(*ov) +
                                " V standoff — the substitute can conduct at the circuit's "
                                "working voltage");
                return reject("breakdown minimum at or below the original's working voltage");
            }
            demote();
            penalty += opt.gate_weight * kVerdictFailPenalty;
            ++worse;
            notes.push_back("standoff " + volts(*sv) + " V against the original's " + volts(*ov) +
                            " V (" + signed_pct(100.0 * (*sv / *ov - 1.0)) +
                            ") — below the circuit's working voltage; its leakage there is not "
                            "specified");
        }

        // Polarity. The verdict is always reported for a protection original (Qarlos r13,
        // seeds 25078643 / 25183372): SMB10J30CAH and SMCG75CA-HRA are bidirectional, but
        // their series are not among the decoded ones, so SMBJ30A came back with a bare
        // UNVERIFIED polarity and no word, and SMCG78A-M3/57T (both sides undecodable) with no
        // polarity row at all. An unknown polarity on either side is UNVERIFIED with a note
        // saying which side could not be read; like the other one-sided unknowns of a
        // secondary nature it neither demotes nor caps (no cap existed here before either).
        // The record's own polarity (SAS electrical.polarity) comes first; the part-number
        // decode is consulted only where the record is silent (Qarlos r32, seeds 35132627 /
        // 35237356: SMF4L16AH and TESDS5V0A state "unidirectional" in their records but sit in
        // no decoded series, so both came back "stated by neither record"). A record that
        // contradicts its own part-number decode (none in TAS 33069cb) is not read either way:
        // the side stays UNKNOWN with a note naming the contradiction.
        struct SidePolarity { TvsPolarity p = TvsPolarity::Unknown; std::string src; bool conflict = false; };
        auto side_polarity = [&](const json& o) {
            SidePolarity sp;
            const std::string rec = str(o, "tvs_polarity");
            const TvsPolarity stated = rec == "unidirectional" ? TvsPolarity::Uni
                                       : rec == "bidirectional" ? TvsPolarity::Bi
                                                                : TvsPolarity::Unknown;
            const TvsPolarity decoded = tvs_polarity_from_mpn(str(o, "mpn"));
            if (stated != TvsPolarity::Unknown && decoded != TvsPolarity::Unknown &&
                stated != decoded) {
                sp.conflict = true;
                return sp;
            }
            if (stated != TvsPolarity::Unknown) { sp.p = stated; sp.src = "stated by its record"; }
            else if (decoded != TvsPolarity::Unknown) { sp.p = decoded; sp.src = "decoded from its part number"; }
            return sp;
        };
        const SidePolarity osp = side_polarity(original), ssp = side_polarity(cand);
        const TvsPolarity op = osp.p, sp = ssp.p;
        {
            auto pol = [](TvsPolarity t) {
                return std::string(t == TvsPolarity::Bi ? "bidirectional" : "unidirectional");
            };
            const std::string basis = "the original " + osp.src + ", the substitute " + ssp.src;
            if (op == TvsPolarity::Bi && sp == TvsPolarity::Uni) {
                params.push_back({{"name", "polarity"}, {"verdict", FAIL}});
                demote();
                penalty += opt.gate_weight * kVerdictFailPenalty;
                ++worse;
                notes.push_back("unidirectional substitute for a bidirectional original (" +
                                basis +
                                ") — it does not clamp a negative excursion, it conducts it as "
                                "a forward diode");
            } else if (op == TvsPolarity::Uni && sp == TvsPolarity::Bi) {
                // The mirror image is no silent pass either (Qarlos 2026-11-08). A
                // unidirectional original clamps a NEGATIVE excursion as a forward diode at
                // about -1 V; a bidirectional part lets it swing to its reverse breakdown,
                // tens of volts for a 58 V standoff, and no longer conducts the reverse-
                // polarity fault a uni part is often placed to blow a fuse with. A
                // different clamping characteristic: FAIL, capping at major_review, the
                // same weight as the opposite case (conservative; for the owner to confirm).
                params.push_back({{"name", "polarity"}, {"verdict", FAIL}});
                demote();
                penalty += opt.gate_weight * kVerdictFailPenalty;
                ++worse;
                notes.push_back("bidirectional substitute for a unidirectional original (" +
                                basis +
                                ") — a negative excursion is no longer clamped near -1 V by "
                                "forward conduction but only at the substitute's reverse "
                                "breakdown; confirm what the protected circuit tolerates below "
                                "ground");
            } else if (op == TvsPolarity::Unknown || sp == TvsPolarity::Unknown) {
                params.push_back({{"name", "polarity"}, {"verdict", UNVERIFIED}});
                // Unverified on a primary identity axis (ABT #3738, decision 2026-12-21; Qarlos
                // r48 #93): P4SMA30CA (bidirectional) ranked SMA5J26A-M3/5A, whose polarity
                // neither its record nor its part number gives (a unidirectional part on its
                // datasheet), above P4SMA30CA-M3/5A, a verified bidirectional match with a 2 %
                // Ipp shortfall. Uni / bi is what the part clamps, so an unknown one is not a
                // secondary gap: demoted, capped at minor_review (primary_unverified), and
                // the FAIL penalty of missing required data, so it ranks below a verified
                // match whose ratings fall short by a WARN. Either side unknown counts: with
                // the original's polarity unknown no candidate is verified, and every one
                // carries the same penalty.
                tvs_polarity_unverified = true;
                demote();
                penalty += opt.gate_weight * kVerdictFailPenalty;
                for (const auto* side : {&osp, &ssp})
                    if (side->conflict)
                        notes.push_back(std::string("the ") +
                                        (side == &osp ? "original's" : "substitute's") +
                                        " record states a TVS polarity its part number "
                                        "contradicts — neither is used; confirm the polarity "
                                        "from its datasheet");
                if (op == TvsPolarity::Bi)
                    notes.push_back("the original is bidirectional (" + osp.src +
                                    "); the substitute's polarity cannot be read from its "
                                    "record or part number — confirm it clamps both polarities");
                else if (op == TvsPolarity::Uni)
                    notes.push_back("the original is unidirectional (" + osp.src +
                                    "); the substitute's polarity cannot be read from its "
                                    "record or part number — confirm it is unidirectional too "
                                    "(a bidirectional part no longer clamps a negative "
                                    "excursion near -1 V)");
                else if (sp != TvsPolarity::Unknown)
                    notes.push_back("the substitute is " + pol(sp) + " (" + ssp.src +
                                    "); the original's polarity cannot be read from its record "
                                    "or part number — confirm from the original's datasheet "
                                    "that it is " + pol(sp) + " too before this swap");
                else
                    notes.push_back("TVS polarity (unidirectional / bidirectional) is stated by "
                                    "neither record and decodes from neither part number — "
                                    "confirm from both datasheets that the substitute clamps the "
                                    "same polarities as the original");
            } else {
                params.push_back({{"name", "polarity"}, {"verdict", PASS}});
            }
        }
    }

    // ── junction capacitance, every diode whose original states one ─────────
    // It loads the line a protection part guards, and it is the switching/RF behaviour of a
    // small-signal or Schottky part. It was compared only for TVS / ESD originals, so BAS70JW
    // (2 pF small-signal Schottky) took SB3100 (a 3 A rectifier whose record states no Cj,
    // hundreds of pF on its datasheet) and SBL10100A as minor_review (Qarlos 2026-11-09, seed
    // 21203670). Rules (OWNER DECIDED for the absent case):
    //  * both state Cj: equal or lower PASS, up to 2x WARN, beyond FAIL (counted worse);
    //  * the original states one and the substitute's record does not: UNVERIFIED, noted,
    //    with the missing-required-data consequence (FAIL penalty, capped at major_review) —
    //    a part whose capacitance may be 100x the original's is never a minor review. This
    //    is the one secondary electrical that keeps a cap: the owner kept it explicitly on
    //    2026-11-12 (BAS70JW must not get 3 A / 10 A rectifiers as usable substitutes).
    //    Scoped by the owner on 2026-11-30 (ABT #2649) to non-power originals
    //    (diode_cj_missing_caps): for a rectifier / fast-recovery / ultrafast / SiC Schottky
    //    original, or a Schottky rated above 0.5 A If(AV), it is UNVERIFIED with a note only,
    //    like any secondary axis;
    //  * only the substitute states one: UNVERIFIED, nothing to hold it to.
    // Cj is stated AT a reverse bias (junction_capacitance_vr) and falls steeply with it, so
    // two values compare only on a common bias — the ESR / ripple frequency-basis rule
    // (basis_unverified above), applied to the bias (Qarlos r8 seed 22774605: PMEG6020EPAF,
    // 250 pF at 1 V, passed against MBRS2560T3G's 170 pF at 48 V):
    //  * both state the bias and it is the same -> compared as stated;
    //  * both state it and it differs, or the original states it and the substitute does
    //    not -> UNVERIFIED (junction_capacitance and a junction_capacitance_basis row), a
    //    note giving both values and biases, no direction, no penalty; Cj is a secondary
    //    electrical, so no demotion and no cap (owner's secondary-axis rule, 2026-11-09);
    //  * the original states no bias -> compared as stated, exactly as before (no basis
    //    exists for any candidate, so none is skewed against another).
    // No conversion between biases is attempted: never a C(V) model with an assumed
    // built-in potential and grading coefficient.
    if (cat == "diode") {
        const auto oc = num(original, "junction_capacitance"),
                   sc = num(cand, "junction_capacitance");
        const auto ovr = num(original, "junction_capacitance_vr"),
                   svr = num(cand, "junction_capacitance_vr");
        auto pf = [](double f) {
            char b[48];
            std::snprintf(b, sizeof b, "%g pF", f * 1e12);
            return std::string(b);
        };
        const std::string load = protection ? "more load on the protected line; check its "
                                              "signal integrity"
                                            : "more capacitance across the junction; check "
                                              "switching speed and signal loading in the "
                                              "original's circuit";
        auto bias = [](double v) {
            char b[32];
            std::snprintf(b, sizeof b, "%g V", v);
            return std::string(b);
        };
        const bool cj_basis_differs =
            oc && sc && ovr &&
            !(svr && std::fabs(*ovr - *svr) <= 1e-9 * std::max(std::fabs(*ovr), std::fabs(*svr)));
        // A different bias does not always leave the comparison open. Cj only FALLS as the
        // reverse bias rises (a depletion capacitance), and every stated or unstated bias is a
        // reverse bias >= 0 V. So (Qarlos bench 20300704: CDSOD323-T12C-DSL, 3 pF at 0 V,
        // against SD12T1G's 150 pF at no stated bias, called "not directly comparable"):
        //  * the substitute's value was taken at a bias at or ABOVE the original's — always so
        //    when the original's is 0 V — and already exceeds the original's: at the
        //    original's bias it is at least that large, so it is worse by at least that ratio.
        //    Judged as stated (the both-state rule: up to 2x WARN, beyond FAIL); a ratio of
        //    2x or less is only a lower bound, so the verdict is WARN with a note saying so.
        //  * the substitute's value was taken at a bias at or BELOW the original's (both
        //    stated) and is already no larger: at the original's bias it is smaller still —
        //    PASS.
        // Anything else stays UNVERIFIED as below. No C(V) model is used: only the sign of
        // the slope.
        const bool sub_bias_at_or_above =
            ovr && (*ovr <= 0.0 || (svr && *svr >= *ovr));
        const bool sub_bias_at_or_below = ovr && svr && *svr <= *ovr;
        const bool cj_bound_worse = cj_basis_differs && sub_bias_at_or_above && *sc > *oc;
        const bool cj_bound_pass = cj_basis_differs && sub_bias_at_or_below && *sc <= *oc;
        auto at_bias = [&](const std::optional<double>& v) {
            return v ? " at " + bias(*v) : std::string(" at no stated reverse voltage");
        };
        // A stated Cj(Vr) curve resolves the different bias first (owner curve rule
        // 2026-11-14): the substitute's curve read at the original's bias, else the original's
        // read at the substitute's stated bias — inside the measured range only, never
        // extrapolated, linear in Vr (curve_checks). The capacitances are then compared on that
        // common bias with the junction-capacitance spec; the bound rules below are only for
        // a pair no curve settles.
        std::optional<double> cj_s_at, cj_o_at;
        if (cj_basis_differs) {
            using curve_checks::read_at;
            if (const auto c = curve_checks::view_curve(cand, "cj_curve"))
                cj_s_at = read_at(*c, *ovr, Interp::Linear);
            if (!cj_s_at && svr)
                if (const auto c = curve_checks::view_curve(original, "cj_curve"))
                    cj_o_at = read_at(*c, *svr, Interp::Linear);
        }
        if (cj_s_at || cj_o_at) {
            const ParamSpec spec{"junction_capacitance", Dir::Lower, 2.0, std::nullopt, false,
                                 false, nullptr};
            const double o_c = cj_s_at ? *oc : *cj_o_at, s_c = cj_s_at ? *cj_s_at : *sc;
            const ParamOutcome cmp = compare_numeric(spec, o_c, s_c);
            const char* v = cmp.verdict;
            params.push_back({{"name", "junction_capacitance"}, {"verdict", v}});
            char rb[400];
            if (cj_s_at)
                std::snprintf(rb, sizeof rb,
                              "junction capacitance compared at the original's %s: the "
                              "substitute's Cj(Vr) curve reads %.4g pF there (its record states "
                              "%s%s) against the original's %s",
                              bias(*ovr).c_str(), *cj_s_at * 1e12, pf(*sc).c_str(),
                              at_bias(svr).c_str(), pf(*oc).c_str());
            else
                std::snprintf(rb, sizeof rb,
                              "junction capacitance compared at the substitute's %s: the "
                              "original's Cj(Vr) curve reads %.4g pF there (its record states "
                              "%s at %s) against the substitute's %s",
                              bias(*svr).c_str(), *cj_o_at * 1e12, pf(*oc).c_str(),
                              bias(*ovr).c_str(), pf(*sc).c_str());
            notes.push_back(rb + (cj_s_at ? curve_checks::inferred_units(cand, "cj_curve", "substitute's")
                                          : curve_checks::inferred_units(original, "cj_curve",
                                                                         "original's")));
            if (v == FAIL || v == WARN) {
                demote();
                penalty += opt.gate_weight *
                           (v == FAIL ? kVerdictFailPenalty : warn_penalty(cmp.warn_depth));
                ++worse;
                notes.push_back("junction capacitance " + pf(s_c) + " against the original's " +
                                pf(o_c) + " on a common bias — " + load);
            } else {
                note_direction(Dir::Lower, o_c, s_c);
            }
        } else if (cj_bound_worse) {
            const ParamSpec spec{"junction_capacitance", Dir::Lower, 2.0, std::nullopt, false,
                                 false, nullptr};
            const ParamOutcome cmp = compare_numeric(spec, oc, sc);
            const char* v = cmp.verdict;
            params.push_back({{"name", "junction_capacitance"}, {"verdict", v}});
            demote();
            penalty += opt.gate_weight *
                       (v == FAIL ? kVerdictFailPenalty : warn_penalty(cmp.warn_depth));
            ++worse;
            notes.push_back("junction capacitance " + pf(*sc) + at_bias(svr) +
                            " against the original's " + pf(*oc) + " at " + bias(*ovr) +
                            " — Cj only falls as reverse bias rises, so at the original's bias "
                            "the substitute's is at least " + pf(*sc) +
                            (v == FAIL ? std::string("")
                                       : std::string(" (a lower bound: it may be more than 2x)")) +
                            "; " + load);
        } else if (cj_bound_pass) {
            params.push_back({{"name", "junction_capacitance"}, {"verdict", PASS}});
            note_direction(Dir::Lower, oc, sc);
        } else if (cj_basis_differs) {
            params.push_back({{"name", "junction_capacitance"}, {"verdict", UNVERIFIED}});
            params.push_back({{"name", "junction_capacitance_basis"}, {"verdict", UNVERIFIED}});
            notes.push_back(
                svr ? "junction capacitance quoted at different reverse voltages (original " +
                          pf(*oc) + " at " + bias(*ovr) + ", substitute " + pf(*sc) + " at " +
                          bias(*svr) +
                          ") — not directly comparable, Cj falls with reverse bias; confirm the "
                          "substitute's Cj at the original's bias from its datasheet"
                    : "the original's junction capacitance is " + pf(*oc) + " at " + bias(*ovr) +
                          "; the substitute's record states " + pf(*sc) +
                          " at no reverse voltage — not directly comparable; confirm its Cj at "
                          "the original's bias from the datasheet");
        } else if (oc && sc) {
            const ParamSpec spec{"junction_capacitance", Dir::Lower, 2.0, std::nullopt, false,
                                 false, nullptr};
            const ParamOutcome cmp = compare_numeric(spec, oc, sc);
            const char* v = cmp.verdict;
            params.push_back({{"name", "junction_capacitance"}, {"verdict", v}});
            if (v == FAIL || v == WARN) {
                demote();
                penalty += opt.gate_weight *
                           (v == FAIL ? kVerdictFailPenalty : warn_penalty(cmp.warn_depth));
                ++worse;
                notes.push_back("junction capacitance " + pf(*sc) + " against the original's " +
                                pf(*oc) + " — " + load);
            } else {
                note_direction(Dir::Lower, oc, sc);
            }
        } else if (oc) {
            params.push_back({{"name", "junction_capacitance"}, {"verdict", UNVERIFIED}});
            if (diode_cj_missing_caps(str(original, "technology"), num(original, "if_avg"))) {
                demote();
                penalty += opt.gate_weight * kVerdictFailPenalty;
                missing_required_data = true;
                notes.push_back("substitute's record carries no junction capacitance — the "
                                "original states " + pf(*oc) +
                                "; confirm it from the datasheet before this swap");
            } else {
                notes.push_back("substitute's record carries no junction capacitance — the "
                                "original states " + pf(*oc) +
                                "; a secondary rating for a " + str(original, "technology") +
                                " original, so it is noted, not graded — confirm it from the "
                                "datasheet if the circuit depends on it");
            }
        } else if (sc) {
            params.push_back({{"name", "junction_capacitance"}, {"verdict", UNVERIFIED}});
        }
    }

    // ── measured curves (owner rule 2026-11-14: Kelvin compares ALL existing graphs) ──
    // Every curve both records state, judged point by point with its quantity's scalar spec on
    // the overlap (curve_checks::run, CrossRefCurveChecks.hpp). A WARN or FAIL is a regression
    // on that axis exactly as the scalar's would be: demoted, penalised (the depth-scaled warn),
    // counted worse. UNVERIFIED (different conditions, no overlap, an unreadable curve) adds the
    // row and its note only — no penalty, no cap. Every row carries its note: the x where the
    // curves are worst (or closest to the limit) and both values there.
    for (const auto& cr : curve_checks::run(cat, original, cand)) {
        const char* v = cr.result.verdict;
        params.push_back({{"name", cr.row}, {"verdict", v}});
        notes.push_back(cr.result.note);
        if (v == std::string(FAIL) || v == std::string(WARN)) {
            demote();
            penalty += opt.gate_weight * (v == std::string(FAIL) ? kVerdictFailPenalty
                                                                 : warn_penalty(cr.result.warn_depth));
            ++worse;
        }
    }

    // ── zener voltage (zener originals) ──────────────────────────────────────
    // Vz IS the zener. Vrrm above only compares the marking as a HigherBetter rating, so a
    // 24 V zener came back drop_in / upgrade for a 22 V (21.2 V) one and 11-20 V zeners
    // drop_in / recommended for a 9.1 V one (Qarlos 2026-11-08). Rule (conservative, for
    // the owner to confirm):
    //  * the original's window is its stated breakdown band [vz_min, vz_max]; with no band
    //    on record, its marked/resolved Vz (vrrm) is the only datum and the window is that
    //    point +/- kZenerPointTol (1 %, well inside the ~8-10 % E24 step, so it separates
    //    neighbouring voltages and absorbs a band midpoint against a marked nominal).
    //  * the substitute's Vz (its nominal, else its band midpoint — what vrrm carries)
    //    outside that window: a different zener voltage, REJECTED.
    //  * inside, and the substitute's guaranteed band also inside: PASS.
    //  * inside, but its guaranteed band reaches outside the original's: FAIL (caps at
    //    major_review) — the part is not guaranteed to regulate where the circuit was
    //    designed to.
    //  * inside, substitute states no band against an original that does: UNVERIFIED (its
    //    note, above, names the window going unchecked).
    //  * inside, but the original states no band (a nominal only, or one edge): UNVERIFIED —
    //    a nominal is not a window (owner 2026-11-29, ABT #2625).
    //  * no Vz on either side: UNVERIFIED, and with no Vz on the substitute the grade is
    //    capped as missing required data.
    //  Every UNVERIFIED Vz caps the grade at minor_review (zener_vz_unverified; owner
    //  2026-11-29, ABT #2625: "Zener: Vz rules, no vrrm"). The 'vrrm' rating row is not graded
    //  for a zener (critical ratings below), so Vz is decided here alone and an unverified Vz
    //  is never drop_in. (Replaces the ABT #488 reading that an absent band is not a demotion.)
    // web/src/crossref.js pre-filters the pool at exactly these edges (kZenerEdgeTol, kZenerPointTol).
    const bool zener = cat == "diode" && o_tech == "zener";
    bool zener_off_nominal = false;
    if (zener) {
        constexpr double kZenerEdgeTol = 1e-3;   // rounding slack on a stated band edge
        constexpr double kZenerPointTol = 0.01;  // window of a band-less original
        const auto oc = num(original, "vrrm"), olo = num(original, "vz_min_V"),
                   ohi = num(original, "vz_max_V");
        const auto sc = num(cand, "vrrm"), slo = num(cand, "vz_min_V"),
                   shi = num(cand, "vz_max_V");
        const bool o_band = olo && ohi && *ohi >= *olo;
        const bool s_band = slo && shi && *shi >= *slo;
        std::optional<double> wlo, whi;
        if (o_band) {
            wlo = *olo * (1.0 - kZenerEdgeTol);
            whi = *ohi * (1.0 + kZenerEdgeTol);
        } else if (oc) {
            wlo = *oc * (1.0 - kZenerPointTol);
            whi = *oc * (1.0 + kZenerPointTol);
        }
        std::optional<double> s_center = sc;
        if (!s_center && s_band) s_center = 0.5 * (*slo + *shi);
        auto band = [](double lo, double hi) { return volts(lo) + "-" + volts(hi) + " V"; };
        // The test current each Vz is stated AT (owner 2026-11-21, C3): the same current (to
        // 0.1 %, print rounding) -> compared as below; different currents -> the Vz figures
        // are not on one basis, so the in-window verdict is UNVERIFIED and the grade capped at
        // minor_review (a Vz outside the window is still a different zener: the web pool
        // pre-filter drops it at exactly that edge); stated on one side only -> a note.
        const auto o_iz = num(original, "vz_test_current"), s_iz = num(cand, "vz_test_current");
        const bool iz_differs = o_iz && s_iz && std::fabs(*s_iz / *o_iz - 1.0) > 1e-3;
        auto ma = [](double a) {
            char b[32];
            std::snprintf(b, sizeof b, "%g mA", a * 1e3);
            return std::string(b);
        };
        const std::string o_window = o_band ? band(*olo, *ohi)
                                     : oc   ? volts(*oc) + " V (no band on record)"
                                            : std::string();
        if (!wlo) {
            params.push_back({{"name", "zener_voltage"}, {"verdict", UNVERIFIED}});
            zener_vz_unverified = true;
            demote();
            notes.push_back("the original's record states no zener voltage, so the substitute's "
                            "could not be compared — confirm the original's Vz from its datasheet "
                            "before this swap");
        } else if (!s_center) {
            params.push_back({{"name", "zener_voltage"}, {"verdict", UNVERIFIED}});
            zener_vz_unverified = true;
            notes.push_back("substitute's record states no zener voltage — the original's is " +
                            o_window + "; confirm it from the datasheet before this swap");
            demote();
            penalty += opt.gate_weight * kVerdictFailPenalty;
            missing_required_data = true;
        } else if (*s_center < *wlo || *s_center > *whi) {
            params.push_back({{"name", "zener_voltage"}, {"verdict", FAIL}});
            notes.push_back("zener voltage " + volts(*s_center) + " V is outside the original's " +
                            o_window + " — a different zener voltage, not a substitute");
            return reject("a different zener voltage");
        } else if (iz_differs) {
            params.push_back({{"name", "zener_voltage"}, {"verdict", UNVERIFIED}});
            zener_iz_unverified = true;
            zener_vz_unverified = true;
            demote();
            notes.push_back("zener voltages stated at different test currents (the original's "
                            "at " + ma(*o_iz) + ", the substitute's at " + ma(*s_iz) +
                            ") — Vz moves with the current, so the two are not compared; "
                            "confirm the substitute's Vz at the original's operating current "
                            "from its datasheet");
        } else if (o_band && s_band && (*slo < *wlo || *shi > *whi) &&
                   !zener_band_same_by_rounding(original, cand)) {
            params.push_back({{"name", "zener_voltage"}, {"verdict", FAIL}});
            demote();
            penalty += opt.gate_weight * kVerdictFailPenalty;
            ++worse;
            notes.push_back("the substitute guarantees Vz " + band(*slo, *shi) +
                            ", reaching outside the original's " + o_window +
                            " — not guaranteed to regulate where the circuit was designed to");
        } else if (o_band && !s_band) {
            // The substitute states no guaranteed band: inside the window at its nominal, but
            // nothing says it regulates there (owner 2026-11-29: a nominal is not a window).
            params.push_back({{"name", "zener_voltage"}, {"verdict", UNVERIFIED}});
            zener_vz_unverified = true;
            demote();
        } else if (!o_band) {
            // The original states only a nominal (or one edge): its "window" is a point, not a
            // guaranteed band, so nothing can be verified against it (owner 2026-11-29, ABT #2625:
            // DDZ33DSF states 32.3 V and no window). UNVERIFIED and capped.
            params.push_back({{"name", "zener_voltage"}, {"verdict", UNVERIFIED}});
            zener_vz_unverified = true;
            demote();
            notes.push_back("the original states a nominal Vz of " + volts(*oc) +
                            " V and no guaranteed band, so the substitute's Vz is not verified "
                            "against a window — confirm both Vz tolerances from the datasheets");
        } else {
            params.push_back({{"name", "zener_voltage"}, {"verdict", PASS}});
        }
        if (wlo && s_center && (o_iz.has_value() != s_iz.has_value()))
            notes.push_back(o_iz ? "the original's Vz is stated at " + ma(*o_iz) +
                                       "; the substitute's record states no test current, so "
                                       "the two Vz may not be on one basis — confirm its test "
                                       "current from the datasheet"
                                 : "the substitute's Vz is stated at " + ma(*s_iz) +
                                       "; the original's record states no test current, so "
                                       "the two Vz may not be on one basis — confirm the "
                                       "original's test current from its datasheet");
        // A substitute whose Vz lies inside the original's window but away from its nominal
        // is a different marked voltage, and the verdicts above say nothing about it: a 6.0 V
        // 1N5233B sat at the top edge of BZV55-C5V6's 5.2-6.0 V window, 7 % above its 5.6 V,
        // with no word (Qarlos bench 20680025). Note only — the verdict and grade are those
        // decided above; an offset within kZenerPointTol is the same marking.
        if (wlo && s_center && oc && *oc > 0.0 &&
            std::fabs(*s_center / *oc - 1.0) > kZenerPointTol) {
            // Owner 2026-11-13: such a part also RANKS after every exact-nominal zener — the
            // resistor near-value tier (value_differs sort key in cross_reference), not a
            // penalty another term could outweigh. Its grade and direction stay those
            // decided above (zener_off_nominal does not take the resistor's grade cap).
            zener_off_nominal = true;
            notes.push_back("the substitute's Vz " + volts(*s_center) + " V is " +
                            signed_pct(100.0 * (*s_center / *oc - 1.0)) +
                            " from the original's " + volts(*oc) + " V, inside its " + o_window +
                            " window but a different nominal — check the circuit tolerates "
                            "the shift");
        }
    }

    // ── forward-current basis (multi-die diode packages) ─────────────────────
    // SAS diode.json: for a package declared part.dieConfiguration 'dual', every electrical
    // value is PER DIODE (per leg), never the package total; a record that declares no
    // configuration is, by the schema, one die. A rating is only comparable on the same
    // basis, and the record is the only admissible witness of the basis — never the MPN.
    // Rule (Qarlos 2026-11-08, run 4 seed 20292785: MBRF1560CT, 15 A whole-device, graded
    // if_avg 'pass' against VFT2060C's 10 A per leg):
    //  * both sides state their configuration, or neither does: compared as stated (both
    //    per diode by the schema's definition);
    //  * one side states a MULTI-die package and the other states none: the other side's
    //    figure cannot be shown to be per leg — catalogue imports routinely omit the field on
    //    dual parts and copy the vendor table's whole-device current — so if_avg is
    //    UNVERIFIED, the grade is capped as missing required data (the current rating went
    //    unweighed, exactly as an unstated surge waveform caps a TVS) and the direction is
    //    unknown — UNLESS the verdict is the same under every reading of the unstated basis
    //    (see `settled` below), in which case it is compared as stated. Decision for the
    //    owner to confirm: the cap is major_review, the same as a rating the substitute does
    //    not state at all.
    bool current_basis_blind = false;
    std::string current_basis_note;
    if (cat == "diode") {
        const std::string odc = str(original, "die_configuration"),
                          sdc = str(cand, "die_configuration");
        auto multi = [](const std::string& c) { return !c.empty() && c != "single"; };
        const auto oi = num(original, "if_avg"), si = num(cand, "if_avg");
        const bool cand_basis_unknown = multi(odc) && sdc.empty();
        const bool orig_basis_unknown = multi(sdc) && odc.empty();
        // An unstated basis only ever moves a figure DOWN when it is brought to per leg (a
        // whole-device figure divides among the legs), so the stated number is the most
        // generous per-leg reading of it. A verdict that holds under every reading is not
        // unknown and is kept: a substitute whose figure FAILS even read as per leg (1 A
        // against 10 A per leg) fails, and one that PASSES against the original's figure
        // read as per leg (the strictest requirement it can mean) passes.
        std::optional<ScoreResult> best;
        if (oi && si && (cand_basis_unknown || orig_basis_unknown))
            for (const auto& r : critical_ratings(cat))
                if (std::string(r.key) == "if_avg")
                    best = score_directional(oi, si, r.mode, r.warn_factor, r.gate_factor);
        const bool settled = best && ((cand_basis_unknown && best->verdict == FAIL) ||
                                      (orig_basis_unknown && best->verdict == PASS));
        if (best && !settled) {
            auto amps = [](double v) {
                char b[32];
                std::snprintf(b, sizeof b, "%g A", v);
                return std::string(b);
            };
            auto side = [&](const std::string& who, const std::string& dc, double a) {
                return dc.empty() ? who + "'s " + amps(a) + " (its record states no die "
                                                            "configuration, so per leg or "
                                                            "whole device is unknown)"
                                  : who + "'s " + amps(a) + " per diode (a '" + dc +
                                        "' package)";
            };
            current_basis_note =
                "forward current not comparable: the " + side("original", odc, *oi) +
                " against the " + side("substitute", sdc, *si) +
                " — confirm the per-leg I_F(AV) of both from their datasheets before this swap";
        }
    }

    // ── critical ratings (Vds / Vrrm / rated voltage / Id / If) ──────────────
    for (const auto& r : critical_ratings(cat, diode_bridge_pair)) {
        // A varistor's energy rating is a datasheet rating of the disc / block MOVs only
        // (varistor_energy_applies): a multilayer chip varistor publishes none, so for any
        // other original the axis is not compared and nothing is penalised (owner 2026-11-15).
        if (cat == "varistor" && (std::string(r.key) == "energy_absorption" ||
                                  std::string(r.key) == "energy_absorption_2ms")) {
            if (!varistor_energy_applies(str(original, "technology"))) continue;
            const auto o10 = num(original, "energy_absorption"), s10 = num(cand, "energy_absorption"),
                       o2 = num(original, "energy_absorption_2ms"),
                       s2 = num(cand, "energy_absorption_2ms");
            const auto axis = varistor_energy_axis(std::string(r.key) == "energy_absorption_2ms",
                                                   o10.has_value(), s10.has_value(),
                                                   o2.has_value(), s2.has_value());
            if (axis == EnergyAxis::Skip) continue;
            if (axis == EnergyAxis::PulsesDiffer) {
                // Capped like a hard rating the substitute does not state: the original's was
                // not weighed.
                params.push_back({{"name", r.key}, {"verdict", UNVERIFIED}});
                hard_rating_unverified = true;
                energy_pulse_blind = true;
                char b[400];
                std::snprintf(b, sizeof b,
                              "energy rating not compared: the original states %g J for a %s "
                              "pulse, the substitute %g J for a %s pulse; ratings at different "
                              "pulses are not the same rating, so this hard rating is UNVERIFIED "
                              "and the swap cannot be a drop-in; confirm both at one pulse from "
                              "the datasheets",
                              o10 ? *o10 : *o2, o10 ? "10/1000 us" : "2 ms", s10 ? *s10 : *s2,
                              s10 ? "10/1000 us" : "2 ms");
                notes.push_back(b);
                continue;
            }
        }
        // A zener has no reverse-voltage rating: the diode extractor stores its breakdown
        // NOMINAL (Vz) under vrrm_rated, so a 'vrrm' row on a zener compares the same Vz number
        // a second time, as a rating. Its PASS granted drop_in while the zener_voltage row, the
        // one that grades Vz, said UNVERIFIED (ABT #2625: BZT52C4V7 drop_in for BZT52H-A4V7-QX
        // on a 'vrrm' pass of 4.7 V vs 4.7 V). Owner 2026-11-29, "Zener: Vz rules, no vrrm":
        //  * zener ORIGINAL: no 'vrrm' row at all; the zener block above grades Vz and its
        //    UNVERIFIED caps the grade (zener_vz_unverified);
        //  * zener SUBSTITUTE for a non-zener original: its record states no Vrrm (the number in
        //    the slot is its Vz), so the rating is read as unstated by the substitute — the
        //    hard-rating rule below then makes it UNVERIFIED and caps the grade.
        if (cat == "diode" && std::string(r.key) == "vrrm" && zener) continue;
        auto o = num(original, r.key), s = num(cand, r.key);
        if (cat == "diode" && std::string(r.key) == "vrrm" && str(cand, "technology") == "zener")
            s.reset();
        // An IGBT's continuous collector current (Alf 2026-12-08, ABT #3183): compared at the
        // highest case temperature BOTH records state. A 40 A-class part rated 80 A at 25 degC
        // passed for AIKW75N60CT (75 A at 100 degC) on the 25 degC figures alone. When no hot
        // (> 25 degC) temperature is common, the 25 degC comparison stands and a note names
        // the hot rating the other record cannot be held to.
        // A record that states Ic ONLY at a hotter case temperature (ABT #3648: modules rated
        // 1000 A at Tc = 100 degC, no 25 degC point) has no 25 degC figure, and the one-sided
        // rule below said its "record states none". A continuous rating falls as the case
        // heats, so a hot rating is a FLOOR on the same part's 25 degC rating: it settles the
        // comparison when the floor already covers the other side (a substitute's floor at or
        // above the original's 25 degC rating passes; an original's floor above the
        // substitute's 25 degC rating is a proven shortfall, scored against that floor) and
        // is named, not called "none", when it does not (`case_current_floor_note`).
        // A MOSFET's drain current (ABT #4196) goes the same way when either record states it in
        // the points form; two bare numbers are compared at 25 degC as before. When neither states
        // a 25 degC rating and no case temperature is common, the row is UNVERIFIED with a note
        // naming both sides (capped like a one-sided rating).
        std::string case_current_floor_note;
        const bool fet_points = cat == "mosfet" && std::string(r.key) == "id" &&
                                (mosfet_id_listed(original) || mosfet_id_listed(cand));
        if (fet_points || (cat == "igbt" && std::string(r.key) == "ic")) {
            const char* what = fet_points ? "drain current (Id)" : "collector current (Ic)";
            const char* sym = fet_points ? "Id" : "Ic";
            const auto op = fet_points ? mosfet_id_points(original) : igbt_ic_points(original),
                       sp = fet_points ? mosfet_id_points(cand) : igbt_ic_points(cand);
            std::optional<double> common_tc;
            for (const auto& [tc, a] : op)
                if (sp.count(tc) && (!common_tc || tc > *common_tc)) common_tc = tc;
            if (fet_points && !common_tc && !o && !s) {
                if (op.empty()) orig_unstated(r.key);
                params.push_back({{"name", r.key}, {"verdict", UNVERIFIED}});
                demote();
                current_rating_one_sided = true;
                // A continuous rating falls as the case heats: a substitute's rating at a cooler
                // case, already below the original's at a hotter one, is a proven shortfall. Said
                // in the note; the verdict stays with the rule above.
                std::string below;
                for (const auto& [to, ao] : op)
                    for (const auto& [ts, as] : sp)
                        if (below.empty() && ts < to && as < ao) {
                            char b[240];
                            std::snprintf(b, sizeof b,
                                          "; a continuous rating falls as the case heats, so at "
                                          "%g degC the substitute carries less than the original's "
                                          "%g A",
                                          to, ao);
                            below = b;
                        }
                notes.push_back("continuous drain current (Id) not compared: the original " +
                                mosfet_id_states(original) + "; the substitute " +
                                mosfet_id_states(cand) +
                                " — the records state no common case temperature, and ratings at "
                                "different temperatures are not the same rating" +
                                below +
                                "; confirm the drain current both carry from the datasheets before "
                                "this swap");
                continue;
            }
            if (common_tc && (*common_tc > 25.0 || (fet_points && *common_tc != 25.0))) {
                o = op.at(*common_tc);
                s = sp.at(*common_tc);
                char b[240];
                std::snprintf(b, sizeof b,
                              "continuous %s compared at Tc = %g degC, the "
                              "highest case temperature both records state: %g A against the "
                              "original's %g A",
                              what, *common_tc, *s, *o);
                notes.push_back(b);
            } else {
                auto hot = [&](const std::map<double, double>& pts, const char* whose,
                               const char* other) {
                    for (auto it = pts.rbegin(); it != pts.rend(); ++it) {
                        if (!(it->first > 25.0)) break;
                        char b[320];
                        std::snprintf(b, sizeof b,
                                      "%s states a continuous %s of %g A at "
                                      "Tc = %g degC; %s record states no rating at that case "
                                      "temperature, so %s is compared at 25 degC only — confirm "
                                      "the hot rating from the datasheets",
                                      whose, what, it->second, it->first, other, sym);
                        notes.push_back(b);
                        break;  // the hottest one names the gap
                    }
                };
                // Only a side that states its 25 degC rating is "compared at 25 degC"; a
                // hot-only side is handled by its floor below (ABT #3648).
                if (o) hot(op, "the original", "the substitute's");
                if (s) hot(sp, "the substitute", "the original's");
                // The largest rating stated at a hot (> 25 degC) case: the 25 degC floor.
                auto floor25 = [](const std::map<double, double>& pts) {
                    std::optional<std::pair<double, double>> f;  // {Tc, A}
                    for (const auto& [tc, a] : pts)
                        if (tc > 25.0 && (!f || a > f->second)) f = std::make_pair(tc, a);
                    return f;
                };
                char b[480];
                if (o && !s) {
                    if (const auto f = floor25(sp)) {
                        if (f->second >= *o) {
                            s = f->second;
                            std::snprintf(b, sizeof b,
                                          "the substitute states its continuous %s "
                                          "only at a hotter case: %g A at Tc = %g "
                                          "degC; a continuous rating falls as the case heats, so "
                                          "at 25 degC it carries at least that, at or above the "
                                          "original's %g A",
                                          what, f->second, f->first, *o);
                            notes.push_back(b);
                        } else {
                            std::snprintf(b, sizeof b,
                                          "the original states a continuous %s "
                                          "of %g A at 25 degC; the substitute states one "
                                          "only at a hotter case, %g A at Tc = %g degC — its 25 "
                                          "degC rating is at least that, but whether it reaches "
                                          "the original's is unknown; confirm it from the "
                                          "datasheet before this swap",
                                          what, *o, f->second, f->first);
                            case_current_floor_note = b;
                        }
                    }
                } else if (!o && s) {
                    if (const auto f = floor25(op)) {
                        if (*s < f->second) {
                            o = f->second;
                            std::snprintf(b, sizeof b,
                                          "the original states its continuous %s "
                                          "only at a hotter case: %g A at Tc = %g degC; a "
                                          "continuous rating falls as the case heats, so at 25 "
                                          "degC it carries at least that — the substitute's %g A "
                                          "at 25 degC is below it",
                                          what, f->second, f->first, *s);
                            notes.push_back(b);
                        } else {
                            std::snprintf(b, sizeof b,
                                          "the substitute states a continuous %s "
                                          "of %g A at 25 degC; the original states one only "
                                          "at a hotter case, %g A at Tc = %g degC — its 25 degC "
                                          "rating is at least that and may exceed the "
                                          "substitute's; confirm the original's 25 degC rating "
                                          "from its datasheet before this swap",
                                          what, *s, f->second, f->first);
                            case_current_floor_note = b;
                        }
                    }
                }
            }
        }
        // A MOSFET whose record rates its drain current only at an AMBIENT temperature (Alf
        // 2026-12-09; id_ambient / id_ambient_ta, read only when the record states no
        // case-referred Id). A case-referred Id and an ambient-referred one are different
        // ratings of different things (a T_C = 25 C figure is several times a board-mounted
        // T_A = 25 C one for the same die), so they are never compared as one:
        //  * both records state a case-referred Id: compared as before; an ambient figure is
        //    not read for either;
        //  * one states a case-referred Id, the other only an ambient one: the one-sided rule
        //    below (UNVERIFIED, capped at minor_review), its note naming both figures;
        //  * neither states a case-referred Id and both state ambient ones at a common
        //    ambient temperature: compared on those (same basis) at the highest such
        //    temperature (as the IGBT's Ic, ABT #3183), with a note saying so;
        //  * neither states a case-referred Id, and no ambient temperature is common or only
        //    one record states ambient ratings: UNVERIFIED, demoted and capped at
        //    minor_review like a one-sided current rating, with a note naming what each
        //    record states.
        if (cat == "mosfet" && std::string(r.key) == "id" && !o && !s) {
            const auto op = mosfet_id_ambient_points(original),
                       sp = mosfet_id_ambient_points(cand);
            std::optional<double> common_ta;
            for (const auto& [ta, a] : op)
                if (sp.count(ta) && (!common_ta || ta > *common_ta)) common_ta = ta;
            if (common_ta) {
                o = op.at(*common_ta);
                s = sp.at(*common_ta);
                char b[360];
                std::snprintf(b, sizeof b,
                              "continuous drain current (Id) compared on the ambient-referred "
                              "ratings both records state, at T_A = %g degC (the highest ambient "
                              "temperature both state; neither states a case-referred Id): %g A "
                              "against the original's %g A — the board mounting each rating "
                              "assumes is its own datasheet's",
                              *common_ta, *s, *o);
                notes.push_back(b);
            } else if (!op.empty() || !sp.empty()) {
                params.push_back({{"name", r.key}, {"verdict", UNVERIFIED}});
                demote();
                current_rating_one_sided = true;
                notes.push_back("continuous drain current (Id) not compared: the original " +
                                mosfet_id_states(original) + "; the substitute " +
                                mosfet_id_states(cand) +
                                (!op.empty() && !sp.empty()
                                     ? " — no ambient temperature is common to both, and "
                                       "ratings at different ambient temperatures are not the "
                                       "same rating"
                                     : "") +
                                "; confirm the drain current both carry from the datasheets "
                                "before this swap");
                continue;
            }
        }
        if (!o && !s) {
            both_unstated(r.key);  // owner 2026-11-14
            // Neither states a continuous Id, but a time-limited one is not "nothing stated"
            // (ABT #4046): name it. Never compared; no verdict.
            if (cat == "mosfet" && std::string(r.key) == "id")
                for (const json* p : {&original, &cand})
                    if (const std::string tr = transient_id_text(*p); !tr.empty())
                        notes.push_back(std::string(p == &cand ? "the substitute" : "the original") +
                                        " states only a time-limited drain current, " + tr +
                                        ", which is not a continuous rating (Id) and was not "
                                        "compared");
            continue;
        }
        if (!o && s && is_primary_rating(cat, r.key)) orig_unstated(r.key);
        if (!current_basis_note.empty() && std::string(r.key) == "if_avg") {
            params.push_back({{"name", r.key}, {"verdict", UNVERIFIED}});
            notes.push_back(current_basis_note);
            demote();
            penalty += opt.gate_weight * kVerdictFailPenalty;
            missing_required_data = true;
            current_basis_blind = true;
            continue;
        }
        auto v = score_directional(o, s, r.mode, r.warn_factor, r.gate_factor);
        // A TVS / ESD part's standoff cannot pass as a reverse voltage rating (ABT #4124, above).
        if (protection_for_other && std::string(r.key) == "vrrm" && v.verdict == PASS) {
            params.push_back({{"name", r.key}, {"verdict", UNVERIFIED}});
            hard_rating_unverified = true;
            continue;
        }
        // A MOSFET substitute that states a pulsed drain current and no continuous one (ABT #4127,
        // decision 2026-12-25: BSC120N03MS G, 39 A continuous, took AON2420, 32 A PULSED, as an
        // 'upgrade'). A part carries no more continuously than pulsed on the same mounting, so a
        // pulsed limit below the original's continuous rating WARNs, with both figures. Not a
        // FAIL: a pulsed rating can be stated for a board in free air. At or above it, nothing
        // is shown and the one-sided rule below stands.
        std::optional<double> pulsed_below;
        if (cat == "mosfet" && std::string(r.key) == "id" && o && !s)
            if (const auto p = num(cand, "id_pulsed"); p && *p < *o && !same_stated_value(*p, *o)) {
                pulsed_below = p;
                v.verdict = WARN;
                v.penalty = kVerdictWarnPenalty;
            }
        params.push_back({{"name", r.key}, {"verdict", v.verdict}});
        // A primary CURRENT rating stated by one record only (owner 2026-11-13, Y1). The
        // voltage ratings are hard (a substitute missing one rejects; an original missing one
        // is direction_blind below); the current ratings were silently UNVERIFIED, so a dual
        // whose dies state no Id (CSD88584Q5DC) came back drop_in either way round. Now:
        // UNVERIFIED, demoted, capped at minor_review (primary_unverified), and a note naming
        // the side that states it. No penalty and no direction change.
        if ((r.key == std::string("id") || r.key == std::string("if_avg") ||
             r.key == std::string("rectified_output_current") || r.key == std::string("ic")) &&
            (o.has_value() != s.has_value())) {
            static const std::map<std::string, const char*> kCur = {
                {"id", "continuous drain current (Id)"},
                {"if_avg", "average forward current (If(AV))"},
                {"rectified_output_current", "bridge rectified output current (Io)"},
                {"ic", "continuous collector current (Ic)"}};
            const char* what = kCur.at(r.key);
            char b[96];
            std::snprintf(b, sizeof b, "%g A", o ? *o : *s);
            current_rating_one_sided = true;
            demote();
            // The silent side may still state an AMBIENT-referred drain current (the dies'
            // ambientRatings, id_ambient_curves): "states none" read as no current at all
            // (Qarlos r34, seed 36075188: AON2803, 3.8 A per die at 25 degC ambient, against
            // SiS415DNT's 35 A). A different basis from a case-rated Id, so the verdict is
            // unchanged; the note names what that record does state.
            std::string ambient;
            if (r.key == std::string("id")) {
                const json& silent = o ? cand : original;
                // A T_A-only record's own ambient Id points (Alf 2026-12-09) are the figures
                // to name; the curves are read for records that state none.
                if (const auto pts = mosfet_id_ambient_points(silent); !pts.empty())
                    ambient = " (it states only ambient-referred ratings, " +
                              ambient_id_text(pts) +
                              " — not the same basis as a case-rated Id)";
                // Only time-limited ratings (ABT #4046): BSL802SN's 7.5 A holds for 5 s, and the
                // curve below quoted it as an ambient rating with no limit.
                if (const std::string tr = transient_id_text(silent);
                    ambient.empty() && !tr.empty())
                    ambient = " (it states only a time-limited ambient rating, " + tr +
                              " — not a continuous rating)";
                if (auto it = silent.find("id_ambient_curves");
                    ambient.empty() && it != silent.end() && it->is_array())
                    for (const auto& c : *it) {
                        // A curve stating a duration is time-limited, not a continuous rating.
                        if (const auto cd = c.find("conditions");
                            cd != c.end() && cd->is_object() && cd->contains("duration"))
                            continue;
                        const auto xs = c.find("x"), ys = c.find("y");
                        if (xs == c.end() || ys == c.end() || !xs->is_array() || !ys->is_array() ||
                            xs->empty() || xs->size() != ys->size() || !(*xs)[0].is_number() ||
                            !(*ys)[0].is_number())
                            continue;
                        char ab[160];
                        std::snprintf(ab, sizeof ab,
                                      " (it states only an ambient-referred rating, %.3g A at "
                                      "%g degC ambient — not the same basis as a case-rated Id)",
                                      (*ys)[0].get<double>(), (*xs)[0].get<double>());
                        ambient = ab;
                        break;
                    }
            }
            if (!case_current_floor_note.empty())
                notes.push_back(case_current_floor_note);  // names the hot-only rating (ABT #3648)
            else if (pulsed_below) {
                char pb[32];
                std::snprintf(pb, sizeof pb, "%g A", *pulsed_below);
                notes.push_back(std::string("the substitute's PULSED drain current limit, ") + pb +
                                ", is below the original's continuous drain current (Id) of " + b +
                                "; its record states no continuous rating" + ambient +
                                " — it is unlikely to carry the original's current; confirm its "
                                "continuous rating and the mounting both figures assume from the "
                                "datasheets before this swap");
            } else
            notes.push_back(o ? std::string("the original states a ") + what + " of " + b +
                                    "; the substitute's record states none" + ambient +
                                    " — whether it "
                                    "carries the original's current is unknown; confirm its "
                                    "rating from the datasheet before this swap"
                              : std::string("the substitute states a ") + what + " of " + b +
                                    "; the original's record states none" + ambient +
                                    ", so it could not be "
                                    "weighed against the original's requirement — confirm the "
                                    "original's rating from its datasheet before this swap");
        }
        if (r.hard && o && !s) {
            static const std::map<std::string, const char*> kHard = {
                {"vds", "drain-source voltage rating (Vds)"},
                {"vrrm", "reverse voltage rating (Vrrm)"},
                {"voltage", "rated voltage"},
                {"vces", "collector-emitter voltage rating (Vces)"},
                {"vceo", "collector-emitter voltage rating (Vceo)"},
                {"max_continuous_dc_voltage", "maximum continuous DC voltage"},
                {"max_continuous_ac_voltage", "maximum continuous AC voltage"},
                {"energy_absorption", "energy rating"},
                {"energy_absorption_2ms", "single-pulse energy rating (2 ms)"}};
            const auto it = kHard.find(r.key);
            hard_rating_unverified = true;
            const std::string gone = withdrawn_rating_text(cat, r.key, cand);  // ABT #4125
            notes.push_back(std::string("the original states a ") +
                            (it != kHard.end() ? it->second : r.key) +
                            (gone.empty() ? std::string("; the substitute's record states none")
                                          : "; the substitute's rating " + gone) +
                            " — this hard rating is "
                            "UNVERIFIED, so the swap cannot be a drop-in; confirm it from the "
                            "datasheet");
        }
        // A shortfall that is not a rejection must say so (Qarlos r13 seed 25078643: the
        // 600 V SiHL033N60SF for the 650 V FCH023N65S3L4 carried a 'warn' Vds row and no
        // word about it, so it read as a mild review). The verdict, penalty and grade are
        // unchanged; this is the note. A protection diode's standoff (its vrrm) is skipped:
        // the standoff-band rule above already notes every standoff below the original's.
        if ((v.verdict == WARN || (v.verdict == FAIL && !(r.hard && o))) && o && s &&
            !(protection && std::string(r.key) == "vrrm")) {
            const auto [what, unit] = critical_rating_name(r.key);
            char b[320];
            std::snprintf(b, sizeof b, "%s %g %s against the original's %g %s (%s)", what, *s,
                          unit, *o, unit, signed_pct(100.0 * (*s / *o - 1.0)).c_str());
            const bool voltage = std::string(unit) == "V";
            notes.push_back(std::string(b) +
                            (voltage ? " — below the original's rating: less margin to the "
                                       "circuit's peak voltage and its transients; confirm the "
                                       "application's worst-case voltage is covered"
                                     : " — below the original's rating: less margin at the "
                                       "circuit's current; confirm the application's "
                                       "worst-case current and thermal margin are covered"));
        }
        if (v.verdict == FAIL) {
            if (r.hard && o) {
                const auto [what, unit] = critical_rating_name(r.key);
                return reject(s ? rating_shortfall_reason(what, unit, *o, *s)
                                : std::string("a critical rating does not cover the original's — ") +
                                      what);
            }
            demote();
            penalty += opt.gate_weight * v.penalty;
        } else if (v.verdict == WARN) {
            demote();
            penalty += opt.gate_weight * v.penalty;
        } else {
            penalty += opt.overdim_weight * overdim_penalty(o, s);
            // A protection diode's standoff has its own above-band rule (standoff_band).
            if (v.verdict == PASS && r.mode == Mode::HigherBetter &&
                !(protection && std::string(r.key) == "vrrm"))
                gross_over_rating(r.key, o, s);
        }
        if (v.verdict == WARN || v.verdict == FAIL)
            ++worse;  // a shortfall verdict is a regression, inside the neutral band or not
        else if (!(protection && std::string(r.key) == "vrrm"))
            // A protection diode's standoff is the rail it guards, not a margin: a 12 V
            // standoff part on a 5.5 V line clamps later, which is no upgrade (ABT #2034).
            note_direction(r.mode == Mode::HigherBetter ? Dir::Higher : Dir::Lower, o, s);
        if (r.hard && !o && s) {
            direction_blind = true;
            blind_axes.push_back(param_label(r.key));
        }
    }

    // ── diode package topology (die configuration / internal connection) ─────
    // How many die a package holds and how they are bonded inside it fix its pinout and the
    // circuit it forms: a common-cathode centre-tap rectifier is not a common-anode one, a
    // series pair (BAV99) is neither, and a single diode is not a dual. Rule (coordinator,
    // Qarlos 2026-11-08 round 2), applied to each field separately, from the record only —
    // never inferred from the MPN or the package:
    //  * both sides state it and the values differ: FAIL, the candidate is rejected, and the
    //    note names both — the topology is not interchangeable;
    //  * one side states it and the other does not: UNVERIFIED with a note, and the grade is
    //    capped below drop_in (minor_review). It adds no further penalty or cap where the
    //    forward-current basis rule above has already capped the row for the same silence;
    //  * neither side states it: silent (the overwhelming majority of the catalogue).
    // Decision for the owner to confirm: a stated 'single' against an unstated configuration
    // is UNVERIFIED too, although the schema reads an absent dieConfiguration as one die.
    //
    // MOSFETs (owner 2026-11-13): die configuration (single / dual / complementary) is graded
    // by the same rule. A dual's ratings are per die, a complementary part holds an n- and a
    // p-channel die, and either one has a different pinout from a single die — so a
    // single-die substitute for a dual original is not a drop_in. Single-die MOSFET records
    // state no configuration, so that case lands in the one-sided branch: UNVERIFIED, capped
    // at minor_review.
    bool topology_unverified = false;
    // A BJT's die configuration and internal connection (Alf 2026-12-09): a dual is read from
    // its identical dies like a MOSFET dual, and graded the same way.
    if (cat == "diode" || cat == "mosfet" || cat == "bjt") {
        struct Field {
            const char* key;
            const char* label;
        };
        std::vector<Field> fields{{"die_configuration", "die configuration"}};
        // MOSFET internal connection (halfBridge / independent / commonDrain), owner
        // 2026-11-13 V2: the same rule as the diode one, field for field.
        fields.push_back({"internal_connection", "internal connection"});
        for (const Field f : fields) {
            const std::string o = str(original, f.key), s = str(cand, f.key);
            if (o.empty() && s.empty()) continue;
            if (!o.empty() && !s.empty()) {
                if (o == s) {
                    params.push_back({{"name", f.key}, {"verdict", PASS}});
                    continue;
                }
                params.push_back({{"name", f.key}, {"verdict", FAIL}});
                notes.push_back(std::string(f.label) + " differs: the original is '" + o +
                                "', the substitute '" + s +
                                "' — a different package topology and pinout, not a substitute");
                return reject(cat == "diode" ? "a different diode package topology"
                              : cat == "bjt" ? (std::string(f.key) == "internal_connection"
                                                    ? "a different BJT internal connection"
                                                    : "a different BJT die configuration")
                              : std::string(f.key) == "internal_connection"
                                  ? "a different MOSFET internal connection"
                                  : "a different MOSFET die configuration");
            }
            params.push_back({{"name", f.key}, {"verdict", UNVERIFIED}});
            notes.push_back(o.empty()
                                ? "the substitute's record states " + std::string(f.label) + " '" +
                                      s + "' and the original's states none — confirm the "
                                      "original's package topology and pinout match"
                                : "the original's record states " + std::string(f.label) + " '" +
                                      o + "' and the substitute's states none — confirm the "
                                      "substitute's package topology and pinout from its "
                                      "datasheet");
            if (!current_basis_blind && !topology_unverified) {
                demote();
                penalty += opt.gate_weight * kVerdictWarnPenalty;
            }
            topology_unverified = true;
        }
    }
    // Diode count (owner 2026-11-13, AA1; SAS bcc7a93 electrical.numberOfElements /
    // dies[]): how many diodes the package holds is an identity like the die configuration —
    // an 8-line ESD array is not a 4-line one, whatever their per-line ratings. Graded only
    // when at least one record STATES a count; a stated 'dual' without one is 2 and a stated
    // 'single' is 1, because SAS defines them so (an absent configuration is not read as
    // one). Same rule as above: both known and different -> rejected; one side known ->
    // UNVERIFIED, capped as the die configuration is (no second penalty where that row, or
    // the forward-current basis, already capped for the same silence).
    if (cat == "diode" && (num(original, "number_of_elements") || num(cand, "number_of_elements"))) {
        auto count_of = [](const json& p) -> std::optional<double> {
            if (auto n = num(p, "number_of_elements")) return n;
            const std::string dc = str(p, "die_configuration");
            if (dc == "dual") return 2.0;
            if (dc == "single") return 1.0;
            return std::nullopt;
        };
        const auto o = count_of(original), s = count_of(cand);
        auto n_str = [](double v) {
            char b[32];
            std::snprintf(b, sizeof b, "%g", v);
            return std::string(b);
        };
        if (o && s) {
            if (*o == *s) {
                params.push_back({{"name", "number_of_elements"}, {"verdict", PASS}});
            } else {
                params.push_back({{"name", "number_of_elements"}, {"verdict", FAIL}});
                notes.push_back("number of diodes differs: the original holds " + n_str(*o) +
                                ", the substitute " + n_str(*s) +
                                " — a different package and pinout, not a substitute");
                return reject("a different number of diodes in the package");
            }
        } else {
            params.push_back({{"name", "number_of_elements"}, {"verdict", UNVERIFIED}});
            notes.push_back(o ? "the original's record states " + n_str(*o) +
                                    " diodes in the package and the substitute's states no "
                                    "count — confirm the substitute's diode count and pinout "
                                    "from its datasheet"
                              : "the substitute's record states " + n_str(*s) +
                                    " diodes in the package and the original's states no "
                                    "count — confirm the original's diode count and pinout match");
            if (!current_basis_blind && !topology_unverified) {
                demote();
                penalty += opt.gate_weight * kVerdictWarnPenalty;
            }
            topology_unverified = true;
        }
    }

    // Lead counts of the two stated cases (ABT #4050, decided 2026-12-24: a NOTE, no verdict, no
    // penalty). BZX84C3V6S (SOT363, a dual zener its record does not mark as one) took the
    // two-lead BZX384C3V6 with nothing said: both records silent on the element count gives no
    // row. Only for cases diode_case_leads knows, and only while a side's count is unstated.
    if (cat == "diode") {
        auto count_stated = [](const json& p) {
            const std::string dc = str(p, "die_configuration");
            return num(p, "number_of_elements").has_value() || dc == "dual" || dc == "single";
        };
        const bool o_n = count_stated(original), s_n = count_stated(cand);
        const std::string oc = str(original, "case_code"), sc = str(cand, "case_code");
        const auto ol = diode_case_leads(oc), sl = diode_case_leads(sc);
        if (ol && sl && *ol != *sl && !(o_n && s_n))
            notes.push_back("the cases have different lead counts: the original's " + oc + " has " +
                            std::to_string(*ol) + ", the substitute's " + sc + " has " +
                            std::to_string(*sl) + ", and " +
                            (!o_n && !s_n ? std::string("neither record states")
                             : !o_n       ? std::string("the original's record does not state")
                                          : std::string("the substitute's record does not state")) +
                            " how many diodes the package holds — confirm the diode count and the "
                            "pinout from the datasheets before this swap");
    }

    // ── temperature grade tie-break when the original states none ───────────
    if (cat == "capacitor" && !num(original, "temp_max_C")) {
        if (const auto t = num(cand, "temp_max_C"); t && *t < 125.0)
            penalty += kUnknownTempGradePenaltyPerC * (125.0 - *t);
    }

    // ── operating-point requirements (the circuit, not the original) ────────
    for (const auto& [key, need] : opt.requirements) {
        const auto s = num(cand, key.c_str());
        const std::string label = param_label(key);
        char buf[160];
        if (!s) {
            params.push_back({{"name", "required_" + key}, {"verdict", WARN}});
            std::snprintf(buf, sizeof buf, "%s not stated — cannot confirm it meets the circuit's %g",
                          label.c_str(), need);
            notes.emplace_back(buf);
            missing_required_data = true;
            demote();
            penalty += opt.gate_weight * kVerdictWarnPenalty;
            continue;
        }
        if (*s < need) {
            params.push_back({{"name", "required_" + key}, {"verdict", FAIL}});
            std::snprintf(buf, sizeof buf, "%s %g is below the circuit's requirement of %g",
                          label.c_str(), *s, need);
            notes.emplace_back(buf);
            return reject("does not meet the circuit's operating-point requirement");
        }
        params.push_back({{"name", "required_" + key}, {"verdict", PASS}});
        penalty += opt.overdim_weight * overdim_penalty(need, s);
    }

    // ── mount type ───────────────────────────────────────────────────────────
    const std::string o_pkg = str(original, "package").empty() ? str(original, "case_code")
                                                               : str(original, "package");
    const std::string s_pkg =
        str(cand, "package").empty() ? str(cand, "case_code") : str(cand, "package");
    // Mount type: an SMD part cannot stand in for a leaded one. Skipped for
    // categories whose package strings vary too much by series to classify.
    // This is the ONE mount comparison for every family, connectors included. A
    // connector's board attach is CONAS mechanical.mountingStyle (smt / tht / pressFit /
    // skedd / panel / cable), which its spec carries under `mounting`; every other
    // family's explicit assembly type travels as `mount`. compare_mount classifies the
    // connector classes too (normalize_mount), so a press-fit part against an SMT one is
    // Incompatible here rather than in a parallel connector-only key that pushed a second
    // 'mounting' verdict and a second note for the same pair.
    const bool connector = cat == "connector";
    const char* mount_key = connector ? "mounting" : "mount";
    const std::string o_mt = str(original, mount_key), s_mt = str(cand, mount_key);
    // Magnetics and chip beads are off the generic gate because their case strings ("No
    // Tabs", "With Tabs", "Nonstandard", "2.5x2.0") do not classify. That skip also threw away
    // the mount the record STATES (MAS mechanical.mounting / assemblyType): a THT axial TDK
    // B78108S1562K000 came back minor_review for an SMT M83446/10-95FJ with no mount note
    // (Qarlos 2026-11-09, seed 22146231). Rule: for these two categories the gate runs on the
    // EXPLICIT mounts alone — package strings are never classified — with the shared outcome:
    // both stated and different rejects, one stated and the other not caps the grade.
    // Diodes and MOSFETs are off the generic gate for the same reason (mount_gate_applies:
    // series-specific package strings), and that skip discarded their STATED mount too: an
    // smt diode and a tht one compared as the same mount, so a through-hole substitute never
    // graded below a same-mount SMD one on its mount (ABT #2624). Owner 2026-11-29: "SMD<->THT
    // is a FAIL" — a STATED SMD <-> through-hole change is a mount FAIL in every family; an
    // unstated mount on either side stays UNVERIFIED. So they take the explicit-mount rule too.
    const bool explicit_mount_only =
        cat == "magnetic" || cat == "chipBead" || cat == "diode" || cat == "mosfet";
    const std::string o_mpkg = explicit_mount_only ? std::string() : o_pkg;
    const std::string s_mpkg = explicit_mount_only ? std::string() : s_pkg;
    // Name what each side's class was read from — its EXPLICIT assembly type when the
    // record states one, its package string otherwise (mount_class's order). Always
    // quoting the packages printed a half-empty "mount type incompatible:  -> 8x8x10"
    // for the many records that state a mount type but carry no package string.
    auto mount_src = [](const std::string& mt, const std::string& pkg) {
        return !normalize_mount(mt).empty() ? mt : pkg;
    };
    // For every other family the mount is part of the physical fit and goes with
    // check_footprint. A connector's board attach is an IDENTITY of the part (owner's rule,
    // 2026-11-09): it is compared even when the caller switches the footprint check off.
    if (connector || opt.check_footprint) {
        const MountMatch mount_match = (mount_gate_applies(cat) || explicit_mount_only)
                                           ? compare_mount(o_mt, s_mt, o_mpkg, s_mpkg)
                                           : MountMatch::Same;
        if (mount_match == MountMatch::Incompatible) {
            params.push_back({{"name", "mounting"}, {"verdict", FAIL}});
            if (connector) {
                // A press-fit part needs a press and plated holes sized for it, an SMT one a
                // reflow pass on pads: a different board process, not a parameter.
                notes.push_back("board mount differs: " + mount_src(o_mt, o_pkg) + " -> " +
                                mount_src(s_mt, s_pkg) +
                                " — a different board-attach process, not a drop-in");
                return reject("board mount differs (a different board-attach process)");
            }
            notes.push_back("mount type incompatible: " + mount_src(o_mt, o_mpkg) + " -> " +
                            mount_src(s_mt, s_mpkg));
            return reject("mount type incompatible (a different board-mount process)");
        }
        // A bare die against a packaged part, either way round (ABT #3763; after the stated-mount
        // rejection above, which keeps its own note when both mounts are stated and differ): a
        // die is wire-bonded or flip-chip attached, not reflowed on a land or soldered through
        // holes, so this is a different board-attach process — the stated SMD <-> through-hole rule (R5, owner
        // 2026-11-29): a FAIL on the mount row and a rejection. Decided on the package / case
        // each record states (is_bare_die_package). When the other record states no package,
        // case or mount at all, nothing establishes that it is packaged: a WARN on the mount
        // row with a note, capped at major_review (bare_die_unstated) — never minor_review or
        // better, the bare die's own nature being on record. Two dies: no rule here.
        const bool o_die = is_bare_die_package(o_pkg), s_die = is_bare_die_package(s_pkg);
        if (o_die != s_die) {
            const std::string& other_pkg = o_die ? s_pkg : o_pkg;
            const std::string& other_mt = o_die ? s_mt : o_mt;
            const std::string die_side = o_die ? "the original" : "the substitute";
            const std::string die_pkg = o_die ? o_pkg : s_pkg;
            if (!other_pkg.empty() || !normalize_mount(other_mt).empty()) {
                params.push_back({{"name", "mounting"}, {"verdict", FAIL}});
                notes.push_back("bare die against a packaged part: " + die_side + " is sold as \"" +
                                die_pkg + "\" (an unpackaged die), the " +
                                (o_die ? "substitute" : "original") + " is " +
                                mount_src(other_mt, other_pkg) +
                                " — a die is bonded, not soldered to a land; a different "
                                "board-attach process, not a substitute");
                return reject("bare die against a packaged part (a different board-attach "
                              "process)");
            }
            params.push_back({{"name", "mounting"}, {"verdict", WARN}});
            demote();
            penalty += opt.footprint_weight * kVerdictWarnPenalty;
            bare_die_unstated = true;
            notes.push_back(die_side + " is sold as \"" + die_pkg +
                            "\" (an unpackaged die); the " +
                            (o_die ? "substitute's" : "original's") +
                            " record states no package, case or mount — if it is a packaged part "
                            "this is a different board-attach process; confirm both from the "
                            "datasheets");
        }
        const std::string o_cls = mount_class(o_mt, o_mpkg), s_cls = mount_class(s_mt, s_mpkg);
        // A connector's board attach is one of its identity rows in the verdict table, so a
        // match is reported, not left blank (the other families keep a silent match).
        if (connector && mount_match == MountMatch::Same && !o_cls.empty() && !s_cls.empty())
            params.push_back({{"name", "mounting"}, {"verdict", PASS}});
        if (connector && mount_match == MountMatch::Unknown &&
            (!o_cls.empty() || !s_cls.empty())) {
            // One record states its board attach and the other does not: whether it goes on
            // the same board process is unknown, so the swap cannot be called a drop-in —
            // WT16PRD8CD (no mountingStyle, no pitch) came back drop_in for an SMT Samtec
            // original. Capped like an unverified footprint (minor_review).
            params.push_back({{"name", "mounting"}, {"verdict", UNVERIFIED}});
            mount_unverified = true;
            // A gap toward the several-gaps cap only when the original states the board
            // mount (owner 2026-11-13, W1).
            if (!o_cls.empty()) connector_identity_gaps.push_back("board mount");
            notes.push_back(!o_cls.empty()
                                ? "the original is " + mount_src(o_mt, o_pkg) +
                                      "-mounted; the substitute's record states no board mount — "
                                      "confirm it uses the same board-attach process"
                                : "the original's record states no board mount; the substitute "
                                  "is " + mount_src(s_mt, s_pkg) + "-mounted — confirm it uses the same "
                                  "board-attach process");
        } else if (!bare_die_unstated && mount_match == MountMatch::Unknown &&
                   (!o_cls.empty() || !s_cls.empty())) {
            // (A bare die against an unstated package already has its mount row: ABT #3763.)
            // One record states its mount and the other does not: not on record is not
            // compatible — SMD vs through-hole is a different board process. Capped like
            // an unverified footprint. (Neither stating one leaves the axis silent, the
            // same known-vs-absent rule the height axis follows.)
            params.push_back({{"name", "mounting"}, {"verdict", UNVERIFIED}});
            // A magnetic or chip bead whose ORIGINAL establishes no mount class (owner
            // 2026-12-08, ABT #3263, the ABT #2824 ladder): every candidate's mount is then
            // equally unverified, and a candidate stating none takes no row at all, so capping
            // the one that states its mount graded it below the ones that state nothing
            // (SPM10054T-6R8M-HZR, smt, minor_review behind drop_in parts with no mount on
            // record for Sumida WMC0840T150DS-6R8MC; Qarlos r40-42 seed 40683264). The row and
            // the note stay; the cap applies only when the original's mount is established.
            if (!((cat == "magnetic" || cat == "chipBead") && o_cls.empty()))
                mount_unverified = true;
            // Report what the record SAYS: a stated mount Kelvin does not classify (CAS
            // "Screw Type", "Chassis Mount") is quoted as stated, never called "not stated" —
            // the note contradicted the record when Snap-In was unclassified (Qarlos 2026-11-09).
            auto said = [](const std::string& cls, const std::string& mt) {
                if (!cls.empty()) return cls;
                if (!mt.empty()) return "\"" + mt + "\" (not classifiable as SMD or through-hole)";
                return std::string("not stated");
            };
            notes.push_back("mount type not established (original: " + said(o_cls, o_mt) +
                            ", substitute: " + said(s_cls, s_mt) +
                            ") — confirm SMD vs through-hole from the datasheets");
        }
    }

    // ── leaded form: axial vs radial (capacitors) ───────────────────────────
    // A leaded body's form is its land pattern: an axial part lies along the board with a
    // lead out of each end (holes a body length plus bends apart), a radial one stands with
    // both leads out of one face (holes at its lead spacing). Neither fits the other's holes,
    // whatever the two bodies measure. KEMET C322C270JAG5TA (radial, 5.08 mm) took axial
    // A330J15C0GL5TAA parts with no form-factor note, and the axial M39003/01-2751/PR took
    // radial molded T378 tantalums graded "one case size larger" (Qarlos 2026-11-09, seeds
    // 21517857 / 20994212). Rule (land identity, the connector-orientation treatment):
    //   * both records state a form and it differs -> FAIL with a note (a different land);
    //   * one states a form and the other does not, and the other is not an established SMD
    //     part (that mismatch is the mount gate's) -> UNVERIFIED, noted, capped below drop_in;
    //   * neither states one -> silent (identical for every candidate).
    bool lead_form_unverified = false;
    if (cat == "capacitor" && opt.check_footprint) {
        const std::string o_lf = str(original, "lead_form"), s_lf = str(cand, "lead_form");
        if (!o_lf.empty() && !s_lf.empty()) {
            if (o_lf != s_lf) {
                params.push_back({{"name", "lead_form"}, {"verdict", FAIL}});
                demote();
                penalty += opt.footprint_weight * kEstablishedFootprintMismatchPenalty;
                notes.push_back("leaded form differs: the original is " + o_lf +
                                "-leaded, the substitute " + s_lf +
                                "-leaded — a different land pattern (hole positions), not a "
                                "drop-in");
            } else {
                params.push_back({{"name", "lead_form"}, {"verdict", PASS}});
            }
        } else if (!o_lf.empty() || !s_lf.empty()) {
            const bool other_smd = mount_class(o_lf.empty() ? o_mt : s_mt,
                                               o_lf.empty() ? o_pkg : s_pkg) == "smd";
            if (!other_smd) {
                lead_form_unverified = true;
                params.push_back({{"name", "lead_form"}, {"verdict", UNVERIFIED}});
                demote();
                notes.push_back(!o_lf.empty()
                                    ? "the original is " + o_lf +
                                          "-leaded; the substitute's record states no axial / "
                                          "radial form — confirm its lead form from the datasheet"
                                    : "the substitute is " + s_lf +
                                          "-leaded; the original's record states no axial / "
                                          "radial form — confirm both lead forms match");
            }
        }
    }

    // ── terminal form: wire leads, snap-in pins, screw terminals (capacitors) ──
    // A snap-in can and a wire-leaded one are the same mount class (leaded) and the same lead form
    // (radial), so nothing above told them apart: RARE3471M1HJ25300T (THT, 0.8 mm wire leads) took
    // the snap-in MAL205659471E3 and RARE3331M2RK35300T the MAL205722331E3 family with no word on
    // it (ABT #3339 / #3406). Rule: both stated and different -> WARN with a note, demoted
    // (minor_review through any_warn); one side not stated -> UNVERIFIED with a note, no demotion
    // and no cap; neither stated -> silent. An SMD side is the mount gate's. A wire-leaded side
    // against a record the lead-form rule above already reported as stating no axial / radial form
    // is the same missing fact, so it is not reported twice.
    if (cat == "capacitor" && opt.check_footprint) {
        const TerminalForm o_tf = parse_terminal_form(str(original, "terminal_form")),
                           s_tf = parse_terminal_form(str(cand, "terminal_form"));
        const bool o_stated = o_tf != TerminalForm::NotStated,
                   s_stated = s_tf != TerminalForm::NotStated;
        auto named = [](TerminalForm f) {
            switch (f) {
                case TerminalForm::Leaded: return "wire-leaded";
                case TerminalForm::SnapIn: return "a snap-in part";
                case TerminalForm::Screw: return "a screw-terminal part";
                case TerminalForm::NotStated: break;
            }
            throw std::logic_error("a terminal form that is not stated has no name");
        };
        if (o_stated && s_stated) {
            params.push_back({{"name", "terminal_form"}, {"verdict", o_tf == s_tf ? PASS : WARN}});
            if (o_tf != s_tf) {
                demote();
                notes.push_back(std::string("terminal form differs: the original is ") +
                                named(o_tf) + ", the substitute is " + named(s_tf) +
                                " — different terminals and board holes; check the land pattern in "
                                "both datasheets");
            }
        } else if (o_stated || s_stated) {
            const TerminalForm stated = o_stated ? o_tf : s_tf;
            const bool other_smd =
                mount_class(o_stated ? s_mt : o_mt, o_stated ? s_pkg : o_pkg) == "smd";
            const bool reported = lead_form_unverified && stated == TerminalForm::Leaded;
            if (!other_smd && !reported) {
                params.push_back({{"name", "terminal_form"}, {"verdict", UNVERIFIED}});
                notes.push_back(std::string("the ") + (o_stated ? "original" : "substitute") +
                                " is " + named(stated) + "; the " +
                                (o_stated ? "substitute" : "original") +
                                "'s record does not state its terminal form — confirm it from the "
                                "datasheet");
            }
        }
    }

    // ── flexible termination (capacitors; Alf 2026-12-03, ABT #2783) ─────────
    // KEMET's C1210X123F5JAC7800 (FT-CAP) took standard parts with no word on the termination it
    // was chosen for. Decided on the stated construction only (CAS part.termination):
    //   * flexible -> standard: WARN, demoted with the warn penalty, a board-flex note, and the
    //     grade capped at major_review (flexible_termination_lost);
    //   * standard -> flexible: PASS, counted as better;
    //   * the same construction: PASS; either side unstated: no row and no note.
    if (cat == "capacitor") {
        auto termination = [](const json& j) -> CapacitorTermination {
            const auto it = j.find("termination");
            if (it == j.end() || it->is_null()) return CapacitorTermination::Unstated;
            const auto t = it->is_string() ? capacitor_termination_from(it->get<std::string>())
                                           : std::nullopt;
            if (!t)
                throw std::invalid_argument("cross_reference: '" + str(j, "mpn") +
                                            "' termination " + it->dump() +
                                            " is not standard / flexible or null");
            return *t;
        };
        const CapacitorTermination o_t = termination(original), s_t = termination(cand);
        if (o_t != CapacitorTermination::Unstated && s_t != CapacitorTermination::Unstated) {
            const bool lost = o_t == CapacitorTermination::Flexible &&
                              s_t == CapacitorTermination::Standard;
            params.push_back({{"name", "flexible_termination"}, {"verdict", lost ? WARN : PASS}});
            if (lost) {
                demote();
                penalty += opt.gate_weight * kVerdictWarnPenalty;
                ++worse;
                flexible_termination_lost = true;
                notes.push_back("the original has flexible terminations, the substitute standard "
                                "ones — board flex (depanelling, mounting screws, connectors) can "
                                "crack the ceramic of a standard part; use it only where the board "
                                "does not bend at this position");
            } else if (o_t != s_t) {
                ++better;
            }
        }
    }

    // ── physical fit ─────────────────────────────────────────────────────────
    if (opt.check_footprint) {
        auto o_dims = dims_of(original, cat), s_dims = dims_of(cand, cat);
        // Two analog records both naming the bare "SOT-23", only one with a pinout count (ABT
        // #3470): the count sizes one side and the other keeps the 3-lead outline, a body
        // difference neither record states. Both are sized from the shared name, as without it.
        if (cat == "analog" && bare_sot23(str(original, "case_code")) &&
            bare_sot23(str(cand, "case_code")) &&
            num(original, "pinout_pins").has_value() != num(cand, "pinout_pins").has_value()) {
            json o_named = original, s_named = cand;
            o_named.erase("pinout_pins");
            s_named.erase("pinout_pins");
            o_dims = dims_of(o_named, cat);
            s_dims = dims_of(s_named, cat);
        }
        // The case identities every case-kept gate below compares (series-aware for capacitors).
        auto case_ids = case_identities_of(cat, original, cand);
        // Capacitor case codes from different systems that resolve to the same body (owner
        // 2026-11-13, W2): when both bodies resolve (drawn, or from the series' own table) and
        // agree within kSameChipCodeBodySpread on both axes, orientation-agnostic, the case is
        // the same and the footprint is decided on the body. CWR06FC475KC/HR ("D", the CWR06
        // table's 3.81 x 2.54 mm) against CWR09FC475KR ("1510", drawn 3.81 x 2.54 mm) was a
        // "different_case" WARN naming two identical bodies. Chip bodies only: a leaded body's
        // land is its lead pitch, never its outline (capacitor_case_side letter_ok).
        if (cat == "capacitor" && case_ids.first != case_ids.second && o_dims && s_dims &&
            has_land(*o_dims) && has_land(*s_dims) && capacitor_case_side(original).letter_ok &&
            capacitor_case_side(cand).letter_ok) {
            const LandCompare lc = compare_land(*o_dims, *s_dims);
            if (lc.overflow <= kSameChipCodeBodySpread && lc.lin >= 1.0 - kSameChipCodeBodySpread)
                case_ids.second = case_ids.first;
        }
        // A part with NO dimensions must not be offered as a substitute for an
        // original whose footprint we DO know: its fit can never be verified. For
        // families where the footprint is the mechanical fit and the case code is
        // not a reliable size (magnetics, chip beads), such a substitute is
        // EXCLUDED — rejected and flagged as a data gap — rather than guessed at.
        // The real remedy is to backfill its dimensions (datasheet Seeker); until
        // then it is not a substitute anyone can trust. (Other families resolve
        // dimensions reliably from their EIA/JEDEC case code, so this does not touch
        // them. And when the ORIGINAL itself has no footprint there is nothing to
        // fit to, so a dimensionless-vs-dimensionless compare — e.g. a part against
        // itself — is left to the electrical verdicts, never rejected here. The same
        // goes for an original that states only one land axis: one axis is not a
        // footprint to fit to, so it grades the substitute rather than excluding it.)
        // Both sides are tested on a COMPLETE land, which is what "has a footprint"
        // meant before a half-stated drawing could reach here at all: for a custom
        // land pattern one axis verifies nothing, so this stays exactly as strict.
        if ((cat == "magnetic" || cat == "chipBead") && o_dims && has_land(*o_dims) &&
            (!s_dims || !has_land(*s_dims))) {
            out["missing_dimensions"] = true;  // partial/incomplete catalogue record
            params.push_back({{"name", "footprint"}, {"verdict", UNVERIFIED}});
            notes.push_back(
                "no complete land pattern on record — footprint fit cannot be verified; excluded "
                "from cross-reference until its dimensions are added (catalogue data gap)");
            return reject("no dimensional data — cannot verify footprint fit", true);
        }
        // strict_case: a true drop-in KEEPS the footprint. Only a same-size
        // substitute (the case kept) scores 0 on footprint and ranks first; a
        // materially smaller body is a different land pattern (different pinout/pads
        // for an IC package, different pad geometry for a chip) — a footprint change
        // (FootprintTier::Smaller) that must be reviewed, never a clean drop-in.
        // Applied to every family (a catalogue audit found ~3k "drop_in"s across a
        // changed package — e.g. a MOSFET QFN 8x8 -> QFN 6x5). Chip passives lose
        // the old "smaller frees board space" right-sizing by deliberate choice.
        const bool strict_case = true;
        // A device-class conflict decides the footprint, and the body outline must not
        // be allowed to overrule it: an EXB-V8V array and a discrete 1206 share a
        // 3.2 x 1.6 mm outline, so the size compare below would report "fits" for a
        // part that lands on two pads out of eight. Claiming the slot first is what
        // stops that — every compare below is guarded on it still being free. A
        // four-terminal bridge module is the same story one rung coarser: the
        // case-code gate below would have called SMC -> SIP-4 an ordinary
        // "different_case" WARN, when the pads cannot be made to match at all.
        if (resistor_class_conflict || diode_class_conflict || igbt_class_conflict) {
            out["footprint"] = "different_land_pattern";
            params.push_back({{"name", "footprint"}, {"verdict", FAIL}});
            penalty += opt.footprint_weight * kVerdictFailPenalty;
        }
        // The connector equivalent, and for the same reason: the pitch decides the land
        // pattern and there is no body outline to weigh against it. Say WHERE the last
        // contact ends up — "pitch differs" is abstract, "pin 13 sits 6.5 mm off its pad"
        // is the reason the board does not accept the part.
        auto o_pitch = num(original, "pitch_mm"), s_pitch = num(cand, "pitch_mm");
        // A different row count is the same failure (connector_pitch_fit): reported here even
        // when a record states no pitch, since the arrangement alone settles it.
        if (connector_pitch.rows_differ && !out.contains("footprint")) {
            out["footprint"] = "different_land_pattern";
            params.push_back({{"name", "footprint"}, {"verdict", FAIL}});
            penalty += opt.footprint_weight * kVerdictFailPenalty;
            demote();
            notes.push_back("contact rows differ: " +
                            std::to_string(static_cast<long>(connector_pitch.o_rows)) + " -> " +
                            std::to_string(static_cast<long>(connector_pitch.s_rows)) +
                            " rows — a different pin field, a different land pattern, not a "
                            "drop-in");
        }
        if (connector_pitch_conflict && o_pitch && s_pitch && !out.contains("footprint")) {
            out["footprint"] = "different_land_pattern";
            params.push_back({{"name", "footprint"}, {"verdict", FAIL}});
            penalty += opt.footprint_weight * kVerdictFailPenalty;
            std::string note = "pitch differs: " + mm(*o_pitch * 1e-3) + " -> " +
                               mm(*s_pitch * 1e-3) + " mm (" +
                               signed_pct(100.0 * (*s_pitch / *o_pitch - 1.0)) + ")";
            // The row the verdict was taken over (connector_pitch_fit): the per-row count
            // when a record states the rows, else the stated position count.
            std::optional<double> n;
            if (connector_pitch.per_row > 0.0) n = connector_pitch.per_row;
            else n = num(original, "positions");
            // Without a stated row count the verdict rests on the adjacent contact alone
            // (connector_pitch_fit); the end-pin figure is then for a single row, said so.
            // When the records' rows hold one contact each, the 2 is connector_pitch_fit's lower
            // bound, not a row length any record states: the note names only the neighbouring
            // contact (R4, ABT #3192: Amphenol 10131318-021210RLF, 2 positions in 2 rows, was
            // said to have "2 positions per row").
            // A row count only the substitute states says nothing about the original's row (ABT
            // #3342: WAGO 2231-106/037-000, 6 positions and no row count, took the 2-row
            // 10158453-06LF with "over 3 positions per row ... 1.4 mm"; #3462): the neighbouring
            // contact is certain when it is already off its pad; otherwise the figure is given
            // as the substitute's own row.
            const double neighbour_mm = std::fabs(*s_pitch - *o_pitch);
            if (connector_pitch.per_row_is_bound ||
                (connector_pitch.row_from_substitute && neighbour_mm > kConnectorPinFieldLimitMm))
                note += "; the neighbouring contact sits " +
                        mm(neighbour_mm * 1e-3) + " mm off its pad";
            else if (connector_pitch.row_from_substitute)
                note += "; over the substitute's own rows of " +
                        std::to_string(static_cast<long>(connector_pitch.per_row)) +
                        " the last contact sits " + mm(connector_pitch.offset_mm * 1e-3) +
                        " mm off, and the original's record does not state its row count";
            else if (n && *n >= 2.0)
                note += (connector_pitch.per_row > 0.0 ? "; over " : "; in a single row of ") +
                        std::to_string(static_cast<long>(*n)) +
                        (connector_pitch.per_row > 0.0 ? " positions per row" : " positions") +
                        " the last contact sits " +
                        mm(std::fabs(*s_pitch - *o_pitch) * (*n - 1.0) * 1e-3) +
                        " mm off its pad";
            notes.push_back(note + " — a different land pattern, not a drop-in");
        }
        // "Case kept" gate for the families whose CASE CODE is the footprint (chip
        // passives + IC packages, i.e. everything except magnetics/chip beads whose
        // codes are unreliable). A true drop-in keeps the package; a DIFFERENT case
        // is a different land pattern (pinout/pads), so it is a substitute to review,
        // not a drop-in — and this is caught even when neither part's exact body
        // dimensions resolve (DO-214AB, SOD-128, QFN NxN … are often not in the
        // dimension tables). Magnetics/chip beads fall through to the SIZE check.
        // Magnetics and chip beads take part only when BOTH case codes decode as chip size
        // codes and no reading of the two can be the same size (magnetic_case_codes_differ):
        // a stated "0402" against "0302 (0804 Metric)" is a different land however either is
        // read, and LQW04AN47NH20D came back 'upgrade' for CWW0402-47RGS with no package note
        // (Qarlos 2026-11-09, seed 20784754). Their undecodable strings still fall through to
        // the SIZE check.
        // A LEADED pair whose records both state the lead pitch, and the same one: the holes
        // are the land (see "lead pitch" below), so the case STRINGS do not decide it. WIMA
        // FKP2C016801D00HO00 ("PCM 5", 7.2 x 4.5 x 6 mm, 5 mm pitch) took KEMET
        // PFR5682G63J11L4Bulk ("7.2x6x4.5mm", the same box, 5 mm pitch) as "different
        // package/case — different land pattern" (Qarlos bench seed 20575296). The body
        // compare below still decides clearance and keep-out; a different lead pitch is
        // still a different land, and the lead-pitch rule below (FAIL, "lead pitch differs")
        // says so — the case-string gate must not pre-empt it with its WARN when both
        // pitches are on record.
        constexpr double kLeadPitchTolM = 0.1e-3;
        const auto o_lp = num(original, "lead_pitch_m"), s_lp = num(cand, "lead_pitch_m");
        const std::string o_mcls = mount_class(o_mt, o_pkg), s_mcls = mount_class(s_mt, s_pkg);
        const bool leaded_pair = cat != "connector" && (o_mcls == "leaded" || s_mcls == "leaded");
        const bool pitches_decide = leaded_pair && o_lp && s_lp;
        // A wide-terminal chip code against a standard one, both stated (ABT #3424): the bodies can
        // be the same box and the case gate below then called it an ordinary different case
        // (WARN), but the terminations sit on the other two sides, so the pads cannot be made to
        // match: a different land pattern (FAIL), like a different lead pitch. A side with no case
        // code is the UNVERIFIED wide-terminal rule further down.
        if ((cat == "resistor" || cat == "capacitor" || cat == "varistor") &&
            !out.contains("footprint")) {
            const std::string oc = str(original, "case_code"), sc = str(cand, "case_code");
            if (chip_terminal_sides_differ(oc, sc)) {
                out["footprint"] = "different_land_pattern";
                params.push_back({{"name", "footprint"}, {"verdict", FAIL}});
                demote();
                penalty += opt.footprint_weight * kVerdictFailPenalty;
                const bool sub_wide = wide_terminal_chip_code(canonical_chip_case(sc));
                notes.push_back(std::string("terminal sides differ (") + oc + " -> " + sc +
                                "): the " + (sub_wide ? "substitute" : "original") +
                                "'s case is a wide-terminal chip with its terminations along the "
                                "long sides, the " + (sub_wide ? "original" : "substitute") +
                                "'s has them on the short sides — a different land pattern, not a "
                                "drop-in");
            }
        }
        // ABT #3639: two timing records shown to be the same BODY (same_timing_body below) whose
        // pad count is stated by ONE of them only. A 2016 or 3225 crystal body is built with two
        // pads and with four, so the body alone does not establish the land: Suntsu
        // SXT2148BA27-16.000M (a stated 2.0 x 1.6 mm body, no case string, no pad count) took
        // Abracon ABM11AAIG-16.000MHz-2Z-T3 ("2016 2-SMD") as footprint 'fits' / drop_in while
        // its own note said the pad layout was not established. Rule R1: one side unstated is
        // UNVERIFIED with a note, capped like any unverified land (applied after the body
        // compare, where a 'fits' is turned into 'unknown'). Neither side stating a count is
        // not this rule (missing on both sides, owner 2026-11-12); both stating it and
        // different is ABT #2680's different case.
        // ── a package stated only on the orderable codes (ABT #3642) ──────────────
        // MCP6472 (MSOP, SOIC and TDFN codes) and ADC3549 ("VQFNP (RTD)" on every code) were told
        // "no case or package". Rules (decided 2026-12-25):
        //   * every code names one outline: it is the part's case (order_code_package). For the
        //     families with no case alias table (analog, timing) it is weighed by
        //     package_outline_match, so TI's "SOIC (D)" is never a different case from "SOIC";
        //     the other families read it through their own table, in the gates below;
        //   * the codes name several, or some name none: UNVERIFIED, and the note lists them.
        // Two bodies both DRAWN in the records are compared as before. An original stating
        // nothing about its land keeps the N1b rule (no candidate is capped for it).
        {
            using Kind = OrderCodeOutline::Kind;
            const bool several =
                o_order.outline.kind == Kind::Several || s_order.outline.kind == Kind::Several;
            const bool from_codes =
                o_order.outline.kind != Kind::None || s_order.outline.kind != Kind::None;
            auto drawn_land = [](const std::optional<Dims>& d) {
                return d && has_land(*d) && !d->land_from_table;
            };
            const std::string oc = str(original, "case_code"), sc = str(cand, "case_code");
            const bool no_alias_table = cat == "analog" || cat == "timeBase";
            if (from_codes && !out.contains("footprint") &&
                !(drawn_land(o_dims) && drawn_land(s_dims))) {
                auto said = [](const OrderCodePackage& p, const std::string& code) {
                    if (p.outline.kind != Kind::None)
                        return p.outline.listed + " (from its orderable codes)";
                    return code.empty() ? std::string("no package stated") : code;
                };
                const std::string both =
                    "original: " + said(o_order, oc) + "; substitute: " + said(s_order, sc);
                std::optional<OutlineMatch> match;
                if (!several && no_alias_table && !oc.empty() && !sc.empty() &&
                    !generic_package_names_no_land(oc) && !generic_package_names_no_land(sc))
                    match = package_outline_match(cat, oc, sc, stated_lead_count(original),
                                                  stated_lead_count(cand));
                // Whatever the packages, two pinouts of different length are not one land.
                else if (several && cat == "analog" &&
                         lead_counts_differ(stated_lead_count(original), stated_lead_count(cand)))
                    match = OutlineMatch::Different;
                if (match == OutlineMatch::Different) {
                    out["footprint"] = "different_case";
                    params.push_back({{"name", "footprint"}, {"verdict", WARN}});
                    demote();
                    penalty += opt.footprint_weight * kEstablishedFootprintMismatchPenalty;
                    const auto ol = stated_lead_count(original), sl = stated_lead_count(cand);
                    char leads[80] = "";
                    if (ol && sl && *ol != *sl)
                        std::snprintf(leads, sizeof leads, ", %g leads against %g", *ol, *sl);
                    notes.push_back("different package/case (" + both + ")" + leads +
                                    " — different land pattern; a substitute to re-lay-out, not a "
                                    "drop-in (verify pads/pinout)");
                } else if (several || match == OutlineMatch::NotEstablished) {
                    out["footprint"] = "unknown";
                    params.push_back({{"name", "footprint"}, {"verdict", UNVERIFIED}});
                    penalty += opt.footprint_weight * kUnknownDimPenalty;
                    if (o_order.outline.kind == Kind::None && oc.empty() &&
                        str(original, "package").empty() && !(o_dims && has_any_land(*o_dims)))
                        footprint_unstated_both = true;
                    else
                        demote();
                    notes.push_back(
                        (several ? std::string("the orderable codes do not settle on one package (")
                                 : std::string("the two package names do not establish the same "
                                               "outline (")) +
                        both +
                        ") — footprint fit is UNVERIFIED; confirm the package of the code you "
                        "order from the datasheet");
                }
            }
        }
        std::optional<int> timing_pads_one_sided_o, timing_pads_one_sided_s;
        bool timing_pads_unverified = false;
        // ABT #4025: the same body by both records' stated length and width, neither case string
        // naming a body code; the pads are on record for neither (see stated_same_timing_body).
        bool timing_stated_body_only = false;
        if (!out.contains("footprint") && !pitches_decide) {
            const std::string oc = str(original, "case_code"), sc = str(cand, "case_code");
            const bool magnetic_case = cat == "magnetic" || cat == "chipBead";
            // A generic style string ("4-SMD, No Lead", "SMD", "Radial") names a pad count,
            // not a land, so it can no more establish a DIFFERENT land than the same one
            // (generic_package_names_no_land): ECS-TXO-2016-33-120-TR "4-SMD, No Lead" took
            // ATX-H13-E-12.000MHZ-F25 "2016 4-SMD" as "a different land pattern" (Qarlos r24
            // seed 31048196). The fit is left to the body compare / UNVERIFIED below.
            const bool generic_side =
                generic_package_names_no_land(oc) || generic_package_names_no_land(sc);
            // Two timing case strings naming the same standard body in different notation
            // (timing_case_body_code: "2520 4-SMD" / "IQXO-951 2520", r24 seed 30943467) have
            // not been shown to differ; whether the pads match is left to the body compare /
            // UNVERIFIED below, while a 3225 or a 2016 against a 2520 stays a different case.
            std::optional<std::string> o_body, s_body;
            if (cat == "timeBase") {
                o_body = timing_case_body_code(oc, num(original, "length_m"),
                                               num(original, "width_m"));
                s_body = timing_case_body_code(sc, num(cand, "length_m"), num(cand, "width_m"));
            }
            // A record whose case string is a vendor package code naming no body ("CFPS-39")
            // but which STATES a length and width agreeing with the body the other side's
            // case names is the same body too (Qarlos r31: ASEM1-14.31818MHZ-LC-T "3225 4-SMD"
            // against IQD 831025493 "CFPS-39", stated 3.2 x 2.5 mm, was called a different land
            // pattern with "3.2 x 2.5 mm against 3.2 x 2.5 mm" in the same note).
            std::string dims_named_side;  // which side's body comes from its stated dims
            auto dims_name_body = [&](const std::string& body, const std::string& case_str,
                                      const json& p) {
                return timing_case_body_tokens(case_str).empty() &&
                       timing_body_agrees(body, num(p, "length_m"), num(p, "width_m"));
            };
            if (cat == "timeBase" && o_body && !s_body && dims_name_body(*o_body, sc, cand)) {
                s_body = o_body;
                dims_named_side = "substitute";
            } else if (cat == "timeBase" && s_body && !o_body &&
                       dims_name_body(*s_body, oc, original)) {
                o_body = s_body;
                dims_named_side = "original";
            }
            // The mirror image (Qarlos r34, seed 36075188): 7M-12.000MAHJ-T, "4-SMD, No Lead"
            // with a stated 3.2 x 2.5 mm body, took ABM3C-12.000MHZ-D4Y-T "5032 4-SMD" with no
            // footprint word, because the generic side named no land. Its STATED length and
            // width (both, outside the body code's tolerance in either orientation) establish
            // that it is not the body the other side's case names: a different case.
            std::string contradicted_side;  // the side whose stated dims contradict the other's body
            auto dims_contradict_body = [&](const std::string& body, const std::string& case_str,
                                            const json& p) {
                const auto l = num(p, "length_m"), w = num(p, "width_m");
                return timing_case_body_tokens(case_str).empty() && l && w &&
                       !timing_body_agrees(body, l, w);
            };
            if (cat == "timeBase" && dims_named_side.empty()) {
                if (o_body && !s_body && dims_contradict_body(*o_body, sc, cand))
                    contradicted_side = "substitute";
                else if (s_body && !o_body && dims_contradict_body(*s_body, oc, original))
                    contradicted_side = "original";
            }
            const bool same_timing_body = o_body && s_body && *o_body == *s_body;
            // ABT #4025: two case strings that name no body code ("1.6mm x 1.2mm" against "1.6 x
            // 1.2 x 0.45 mm") on two records that both STATE a length and width, and the same
            // ones (either orientation), are one body: SXT11412ED27-25.000M -> 416F250X2CLR read
            // "1.6 x 1.2 mm against 1.6 x 1.2 mm - different land pattern". Equal stated figures
            // only, no size band (conservative). It never establishes the pads, so a 'fits' read
            // off the body becomes UNVERIFIED below. A string naming a standard holder outline
            // (HC-49) keeps the outline rules.
            const bool stated_same_timing_body = [&] {
                if (cat != "timeBase" || same_timing_body || oc.empty() || sc.empty() ||
                    generic_side || case_ids.first == case_ids.second)
                    return false;
                if (!timing_case_body_tokens(oc).empty() || !timing_case_body_tokens(sc).empty() ||
                    timing_named_outline(oc) || timing_named_outline(sc))
                    return false;
                const auto ol = num(original, "length_m"), ow = num(original, "width_m"),
                           sl = num(cand, "length_m"), sw = num(cand, "width_m");
                if (!ol || !ow || !sl || !sw) return false;
                return same_stated_value(std::max(*ol, *ow), std::max(*sl, *sw)) &&
                       same_stated_value(std::min(*ol, *ow), std::min(*sl, *sw));
            }();
            // ABT #2677 (owner 2026-11-30): two cans whose case strings are both a pure
            // diameter x length ("35x35" / "Ø35x30") with the SAME diameter, and whose records
            // both state that diameter (the can fold puts it in both land axes), differ only
            // in the can's length, which is its height above the board — not its land. The
            // strings must not call it a different land pattern (Vishay MAL225923681E3
            // "Ø35x30" against CDE 381EL681M250A032 "35x35": "35 x 35 mm against 35 x 35 mm
            // — different land pattern"). What decides the land is then the lead-pitch rule
            // below: with a pitch on record for neither, the fit is UNVERIFIED, never 'fits'.
            bool same_can_diameter = false;
            if (cat == "capacitor") {
                const auto oc_can = can_diameter_length_case(oc), sc_can = can_diameter_length_case(sc);
                auto states_diameter = [](const json& p, double d_mm) {
                    constexpr double kCanDiameterTolMm = 0.05;
                    const auto l = num(p, "length_m"), w = num(p, "width_m");
                    return l && w && std::fabs(*l * 1e3 - d_mm) <= kCanDiameterTolMm &&
                           std::fabs(*w * 1e3 - d_mm) <= kCanDiameterTolMm;
                };
                same_can_diameter = oc_can && sc_can &&
                                    oc_can->diameter_mm == sc_can->diameter_mm &&
                                    states_diameter(original, oc_can->diameter_mm) &&
                                    states_diameter(cand, sc_can->diameter_mm);
            }
            // ABT #2680 (owner 2026-11-30): both timing case strings state a pad count in the
            // "N-SMD" form and the counts differ ("5032 4-SMD" against "2-SMD, No Lead", or
            // "3225 4-SMD" against "3225 2-SMD"): a different land pattern and pinout is
            // ESTABLISHED, whatever the bodies or the generic wording — a different case, the
            // ordinary WARN plus the established-mismatch penalty below (minor_review), not a
            // FAIL. 7A-24.000MAHE-T (2 pads, no dimensions) ranked first against the 4-pad
            // ABM3BN-24.000MHZ-12-D4Y-T as merely 'dimensions unavailable'.
            std::optional<int> o_pads, s_pads;
            if (cat == "timeBase") {
                o_pads = timing_case_pad_count(oc);
                s_pads = timing_case_pad_count(sc);
                // A named two-lead holder (HC-49/U, HC-49/US) has its outline's terminal
                // count (ABT #2824, owner 2026-12-03).
                if (!o_pads)
                    if (const auto ol = timing_named_outline(oc)) o_pads = ol->terminals;
                if (!s_pads)
                    if (const auto ol = timing_named_outline(sc)) s_pads = ol->terminals;
            }
            const bool pads_differ = o_pads && s_pads && *o_pads != *s_pads;
            // ABT #2922 / #2923: the r34 rule above also holds when the contradicted side
            // states NO case string at all, only its length and width. Suntsu
            // SXT21410FD48-16.000M (no case string, a stated 2.0 x 1.6 mm body) took Abracon
            // ABM10AIG-16.000MHZ-4Z-T "2520 4-SMD" as footprint 'unknown', "dimensions
            // unavailable", because the gate demanded two case strings. The side whose case
            // names the body always has a string; only the contradicted side may lack one.
            const bool timing_dims_contradict = cat == "timeBase" && !contradicted_side.empty();
            // ABT #2986 (decided 2026-12-05): one side's case string names a standard holder
            // outline (timing_named_outline: HC-49/U, HC-49/US, about 11 x 4.7 mm) and the
            // other side states NO case string, only its length and width. The outline's body
            // is a standard approximate size, not a drawing, so the stated body establishes a
            // different case only when it is more than kTimingOutlineBodyBand smaller or larger
            // on either (sorted) axis; inside the band nothing is established (UNVERIFIED).
            // Suntsu SXT21418FB07-24.000M (2.0 x 1.6 mm) took Abracon
            // ABLS-24.000MHZ-D-R60-1-W-T "HC-49/US SMD 4.5mm Height" as minor_review with the
            // footprint only 'unknown'.
            enum class OutlineContradicted { None, Original, Substitute };
            OutlineContradicted outline_contradicted = OutlineContradicted::None;
            std::optional<TimingNamedOutline> named_outline;  // the other side's outline
            if (cat == "timeBase" && !timing_dims_contradict && !o_body && !s_body) {
                auto outside_band = [](const TimingNamedOutline& ol, const json& p) {
                    const auto l = num(p, "length_m"), w = num(p, "width_m");
                    if (!l || !w) return false;
                    const double r_long = std::max(*l, *w) * 1e3 / ol.length_mm;
                    const double r_short = std::min(*l, *w) * 1e3 / ol.width_mm;
                    return r_long > kTimingOutlineBodyBand || r_short > kTimingOutlineBodyBand ||
                           r_long < 1.0 / kTimingOutlineBodyBand ||
                           r_short < 1.0 / kTimingOutlineBodyBand;
                };
                const auto o_ol = timing_named_outline(oc), s_ol = timing_named_outline(sc);
                if (s_ol && oc.empty() && outside_band(*s_ol, original)) {
                    outline_contradicted = OutlineContradicted::Original;
                    named_outline = s_ol;
                } else if (o_ol && sc.empty() && outside_band(*o_ol, cand)) {
                    outline_contradicted = OutlineContradicted::Substitute;
                    named_outline = o_ol;
                }
            }
            const bool outline_dims_contradict =
                outline_contradicted != OutlineContradicted::None;
            // Two magnetics whose lands are both drawn are graded from the lands below, however
            // the cases are written (Alf 2026-12-25, ABT #4136): one 2.0 x 1.6 mm Murata body was
            // different_case (major_review) as "0806 (2016 Metric)" and overflows (redesign) with
            // no code, against a 1.6 x 0.8 mm original. Beads too (Alf 2026-12-26).
            const bool magnetic_lands_known = magnetic_case && o_dims && s_dims &&
                                              has_land(*o_dims) && has_land(*s_dims);
            if (magnetic_case ? !magnetic_lands_known && magnetic_case_codes_differ(oc, sc)
                              : ((!oc.empty() && !sc.empty() &&
                                  ((case_ids.first != case_ids.second &&
                                    (!generic_side || !contradicted_side.empty()) &&
                                    !same_timing_body && !stated_same_timing_body &&
                                    !same_can_diameter) ||
                                   pads_differ)) ||
                                 timing_dims_contradict || outline_dims_contradict)) {
                out["footprint"] = "different_case";
                params.push_back({{"name", "footprint"}, {"verdict", WARN}});
                demote();
                // An ESTABLISHED land-pattern change, so it sits above the
                // unverified rung of the footprint ladder — never below it.
                penalty += opt.footprint_weight * kEstablishedFootprintMismatchPenalty;
                // Name the two bodies when both resolve, so the note carries the reason and
                // not just two strings: CWR06DC155JCA's case "A" is CWR06's 2.54 x 1.27 mm,
                // not the EIA 3216 (owner 2026-11-13, r16 26859036).
                std::string bodies;
                if (o_dims && s_dims && has_land(*o_dims) && has_land(*s_dims)) {
                    bodies = " — " + land_mm(*o_dims) + " against " + land_mm(*s_dims);
                    // Say where a size the record does not state comes from (Qarlos bench
                    // 20680025: CWR06FH335KCB's 5.08 x 1.27 mm is its series' case C).
                    std::vector<std::string> src;
                    if (o_dims->land_from_table && !o_dims->land_source.empty())
                        src.push_back("the original's from " + o_dims->land_source);
                    if (s_dims->land_from_table && !s_dims->land_source.empty())
                        src.push_back("the substitute's from " + s_dims->land_source);
                    if (!src.empty())
                        bodies += " (" + src[0] + (src.size() > 1 ? "; " + src[1] : "") +
                                  " — a table size, not one the record states)";
                }
                if (!contradicted_side.empty()) {
                    const json& p = contradicted_side == "original" ? original : cand;
                    char db[64];
                    std::snprintf(db, sizeof db, "%g x %g mm", *num(p, "length_m") * 1e3,
                                  *num(p, "width_m") * 1e3);
                    bodies += " (the " + std::string(contradicted_side == "original" ? "substitute" : "original") +
                              "'s case names the " +
                              (contradicted_side == "original" ? *s_body : *o_body) +
                              " body; the " + contradicted_side + "'s record states " + db + ")";
                }
                if (outline_dims_contradict) {
                    const bool orig_states = outline_contradicted == OutlineContradicted::Original;
                    const json& p = orig_states ? original : cand;
                    char db[400];
                    std::snprintf(db, sizeof db,
                                  " (the %s's case names the %s, a %d-lead crystal holder of "
                                  "about %g x %g mm, a standard outline size, not one the record "
                                  "states; the %s's record states %g x %g mm, more than %gx "
                                  "smaller or larger on an axis)",
                                  orig_states ? "substitute" : "original", named_outline->name,
                                  named_outline->terminals, named_outline->length_mm,
                                  named_outline->width_mm, orig_states ? "original" : "substitute",
                                  *num(p, "length_m") * 1e3, *num(p, "width_m") * 1e3,
                                  kTimingOutlineBodyBand);
                    bodies += db;
                }
                if (pads_differ) {
                    bodies += " — " + std::to_string(*o_pads) + " pads against " +
                              std::to_string(*s_pads) + " (the pad counts both case strings state";
                    // A named outline's count is its standard terminal count (ABT #2824): say
                    // which outline, and its approximate standard body.
                    for (const auto& [side, cs] : {std::pair<const char*, const std::string*>{
                                                       "original", &oc},
                                                   {"substitute", &sc}})
                        if (const auto ol = timing_named_outline(*cs)) {
                            char db[200];
                            std::snprintf(db, sizeof db,
                                          "; the %s's %s is a %d-lead crystal holder of about "
                                          "%g x %g mm, a standard outline size, not one the "
                                          "record states",
                                          side, ol->name, ol->terminals, ol->length_mm,
                                          ol->width_mm);
                            bodies += db;
                        }
                    bodies += ")";
                }
                // A side with no case string (ABT #2922: only its length and width) is
                // named as such, never as an empty string.
                auto shown = [](const std::string& c) {
                    return c.empty() ? std::string("no case stated") : c;
                };
                notes.push_back("different package/case (" + shown(oc) + " -> " + shown(sc) + ")" + bodies +
                                " — different land pattern; a substitute to re-lay-out, not a "
                                "drop-in (verify pads/pinout)");
            } else if (stated_same_timing_body) {
                timing_stated_body_only = true;
            } else if (!magnetic_case && same_timing_body && case_ids.first != case_ids.second) {
                if (o_pads.has_value() != s_pads.has_value()) {
                    timing_pads_unverified = true;
                    timing_pads_one_sided_o = o_pads;
                    timing_pads_one_sided_s = s_pads;
                }
                if (dims_named_side.empty())
                    notes.push_back("both records name the " + *o_body + " body ('" + oc +
                                    "' / '" + sc + "') in different notation — the same body "
                                    "size; the pad layout is not established by the case "
                                    "strings");
                else {
                    // The parenthesis names what the dimension-named side states: its case
                    // string, or, when it states none, the length and width that named the
                    // body (ABT #2844: SXT11410EE38-27.120M, no case string, printed "()").
                    const json& named = dims_named_side == "substitute" ? cand : original;
                    std::string stated = dims_named_side == "substitute" ? sc : oc;
                    if (stated.empty()) {
                        char db[64];
                        std::snprintf(db, sizeof db, "%g x %g mm", *num(named, "length_m") * 1e3,
                                      *num(named, "width_m") * 1e3);
                        stated = db;
                    }
                    notes.push_back(
                        "the " + std::string(dims_named_side == "substitute" ? "original" : "substitute") +
                        "'s case '" + (dims_named_side == "substitute" ? oc : sc) + "' names the " +
                        *o_body + " body and the " + dims_named_side + "'s record states that body (" +
                        stated +
                        ") — the same body size; the pad layout is not established by the case "
                        "strings");
                }
            }
        }
        // ── lead pitch: the land of a LEADED body ───────────────────────────
        // A through-hole part lands on its holes, and where they sit is the lead pitch,
        // not the body outline: a radial film capacitor's PCM 15 IS its land pattern, its
        // 18 x 7 mm box only the keep-out. The body compare below therefore cannot call a
        // leaded part's land kept on its own — it graded R60II34705030K (no pitch on
        // record) 'fits' against MKP4D034704D00MSSD (PCM 15, two-hole land) on the box
        // size alone (Qarlos 2026-11-08, seed 20276947). Rule, for every family except
        // connectors (whose pitch is their own axis above), whenever either side is leaded:
        //   both lead pitches stated, more than kLeadPitchTolM apart -> a different land
        //     pattern (FAIL, a re-layout), exactly like the connector pitch;
        //   both stated and equal                                -> the holes are kept;
        //     the body compare still decides clearance and keep-out;
        //   either one unstated -> the land is established only by two equal case codes
        //     (a registered outline such as DO-41 or TO-220 names its hole pattern); with
        //     no such case match a body 'fits' becomes UNVERIFIED, never a pass.
        // DECISIONS for the owner: kLeadPitchTolM = 0.1 mm treats 2.50 / 2.54 and
        // 5.00 / 5.08 mm as one hole pattern (the usual metric/inch cross-use); and an
        // axial part with no pitch on record is held to the same rule, although its lead
        // bend is chosen by the layout rather than by the part.
        bool lead_land_unverified = false;
        if (leaded_pair && !out.contains("footprint")) {
            if (o_lp && s_lp) {
                if (std::fabs(*o_lp - *s_lp) > kLeadPitchTolM) {
                    out["footprint"] = "different_land_pattern";
                    params.push_back({{"name", "footprint"}, {"verdict", FAIL}});
                    demote();
                    penalty += opt.footprint_weight * kVerdictFailPenalty;
                    notes.push_back("lead pitch differs: " + mm(*o_lp) + " -> " + mm(*s_lp) +
                                    " mm — the holes are in different places; a different land "
                                    "pattern, not a drop-in");
                }
            } else {
                const std::string oc = str(original, "case_code"), sc = str(cand, "case_code");
                // A generic style string ("Radial", "Cylindrical Can, Radial") names no hole
                // pattern, so two records stating it have not shown the same land
                // (generic_package_names_no_land, Qarlos r12/r13).
                const bool same_case = cat != "magnetic" && cat != "chipBead" && !oc.empty() &&
                                       !sc.empty() &&
                                       case_ids.first == case_ids.second &&
                                       !generic_package_names_no_land(oc);
                lead_land_unverified = !same_case;
            }
        }
        // A wide-terminal chip (1225, 0612, ...) against a record that states no case code:
        // the outline compare below would turn the 3.2 x 6.4 mm 1225 and call it a fit for a
        // 6.6 x 3.2 mm drawing, but its pads run along the long sides and nothing in the
        // other record says its land does (M55342H09B10D0PWS vs AC1225FK-0710RL, Qarlos
        // 2026-11-08). When BOTH state codes and they differ, the case gate above has
        // already ruled. So the fit is UNVERIFIED — capped like any unverified land.
        if (cat == "resistor" && !out.contains("footprint")) {
            const std::string oc = str(original, "case_code"), sc = str(cand, "case_code");
            const bool ow = wide_terminal_chip_code(oc), sw = wide_terminal_chip_code(sc);
            if (ow != sw && (ow ? sc : oc).empty()) {
                out["footprint"] = "unknown";
                params.push_back({{"name", "footprint"}, {"verdict", UNVERIFIED}});
                demote();
                penalty += opt.footprint_weight * kUnknownDimPenalty;
                // The note claims only what the records establish (Qarlos 2026-11-09:
                // RWR80S28R0FSRSL and RLR32C2701GRRSL are axial bodies 10-14 mm long, and
                // ERJB2CJR024V's LVR candidates state no dimensions at all, yet each note
                // said the outlines "match when turned"). Rule:
                //   * both records state both land axes and the orientation-agnostic compare
                //     finds the same box (no axis over by more than the 2 % slack, none short
                //     of kUndersizeBand) -> the outlines match only when turned;
                //   * both state both axes and the boxes differ -> say so, with both boxes;
                //   * either record lacks a complete land outline -> say which one states no
                //     dimensions; nothing about the outline is claimed.
                // The verdict is UNVERIFIED in every case, as before.
                const std::string wide_side = sw ? "substitute" : "original";
                const std::string plain_side = sw ? "original" : "substitute";
                const auto& wide_dims = sw ? s_dims : o_dims;
                const auto& plain_dims = sw ? o_dims : s_dims;
                auto box = [](const Dims& d) { return mm(*d.length) + " x " + mm(*d.width) + " mm"; };
                std::string outline;
                if (plain_dims && has_land(*plain_dims) && wide_dims && has_land(*wide_dims)) {
                    const LandCompare lc = compare_land(*plain_dims, *wide_dims);
                    const bool same_box =
                        lc.overflow <= kDimTolerance - 1.0 && lc.lin >= kUndersizeBand;
                    outline = same_box
                                  ? "the outlines match only when turned, the pads do not"
                                  : "the outlines differ as well (" + plain_side + " " +
                                        box(*plain_dims) + ", " + wide_side + " " +
                                        box(*wide_dims) + ")";
                } else {
                    const bool plain_has = plain_dims && has_land(*plain_dims);
                    const bool wide_has = wide_dims && has_land(*wide_dims);
                    outline = std::string("the ") +
                              (!plain_has && !wide_has ? "records state"
                               : !plain_has            ? plain_side + "'s record states"
                                                       : wide_side + "'s record states") +
                              " no complete outline dimensions, so the outlines could not be "
                              "compared either";
                }
                notes.push_back("the " + wide_side + " is a wide-terminal " + (sw ? sc : oc) +
                                " chip (terminations along the long sides) and the " +
                                plain_side + "'s record states no case code — " + outline +
                                "; verify the land pattern");
            }
        }
        // A leaded L x W x T body with no height whose record does not say which of L and W
        // stands up from the board (RowBase.box_axes_ambiguous): TDK and Murata draw L across
        // the leads and W upward, KEMET the reverse (Views.cpp fill_dimensions cites the
        // drawings). The row carries no box, so no size compare can rule; the footprint is
        // UNVERIFIED, capped like any unverified land, with a note naming whose box it is.
        // An established mismatch decided above (a different lead pitch, a different case,
        // a class conflict) still stands: it does not depend on the body's orientation.
        {
            const bool o_amb = flag(original, "box_axes_ambiguous"),
                       s_amb = flag(cand, "box_axes_ambiguous");
            if ((o_amb || s_amb) && !out.contains("footprint")) {
                out["footprint"] = "unknown";
                params.push_back({{"name", "footprint"}, {"verdict", UNVERIFIED}});
                demote();
                penalty += opt.footprint_weight * kUnknownDimPenalty;
                const std::string who =
                    o_amb && s_amb ? "both records draw their bodies as L x W x T with no "
                                     "height, and neither says"
                    : o_amb        ? "the original's record draws its body as L x W x T with "
                                     "no height, and does not say"
                                   : "the substitute's record draws its body as L x W x T with "
                                     "no height, and does not say";
                notes.push_back(who +
                                " which of L and W is the height above the board (vendors' "
                                "drawings disagree), "
                                "so the body's footprint and height could not be established; "
                                "footprint fit is UNVERIFIED, confirm the land and clearance "
                                "from the datasheet drawings");
            }
        }
        // ── same stated case = same land (MOSFETs, diodes, IGBTs, BJTs) ──────
        // A MOSFET or diode case code names a registered outline (TO-220, DPAK, SOD-323,
        // DO-214AB ...), and two records naming the same one name the same pads. The body
        // compare below must not overrule that with a box neither record states: NTP18G120
        // (TO-220, drawn 15.7 x 10.2 mm) took IPP200N15N3 (TO-220, no mechanical block) as
        // "smaller body ... not a drop-in" because the candidate's box was the package
        // TABLE's 10.16 x 4.57 mm TO-220 row, whose axes are width x thickness (Qarlos
        // 2026-11-09, seed 22041502). The same gap left a SOD323 zener 'unknown' against a
        // SOD-323 one (seed 21517857). Rule: both records state case codes with the same
        // case_identity, and at least one side's land is NOT a drawing of its own (a table
        // outline, or none at all) -> the land is kept: footprint 'fits', PASS. When BOTH
        // records draw their own bodies, those drawings are compared as before.
        // IGBTs too (Qarlos r32 seed 35027898): AOK30B120D2 (case "TO247", drawn 21 x 15.8 x
        // 5 mm, lying flat) took STGW28IH125DF (case "TO-247", no mechanical block) as
        // "smaller body ... needs a new land pattern" against the TO-247 table row, whose axes
        // are width x thickness x length. One registered outline, the same pads.
        // BJTs too (owner 2026-11-21, A5): their case codes read the same transistor outline
        // table (canonical_transistor_case) as the IGBTs'.
        if ((cat == "mosfet" || cat == "diode" || cat == "igbt" || cat == "bjt") &&
            !out.contains("footprint")) {
            const std::string oc = str(original, "case_code"), sc = str(cand, "case_code");
            auto drawn_land = [](const std::optional<Dims>& d) {
                return d && has_land(*d) && !d->land_from_table;
            };
            // A generic style string ("Module") names no outline, so it keeps no land.
            if (!oc.empty() && !sc.empty() && case_ids.first == case_ids.second &&
                !generic_package_names_no_land(oc) && !generic_package_names_no_land(sc) &&
                !(drawn_land(o_dims) && drawn_land(s_dims))) {
                out["footprint"] = "fits";
                params.push_back({{"name", "footprint"}, {"verdict", PASS}});
            }
        }
        // ── magnetic dual chip code against the substitute's drawn body (owner, 2026-11-13) ──
        // An original whose record draws no land but states a dual chip code ("3131 (8080
        // Metric)") had its size thrown away: LQH88PN220M38L (8.0 x 8.0 mm) ranked the 42 x
        // 33 mm AGP4233-223ME first as an unverified footprint (Qarlos bench 20276947), and
        // LQP02HV18NJ02L (0.4 x 0.2 mm) took 1.0 x 0.5 mm MHQ1005P18NGT000 the same way (bench
        // 20784754). The code's metric half is decoded (magnetic_dual_code_body) and set
        // against the substitute's drawn body, sorted axes:
        //   more than kMagneticCodeBodyBand larger or smaller on either axis -> an ESTABLISHED
        //     size difference: the decoded body stands in for the original's land and the
        //     ordinary size compare below grades it (one size larger / smaller / crossed land
        //     / overflow — the treatment of every other family's established mismatch);
        //   inside the band -> UNVERIFIED with a note: a decoded code is not a drawn land, so
        //     it never reads as 'fits' (capped like any one-sided unknown footprint).
        // Only the original's code is decoded: a magnetic substitute with no complete drawing
        // against an original that has one was already rejected above (missing_dimensions).
        if (cat == "magnetic" && !out.contains("footprint") &&
            (!o_dims || !has_any_land(*o_dims)) && s_dims && has_land(*s_dims)) {
            const std::string oc = str(original, "case_code");
            if (const auto coded = magnetic_dual_code_body(oc)) {
                const double s_long = std::max(*s_dims->length, *s_dims->width);
                const double s_short = std::min(*s_dims->length, *s_dims->width);
                const double r_long = s_long / *coded->length, r_short = s_short / *coded->width;
                const bool outside = r_long > kMagneticCodeBodyBand ||
                                     r_short > kMagneticCodeBodyBand ||
                                     r_long < 1.0 / kMagneticCodeBodyBand ||
                                     r_short < 1.0 / kMagneticCodeBodyBand;
                const std::string what = "the original's record draws no body; its chip code '" +
                                         oc + "' decodes (metric half) to " + land_mm(*coded) +
                                         " and the substitute's drawn body is " + land_mm(*s_dims);
                if (outside) {
                    Dims od = *coded;
                    if (o_dims) od.height = o_dims->height;
                    o_dims = od;
                    notes.push_back(what + " — more than 1.5x apart on at least one axis, an "
                                           "established size difference");
                } else {
                    out["footprint"] = "unknown";
                    params.push_back({{"name", "footprint"}, {"verdict", UNVERIFIED}});
                    demote();
                    penalty += opt.footprint_weight * kUnknownDimPenalty;
                    notes.push_back(what + " — within 1.5x on both axes, but a decoded code is "
                                           "not a drawn land; footprint fit is UNVERIFIED, "
                                           "confirm the pads before substituting");
                }
            }
        }
        // Two varistor discs whose diameters are different kinds of figure (ABT #4023;
        // compare_discs): their size order is unverified, unless the figures prove it.
        std::string disc_kinds;  // both figures and their kinds, set when unverified
        bool disc_heights = false;
        if (cat == "varistor" && o_dims && s_dims) {
            const auto od = disc_diameter(original), sd = disc_diameter(cand);
            // Only when the diameter is what the size compare below reads.
            if (od && sd && o_dims->length == od->value && s_dims->length == sd->value) {
                const DiscOrder order = compare_discs(*od, *sd);
                if (order == DiscOrder::Unverified) {
                    disc_kinds = "the original's disc diameter is stated as " + disc_said(*od) +
                                 " and the substitute's as " + disc_said(*sd) +
                                 ", different kinds of figure that do not show which disc is larger";
                    // A standing disc is as tall as its diameter.
                    disc_heights = o_dims->height == od->value && s_dims->height == sd->value;
                } else if (order == DiscOrder::AtMinimum) {
                    // Larger even at its smallest: graded on that proven difference. (Of two
                    // different kinds, at most one is a maximum.)
                    const bool s_max = sd->kind == DiameterKind::Maximum;
                    const DiscDiameter& d = s_max ? *sd : *od;
                    Dims& dims = s_max ? *s_dims : *o_dims;
                    for (auto* axis : {&dims.length, &dims.width, &dims.height})
                        if (*axis == d.value) *axis = *d.minimum;
                    notes.push_back("the original's disc diameter is stated as " + disc_said(*od) +
                                    " and the substitute's as " + disc_said(*sd) +
                                    ": sizes are compared at the " +
                                    (s_max ? "substitute's" : "original's") +
                                    " minimum, the difference the records prove");
                }
            }
        }
        FootprintTier tier = disc_kinds.empty() ? footprint_tier(o_dims, s_dims, strict_case)
                                                : FootprintTier::Unknown;
        // Same standard chip code on both records: a drawing a few percent off the original's
        // is the same land, not a larger case (see kSameChipCodeBodySpread). Resistors, and two
        // ceramic chip capacitors (ABT #4164: Syfer draws 1808 as 4.5 x 2.0 mm, KEMET as 4.7 x
        // 2.0 mm; a leaded body's code is not its land), which also get a note with both bodies.
        const bool ceramic_chips = cat == "capacitor" &&
                                   str(original, "technology").rfind("ceramic", 0) == 0 &&
                                   str(cand, "technology").rfind("ceramic", 0) == 0 &&
                                   capacitor_case_side(original).letter_ok &&
                                   capacitor_case_side(cand).letter_ok;
        bool same_code_spread = false;
        if ((cat == "resistor" || ceramic_chips) && tier == FootprintTier::OneSizeLarger &&
            o_dims && s_dims &&
            same_standard_chip_code(str(original, "case_code"), str(cand, "case_code")) &&
            compare_land(*o_dims, *s_dims).overflow <= kSameChipCodeBodySpread) {
            tier = FootprintTier::Fits;
            same_code_spread = true;
        }
        // A small body within 0.1 mm of the original's is the same size (owner 2026-12-03, ABT
        // #2820; small_body_within_spread), every family.
        bool small_body_spread = false;
        bool axial_body_spread = false;
        if (tier == FootprintTier::OneSizeLarger && o_dims && s_dims &&
            small_body_within_spread(*o_dims, *s_dims)) {
            tier = FootprintTier::Fits;
            small_body_spread = true;
        }
        // Two axial resistor bodies within 5 % on length and on diameter are the same size
        // (owner 2026-12-08, ABT #3239; axial_bodies_same_size): no tier, no note. Neither
        // side may be an SMD mount or a MELF (RAS technology enum) — those lie flat as well,
        // but on pads, which is not the body this rule was set for.
        if (cat == "resistor" && tier == FootprintTier::OneSizeLarger && o_dims && s_dims &&
            normalize_mount(str(original, "mount")) != "smd" &&
            normalize_mount(str(cand, "mount")) != "smd" &&
            str(original, "technology") != "melf" && str(cand, "technology") != "melf" &&
            axial_bodies_same_size(*o_dims, *s_dims)) {
            tier = FootprintTier::Fits;
            axial_body_spread = true;
        }
        // "One case size larger" describes a body that grew. One that overhangs the original
        // on one axis but is materially SHORTER on the other (below kUndersizeBand, the same
        // "materially smaller" line footprint_tier draws) did not grow: it is a different land.
        // RNC55K1472FSB14 (6.35 x 2.39 mm axial) took ERJS14F1472U (3.2 x 2.5 mm chip) as
        // "about one case size larger" (Qarlos 2026-11-08 seed 20276947). The overhang still
        // costs what it did — same penalty rung, same WARN, same minor_review cap — only the
        // tier name and the note change.
        const bool crossed_land = tier == FootprintTier::OneSizeLarger && o_dims && s_dims &&
                                  compare_land(*o_dims, *s_dims).lin < kUndersizeBand;
        // A LAND to fit to is what this branch needs, not merely a drawing. An
        // original whose record states only a height has no pads to compare
        // against, so it belongs to the "original states no package dimensions"
        // branch below — which is where it went before a land-less drawing could
        // reach here at all.
        // Where the "about one case size larger" note sits in `notes`, so the area rule below
        // can withdraw it by position (never by matching its text) when it fails the land.
        std::optional<size_t> one_size_larger_note;
        if (o_dims && has_any_land(*o_dims) && !out.contains("footprint")) {
            // A same-code spread scores as the fit it is: the strict_case Fits term (0 at the
            // same size, rising only for an undersize body), not the one-size-larger rung.
            // A small-body spread scores as the fit it is too (footprint_penalty's Fits term).
            double fit_penalty =
                same_code_spread
                    ? kUndersizeWeight * std::max(0.0, 1.0 - compare_land(*o_dims, *s_dims).lin)
                : small_body_spread || axial_body_spread
                    ? (strict_case
                           ? kUndersizeWeight *
                                 std::max(0.0, 1.0 - compare_land(*o_dims, *s_dims).lin)
                           : kFitAreaWeight * compare_land(*o_dims, *s_dims).area)
                : !disc_kinds.empty()
                    ? kUnknownDimPenalty
                    : footprint_penalty(o_dims, s_dims, strict_case);
            // Same ladder rule as the case-code gate above: a body the compare has
            // ESTABLISHED not to match the pads (smaller than them, or overhanging
            // them) is a worse answer than one nobody could verify, so it is
            // floored onto the rung above UNVERIFIED. The continuous term stands
            // wherever it is already higher — a 3x-oversize part must still cost
            // more than a 1.1x one — and below the rung the parts tie on footprint
            // and are ordered by their electricals, which is what separates two
            // substitutes that both need a re-layout anyway.
            if (tier != FootprintTier::Fits && tier != FootprintTier::Unknown)
                fit_penalty = std::max(fit_penalty, kEstablishedFootprintMismatchPenalty);
            penalty += opt.footprint_weight * fit_penalty;
            // "different_case" is the existing name for a land the pads cannot match (the
            // case-code gate above); the grade reads it as a WARN, exactly as one_size_larger.
            out["footprint"] = crossed_land ? "different_case" : footprint_tier_name(tier);
            const char* verdict = tier == FootprintTier::Fits            ? PASS
                                  : tier == FootprintTier::Smaller       ? WARN
                                  : tier == FootprintTier::OneSizeLarger ? WARN
                                  : tier == FootprintTier::Overflows     ? FAIL
                                                                         : UNVERIFIED;
            params.push_back({{"name", "footprint"}, {"verdict", verdict}});
            // Heaviside demotes rather than rejects an oversize part: it is a
            // real part that works electrically and needs a board-space check.
            // The engineer decides whether the board has room.
            // Each note states the land it is talking about. Four geometrically
            // different outcomes used to carry the same sentence, so an engineer
            // could not tell a part that overhangs the pads from one that no longer
            // covers them (ABT #513).
            if (same_code_spread && ceramic_chips)
                notes.push_back("both records state the chip size " +
                                canonical_chip_case(str(cand, "case_code")) +
                                "; the substitute's body is drawn slightly larger (" +
                                land_mm(*s_dims) + " vs " + land_mm(*o_dims) +
                                "), within what makers' drawings of one size differ by: the same "
                                "land, not a larger case");
            if (small_body_spread)
                notes.push_back("body slightly larger than the original's (" + land_mm(*s_dims) +
                                " vs " + land_mm(*o_dims) +
                                "), by at most 0.1 mm on a body under 2 mm: the same size, "
                                "not a larger case");
            if (crossed_land) {
                demote();
                notes.push_back("different land, not a larger case (" + land_mm(*s_dims) +
                                " vs " + land_mm(*o_dims) +
                                ") — longer on one axis and much shorter on the other, so the "
                                "pads do not match; it needs a new land pattern, verify the pads "
                                "before substituting");
            } else if (tier == FootprintTier::OneSizeLarger) {
                demote();
                one_size_larger_note = notes.size();
                notes.push_back("about one case size larger (" + land_mm(*s_dims) + " vs " +
                                land_mm(*o_dims) + ") — verify board fit");
            } else if (tier == FootprintTier::Smaller) {
                demote();
                notes.push_back("smaller body than the original (" + land_mm(*s_dims) + " vs " +
                                land_mm(*o_dims) +
                                ") — the land pattern differs, so this is not a drop-in; it needs "
                                "a new land pattern, verify the pads before substituting");
            } else if (tier == FootprintTier::Overflows) {
                demote();
                notes.push_back("larger than the original's footprint (" + land_mm(*s_dims) +
                                " vs " + land_mm(*o_dims) + ") — board respin likely");
            } else if (tier == FootprintTier::Unknown) {
                // Non-magnetic family whose original has a footprint but whose
                // substitute's case code did not resolve to one: the fit is
                // UNVERIFIED (magnetics/chip beads are already excluded above). It
                // must not read as a drop-in, so the grade is capped below. The same
                // rung takes a half-stated land on either side: the axes that COULD
                // be compared did not rule the fit out, which is not the same as
                // ruling it in.
                demote();
                // Three different silences, and the note must name the right one.
                // "mechanical dimensions unavailable" is true only of a record that
                // states NONE; printing it beside a row that lists a height (or a
                // length) overstates the gap and buries the fact that the stated
                // axis matches (ABT #499). What is missing is named instead.
                if (!disc_kinds.empty()) {
                    notes.push_back(disc_kinds + " — footprint fit is UNVERIFIED, compare the two "
                                                 "outline drawings");
                } else if (!s_dims || (!has_any_land(*s_dims) && !s_dims->height)) {
                    notes.push_back(
                        "mechanical dimensions unavailable for the substitute — footprint fit "
                        "could not be verified; confirm it fits the original's land pattern");
                } else if (has_any_land(*s_dims)) {
                    notes.push_back("only part of the land is on record (" + land_mm(*s_dims) +
                                    " vs " + land_mm(*o_dims) +
                                    ") — what is stated does not rule the fit out, but does not "
                                    "confirm it either; verify the land pattern");
                } else {
                    // A drawing with a height and no land. It says something real —
                    // the clearance axis above judges it — but nothing at all about
                    // the pads, so the footprint stays unverified and the note says
                    // which of the two it is talking about.
                    notes.push_back("the substitute's record states its height (" +
                                    mm(*s_dims->height) +
                                    " mm) but neither land dimension, so its fit to the "
                                    "original's " +
                                    land_mm(*o_dims) +
                                    " land could not be verified; confirm the land pattern");
                }
            }
        } else if ((!o_dims || !has_any_land(*o_dims)) && footprint_is_the_body(cat) &&
                   !out.contains("footprint")) {
            // The same rung, seen from the ORIGINAL's side. Every branch above needs a
            // footprint for the ORIGINAL; with none, the package axis vanished from the
            // verdict table entirely and "drop_in" — the grade that asserts the part
            // solders into the existing land pattern — was awarded with zero mechanical
            // information about the original. Murata LQP02HQ30NHZ2E, a 01005 (0402
            // metric, 0.4 x 0.2 mm) chip, came back drop_in / penalty 0 / notes null
            // against a Pulse BSCH0010050533NJCP whose 1005-metric body is stated only
            // in its free-text description — indistinguishable from the two candidates
            // that ARE the original's size (ABT #545). The axis is always reported now:
            // silence is what let the top grade through, and reporting UNVERIFIED is
            // what the tool already does for an electrical parameter nobody can check.
            const std::string oc = str(original, "case_code"), sc = str(cand, "case_code");
            // The case-kept gate above only publishes its NEGATIVE. Its positive is a
            // verdict too, and for the families whose case code IS the land pattern it
            // is the one way the fit can be established with no drawing on either side:
            // two records naming the same package name the same pads. Magnetics and
            // chip beads are excluded here exactly as they are there — a magnetic
            // "1210" is an EIA chip or a molded power inductor, so equal codes are not
            // an equal land.
            const bool same_code = cat != "magnetic" && cat != "chipBead" && !oc.empty() &&
                                   !sc.empty() && case_ids.first == case_ids.second;
            // ... unless the shared code is a generic style string ("4-SMD, No Lead", "SMD")
            // that names a pad count, not a size: it establishes nothing, so the fit is
            // UNVERIFIED, never 'fits' (generic_package_names_no_land; Qarlos r12/r13,
            // 7M-26.000MAHE-T -> FA-20H 26.0000MF10Z-W and three more timing pairs). When the
            // substitute states no land either, NEITHER record states the datum: the verdict
            // and the note stand, but the grade is not capped for it (owner, 2026-11-12:
            // missing data on BOTH sides is not capped). A substitute that does state a land
            // falls through to the one-sided branch below, which keeps its cap.
            const bool generic_code = same_code && generic_package_names_no_land(oc);
            if (same_code && !generic_code) {
                out["footprint"] = "fits";
                params.push_back({{"name", "footprint"}, {"verdict", PASS}});
            } else if (generic_code && (!s_dims || !has_any_land(*s_dims))) {
                out["footprint"] = "unknown";
                params.push_back({{"name", "footprint"}, {"verdict", UNVERIFIED}});
                // The ladder's UNVERIFIED rung (see kEstablishedFootprintMismatchPenalty):
                // an unknown fit costs what an unknown fit costs everywhere else.
                penalty += opt.footprint_weight * kUnknownDimPenalty;
                footprint_unstated_both = true;
                notes.push_back("both records state only the generic package '" + oc +
                                "', which names a pad count, not a body size, and neither "
                                "states its dimensions — footprint fit is UNVERIFIED, confirm "
                                "the land pattern from both datasheets");
            } else if (const auto o_pins = cat == "analog" ? num(original, "pinout_pins")
                                                            : std::optional<double>();
                       o_pins && stated_lead_count(cand) &&
                       (*stated_lead_count(cand) < *o_pins ||
                        *stated_lead_count(cand) > *o_pins + 1)) {
                // More leads than the original's pinout is another package too (ABT #4066:
                // ADS42JB49, pins 1..64, took the 144-ball AD9652 and the 196-ball AD9684 as
                // "confirm the pads"). One extra is not flagged: an exposed pad may be numbered
                // as a pin of its own (65 against 64).
                // An established package change with no land on record (ABT #3125: ADS9810,
                // whose record states no package but a pinout running 1..56, took the 48-Lead
                // LQFP LTC2335-18 as drop_in with the footprint UNVERIFIED). A package with
                // fewer leads than the original's pinout has pins cannot carry that pinout, so
                // it is a different package — the different_case WARN (demoted, the
                // established-mismatch penalty, minor_review), whatever the land would be.
                const double s_pins = *stated_lead_count(cand);
                out["footprint"] = "different_case";
                params.push_back({{"name", "footprint"}, {"verdict", WARN}});
                demote();
                penalty += opt.footprint_weight * kEstablishedFootprintMismatchPenalty;
                char b[200];
                std::snprintf(b, sizeof b,
                              "the original's pinout runs to pin %g; the substitute's %s has %g",
                              *o_pins, num(cand, "pinout_pins") ? "pinout" : "package", s_pins);
                notes.push_back(std::string(b) +
                                (s_pkg.empty() ? std::string() : " (" + s_pkg + ")") +
                                " — a different package and pinout; a substitute to re-lay-out, "
                                "not a drop-in");
            } else {
                out["footprint"] = "unknown";
                params.push_back({{"name", "footprint"}, {"verdict", UNVERIFIED}});
                // The ladder's UNVERIFIED rung, as in every other unknown-footprint branch
                // (owner, 2026-11-12). This branch used to add nothing, so a candidate whose
                // package was unknown outranked one whose package was KNOWN to differ (which
                // pays unknown + a warn): an obsolete 160 V-class TVS stating no case ranked
                // first for a 120 V P4SMA120CA-Q, ahead of the exact-class 1KSMB120A in a
                // stated DO-214AA (Qarlos bench 20284866; also r11 24136082, TSM120N06LCS).
                penalty += opt.footprint_weight * kUnknownDimPenalty;
                // NEITHER record states anything about the land: no land dimension on either
                // side (the original's is absent to reach this branch) and no package / case
                // code on either. The verdict and the penalty stand, but the grade is not
                // capped for it — missing data on BOTH sides is not capped (owner,
                // 2026-11-12), exactly as the generic-package branch above. A substitute
                // that states a land or a package, or an original that states a package,
                // is one-sided and keeps the cap.
                //
                // When the ORIGINAL states no land, no candidate is capped for footprint (owner,
                // 2026-11-13, N1b): with nothing to fit against, a candidate that states its
                // dimensions has not been shown to fit any less than one that states none, yet
                // it kept the minor_review cap while the dimensionless one did not
                // (BWLS0006040426NJ00: XFL3012-102MEC capped, SRN3015C-1R0M uncapped). Every
                // candidate still pays kUnknownDimPenalty above. "States no land" is no land
                // dimension (true to reach this branch) and no package / case code. (A magnetic
                // original stating only a case code is left capped: whether that code counts as
                // "no land" is an open question for the owner.) This branch is shared by every
                // family whose footprint is the body, so the rule applies to all of them alike.
                //
                // A generic style string with no size ("4-SMD, No Lead", "SMD") names a pad
                // count, not a land (generic_package_names_no_land), so an original stating only
                // such a string states no land either (owner, 2026-11-21, C14): the FA-20H
                // 24.0000MF15Y-W3 crystal ("4-SMD, No Lead", no dimensions) capped every
                // dimensioned candidate at minor_review while the generic twin stayed drop_in.
                // Both the package and the case code must say nothing about a size.
                auto says_no_land = [](const std::string& s) {
                    return s.empty() || generic_package_names_no_land(s);
                };
                const bool original_states_no_land =
                    says_no_land(str(original, "package")) && says_no_land(str(original, "case_code"));
                if (original_states_no_land) footprint_unstated_both = true;
                // Name what the substitute IS, so an engineer can see the two case
                // sizes for themselves even though the ranker cannot compare them.
                // Only where the substitute states a package at all: where neither
                // record states one the UNVERIFIED verdict is the whole story, and the
                // gap belongs to the catalogue, not to this candidate.
                std::string what = s_pkg;
                if (s_dims && has_land(*s_dims)) what += (what.empty() ? "" : ", ") + land_mm(*s_dims);
                // An original that states its lead pitch has a hole pattern on record, only no
                // body dimensions: the note says what IS there (ABT #2873: 1N5817G, 10.16 mm,
                // read as "states no land dimensions" against SB120's same 10.16 mm).
                std::string why = "the original's record states no land dimensions, so its land "
                                  "pattern could not be established";
                // The original names a sized case and it is the substitute that states no size
                // (ABT #4147: EC2600ETTS-14.7456M TR, "7050 4-SMD", against
                // ASD-14.7456MHZ-LCS-T, "4-SMD, No Lead").
                if (!original_states_no_land && !o_lp && (!s_dims || !has_any_land(*s_dims)) &&
                    says_no_land(str(cand, "package")) && says_no_land(str(cand, "case_code")))
                    why = "the original is " + o_pkg +
                          "; the substitute's record states no land dimensions and no case size "
                          "that names a land, so its land pattern could not be established";
                if (o_lp) {
                    why = "the original's record states no body dimensions and no case size "
                          "that names a land, only a lead pitch of " + mm(*o_lp) + " mm";
                    if (s_lp)
                        why += std::fabs(*o_lp - *s_lp) <= kLeadPitchTolM
                                   ? std::string(", the same as this substitute's")
                                   : ", against this substitute's " + mm(*s_lp) + " mm";
                    why += ", so its fit could not be established";
                }
                if (!what.empty())
                    notes.push_back(why + " — this substitute is " + what +
                                    "; footprint fit is UNVERIFIED, confirm the pads before "
                                    "substituting");
            }
        }
        // The lead-pitch rule's last case (see above): a leaded body that 'fits' with the
        // hole pattern on record for neither or only one side has not had its land
        // compared at all — UNVERIFIED, capped like any unverified footprint.
        if (lead_land_unverified && out.value("footprint", "") == "fits") {
            out["footprint"] = "unknown";
            for (auto& p : params)
                if (p.value("name", "") == "footprint") p["verdict"] = UNVERIFIED;
            demote();
            penalty += opt.footprint_weight * kUnknownDimPenalty;
            auto pitch_said = [](const std::optional<double>& lp) {
                return lp ? mm(*lp) + " mm" : std::string("not stated");
            };
            notes.push_back("the body fits, but the lead pitch — the land pattern of a leaded "
                            "part — is not on record for both (original: " + pitch_said(o_lp) +
                            ", substitute: " + pitch_said(s_lp) +
                            "); footprint fit is UNVERIFIED, confirm the hole pattern from the "
                            "datasheet");
        }
        // ABT #3639 (see timing_pads_unverified above): the same body, the pad count on one
        // record only. A 'fits' read off the body is UNVERIFIED, capped like any unverified land.
        if (timing_pads_unverified && out.value("footprint", "") == "fits") {
            out["footprint"] = "unknown";
            for (auto& p : params)
                if (p.value("name", "") == "footprint") p["verdict"] = UNVERIFIED;
            demote();
            penalty += opt.footprint_weight * kUnknownDimPenalty;
            auto pads_said = [](const std::optional<int>& n) {
                return n ? std::to_string(*n) + " pads" : std::string("not stated");
            };
            notes.push_back("the bodies are the same size, but the pad count is on record for one "
                            "side only (original: " + pads_said(timing_pads_one_sided_o) +
                            ", substitute: " + pads_said(timing_pads_one_sided_s) +
                            ") — the same body is made with two pads and with four; footprint fit "
                            "is UNVERIFIED, confirm the pads from the datasheet");
        }
        // ABT #4025 (see timing_stated_body_only above): capped like any unverified land.
        if (timing_stated_body_only && out.value("footprint", "") == "fits") {
            out["footprint"] = "unknown";
            for (auto& p : params)
                if (p.value("name", "") == "footprint") p["verdict"] = UNVERIFIED;
            demote();
            penalty += opt.footprint_weight * kUnknownDimPenalty;
            notes.push_back("both records state the same body size ('" +
                            str(original, "case_code") + "' / '" + str(cand, "case_code") +
                            "'), but the pad layout is not established by the case strings; "
                            "footprint fit is UNVERIFIED, confirm the pads from the datasheets");
        }
        // ── footprint area ratio (owner 2026-11-21, C5) ─────────────────────────
        // A footprint WARN (a different case, a smaller body, one case size larger, a crossed
        // land) whose two lands differ in AREA by 2x or more, either way, is a footprint FAIL
        // (any_fail -> major_review): at that size the part is not a near land to rework but a
        // different board layout. Below 2x it stays the WARN it was. Every family that compares
        // bodies, on the two complete lands the compare above used (length x width, as stated
        // or as the case table resolved them). Penalty unchanged.
        // A timing side whose land did not resolve but whose case string names a standard
        // crystal / oscillator body (timing_case_body_code, LLWW in tenths of a millimetre; the
        // body the case gate above already reads) is weighed at that body (ABT #3178). Only the
        // chip tables sized a timing body before, so "3225" (read as the metric 1210 chip) met
        // this rule — 416F25033ADT (1.6 x 1.2 mm) -> ABM81 "3225 4-SMD" FAILed at 4.17x — while
        // the larger "5032 4-SMD" (8.3x) and "2520 4-SMD" (2.6x) bodies stayed a WARN and
        // ranked minor_review. Used for this rule only: it never makes a land 'fit'.
        std::optional<Dims> o_area_dims = o_dims, s_area_dims = s_dims;
        if (cat == "timeBase") {
            auto body_land = [&](std::optional<Dims>& d, const json& p) {
                if (d && has_land(*d)) return;
                const auto body = timing_case_body_code(str(p, "case_code"), num(p, "length_m"),
                                                        num(p, "width_m"));
                if (!body) return;
                Dims b;
                b.length = std::stod(body->substr(0, 2)) * 1e-4;
                b.width = std::stod(body->substr(2)) * 1e-4;
                d = b;
            };
            body_land(o_area_dims, original);
            body_land(s_area_dims, cand);
        }
        if (o_area_dims && s_area_dims && has_land(*o_area_dims) && has_land(*s_area_dims)) {
            const auto& o_dims = o_area_dims;
            const auto& s_dims = s_area_dims;
            const double oa = *o_dims->length * *o_dims->width,
                         sa = *s_dims->length * *s_dims->width;
            const double ratio = std::max(sa / oa, oa / sa);
            for (auto& p : params)
                if (p.value("name", "") == "footprint" && p.value("verdict", "") == WARN &&
                    ratio >= kFootprintAreaFailRatio * (1.0 - 1e-9)) {
                    p["verdict"] = FAIL;
                    // ABT #2667 (owner 2026-11-30): a body 2x the area or more is not "one case
                    // size larger" (BCL322515RT-4R7M-D, a 3225, against the 2016
                    // LQM2MPZ4R7MG0L read 'one_size_larger' beside this FAIL). It takes the
                    // existing 'different_case' label, as the crossed land above does, and
                    // the "about one case size larger — verify board fit" note is withdrawn.
                    // The grade stays the FAIL's major_review.
                    if (out.value("footprint", "") == "one_size_larger") {
                        out["footprint"] = "different_case";
                        if (one_size_larger_note) {
                            notes.erase(notes.begin() +
                                        static_cast<std::ptrdiff_t>(*one_size_larger_note));
                            one_size_larger_note.reset();
                        }
                    }
                    char ab[96];
                    std::snprintf(ab, sizeof ab, "%.3g", ratio);
                    notes.push_back("footprint area " + std::string(ab) + "x " +
                                    (sa > oa ? "larger" : "smaller") + " than the original's (" +
                                    land_mm(*s_dims) + " vs " + land_mm(*o_dims) +
                                    ") — 2x or more is a different board layout, not a land to "
                                    "rework");
                }
        }
        // ── height / clearance, its own axis ─────────────────────────────────
        // Not part of the land pattern, so it is judged and reported separately
        // and runs whatever the footprint verdict was — a part can need a new land
        // pattern AND more headroom, and an engineer has to be told both. Only a
        // TALLER substitute is a risk; a shorter one keeps the pads and asks less
        // of the enclosure.
        // ── two tantalum cases on one land, at different heights (owner 2026-11-13, L2) ──
        // An EIA-series D (7343-31) and E (7343-43), a V (7343-20), or a "7343-43" string all
        // name the 7343 land (capacitor_case_identities), so they pass the case gate; what
        // they differ in is the HEIGHT, compared here on its own axis. A side whose record
        // draws no height takes the height its case string designates (tantalum_case_height:
        // a code that spells its height, never a table value); the ordinary clearance rule
        // below then grades it — taller WARN, much taller FAIL, shorter pass. Only for two
        // DIFFERENT case strings that the gate found to be one land.
        if (cat == "capacitor" && case_ids.first == case_ids.second &&
            normalize_case_code(str(original, "case_code")) !=
                normalize_case_code(str(cand, "case_code"))) {
            const auto oh = tantalum_case_height(capacitor_case_side(original));
            const auto sh = tantalum_case_height(capacitor_case_side(cand));
            std::vector<std::string> read;
            bool o_designated = false, s_designated = false;
            auto fill = [&](std::optional<Dims>& d, const std::optional<CaseHeight>& h,
                            const char* who, bool& designated) {
                if (!h || (d && d->height)) return;
                if (!d) d = Dims{};
                d->height = h->height_m;
                d->height_from_table = false;
                designated = true;
                read.push_back(std::string(who) + " " + h->designation + " (" +
                               mm(h->height_m) + " mm)");
            };
            fill(o_dims, oh, "the original's", o_designated);
            fill(s_dims, sh, "the substitute's", s_designated);
            if (!read.empty() && o_dims && o_dims->height && s_dims && s_dims->height) {
                std::string what;
                for (size_t i = 0; i < read.size(); ++i) what += (i ? ", " : "") + read[i];
                // Owner 2026-11-21 (C8): a height read from a case designation is a MAXIMUM
                // (the EIA 7343-31 D case is "up to 3.1 mm"), so it is compared against the
                // other side's stated MAXIMUM height (capacitor row height_max), never its
                // nominal: T51D156M025C0100 (case D, 3.1 mm) came back "taller" than
                // T540D156K025DH8710's 2.8 mm nominal, whose stated maximum is 3.1 mm (Qarlos
                // r36, seed 37541394). Where the other side states no maximum, its stated
                // height is compared as before (the r17-L2 behaviour; whether that should be
                // UNVERIFIED instead is an open owner question), and the note says so.
                std::string against;
                if (o_designated != s_designated) {
                    std::optional<Dims>& other = o_designated ? s_dims : o_dims;
                    const json& other_row = o_designated ? cand : original;
                    const char* other_who = o_designated ? "the substitute's" : "the original's";
                    const auto hmax = num(other_row, "height_max");
                    if (hmax && *hmax > 0) {
                        other->height = *hmax;
                        against = std::string(", against ") + other_who + " stated maximum (" +
                                  mm(*hmax) + " mm)";
                    } else {
                        against = std::string(", against ") + other_who + " stated height (" +
                                  mm(*other->height) + " mm, no maximum on record)";
                    }
                }
                notes.push_back("same land (" + str(original, "case_code") + " -> " +
                                str(cand, "case_code") +
                                "); the case heights differ by designation, read as " + what +
                                " (a maximum)" + against + " — height compared on its own axis");
            }
        }
        // ABT #2808: an original whose stated height IS its stated maximum (CDR31BX472BKURAJ:
        // thickness {maximum 1.3 mm}, no nominal) guarantees only that ceiling, so the
        // substitute is held to it by ITS stated maximum, not its nominal — the C8 rule above
        // (a maximum against the other side's stated maximum). CEU4J2X7R2A472K125AE, 1.25 mm
        // nominal and up to 1.5 mm, passed against the 1.3 mm ceiling. A substitute stating no
        // maximum is compared on its stated height, as before.
        if (cat == "capacitor" && o_dims && o_dims->height && s_dims && s_dims->height) {
            const auto o_hmax = num(original, "height_max"), s_hmax = num(cand, "height_max");
            const auto s_h = num(cand, "height_m");
            auto same = [](double a, double b) {
                return std::fabs(a - b) <= 1e-9 * std::max(std::fabs(a), std::fabs(b));
            };
            if (o_hmax && s_hmax && s_h && same(*o_dims->height, *o_hmax) &&
                same(*s_dims->height, *s_h) && *s_hmax > *s_h) {
                s_dims->height = *s_hmax;
                if (*s_hmax > *o_hmax)
                    notes.push_back("height compared maximum against maximum: the original's "
                                    "stated height " + mm(*o_hmax) + " mm is its stated "
                                    "maximum, and the substitute's stated maximum is " +
                                    mm(*s_hmax) + " mm (nominal " + mm(*s_h) + " mm)");
            }
            // The mirror (ABT #4165): the SUBSTITUTE's stated height is its maximum and the
            // original states a nominal and a maximum. GRM0225C1E2R2WA03 (0.22 mm maximum only)
            // read 10 % taller than MLAST042SCG2R2AWNA01 (0.20 mm nominal, 0.22 mm maximum).
            const auto o_h = num(original, "height_m");
            if (o_hmax && s_hmax && o_h && same(*s_dims->height, *s_hmax) &&
                same(*o_dims->height, *o_h) && *o_hmax > *o_h && !same(*o_hmax, *o_h)) {
                o_dims->height = *o_hmax;
                if (*s_hmax > *o_hmax && !same(*s_hmax, *o_hmax))
                    notes.push_back("height compared maximum against maximum: the substitute's "
                                    "stated height " + mm(*s_hmax) + " mm is its stated "
                                    "maximum, and the original's stated maximum is " +
                                    mm(*o_hmax) + " mm (nominal " + mm(*o_h) + " mm)");
            }
        }
        // ABT #4039: an FFC/FPC connector's matedHeight is its height above the board with the
        // cable in (TAS 179d9a8: 1,138 records, one figure each, none with a mechanical.height;
        // 831 print a height in their description and it is this one in every case, 307 print
        // none). It is judged by the ordinary height rule: past the "taller" band the part does
        // not fit the original's height envelope, as for any stated height.
        if (cat == "connector") {
            auto fill = [](std::optional<Dims>& d, const json& rec) {
                const auto h = ffc_mated_height(rec);
                if (!h) return;
                if (!d) d = Dims{};
                d->height = *h;
            };
            fill(o_dims, original);
            fill(s_dims, cand);
        }
        HeightFit hfit = disc_heights ? HeightFit::Unknown : height_fit(o_dims, s_dims);
        // Standing discs with diameters of different kinds (ABT #4023): the height is that same
        // diameter, so it is unverified too. Noted, no demotion or cap, as any unverified height.
        if (disc_heights && !out.contains("height_fit")) {
            out["height_fit"] = "unknown";
            params.push_back({{"name", "height"}, {"verdict", UNVERIFIED}});
            notes.push_back("a standing disc is as tall as its diameter, and " + disc_kinds +
                            " — vertical clearance is UNVERIFIED");
        }
        // ABT #3080 / #3097 / #3131: the over-voltage note's body claim (gross_over_rating)
        // holds only for a body the records show to be bigger: a land past the original's
        // (the footprint tier's own tolerance) or a taller body (height_fit's bands).
        // ABT #3407 / #3353: the same for a resistor and a magnetic (chip bead included).
        if (!over_rating_body_notes.empty()) {
            const FootprintTier body_tier = disc_kinds.empty() ? footprint_tier(o_dims, s_dims)
                                                               : FootprintTier::Unknown;
            over_rating_body_bigger = hfit == HeightFit::Taller ||
                                      hfit == HeightFit::MuchTaller ||
                                      // A crossed land (longer on one axis, much shorter on the
                                      // other) is not a bigger body (ABT #3407: RLR07C3R83FMB14
                                      // -> WF20P3R83FTL, 6.35 x 2.29 against 5.0 x 2.5 mm).
                                      (body_tier == FootprintTier::OneSizeLarger &&
                                       compare_land(*o_dims, *s_dims).lin >= kUndersizeBand) ||
                                      body_tier == FootprintTier::Overflows;
        }
        // A magnetic is verified ONLY from its drawing (see dims_of), and its height is the
        // axis that varies most across one footprint: a 2.5 x 2.0 mm body ships 1.0 to 1.2 mm
        // tall. The original stating a height and the substitute's record stating none left
        // the axis silent, and VLS252012HBX-100M-1 came back drop_in against a 1.0 mm
        // LQH2HPH100MGR (ABT #2029). The clearance is UNVERIFIED and noted. Height alone is a
        // SECONDARY axis (owner, 2026-11-09): the land is what makes a drop-in, so an unstated
        // height neither demotes nor caps the grade any more; an ESTABLISHED taller body still
        // warns / redesigns below.
        //
        // The same silence is no different on any other family: a chip resistor, a capacitor
        // or a transistor whose original states a height and whose substitute states none
        // has an unverified clearance too, and its axis must say so rather than vanish (or,
        // before the table height was dropped in dims_of, read 'pass' from a typical value).
        if (hfit == HeightFit::Unknown && o_dims &&
            o_dims->height && (!s_dims || !s_dims->height) && !out.contains("height_fit")) {
            out["height_fit"] = "unknown";
            params.push_back({{"name", "height"}, {"verdict", UNVERIFIED}});
            notes.push_back("the substitute's record states no height (the original is " +
                            mm(*o_dims->height) +
                            " mm tall), so vertical clearance could not be verified; confirm it "
                            "from the datasheet");
        }
        // The mirror (ABT #3340): the substitute states its height and the original's record states
        // none, so nothing says whether the substitute is taller. MAL213659471E3 (35 mm tall) took
        // a silent height axis beside a footprint that 'fits' for RARE3471M1HJ25300T, whose record
        // states no height. Same class as above: UNVERIFIED and noted, no demotion, no cap.
        if ((cat == "capacitor" || cat == "resistor" || cat == "varistor") &&
            hfit == HeightFit::Unknown && s_dims && s_dims->height &&
            (!o_dims || !o_dims->height) && !out.contains("height_fit")) {
            out["height_fit"] = "unknown";
            params.push_back({{"name", "height"}, {"verdict", UNVERIFIED}});
            // The space needed is the stated maximum, not the nominal (ABT #4165: 0.85 mm quoted
            // for GQM2195G2E3R6BB12D, which is up to 1.0 mm tall).
            const auto s_h = num(cand, "height_m"), s_hmax = num(cand, "height_max");
            const bool has_max = s_h && s_hmax && *s_hmax > *s_h &&
                                 !same_stated_value(*s_hmax, *s_h) &&
                                 same_stated_value(*s_dims->height, *s_h);
            notes.push_back("the original's record states no height (the substitute is " +
                            (has_max ? "up to " + mm(*s_hmax) + " mm tall, " + mm(*s_h) +
                                           " mm nominal"
                                     : mm(*s_dims->height) + " mm tall") +
                            "), so vertical clearance could not be verified; check it "
                            "against the space on the board");
        }
        if (hfit != HeightFit::Unknown) {
            out["height_fit"] = height_fit_name(hfit);
            params.push_back({{"name", "height"},
                              {"verdict", hfit == HeightFit::Fits         ? PASS
                                          : hfit == HeightFit::Taller     ? WARN
                                                                          : FAIL}});
            if (hfit != HeightFit::Fits) {
                // Same ladder floor the footprint term takes: an ESTABLISHED
                // clearance overshoot is a worse answer than one nobody could
                // verify, never a cheaper one.
                penalty += opt.footprint_weight *
                           std::max(height_penalty(o_dims, s_dims),
                                    kEstablishedFootprintMismatchPenalty);
                demote();
                const std::string delta = mm(*o_dims->height) + " -> " + mm(*s_dims->height) +
                                          " mm (" +
                                          signed_pct(100.0 * height_overflow(o_dims, s_dims)) + ")";
                notes.push_back(hfit == HeightFit::Taller
                                    ? "taller than the original: " + delta +
                                          " — verify vertical clearance"
                                    : "much taller than the original: " + delta +
                                          " — will not fit the original's height envelope");
            }
        }
    }

    // ── dielectric envelope (EIA RS-198), not a string compare ──────────────
    // X7R -> X5R keeps the code "shape" but drops the upper temperature 125 ->
    // 85 degC; X7R -> X7S keeps the temperature and widens tolerance 15 -> 22%.
    // Both are real regressions that comparing code strings cannot articulate.
    // A regression here is a regression on the dielectric axis, so it counts against the
    // direction exactly as a WARN/FAIL on a numeric axis does (ABT #2039): a C0G original
    // with an N750 substitute came back an 'upgrade' on its higher voltage (seed 21517857).
    if (cat == "capacitor") {
        const std::string reg = dielectric_regression(str(original, "dielectric_code"),
                                                      str(cand, "dielectric_code"));
        if (!reg.empty()) {
            params.push_back({{"name", "dielectric_envelope"}, {"verdict", FAIL}});
            ++worse;
            demote();
            penalty += opt.gate_weight * kVerdictFailPenalty;
            notes.push_back(reg);
        } else {
            // Two DIFFERENT stated codes whose equivalence nothing above could decide (an
            // undecodable code such as SL, BX or a vendor's own, or two class-1 codes of one
            // coefficient where one states no tolerance): never silent, never a drop-in. The
            // dielectric_code verdict is UNVERIFIED; say so (Qarlos 2026-11-09: a C0G
            // original's dielectric axis must not be passed over without a word). A secondary
            // axis (owner, 2026-11-09): noted, but no demotion and no grade cap.
            const std::string ok = dielectric_key(str(original, "dielectric_code")),
                              sk = dielectric_key(str(cand, "dielectric_code"));
            bool unverified = false, differs = false;
            for (const auto& p : params)
                if (p.value("name", "") == "dielectric_code") {
                    const std::string v = p.value("verdict", "");
                    unverified = v == UNVERIFIED;
                    differs = v == WARN;
                }
            // Two different codes that neither decode nor rank (ABT #3354): the WARN says they
            // differ, and the two codes do not say which is the more stable, so the row gets its
            // note and the direction cannot claim the substitute is level or ahead. KEMET
            // C0805C273J8JAC7800 (U2J) took Murata GRM2191X1H273JA01D (SL) as an 'upgrade' with
            // no word on the dielectric.
            if (differs) {
                dielectric_order_unknown = true;
                notes.push_back("dielectric codes differ (" + ok + " -> " + sk +
                                ") and the two codes do not establish which is the more "
                                "temperature-stable — compare their temperature characteristics "
                                "in the datasheets");
            }
            // Neither is the substitute shown to be level or ahead (ABT #4063: C0G ->
            // GA342A1XGF390JW31L, SL, read 'upgrade'): the direction is unknown. No penalty, no cap.
            if (!ok.empty() && !sk.empty() && ok != sk && unverified) {
                dielectric_order_unknown = true;
                notes.push_back("dielectric codes differ (" + ok + " -> " + sk +
                                ") and their temperature characteristics could not be compared "
                                "— confirm the substitute's dielectric from its datasheet");
            }
            // The original states its code and the substitute's record states none (ABT #2943):
            // the same unverified axis, and the same rule — noted, no demotion, no cap. KEMET
            // CBR04C209A2GAC (no dielectric on record) came back recommended / drop_in for
            // Vishay's C0G VJ0402D2R1CLBAP without a word (Qarlos r38 seed 38274497).
            if (!ok.empty() && sk.empty() && unverified) {
                notes.push_back("the original's dielectric is " + ok +
                                "; the substitute's record states no dielectric code, so its "
                                "temperature characteristic could not be compared — confirm "
                                "the substitute's dielectric from its datasheet");
            }
        }
        // A BX original (MIL-PRF-39014 / -55681) compares to an EIA class-2 code on its
        // temperature band only (owner decision 2026-11-29, ABT #2606). BX also limits the
        // capacitance change under rated DC voltage to +15/-25 %, which no EIA code
        // specifies, so every EIA class-2 substitute (X7R included) is noted: the equivalence
        // is never claimed in full. A note, no verdict and no penalty.
        {
            const std::string ok = dielectric_key(str(original, "dielectric_code")),
                              sk = dielectric_key(str(cand, "dielectric_code"));
            const auto se = dielectric_envelope(sk);
            // When the substitute's OWN DC-bias curve already exceeds that limit at the
            // original's rated voltage, the shortfall is proven, not a datasheet check (ABT
            // #3648, Qarlos r45-47 seed 42987302): Murata GCJ188R71H682KA01 (X7R) falls from
            // 6.60 nF at 0 V to 4.71 nF at 50 V (-28.7 %), past the -25 % a BX 50 V
            // CDR36BX682AMUMAB guarantees there. The change is read on the substitute's curve
            // (linear in V, inside its measured range only, never extrapolated), from its 0 V
            // point to the original's rated DC voltage; a curve stated at a temperature outside
            // BX's -55..125 degC range is not read. Outside +15/-25 % -> the dc_bias_change row
            // WARNs (R1: a stated limit compared in its natural direction; a secondary
            // characteristic, so WARN, not FAIL), counts against the direction and demotes. Inside
            // it proves nothing for the whole BX range (BX bounds the change at every temperature
            // of -55..125 degC, the curve is one temperature), so the generic note stays.
            std::optional<double> bias_change_pct;
            if (ok == "BX" && sk != "BX" && se && !se->class1) {
                const auto sc = curve_from_spec(cand, "capacitance_bias_curve");
                const auto o_vr = num(original, "voltage");
                if (sc && o_vr && *o_vr > 0 &&
                    (!sc->temperature || (*sc->temperature >= kBxTempMinC &&
                                          *sc->temperature <= kBxTempMaxC))) {
                    const auto c0 = curve_at(sc->curve, 0.0, Interp::Linear),
                               cv = curve_at(sc->curve, *o_vr, Interp::Linear);
                    if (c0 && cv && *c0 > 0) {
                        const double pct = (*cv / *c0 - 1.0) * 100.0;
                        if (pct < -kBxBiasFallPct || pct > kBxBiasRisePct) bias_change_pct = pct;
                    }
                }
            }
            if (bias_change_pct) {
                params.push_back({{"name", "dc_bias_change"}, {"verdict", WARN}});
                ++worse;
                demote();
                penalty += opt.gate_weight * warn_penalty(std::nullopt);
                char buf[400];
                std::snprintf(buf, sizeof buf,
                              "the original's MIL characteristic BX also limits the capacitance "
                              "change under rated DC voltage to +%g/-%g %%; the substitute's own "
                              "DC-bias "
                              "curve changes %+.1f %% from 0 V to the original's rated %g V — "
                              "outside that limit",
                              kBxBiasRisePct, kBxBiasFallPct, *bias_change_pct,
                              *num(original, "voltage"));
                notes.push_back(buf);
            } else if (ok == "BX" && sk != "BX" && se && !se->class1)
                notes.push_back("the original's MIL characteristic BX also limits the capacitance "
                                "change under rated DC voltage to +15/-25 %, which the EIA code " +
                                sk +
                                " does not specify — confirm the substitute's capacitance at the "
                                "circuit's DC bias from its datasheet");
        }
    }

    // ── operating temperature range ─────────────────────────────────────────
    // A substitute must cover the original's whole rated range, at both ends, and
    // the note names both temperatures: "does not reach the original's maximum" is
    // true of 1 degC and of 40 degC, and the engineer has to size the gap against
    // the enclosure ambient, not against the adjective.
    {
        // temp_min_C / temp_max_C are also PARAM_SPECS entries for some categories
        // (connector, timeBase). One physical fact gets one verdict and one penalty,
        // so where that table already ruled, this block adds the note only.
        auto already_judged = [&](const char* name) {
            for (const auto& p : params)
                if (p.value("name", "") == name) return true;
            return false;
        };
        auto o_lo = num(original, "temp_min_C"), s_lo = num(cand, "temp_min_C");
        auto o_hi = num(original, "temp_max_C"), s_hi = num(cand, "temp_max_C");
        if (o_lo && s_lo && *s_lo > *o_lo + 1e-9) {
            if (!already_judged("temp_min_C")) {
                params.push_back({{"name", "temp_min_C"}, {"verdict", FAIL}});
                demote();
                penalty += opt.gate_weight * kVerdictFailPenalty;
            }
            notes.push_back("rated only down to " + degc(*s_lo) + " degC vs the original's " +
                            degc(*o_lo) + " degC — does not cover the original's cold end");
        }
        if (o_hi && s_hi && *s_hi < *o_hi - 1e-9) {
            notes.push_back("rated only to " + degc(*s_hi) + " degC vs the original's " +
                            degc(*o_hi) + " degC — verify the enclosure ambient");
        }
        // A capacitor's operating-range end stated by one record only (ABT #3216): the table row
        // is UNVERIFIED, and the note names the end and the one stated temperature (the
        // resistor / magnetic wording above, both directions).
        if (cat == "capacitor") {
            auto unverified = [&](const char* name) {
                for (const auto& p : params)
                    if (p.value("name", "") == name) return p.value("verdict", "") == UNVERIFIED;
                return false;
            };
            for (const char* k : {"temp_min_C", "temp_max_C"}) {
                if (!unverified(k)) continue;
                const auto o_t = num(original, k), s_t = num(cand, k);
                const char* end = std::string(k) == "temp_min_C" ? "minimum" : "maximum";
                if (o_t && !s_t)
                    notes.push_back(std::string("the original is rated to a ") + end +
                                    " operating temperature of " + degc(*o_t) +
                                    " degC; the substitute's record states no " + end +
                                    " operating temperature — confirm it from the datasheet");
                else if (s_t && !o_t)
                    notes.push_back(std::string("the substitute is rated to a ") + end +
                                    " operating temperature of " + degc(*s_t) +
                                    " degC; the original's record states no " + end +
                                    " operating temperature — confirm the original's from its "
                                    "datasheet");
            }
        }
    }

    // ── MOSFET gate-drive compatibility ─────────────────────────────────────
    // The classic swap failure: a logic-level part replaced by a standard-level
    // one still switches on the bench at 10 V and never fully enhances from a
    // 3.3 V controller. Rds(on) is only meaningful at its stated Vgs, so a part
    // whose Rds(on) is specified at a higher Vgs than the original's is not
    // delivering that resistance in the original's circuit. The converse is just
    // as much of a fact: where the candidate's Rds(on) IS specified at a Vgs the
    // original's drive reaches, that part enhances there by its vendor's own
    // guarantee, and the verdict has to say so.
    if (cat == "mosfet") {
        auto o_th = num(original, "vgs_threshold_max"), s_th = num(cand, "vgs_threshold_max");
        auto o_rv = num(original, "rds_on_vgs"), s_rv = num(cand, "rds_on_vgs");
        // The original's drive level (the Vgs its Rds(on) is specified at, read as the existing
        // drive below) above the substitute's ABSOLUTE gate-source rating: that drive would
        // overstress the substitute's gate, so it can neither be cited as enhancing the part nor
        // left as a "check the drive" caveat (ABT #2827: C2M0080120D, Rds(on) at 20 V, took
        // IMW120R045M1, Vgs max 18 V, with a note that the 20 V drive "fully enhances" it).
        const auto s_gm_rating = num(cand, "vgs_max");
        const bool drive_over_rating = o_rv && s_gm_rating && *o_rv > *s_gm_rating + 1e-9;
        // ── |Vgs(th)| max: the original states one, the substitute does not ──────────
        // (Qarlos 2026-11-09, seed 21098941: logic-level NVMFS5C670NLET1G, Vth max 2 V, took
        // BSC060N10NS6 / BSC046N08NS5 whose records state only a TYPICAL of 3.5 / 3.8 V, with
        // vgs_threshold_max 'unverified' and no caveat.) Rule:
        //   * the substitute's stated TYPICAL is above the original's guaranteed maximum ->
        //     its maximum is higher still (max >= typ), an ESTABLISHED downgrade for the
        //     original's gate drive: the verdict becomes WARN, or FAIL beyond the table's 2x
        //     band, exactly what the stated maximum would have earned at that value at least;
        //   * otherwise -> UNVERIFIED, with a note naming the original's maximum and what the
        //     substitute's record states. A secondary electrical (owner, 2026-11-09): no
        //     demotion, no grade cap.
        // The typical is never read AS the maximum: it only bounds it from below.
        if (o_th && !s_th) {
            const auto s_typ = num(cand, "vgs_threshold_typ");
            for (auto& p : params) {
                if (p.value("name", "") != "vgs_threshold_max") continue;
                if (s_typ && *s_typ > *o_th + 1e-9) {
                    const bool fail = *s_typ > *o_th * 2.0;
                    p["verdict"] = fail ? FAIL : WARN;
                    demote();
                    // WARN band: above the original's maximum up to the 2x FAIL limit.
                    penalty += opt.gate_weight *
                               (fail ? kVerdictFailPenalty
                                     : warn_penalty(warn_depth_between(*s_typ, *o_th,
                                                                       *o_th * 2.0)));
                    ++worse;
                    notes.push_back("higher gate threshold than the original: the substitute's "
                                    "TYPICAL Vgs(th) is " + volts(*s_typ) +
                                    " V, already above the original's guaranteed maximum of " +
                                    volts(*o_th) +
                                    " V, so its maximum is above it too — a downgrade for the "
                                    "original's gate drive (a logic-level drive may not enhance "
                                    "it fully); check the drive voltage against the substitute's "
                                    "datasheet");
                } else {
                    p["verdict"] = UNVERIFIED;
                    notes.push_back(
                        "the original's gate threshold is at most " + volts(*o_th) +
                        " V; the substitute's record states no maximum" +
                        (s_typ ? " (typical " + volts(*s_typ) + " V)" : std::string()) +
                        ", so Vgs(th) is UNVERIFIED — confirm the substitute enhances at the "
                        "original's gate drive from its datasheet");
                }
            }
        }
        // ── |Vgs(th)| max: the substitute states one, the original does not ──────────
        // (ABT #3637: BSZ0703LS states only a TYPICAL Vgs(th) of 1.7 V. NVMYS4D6N06CTWG (max
        // 4 V) and SUP90N06-6m0P (max 4.5 V) came back with vgs_threshold_max 'unverified' and
        // no word; SiSS76LDN (max 1.6 V) and, for IPD100N06S4-03 (typical 3 V), NTD5C632NLT4G
        // (max 2.1 V) likewise, their lower threshold unmentioned.) The mirror of the rule above:
        //   * the substitute's guaranteed MAXIMUM is below the original's stated TYPICAL ->
        //     below the original's maximum too (max >= typ), an ESTABLISHED lower threshold:
        //     PASS, with the lower-threshold note the both-stated case gives (ABT #2816);
        //   * otherwise -> UNVERIFIED with a note (lead rule R1) naming what each record states.
        //     A maximum above the original's typical proves nothing against the original's
        //     unstated maximum; the typical is never read AS the maximum. Secondary axis
        //     (owner, 2026-11-09): no demotion, no cap, no penalty, direction untouched.
        if (!o_th && s_th) {
            const auto o_typ = num(original, "vgs_threshold_typ");
            for (auto& p : params) {
                if (p.value("name", "") != "vgs_threshold_max") continue;
                if (o_typ && *s_th < *o_typ - 1e-9) {
                    p["verdict"] = PASS;
                    notes.push_back(
                        "lower gate threshold than the original: the substitute's Vgs(th) is at "
                        "most " + volts(*s_th) + " V, below the original's TYPICAL " +
                        volts(*o_typ) +
                        " V (its record states no maximum) — it enhances at the original's "
                        "drive, but has less off-state noise margin and turns on more easily "
                        "from a drain dv/dt (Miller turn-on); check the gate's off-state hold, "
                        "gate resistors and dead time");
                } else {
                    p["verdict"] = UNVERIFIED;
                    std::string note = "the substitute's gate threshold is at most " +
                                       volts(*s_th) + " V; the original's record states ";
                    note += o_typ ? "only a typical Vgs(th) of " + volts(*o_typ) +
                                        " V, no maximum"
                                  : std::string("no gate threshold");
                    note += ", so Vgs(th) is UNVERIFIED";
                    // What the two records DO tie the substitute's enhancement to: its Rds(on)
                    // guaranteed at a Vgs no higher than the one the original's is specified at.
                    // The circuit's actual drive is in neither record (R4).
                    if (o_rv && s_rv && *s_rv <= *o_rv + 1e-9 && *s_th < *s_rv)
                        note += " — its Rds(on) is a guaranteed value at Vgs = " + volts(*s_rv) +
                                " V, so it enhances at a drive of that level; at a lower "
                                "(logic-level) drive its enhancement is not established";
                    note += " — confirm the substitute enhances at the original's gate drive "
                            "from its datasheet";
                    notes.push_back(note);
                }
            }
        }
        // A higher maximum inside the 1.25x band the gate_drive check below leaves alone is
        // still a downgrade for a logic-level drive (less overdrive at the same Vgs). The
        // table verdict already WARNs it; it was silent.
        if (o_th && s_th && *s_th > *o_th + 1e-9 && *s_th <= *o_th * 1.25)
            notes.push_back("higher gate threshold than the original (Vgs(th) max " +
                            volts(*s_th) + " V vs " + volts(*o_th) +
                            " V) — less gate overdrive at the original's drive voltage, a "
                            "downgrade for a logic-level drive; check enhancement and switching "
                            "at that drive");
        // A LOWER maximum passes (owner 2026-12-03, ABT #2816: the threshold is directional;
        // more overdrive at the same drive is not a regression), but it is not silent: a part
        // that turns on at a lower gate voltage has less off-state noise margin, and a dv/dt
        // on the drain couples through Cgd to the gate (Miller turn-on). HUF75329D3ST (4 V max,
        // Rds(on) at 10 V) took the logic-level IPD220N06L3 G (2.2 V max) as a clean drop-in
        // with no word. Verdict, penalty, grade and direction unchanged.
        if (o_th && s_th && *s_th < *o_th - 1e-9)
            notes.push_back("lower gate threshold than the original (Vgs(th) max " +
                            volts(*s_th) + " V vs " + volts(*o_th) +
                            " V) — it enhances at the original's drive, but has less off-state "
                            "noise margin and turns on more easily from a drain dv/dt (Miller "
                            "turn-on); check the gate's off-state hold, gate resistors and dead "
                            "time");
        if (o_th && s_th && *s_th > *o_th * 1.25) {
            // "the existing drive voltage" is the Vgs the ORIGINAL's Rds(on) is specified
            // at — the only statement of the drive level either record makes. Where the
            // candidate's own Rds(on) is a guaranteed value at a Vgs that drive reaches,
            // and its threshold sits below it, full enhancement there is guaranteed by the
            // candidate's datasheet: what is left is TIMING, not enhancement. Failing that
            // part contradicted its own record — onsemi's FCB290N80 states 0.29 ohm at
            // Vgs = 10 V with Vth(max) = 4.5 V and was graded a hard fail against an
            // original whose Rds(on) is likewise specified at 10 V — and contradicted this
            // same block's vgs_threshold_max verdict, which had already said warn on the
            // very same quantity (ABT #502). A fail is what the evidence supports only when
            // the candidate's record does not tie its Rds(on) to a drive the original's
            // reaches, or when its threshold climbs into that drive.
            const bool enhances_at_drive =
                o_rv && s_rv && *s_rv <= *o_rv + 1e-9 && *s_th < *o_rv;
            params.push_back(
                {{"name", "gate_drive"}, {"verdict", enhances_at_drive ? WARN : FAIL}});
            demote();
            penalty += opt.gate_weight *
                       (enhances_at_drive ? kVerdictWarnPenalty : kVerdictFailPenalty);
            std::string note = "higher gate threshold than the original (" + volts(*s_th) +
                               " V vs " + volts(*o_th) + " V) — ";
            if (enhances_at_drive && drive_over_rating) {
                // Enhancement holds at the substitute's own Rds(on) Vgs, which lies within its
                // rating, but only once the drive is lowered to it: the original's drive itself
                // exceeds the rating (the vgs_max row FAILs it below).
                note += "its Rds(on) is a guaranteed value at Vgs = " + volts(*s_rv) +
                        " V, but the original's " + volts(*o_rv) +
                        " V drive exceeds its maximum gate-source voltage of " +
                        volts(*s_gm_rating) +
                        " V — the gate drive must be lowered to within that rating; at its " +
                        volts(*s_rv) +
                        " V Rds(on) condition expect slower turn-on and a Miller plateau "
                        "sitting higher — check the gate-drive timing";
            } else if (enhances_at_drive) {
                // R4 (ABT #3637: STB60NF06LT4, Vgs(th) max 2.5 V, Rds(on) stated at 10 V only,
                // -> IPB029N06NF2S, max 3.3 V): the records state the Vgs each Rds(on) is
                // specified at, not the circuit's drive. "the original's own 10 V drive" told a
                // logic-level design it was covered; the note now says what the records support
                // and names the lower drive the original's threshold allows. Verdict unchanged.
                note += "its Rds(on) is a guaranteed value at Vgs = " + volts(*s_rv) +
                        " V, at or below the " + volts(*o_rv) +
                        " V the original's Rds(on) is specified at, so it does fully enhance at "
                        "a drive of that level; the records do not state the circuit's drive, "
                        "and the original's threshold (at most " + volts(*o_th) +
                        " V) also allows a lower one, at which the substitute's enhancement is "
                        "not established — confirm the drive voltage; expect slower turn-on and "
                        "a Miller plateau sitting higher — check the gate-drive timing and the "
                        "switching loss it buys";
            } else if (o_rv && *s_th >= *o_rv) {
                note += "its threshold reaches the " + volts(*o_rv) +
                        " V drive the original's Rds(on) is specified at — it may not "
                        "enhance at all";
            } else if (!s_rv) {
                note += "its record does not state the Vgs its Rds(on) is specified at, so "
                        "full enhancement at the existing drive is not established";
            } else if (o_rv) {
                note += "its Rds(on) is specified at Vgs = " + volts(*s_rv) + " V, above the " +
                        volts(*o_rv) +
                        " V the original's is — it may not fully enhance at the existing "
                        "drive voltage";
            } else {
                note += "the original's record does not state the Vgs its Rds(on) is "
                        "specified at, so the drive level in the existing circuit is "
                        "unknown — it may not fully enhance at it";
            }
            notes.push_back(note);
        }
        if (o_rv && s_rv && *s_rv > *o_rv + 1e-9) {
            params.push_back({{"name", "rds_on_basis"}, {"verdict", WARN}});
            demote();
            penalty += opt.gate_weight * kVerdictWarnPenalty;
            // volts(), not an int cast: a 4.5 V basis printed as "4 V" (Qarlos r10 seed
            // 23717166, CSD17304Q3 -> BSC059N04LS6, and two more pairs).
            notes.push_back("Rds(on) is specified at a higher Vgs (" +
                            volts(*s_rv) + " V vs " + volts(*o_rv) +
                            " V) — it will be higher at the original's drive level");
        }
        // Neither record states the Vgs (ABT #4047: IRF730 -> IPP60R120C7 passed Rds(on) with no
        // word on its basis). The Qg / Coss rule for the same case: compared as stated, with the
        // shared note; no row, no demotion, no cap.
        if (!o_rv && !s_rv) {
            const auto o_r = num(original, "rds_on"), s_r = num(cand, "rds_on");
            if (o_r && s_r) {
                char vals[96];
                std::snprintf(vals, sizeof vals, "original %.4g ohm, substitute %.4g ohm", *o_r,
                              *s_r);
                notes.push_back(compared_as_stated_note("on-resistance", vals, "Vgs", "Rds(on)",
                                                        "falls with"));
            }
        }
        // The candidate's Rds(on) with no stated test Vgs, against an original whose is
        // stated: the two numbers may not describe the same drive, so the rds_on verdict
        // above is a comparison of unknown basis. Say so instead of letting the "pass"
        // stand alone — BSC028N08NS5's 2.8 mOhm (no Vgs on record) passed against a
        // 3.4 mOhm-at-10 V original with nothing beside it (ABT #2045).
        if (o_rv && !s_rv && num(cand, "rds_on")) {
            params.push_back({{"name", "rds_on_basis"}, {"verdict", UNVERIFIED}});
            notes.push_back("the substitute's record does not state the Vgs its Rds(on) is "
                            "specified at (the original's is at " + volts(*o_rv) +
                            " V), so the Rds(on) comparison may not hold at the original's "
                            "drive — confirm it from the datasheet");
        }
        // The mirror (rule R1; ABT #3935, as #3637 did for Vgs max): the ORIGINAL states no test
        // Vgs. Not repeated when rds_on_over_gate_rating already put the row and its note.
        if (!o_rv && s_rv && num(original, "rds_on") && num(cand, "rds_on") &&
            !rds_on_over_gate_rating) {
            params.push_back({{"name", "rds_on_basis"}, {"verdict", UNVERIFIED}});
            notes.push_back("the original's record does not state the Vgs its Rds(on) is "
                            "specified at (the substitute's is at " + volts(*s_rv) +
                            " V), so the Rds(on) comparison may not hold at the existing gate "
                            "drive — confirm it from the original's datasheet");
        }
        // Vgs(max) is the gate's absolute rating: a lower one can be exceeded by
        // the existing driver and destroy the part.
        // A lower rating is a measured regression and counts toward the direction: SiSS60DN
        // (16 V) came back 'upgrade' for IRFR8314 (20 V) beside this very WARN (Qarlos
        // bench 20276947). An original's rating the substitute's record does not state is a
        // secondary axis stated on one side (owner, 2026-11-09): UNVERIFIED and noted, no
        // demotion, no cap — TK290P60Y (30 V) -> IPD60R280P7S showed no Vgs(max) verdict at
        // all (bench 20575296).
        auto o_gm = num(original, "vgs_max"), s_gm = num(cand, "vgs_max");
        if (drive_over_rating) {
            // The existing drive (the original's Rds(on) Vgs) already exceeds the substitute's
            // absolute rating: an established overstress at the original's drive, not a caveat
            // (ABT #2827). FAIL, counted as a regression.
            params.push_back({{"name", "vgs_max"}, {"verdict", FAIL}});
            demote();
            penalty += opt.gate_weight * kVerdictFailPenalty;
            ++worse;
            notes.push_back("the original's " + volts(*o_rv) +
                            " V gate drive (the Vgs its Rds(on) is specified at) exceeds the "
                            "substitute's maximum gate-source voltage of " + volts(*s_gm) +
                            " V" +
                            (o_gm ? " (the original is rated " + volts(*o_gm) + " V)"
                                  : std::string()) +
                            " — the gate drive must be changed before this swap");
        } else if (o_gm && s_gm && *s_gm < *o_gm - 1e-9) {
            params.push_back({{"name", "vgs_max"}, {"verdict", WARN}});
            demote();
            penalty += opt.gate_weight * kVerdictWarnPenalty;
            ++worse;
            notes.push_back("lower maximum gate-source voltage than the original (" +
                            volts(*s_gm) + " V vs " + volts(*o_gm) +
                            " V) — check the existing gate drive cannot exceed it");
        } else if (o_gm && !s_gm) {
            params.push_back({{"name", "vgs_max"}, {"verdict", UNVERIFIED}});
            notes.push_back("the original's maximum gate-source voltage is " + volts(*o_gm) +
                            " V; the substitute's record states none, so it could not be "
                            "checked against the existing gate drive — confirm it from the "
                            "datasheet");
        } else if (!o_gm && s_gm) {
            // The mirror (lead rule R1; ABT #3637: SiSS76LDN, rated 12 V, ranked first for
            // BSZ0703LS, whose record states no rating, with no row and no word). A drive above
            // the rating is the FAIL above; anything else is UNVERIFIED with a note naming the
            // rating, no demotion, no cap (a secondary axis stated on one side, owner
            // 2026-11-09). The Vgs the original's Rds(on) is specified at is quoted only as what
            // the record states, not as the circuit's drive (R4).
            params.push_back({{"name", "vgs_max"}, {"verdict", UNVERIFIED}});
            notes.push_back("the substitute's maximum gate-source voltage is " + volts(*s_gm) +
                            " V; the original's record states none" +
                            (o_rv ? " (its Rds(on) is specified at Vgs = " + volts(*o_rv) + " V)"
                                  : std::string()) +
                            ", so it could not be checked against the existing gate drive — "
                            "confirm the drive, including its overshoot, stays within " +
                            volts(*s_gm) + " V");
        }
    }

    // ── crystal load capacitance ────────────────────────────────────────────
    // A crystal is specified AT a load capacitance; the board's load network is
    // built for that value. A substitute specified for a different CL runs off
    // frequency in the existing circuit while looking entirely correct. Applies
    // to passive resonators only — an oscillator carries its own circuit.
    if (cat == "timeBase" &&
        is_passive_resonator(str(original, "technology"), str(original, "device_type")) &&
        is_passive_resonator(str(cand, "technology"), str(cand, "device_type"))) {
        // Records state CL in farads (load_capacitance) or in pF — the parameter
        // table's own key (load_capacitance_pF); read either, or the gate never
        // sees a value from the latter and waves every CL through.
        auto load_cl = [](const json& j) -> std::optional<double> {
            if (auto f = num(j, "load_capacitance")) return f;
            if (auto pf = num(j, "load_capacitance_pF")) return *pf * 1e-12;
            return std::nullopt;
        };
        auto o_cl = load_cl(original), s_cl = load_cl(cand);
        if (auto ppm = crystal_pull_ppm(o_cl, s_cl)) {
            const double mag = std::abs(*ppm);
            if (mag > 5.0) {  // below this the pull is lost in the part's own tolerance
                // The stated CL, not rounded to a whole pF: 8.5 pF printed as "9 pF vs 9 pF"
                // beside a FAIL (Qarlos r10 seed 23507708, 7V-25.000MAAB-T -> 830051068).
                auto pf = [](double farads) {
                    char b[32];
                    std::snprintf(b, sizeof b, "%g", farads * 1e12);
                    return std::string(b);
                };
                // One CL row (ABT #3764): the table's load_capacitance_pF row, when the specs
                // state CL in pF, already carries the comparison; the gate sets its verdict
                // instead of pushing a second row under another name (TZ2805D ->
                // ABM10A-50.000MHz-10-D2Y-T3 carried both, Qarlos r49 #77). A spec stating CL
                // only in farads has no table row, so the gate adds it under the same name.
                bool cl_row = false;
                for (auto& p : params)
                    if (p.value("name", "") == "load_capacitance_pF") {
                        p["verdict"] = FAIL;
                        cl_row = true;
                    }
                if (!cl_row)
                    params.push_back({{"name", "load_capacitance_pF"}, {"verdict", FAIL}});
                notes.push_back(
                    "specified for a different load capacitance (" +
                    pf(*s_cl) + " pF vs " + pf(*o_cl) +
                    " pF): in the original's load network it would run roughly " +
                    std::to_string(static_cast<int>(std::llround(mag))) +
                    " ppm off frequency (estimate, typical C0/C1)");
                return reject("crystal specified for a different load capacitance");
            }
        }
        // One side states its CL, the other does not (Qarlos r33, seed 35551543:
        // AB308-12.000MHZ-18-R50-5, an 18 pF crystal, took ECS-120-S-5PX-TR, whose record states
        // none, with a bare UNVERIFIED load_capacitance_pF row and no word). The ceramic
        // resonator rule below for a one-sided built-in capacitance: UNVERIFIED (the table row
        // already says so) and a note naming the stated value. CL is a hard-gate spec of the
        // family, so since ABT #2656 (ECS-196-S-23A-EN-TR, no CL on record, took six 18 pF
        // Abracon crystals as drop_in / upgrade) the one-sided case is capped at minor_review
        // and its direction is 'unknown' (crystal_cl_unverified), like every other unverified
        // hard gate; no penalty is added.
        if (o_cl.has_value() != s_cl.has_value()) {
            char b[400];
            if (o_cl)
                std::snprintf(b, sizeof b,
                              "the original is specified at a %g pF load capacitance; the "
                              "substitute's record states none, so whether it oscillates on "
                              "frequency in the original's load network is unknown — this "
                              "hard-gate spec is UNVERIFIED, so the swap cannot be a drop-in; "
                              "confirm its load capacitance from the datasheet",
                              *o_cl * 1e12);
            else
                std::snprintf(b, sizeof b,
                              "the substitute is specified at a %g pF load capacitance; the "
                              "original's record states none — this hard-gate spec is "
                              "UNVERIFIED, so the swap cannot be a drop-in; confirm the "
                              "original's load capacitance from its datasheet before this swap",
                              *s_cl * 1e12);
            notes.push_back(b);
            demote();
            crystal_cl_unverified = true;
        }
    }

    // ── ceramic resonator built-in load capacitors ──────────────────────────
    // A three-terminal ceramic resonator carries its load capacitors inside
    // (TDAS electrical.builtInCapacitance): the board has no load network of its own, so
    // these capacitors ARE the load the resonator oscillates into — the same fact the crystal
    // CL gate above guards, and judged the same way. Not extracted before, so CSTNE16M0VH3C
    // (15 pF) took 22 pF and capacitor-less parts with no verdict at all (Qarlos r11 24031353,
    // r13 25288101, bench 20575296). Rule, between two ceramic resonators:
    //   both stated, different -> FAIL, rejected like a crystal with a different CL, with a
    //     note giving both values. No ppm estimate: the crystal pull formula's typical C0/C1
    //     are quartz figures and say nothing about a ceramic resonator;
    //   both stated, equal     -> PASS;
    //   one side only          -> UNVERIFIED, with a note naming the stated value. TDAS says
    //     an absent value means "no built-in capacitors", but Kelvin does not read silence as
    //     a value: the note says what the record does and does not state. No cap (the CL axis
    //     is not one of the owner's primary axes);
    //   neither                -> silent.
    if (cat == "timeBase" && str(original, "technology") == "ceramicResonator" &&
        str(cand, "technology") == "ceramicResonator") {
        const auto o_b = num(original, "built_in_capacitance"),
                   s_b = num(cand, "built_in_capacitance");
        auto pf = [](double farads) {
            char b[32];
            std::snprintf(b, sizeof b, "%g", farads * 1e12);
            return std::string(b);
        };
        if (o_b && s_b) {
            // 1e-6 relative: the records' farads are decimal renderings, not a tolerance.
            if (std::fabs(*s_b - *o_b) > 1e-6 * std::max(*o_b, *s_b)) {
                params.push_back({{"name", "built_in_capacitance"}, {"verdict", FAIL}});
                notes.push_back("different built-in load capacitors (" + pf(*s_b) + " pF vs " +
                                pf(*o_b) +
                                " pF): the resonator oscillates into its own capacitors, so it "
                                "would run under a different load in the original's circuit");
                return reject("ceramic resonator with different built-in load capacitors");
            }
            params.push_back({{"name", "built_in_capacitance"}, {"verdict", PASS}});
        } else if (o_b || s_b) {
            params.push_back({{"name", "built_in_capacitance"}, {"verdict", UNVERIFIED}});
            notes.push_back(o_b ? "the original has " + pf(*o_b) +
                                      " pF built-in load capacitors; the substitute's record "
                                      "states none — confirm from its datasheet whether it has "
                                      "built-in capacitors (a two-terminal part needs an "
                                      "external load network)"
                                : "the substitute has " + pf(*s_b) +
                                      " pF built-in load capacitors; the original's record "
                                      "states none — confirm both parts' load capacitors and "
                                      "terminal count from the datasheets");
        }
    }

    // ── automotive grade (AEC-Q), decoded from the MPN ───────────────────────
    // Fires even when the original is not in the catalogue, which is exactly
    // when an engineer most needs to be told.
    // The catalogue's structured `qualification` field is authoritative where it
    // exists; the MPN decode is the fallback for parts we hold no record of.
    //
    // Three answers, not two. A family whose spec CARRIES a `qualification` key (MOSFETs)
    // is one whose records can state the grade, so a record that states none is UNKNOWN —
    // not commercial. Reading silence as "commercial" FAILED Vishay's SQ4153EY (an SQ-line
    // part whose TAS record has no part.qualification, like 464 of the 465 Vishay SQ*
    // MOSFETs) against the AEC-Q101 DMP1011LFV as "substitute is commercial", a claim no
    // record makes. Kelvin does not decode the grade from a vendor prefix here: "SQ means
    // automotive" is a guess, and the gap belongs to the catalogue. Likewise a label that
    // says "Automotive" without naming AEC-Q states a market, not a qualification, so it is
    // unknown too. "-" is a placeholder, i.e. silence. Families without the field keep the
    // MPN decode as their only evidence. Capacitors carry the key (ABT #3392; mapped at extraction
    // from the stated application and approvals), so a silent capacitor record is UNKNOWN too and
    // only a stated general-purpose application is commercial.
    // A resistor row carries its stated qualification since ABT #3327 (718,481 records state
    // AEC-Q200): CRCW1206180RFKEA, stated AEC-Q200, took RC1206FR-07180RL with no automotive row.
    // A resistor spec WITHOUT the key (a caller that holds no record) is still an exception (ABT
    // #2966): the MPN decode knows only the automotive series (YAGEO AC), and an MPN it does not
    // recognise says nothing about the part, so it is UNKNOWN, never commercial: Vishay
    // CRCW1206140RFKEA and Panasonic ERA8VEB1400V were FAILED as "commercial" against YAGEO's
    // AC1206FR-07140RL on no record's word (Qarlos r38 seed 38483955).
    enum class Grade { Aec, NotAec, Unknown };
    const bool silent_is_unknown = cat == "resistor";
    auto grade_of = [&](const json& p) {
        switch (stated_qualification(str(p, "qualification"))) {
            case StatedQualification::AecQ: return Grade::Aec;
            case StatedQualification::AutomotiveLabel: return Grade::Unknown;
            case StatedQualification::Other: return Grade::NotAec;
            case StatedQualification::Unstated: break;
        }
        if (is_automotive_grade(str(p, "mpn"), str(p, "manufacturer"), cat)) return Grade::Aec;
        return p.contains("qualification") || silent_is_unknown ? Grade::Unknown : Grade::NotAec;
    };
    // A bare "Automotive" label on the ORIGINAL (Qarlos 2026-11-09, seed 20470567). The label
    // reads UNKNOWN for a SUBSTITUTE (it does not establish AEC-Q), and the same reading on
    // the original's side made the whole gate skip: Infineon's IPW65R048CFDA, qualification
    // "Automotive", was replaced by Vishay SiHG61N65EF (no qualification on record) graded
    // 'recommended' with no note. The original's label is still a statement that the part
    // was built for automotive service, and the design it sits in may depend on that, so the
    // gate engages for it too. Rule (DECISION for the owner to confirm):
    //   * substitute names AEC-Q, or carries the same bare automotive label -> nothing
    //     flagged (it claims at least what the original claims);
    //   * substitute states a non-automotive grade (Industrial, Standard, ...) -> FAIL, as for
    //     an AEC-Q original;
    //   * substitute states nothing -> UNVERIFIED, demoted to partial, with a note.
    auto automotive_label = [&](const json& p) {
        return stated_qualification(str(p, "qualification")) ==
               StatedQualification::AutomotiveLabel;
    };
    const Grade o_grade = grade_of(original);
    const bool o_label_only = o_grade != Grade::Aec && automotive_label(original);
    if (o_label_only) {
        const Grade g = grade_of(cand);
        const std::string oq = str(original, "qualification");
        const std::string q = str(cand, "qualification");
        if (g == Grade::NotAec) {
            params.push_back({{"name", "automotive_grade"}, {"verdict", FAIL}});
            demote();
            penalty += opt.gate_weight * kVerdictFailPenalty;
            notes.push_back("original is labelled \"" + oq + "\" (an automotive part); the "
                            "substitute's record states \"" + q +
                            "\" — not an automotive part");
        } else if (g == Grade::Unknown && !automotive_label(cand)) {
            params.push_back({{"name", "automotive_grade"}, {"verdict", UNVERIFIED}});
            demote();
            notes.push_back("original is labelled \"" + oq +
                            "\" (an automotive part); the substitute's record states no "
                            "qualification, so its automotive grade is UNVERIFIED — confirm "
                            "AEC-Q qualification from the datasheet");
        }
    }
    if (o_grade == Grade::Aec) {
        const Grade g = grade_of(cand);
        if (g == Grade::NotAec) {
            params.push_back({{"name", "automotive_grade"}, {"verdict", FAIL}});
            demote();
            penalty += opt.gate_weight * kVerdictFailPenalty;
            notes.push_back("original is an automotive (AEC-Q) grade part; substitute is commercial");
        } else if (g == Grade::Unknown) {
            // An AEC-Q original cannot be replaced on the record's word by a part whose
            // qualification nobody has established: the verdict is UNVERIFIED and the status
            // is demoted (never 'recommended'), at no extra penalty. The grade is NOT capped
            // (owner rule, ABT #2966): status demotion only.
            params.push_back({{"name", "automotive_grade"}, {"verdict", UNVERIFIED}});
            demote();
            const std::string q = str(cand, "qualification");
            notes.push_back(
                "original is an automotive (AEC-Q) grade part; the substitute's record " +
                (q.empty() || q == "-" ? std::string("states no qualification")
                                       : "says \"" + q + "\" but names no AEC-Q qualification") +
                ", so its grade is UNVERIFIED — confirm AEC-Q qualification from the datasheet");
        }
    }

    // ── magnetic automotive (MAS part.automotive; owner 2026-12-08, ABT #3199) ──────────
    // A magnetic record states its automotive grade only as the MAS boolean part.automotive
    // (MagneticRow.automotive, "yes" / "no" / "" unstated), never as a qualification string, so
    // the grade gate above never saw it: Pulse's ABSY00100505481Y00 (automotive: true) took
    // Murata BLM15BX471SN1D (automotive: false) and others as 'recommended' with no word
    // (Qarlos r40-42 seed 40159619). The boolean names a market, not an AEC-Q qualification
    // (the label rule above). Rule (owner 2026-12-08, follows ABT #884 and #2966): against a
    // stated-automotive original, a substitute that STATES it is not automotive FAILS the
    // automotive_grade row (demoted, fail penalty -> major_review, as ABT #884 ruled for beads);
    // a substitute that states nothing is UNVERIFIED, demoted, with a note, no penalty and no
    // grade cap. A substitute stated automotive passes silently; an original not stated
    // automotive holds nothing. Decided on the row's tri-state value only, nothing decoded from
    // an MPN.
    if ((cat == "magnetic" || cat == "chipBead") && str(original, "automotive") == "yes" &&
        str(cand, "automotive") != "yes") {
        const bool stated_no = str(cand, "automotive") == "no";
        params.push_back({{"name", "automotive_grade"}, {"verdict", stated_no ? FAIL : UNVERIFIED}});
        demote();
        if (stated_no) penalty += opt.gate_weight * kVerdictFailPenalty;
        notes.push_back(std::string("the original is stated an automotive part; the substitute's "
                                    "record ") +
                        (stated_no ? std::string("states it is not an automotive part, so it "
                                                 "does not replace an automotive original")
                                   : std::string("does not state whether it is an automotive "
                                                 "part — confirm its automotive (AEC-Q200) "
                                                 "qualification from the datasheet before this "
                                                 "swap")));
    }

    // ── qualified reliability (MIL / established-reliability level) ──────────
    // A part qualified to a failure-rate level under a named specification (PEAS
    // qualifiedReliability: MIL-PRF-55681 grade S, MIL-PRF-39003 grade R at 0.001 %/1000 h)
    // is bought for that certification; a commercial part of the same ratings does not carry
    // it. CDR31BP470BFYSAB (MIL-PRF-55681, grade S) took Murata GRM commercial parts with no
    // reliability caveat (Qarlos 2026-11-09, seed 20365838). Treated like the AEC-Q grade, the
    // record's word only (nothing decoded from an MPN or a series). Rule:
    //   * the original states no qualification -> nothing to hold, not compared;
    //   * same specification and same grade (or the original states no grade) -> PASS;
    //   * same specification, both state a failure rate -> the substitute's at or below the
    //     original's PASSes, above it FAILs with both rates quoted;
    //   * anything else — the substitute states no qualification, another specification, or
    //     another grade with no rates to compare (the same letter means different rates under
    //     different specifications, and the order of letters is the specification's) ->
    //     UNVERIFIED, noted, and the grade capped below drop_in.
    bool qualification_unverified = false;
    if (cat == "capacitor") {
        const std::string o_q = str(original, "qualified_spec"), s_q = str(cand, "qualified_spec");
        if (!o_q.empty()) {
            const std::string o_g = str(original, "qualified_grade"), s_g = str(cand, "qualified_grade");
            const auto o_fr = num(original, "qualified_failure_rate"),
                       s_fr = num(cand, "qualified_failure_rate");
            auto level = [](const std::string& q, const std::string& g) {
                return q + (g.empty() ? std::string() : " grade " + g);
            };
            auto fit = [](double per_s) {  // FIT = failures per 1e9 h
                char b[48];
                std::snprintf(b, sizeof b, "%.4g FIT", per_s * 3600.0 * 1e9);
                return std::string(b);
            };
            const std::string o_level = level(o_q, o_g);
            if (s_q == o_q && (o_g.empty() || s_g == o_g)) {
                params.push_back({{"name", "qualified_reliability"}, {"verdict", PASS}});
            } else if (s_q == o_q && o_fr && s_fr) {
                const bool worse_rate = *s_fr > *o_fr * (1.0 + 1e-6);
                params.push_back(
                    {{"name", "qualified_reliability"}, {"verdict", worse_rate ? FAIL : PASS}});
                if (worse_rate) {
                    demote();
                    ++worse;
                    penalty += opt.gate_weight * kVerdictFailPenalty;
                    notes.push_back("higher qualified failure rate: the substitute is " +
                                    level(s_q, s_g) + " (" + fit(*s_fr) + ") against the original's " +
                                    o_level + " (" + fit(*o_fr) + ")");
                }
            } else {
                qualification_unverified = true;
                params.push_back({{"name", "qualified_reliability"}, {"verdict", UNVERIFIED}});
                demote();
                notes.push_back(
                    "the original is qualified to " + o_level + "; " +
                    (s_q.empty() ? std::string("the substitute's record states no qualified "
                                               "reliability level")
                                 : "the substitute's record states " + level(s_q, s_g) +
                                       ", which cannot be ranked against it from the records") +
                    " — confirm the program accepts it before substituting");
            }
        }
    }

    // ── rated voltage decoded from the MPN, when the record lacks it ─────────
    if (cat == "capacitor" && !num(original, "voltage") && !num(cand, "voltage")) {
        auto od = decode_cap_mpn(str(original, "mpn"), str(original, "manufacturer"));
        auto sd = decode_cap_mpn(str(cand, "mpn"), str(cand, "manufacturer"));
        if (od.voltage && sd.voltage) {
            const char* verdict = *sd.voltage >= *od.voltage ? PASS : FAIL;
            params.push_back({{"name", "voltage_from_mpn"}, {"verdict", verdict}});
            if (verdict == FAIL) {
                notes.push_back("substitute's MPN-decoded rated voltage is below the original's");
                return reject("rated voltage (decoded from MPN) below the original");
            }
        }
    }

    // ── MLCC DC-bias: compare EFFECTIVE capacitance at the operating point ───
    if (cat == "capacitor" && opt.operating_voltage && *opt.operating_voltage > 0) {
        auto oc = effective_capacitance_at_bias(
            num(original, "value_si"), num(original, "voltage"),
            num(original, "capacitance_saturation_mlcc"), num(original, "vth_mlcc"),
            *opt.operating_voltage);
        auto sc = effective_capacitance_at_bias(
            num(cand, "value_si"), num(cand, "voltage"),
            num(cand, "capacitance_saturation_mlcc"), num(cand, "vth_mlcc"),
            *opt.operating_voltage);
        if (oc || sc) {
            auto v = score_directional(oc, sc, Mode::HigherBetter, 0.9, 0.9);
            params.push_back({{"name", "c_bias"}, {"verdict", v.verdict}});
            if (v.verdict == FAIL || v.verdict == WARN) {
                demote();
                penalty += opt.gate_weight * v.penalty;
                notes.push_back("effective capacitance under DC bias falls short of the original");
            }
            // Asked for by the caller (operating_voltage) and not answerable: said (ABT #3935).
            if (oc.has_value() != sc.has_value())
                notes.push_back(std::string("effective capacitance under DC bias not compared: ") +
                                (oc ? "the substitute's" : "the original's") +
                                " record carries no bias data; confirm it from the datasheet");
        }
    }

    // ── lifecycle ────────────────────────────────────────────────────────────
    // Heaviside never consults this; Kelvin's catalogue carries it, so a
    // substitute that is not in production is surfaced rather than silently
    // recommended.
    //
    // One status rule (owner 2026-11-15): `lifecycle_status` is manufacturerInfo.status as the
    // record states it (null or "" = the record states none). A STATED non-production status
    // keeps the WARN below. A record stating none is not "not marked production" — nothing
    // says it is out of production either — so its lifecycle verdict is UNVERIFIED with a
    // 'status not stated' note: no demotion, no grade cap, and the same penalty term, so it
    // still ranks after an otherwise equal substitute that states production. A spec with no
    // `lifecycle_status` key (or one that is neither a string nor null) is a caller error and
    // throws: falling back to `is_production` cannot tell "not stated" from a stated
    // non-production status, and the no-fallback rule forbids guessing which (ABT #2432).
    //
    // Owner 2026-11-29 (ABT #2616): a STATED "obsolete" is a FAIL, not a WARN — a discontinued
    // part cannot be bought for a new build, so it must never grade drop_in or minor_review
    // (BU426A / BUV47, obsolete, were minor_review for PBHV8540X under the same note as the
    // NRND TTC014). The note names the stated status, so a reader is told the part is
    // discontinued, NRND, or preview/prototype rather than a generic "not production". The
    // other stated non-production values (nrnd, lastTimeBuy, preview, prototype: PEAS
    // manufacturerInfo.status) keep the WARN. "lastTimeBuy" (PEAS-RFC 0009) is an announced
    // discontinuation with final orders still accepted: it can still be bought, so it is not the
    // FAIL of "obsolete", but its note says it is going away (ABT #3616).
    if (opt.check_lifecycle) {
        auto warn_not_production = [&](const std::string& stated) {
            params.push_back({{"name", "lifecycle"}, {"verdict", WARN}});
            demote();
            penalty += opt.gate_weight * kVerdictWarnPenalty;
            notes.push_back(stated == "nrnd"
                                ? std::string("substitute is NRND (not recommended for new "
                                              "designs) — still made, but its manufacturer "
                                              "advises against new designs with it")
                            : stated == "lastTimeBuy"
                                ? std::string("substitute is in its last-time-buy period — its "
                                              "manufacturer has announced its discontinuation and "
                                              "still accepts final orders; do not rely on it for "
                                              "long-term production")
                                : "substitute's stated status is '" + stated +
                                      "', not production — confirm it can be ordered in "
                                      "volume before this swap");
        };
        auto fail_obsolete = [&] {
            params.push_back({{"name", "lifecycle"}, {"verdict", FAIL}});
            demote();
            penalty += opt.gate_weight * kVerdictFailPenalty;
            notes.push_back("substitute is obsolete (discontinued by its manufacturer) — it "
                            "cannot be relied on for a new build");
        };
        auto ls = cand.find("lifecycle_status");
        if (ls == cand.end())
            throw std::invalid_argument("cross_reference: substitute '" + str(cand, "mpn") +
                                        "' has no 'lifecycle_status' key (its record's "
                                        "manufacturerInfo.status, or null when it states none)");
        if (!ls->is_string() && !ls->is_null())
            throw std::invalid_argument("cross_reference: substitute '" + str(cand, "mpn") +
                                        "' has a 'lifecycle_status' that is neither a string "
                                        "nor null");
        std::string st = ls->is_string() ? ls->get<std::string>() : std::string();
        // The orderable codes' own statuses (decided 2026-12-25, ABT #4012; the four readings are
        // read_order_code_lifecycle's). IKD15N60RF states no part status and "nrnd" on its codes:
        // it was a drop_in with "status not stated". IPF013N04NF2S says production while its one
        // code is nrnd: no lifecycle row at all.
        //   * one status shared by the codes: the part's own, through the rows below, and said;
        //   * different ones: never production, so the conservative WARN, with the mix named;
        //   * "production" on some codes and nothing on the others: UNVERIFIED, no cap, as for
        //     any status not stated;
        //   * production against codes that all say otherwise: UNVERIFIED, capped at minor_review.
        const LifecycleReading codes =
            read_order_code_lifecycle(st, string_list(cand, "order_code_statuses"));
        std::string mix;
        for (const auto& s : codes.stated) mix += (mix.empty() ? "" : ", ") + s;
        if (codes.kind == OrderCodeLifecycle::FromCodes) {
            st = codes.status;
            if (st != "production")
                notes.push_back("the substitute's record states no status for the part itself; '" +
                                st + "' is what its orderable codes state");
        }
        if (codes.kind == OrderCodeLifecycle::CodesDiffer) {
            params.push_back({{"name", "lifecycle"}, {"verdict", WARN}});
            demote();
            penalty += opt.gate_weight * kVerdictWarnPenalty;
            notes.push_back("the substitute's orderable codes have different statuses (" + mix +
                            ") and its record states none for the part itself — confirm the "
                            "status of the code you order");
        } else if (codes.kind == OrderCodeLifecycle::PartlyProduction) {
            params.push_back({{"name", "lifecycle"}, {"verdict", UNVERIFIED}});
            penalty += opt.gate_weight * kVerdictWarnPenalty;
            notes.push_back("status not stated for every orderable code: some of the substitute's "
                            "codes are in production, the others state no status — confirm the "
                            "status of the code you order");
        } else if (codes.kind == OrderCodeLifecycle::Contradiction) {
            params.push_back({{"name", "lifecycle"}, {"verdict", UNVERIFIED}});
            demote();
            penalty += opt.gate_weight * kVerdictWarnPenalty;
            lifecycle_contradiction = true;
            notes.push_back("the substitute's record contradicts itself: the part is marked "
                            "production, but every one of its orderable codes is not (" + mix +
                            ") — confirm with the manufacturer that it can still be ordered");
        } else if (st.empty()) {
            params.push_back({{"name", "lifecycle"}, {"verdict", UNVERIFIED}});
            penalty += opt.gate_weight * kVerdictWarnPenalty;
            notes.push_back("status not stated: the substitute's record names no lifecycle "
                            "status, so it cannot be shown to be in production");
        } else if (st == "obsolete") {
            fail_obsolete();
        } else if (st != "production") {
            warn_not_production(st);
        }
    }

    // Say which axis went unweighed, or "unknown" reads as a shrug rather than a specific
    // gap the reader can close from a datasheet.
    if (direction_blind) {
        std::string axes;
        for (size_t i = 0; i < blind_axes.size(); ++i)
            axes += (i ? ", " : "") + blind_axes[i];
        notes.push_back("the original's record states no " + axes +
                        ", so the substitute's could not be weighed against it — better or "
                        "worse on that axis is unknown, whatever the other parameters say");
    }
    if (!magnetic_unweighed.empty()) {
        std::string axes;
        for (size_t i = 0; i < magnetic_unweighed.size(); ++i)
            axes += (i ? ", " : "") + magnetic_unweighed[i];
        notes.push_back("the original states its " + axes + "; the substitute's record does "
                        "not, so whether it is ahead or behind there is unknown — confirm it "
                        "from the datasheet before calling this swap an upgrade");
    }

    // ── a through-hole substitute for an original of no known mount (ABT #3401) ─
    // Diodes and MOSFETs take the explicit-mount rule above, so a package never set the mount, and
    // an original that states no land lifts the footprint cap: JAN1N6842U3 (no mount, package or
    // dimensions) took the TO-220AC MBR1060 of Panjit and Taiwan Semiconductor as a drop_in with
    // no mounting row, while onsemi's MBR1060, which states tht, was minor_review. A package that
    // is through-hole by its JEDEC outline says the same thing as that stated tht: the #2824
    // ladder's one-sided mount (UNVERIFIED, noted, capped at minor_review). It never rejects: an
    // unstated mount stays UNVERIFIED (owner 2026-11-29).
    if (opt.check_footprint && (cat == "diode" || cat == "mosfet") &&
        out.value("footprint", "") == "unknown" && normalize_mount(o_mt).empty() &&
        normalize_mount(s_mt).empty() && !through_hole_by_outline(o_pkg) &&
        through_hole_by_outline(s_pkg)) {
        params.push_back({{"name", "mounting"}, {"verdict", UNVERIFIED}});
        mount_unverified = true;
        notes.push_back("mount type not established (original: not stated, substitute: "
                        "through-hole, from its package " + s_pkg +
                        ") — confirm SMD vs through-hole from the datasheets");
    }

    // ── retracted sources (ABT #2035) ────────────────────────────────────────
    // Every source the substitute's record cites has been retracted (VLIN1626-02G: a
    // category browse page naming no order code). What the row says may be right, but
    // nothing verifies it, so no verdict drawn from it may read 'pass' or 'fits': each
    // becomes UNVERIFIED, the grade is capped as missing required data and the direction
    // is unknown. Regressions stay as they are — data that already disqualifies the part
    // does not become better for being unsourced.
    const bool cand_retracted = flag(cand, "provenance_retracted");
    if (cand_retracted) {
        for (auto& p : params)
            if (p.value("verdict", "") == PASS) p["verdict"] = UNVERIFIED;
        if (out.value("footprint", "") == "fits") out["footprint"] = "unknown";
        if (out.value("height_fit", "") == "fits") out["height_fit"] = "unknown";
        demote();
        penalty += opt.gate_weight * kVerdictFailPenalty;
        missing_required_data = true;
        notes.push_back("every source cited by the substitute's record is retracted — none of "
                        "its data is verified; confirm the part from its datasheet before "
                        "relying on any verdict here");
    }
    // ── inferred-only provenance (owner 2026-11-29, ABT #2608) ───────────────
    // Every provenance entry of the substitute's record, retracted or not, is
    // 'inferredNotVerified': its ratings were inferred (BSC025N10NS6: a series page, a distributor
    // link for a different part), never read from its own datasheet. It was graded on the same
    // footing as datasheet-verified candidates. Now: a 'provenance' row reading UNVERIFIED, a
    // caveat note, demoted, and capped below drop_in (primary_unverified at the grade site). The
    // compared verdicts stay as they are — the owner asked for the caveat and the cap, not for
    // blanking every comparison the way a retraction does.
    const bool cand_inferred_only = flag(cand, "provenance_inferred_only");
    if (cand_inferred_only) {
        params.push_back({{"name", "provenance"}, {"verdict", UNVERIFIED}});
        demote();
        notes.push_back("every source the substitute's record cites is marked 'inferred, not "
                        "verified' — none of its ratings was read from its own datasheet; "
                        "confirm them from the datasheet before relying on this match");
    }
    // The ORIGINAL's whole-record retraction was stated only as the original_unverified flag
    // and the site's banner: a consumer of the candidate (the MCP tool, the harness) got no
    // caveat and no reason (Qarlos r26 31990757, Vishay RGF1K). Named here, with the reason
    // the record gives. Owner 2026-11-13, Z2: the same treatment as a per-field retraction —
    // no PASS can be verified against the original's data, so each reads UNVERIFIED (a
    // 'fits' reads 'unknown') and the direction cannot read 'upgrade' or 'equivalent' (it was
    // PASS / 'upgrade' before: Vishay RGF1K -> 1N4006RLG). Regressions stay as they are. The
    // status stays capped as below; no grade cap beyond what UNVERIFIED implies.
    const bool orig_retracted_blind = flag(original, "provenance_retracted");
    if (orig_retracted_blind) {
        for (auto& p : params)
            if (p.value("verdict", "") == PASS) p["verdict"] = UNVERIFIED;
        if (out.value("footprint", "") == "fits") out["footprint"] = "unknown";
        if (out.value("height_fit", "") == "fits") out["height_fit"] = "unknown";
        const std::string why = str(original, "retraction_reason");
        notes.push_back("every source cited by the original's record is retracted" +
                        (why.empty() ? std::string() : " (" + why + ")") +
                        " — the original's data is unverified, so no verdict against it can be "
                        "relied on; confirm the original from its datasheet");
    }

    // ── fields resting only on retracted sources (owner 2026-11-13, S1) ────────
    // A record can carry a retracted entry for the whole record beside live entries scoped to
    // a few fields (VS-6CWH02FN-M3: a withdrawn category-page citation, and a live product page
    // for electrical.forwardCurrent only). Every other field then rests on the withdrawn source
    // alone. A comparison drawn from such a field, on either record, is read as UNVERIFIED (a
    // PASS cannot be verified by it) and a note names the retraction; a field with a live
    // source grades normally. Regressions stay as they are, as in the whole-record rule above.
    // The direction cannot then read 'upgrade' or 'equivalent' on unverified evidence.
    bool field_retraction_blind = false;
    if (!cand_retracted) {
        const bool orig_whole = flag(original, "provenance_retracted");
        std::vector<std::string> cand_axes, orig_axes;
        // Axes compared worse (WARN / FAIL) on a retracted figure: named too, verdict and
        // direction unchanged (ABT #4125; the verdict staying is owner 2026-11-13).
        std::vector<std::string> cand_worse, orig_worse;
        auto add = [](std::vector<std::string>& v, const std::string& label) {
            if (std::find(v.begin(), v.end(), label) == v.end()) v.push_back(label);
        };
        for (auto& p : params) {
            const std::string verdict = p.value("verdict", "");
            if (verdict != PASS && verdict != WARN && verdict != FAIL) continue;  // not compared
            const std::string name = p.value("name", "");
            const bool s = rests_on_retracted(cat, name, cand);
            const bool o = !orig_whole && rests_on_retracted(cat, name, original);
            if (!s && !o) continue;
            if (verdict != PASS) {
                if (s) add(cand_worse, param_label(name));
                if (o) add(orig_worse, param_label(name));
                continue;
            }
            p["verdict"] = UNVERIFIED;
            if (s) add(cand_axes, param_label(name));
            if (o) add(orig_axes, param_label(name));
        }
        for (const char* axis : {"footprint", "height_fit"}) {
            if (out.value(axis, "") != "fits") continue;
            const std::string name = std::string(axis) == "footprint" ? "footprint" : "height";
            const bool s = rests_on_retracted(cat, name, cand);
            const bool o = !orig_whole && rests_on_retracted(cat, name, original);
            if (!s && !o) continue;
            out[axis] = "unknown";
            if (s) add(cand_axes, name == "footprint" ? "footprint" : "height");
            if (o) add(orig_axes, name == "footprint" ? "footprint" : "height");
        }
        auto join = [](const std::vector<std::string>& v) {
            std::string s;
            for (size_t i = 0; i < v.size(); ++i)
                s += (i == 0 ? "" : i + 1 == v.size() ? " and " : ", ") + v[i];
            return s;
        };
        auto because = [&](const json& row) {
            const std::string r = str(row, "retraction_reason");
            return r.empty() ? std::string() : " (" + r + ")";
        };
        if (!cand_axes.empty())
            notes.push_back("the substitute's " + join(cand_axes) +
                            " rest only on a source its record has retracted" + because(cand) +
                            " — no live source verifies them, so they read unverified; confirm "
                            "them from the datasheet");
        if (!orig_axes.empty())
            notes.push_back("the original's " + join(orig_axes) +
                            " rest only on a source its record has retracted" + because(original) +
                            " — the comparison against them is unverified; confirm them from the "
                            "datasheet");
        for (const bool of_cand : {true, false}) {
            const auto& worse_axes = of_cand ? cand_worse : orig_worse;
            if (worse_axes.empty()) continue;
            notes.push_back(std::string(of_cand ? "the substitute's " : "the original's ") +
                            join(worse_axes) +
                            (worse_axes.size() == 1 ? " rests" : " rest") +
                            " only on a source its record has retracted" +
                            because(of_cand ? cand : original) +
                            " — the comparison came out worse and that verdict stands, but it is "
                            "drawn from a withdrawn figure; confirm it from the datasheet");
        }
        field_retraction_blind = !cand_axes.empty() || !orig_axes.empty();
    }

    // Honesty: an unverified original can never be a clean 'recommended'. An original
    // whose every source is retracted is unverified the same way (ABT #2035).
    if (!opt.original_verified || flag(original, "provenance_retracted")) {
        if (status == "recommended") status = "partial";
        out["original_unverified"] = true;
    }

    // ── several connector identities unverified at once (owner, 2026-11-12) ──
    // One identity stated by one record only is a gap an engineer closes from one datasheet
    // (minor_review, or no cap for a family-variant identity). Three or more together mean
    // the substitute's record establishes almost nothing of what makes it THIS connector:
    // D38999/20MG11BN (female, panel-mount, shell 21, coding N, threaded) took
    // YDIV46E21-11PNC009, whose record states none of the five, as minor_review (Qarlos bench
    // 20365838; it is a wire-to-wire plug). Counted: axes the ORIGINAL states and the
    // substitute's record does not (owner 2026-11-13, W1: an axis stated only by the
    // substitute is not a gap; stating extra data never hurts a candidate) — gender,
    // wire termination, contact pitch, contact rows, board mount, orientation (owner,
    // 2026-11-13; TW-03-05-F-Q-365-090 -> WT12PD9), and the family-variant identities. Contact
    // positions never counts: an original that states them against a silent substitute is
    // rejected (hard identity), so only the substitute-only direction reaches here. DECISION for the owner: the variant
    // identities (actuator type, shell size, coding, coupling type) count although a single one
    // is uncapped (interface_standard's treatment, which is NOT counted); pluggable is a capped
    // one-sided connector axis but not an identity in the owner's list, and is not counted.
    constexpr size_t kConnectorIdentityGapsMajor = 3;
    const bool connector_identity_gaps_major =
        connector_identity_gaps.size() >= kConnectorIdentityGapsMajor;
    if (connector_identity_gaps_major) {
        demote();
        std::string names;
        for (size_t i = 0; i < connector_identity_gaps.size(); ++i)
            names += (i ? ", " : "") + connector_identity_gaps[i];
        notes.push_back(std::to_string(connector_identity_gaps.size()) +
                        " connector identity axes are unverified (stated on one side only: " +
                        names +
                        ") — the substitute's record does not establish that it is the same "
                        "connector; confirm each from the datasheets");
    }

    // The same cap for a rating the original's record states on a retracted source only: it says
    // so instead of "states no" (ABT #4125).
    for (const std::string& w : orig_withdrawn_primary) {
        demote();
        notes.push_back("the original's " + w +
                        ". It was not used, so nothing holds the substitute to the original's "
                        "requirement there — capped below drop_in; confirm the original's rating "
                        "from its datasheet before this swap");
    }
    if (!orig_unstated_primary.empty()) {
        std::string axes;
        for (size_t i = 0; i < orig_unstated_primary.size(); ++i)
            axes += (i ? ", " : "") + orig_unstated_primary[i];
        demote();
        notes.push_back("the original's record states no " + axes +
                        "; the substitute's does, but nothing holds it to the original's "
                        "requirement there — capped below drop_in; confirm the original's "
                        "rating from its datasheet before this swap");
    }
    // No physical data on the candidate at all while the original states some (owner
    // 2026-11-14; kNoPhysicalDataPenalty): capped, a small extra penalty, and a note.
    const bool cand_no_physical_data = (opt.check_footprint || cat == "connector") &&
                                       states_physical_data(original) &&
                                       !states_physical_data(cand);
    if (cand_no_physical_data) {
        demote();
        penalty += opt.footprint_weight * kNoPhysicalDataPenalty;
        // When the mount gate has already reported the missing mount (mount_unverified), this
        // note leaves the mount out: one mount note per candidate (owner 2026-11-14; the
        // connector guard "exactly one mount verdict and one note").
        notes.push_back(mount_unverified
                            ? "the substitute's record states no physical data at all (no case "
                              "or package, no dimensions; its board attach is noted separately) "
                              "— its size is unknown, a ranking penalty, so it ranks after an "
                              "otherwise equal part of a known size; "
                              "confirm the package from its datasheet before this swap"
                            : "the substitute's record states no physical data at all (no case or "
                              "package, no dimensions, no mount) — its size and how it mounts are "
                              "unknown, a ranking penalty, so it ranks after an otherwise equal "
                              "part of a known size; confirm the "
                              "package from its datasheet before this swap");
    }
    if (!both_unstated_primary.empty()) {
        std::string axes;
        for (size_t i = 0; i < both_unstated_primary.size(); ++i)
            axes += (i ? ", " : "") + both_unstated_primary[i];
        demote();
        notes.push_back("neither record states the " + axes +
                        " — a primary rating the match turns on was not compared, so the grade "
                        "is capped below drop_in; confirm it from both datasheets before this "
                        "swap");
    }
    // ABT #3080 / #3097 / #3131 (capacitor), #3407 (resistor), #3353 (magnetic): an over-rating
    // note gains its body claim only now that the bodies were compared (over_rating_body_bigger,
    // set in the physical-fit block).
    if (over_rating_body_bigger)
        for (const auto& [plain, with_body] : over_rating_body_notes)
            for (auto& n : notes)
                if (n == plain) n = with_body;
    out["status"] = status;
    out["penalty"] = penalty;
    out["params"] = params;
    if (!notes.empty()) out["notes"] = notes;

    // ── grade + direction ────────────────────────────────────────────────────
    bool any_warn = false, any_fail = false;
    for (const auto& p : params) {
        const std::string v = p.value("verdict", "");
        if (v == WARN) any_warn = true;
        if (v == FAIL) any_fail = true;
    }
    FootprintTier tier = FootprintTier::Unknown;
    bool footprint_unverified = false;
    if (out.contains("footprint")) {
        const std::string f = out["footprint"];
        tier = f == "fits"              ? FootprintTier::Fits
               : f == "smaller"         ? FootprintTier::Smaller
               : f == "one_size_larger" ? FootprintTier::OneSizeLarger
               : f == "overflows"       ? FootprintTier::Overflows
                                        : FootprintTier::Unknown;
        // Only a literal "unknown" (dims/case-code missing) is UNVERIFIED and blocks
        // a drop-in via grade_for; "different_case" already carries a WARN param
        // (any_warn -> minor_review), so it must not also read as unverified.
        footprint_unverified = (f == "unknown") && !footprint_unstated_both;
    }
    // The clearance axis, carried alongside the land one: a body that no longer
    // clears the enclosure is outside the original's board space just as surely as
    // one that overhangs the pads.
    HeightFit hfit = HeightFit::Unknown;
    if (out.contains("height_fit")) {
        const std::string h = out["height_fit"];
        hfit = h == "fits"          ? HeightFit::Fits
               : h == "taller"      ? HeightFit::Taller
               : h == "much_taller" ? HeightFit::MuchTaller
                                    : HeightFit::Unknown;
    }
    // ── which one-sided UNVERIFIED axes cap the grade (owner's rule, 2026-11-09) ──────────
    // A benchmark showed drop-ins falling from 28 % to 12 %, mostly because a substitute that
    // does not state a SECONDARY axis was capped at minor_review. The rule now:
    //   * PRIMARY axis stated by one side only (or on an incomparable basis) -> UNVERIFIED,
    //     noted, demoted, and capped (minor_review below; major_review where the absence is
    //     missing_required_data);
    //   * SECONDARY axis stated by one side only (or on an incomparable basis) -> UNVERIFIED
    //     and noted, any direction effect kept and any penalty kept, but NO demotion and NO
    //     cap, so drop_in stays reachable;
    //   * an ESTABLISHED mismatch (both sides state the axis: WARN / FAIL) is unchanged.
    //
    //   axis (flag / site)                                   class      unverified ->
    //   ---------------------------------------------------  ---------  -------------------
    //   land / footprint unknown (footprint_unverified)       primary    cap minor_review
    //   land / footprint unknown, NEITHER record states a
    //     land or a package (footprint_unstated_both; also
    //     both naming one generic package string; or the
    //     ORIGINAL states no land and no package,
    //     owner 2026-11-13 N1b)                               both-unst. UNVERIFIED + penalty,
    //                                                                    no cap
    //   lead form axial/radial (lead_form_unverified)         primary    cap minor_review
    //   SMD / THT / board mount (mount_unverified)            primary    cap minor_review
    //   connector pitch alignment (connector_pitch_unverif.)  primary    cap minor_review
    //   connector gender/termination/pitch/rows (identity)    primary    cap minor_review
    //   connector variant identity (actuator type, shell
    //     size, coding, coupling type), one alone             primary    note only, no cap
    //   connector identities stated by the ORIGINAL only, 3
    //     or more of gender, termination, pitch, rows, board
    //     mount, orientation and the variant identities
    //     (connector_identity_gaps; owner 2026-11-13 W1)    primary    cap major_review
    //   connector orientation (connector_orientation_unv.)    primary    cap minor_review
    //   connector pluggable vs fixed (pluggable_unverified)   primary    cap minor_review
    //   cable-core cable diameter / pass count not stated by
    //     the substitute (owner 2026-11-14; cable_core_unv.)  primary    cap minor_review
    //   diode / MOSFET die configuration, internal connection primary  cap minor_review
    //   oscillator control-pin function (timebase_pin_unv.)   primary    cap minor_review
    //   analog switch / mux configuration, one side only
    //     (Qarlos r32-33; analog_configuration_unverified)    primary    cap minor_review
    //   analog supply range, op-amp rail-to-rail input,
    //     switch / mux on-resistance, one side only (owner
    //     2026-11-21, B2; analog_primary_one_sided), in-amp
    //     gain range (B5), isolator isolation voltage (B10;
    //     also tested for different durations, ABT #3935),
    //     difference-amp fixed gain (B12)                     primary    note, cap minor_review
    //     (the supply range also: direction 'unknown', ABT #3347)
    //   analog gain-bandwidth product the original states
    //     and the substitute does not (ABT #3432;
    //     analog_gbw_unverified)                              primary    note, cap minor_review,
    //                                                                    direction 'unknown'
    //   analog output stage, one side only, or neither side
    //     for a comparator (ABT #3347)                        secondary  note only
    //   analog: no non-identity electrical established
    //     (owner 2026-11-21, B1;
    //     analog_electricals_unverified)                      primary    note, cap minor_review
    //   resistor power at rating temp (power_basis_unverif.)  primary    cap minor_review
    //   BJT hFE(min) both stated, test currents differ or one
    //     side states none (ABT #3889; hfe_basis_unverified)  primary    note, cap minor_review,
    //                                                                    direction 'unknown'
    //                                                                    (ABT #4146)
    //   BJT Darlington stated by one record only
    //     (bjt_darlington_unverified)                         primary    note, demoted, cap
    //                                                                    minor_review, direction
    //                                                                    'unknown' (ABT #4146)
    //   BJT power, no common stated basis, the substitute's
    //     figure lower (decided 2026-12-26, ABT #3739;
    //     bjt_power_basis_lower)                              primary    note, cap minor_review,
    //                                                                    direction 'unknown'
    //   BJT hFE(min) the original states and the substitute
    //     does not (decided 2026-12-25, ABT #4145;
    //     hfe_min_absent)                                     primary    note, cap minor_review,
    //                                                                    direction 'unknown'
    //                                                                    (ABT #4146)
    //   BJT Vce(sat) the original states and the substitute
    //     does not (ABT #4145)                                secondary  note only
    //   TVS polarity unknown on either side (ABT #3738;
    //     tvs_polarity_unverified)                            primary    note, demoted, FAIL
    //                                                                    penalty, cap minor_review
    //   capacitor ripple-current basis (ripple_basis_unv.)    primary    cap minor_review
    //   capacitor ripple TEMPERATURE basis differs / unstated
    //     (ripple_temp_basis_unverified; owner 2026-11-13 Z3) primary    cap minor_review
    //   MIL qualified reliability (qualification_unverified)  primary    cap minor_review
    //   safety class / AC rating, Isat, ripple, bead |Z|,
    //     connector family/positions/rated current, analog
    //     subtype/channels, timebase subtype/tech/frequency,
    //     varistor Vclamp/Isurge, TVS Ppk/Ipp, diode If basis,
    //     zener Vz (missing_required_data)                    primary    cap major_review
    //   AEC-Q grade (automotive_grade)                        primary    demoted, no cap*
    //   magnetic rated current absent from the substitute
    //     (owner 2026-11-13; magnetic_rated_absent)           primary    note + FAIL penalty,
    //                                                                    direction 'unknown',
    //                                                                    no cap
    //   magnetic rated current and Isat both absent from
    //     the substitute, rated current stated by the
    //     original (Alf 2026-12-25, ABT #4135;
    //     magnetic_no_current_data)                           primary    as above, demoted, cap
    //                                                                    major_review
    //   magnetic Isat stated by NEITHER record (owner
    //     2026-11-13)                                         both-unst. UNVERIFIED row + note,
    //                                                                    no penalty; capped
    //                                                                    minor_review since
    //                                                                    2026-11-14 (below)
    //   varistor Isurge stated by both, waveform unstated on
    //     one or both sides (owner 2026-11-21, A8;
    //     varistor_surge_waveform_unstated)                   primary    note, cap minor_review
    //   Id / If(AV) / Ic stated by one record only (owner
    //     2026-11-13, Y1; current_rating_one_sided)           primary    note, cap minor_review
    //   a HARD critical rating stated by the original only
    //     (owner 2026-11-15; hard_rating_unverified)          primary    note, cap minor_review
    //   a TVS / ESD part for a diode of another or no stated
    //     class (ABT #4124; protection_for_other)             primary    vrrm UNVERIFIED, class FAIL
    //                                                                    when stated, note, direction
    //                                                                    'unknown'
    //   crystal load capacitance stated by one record only
    //     (ABT #2656; crystal_cl_unverified)                  hard gate  note, cap minor_review,
    //                                                                    direction 'unknown'
    //   chip-bead rated current, connector rated voltage,
    //     diode power dissipation                             primary    no cap*
    //   a primary RATING stated by the substitute and NOT by
    //     the original (owner 2026-11-13, Y2; axes listed in
    //     is_primary_rating; orig_unstated_primary)            primary    note, cap minor_review
    //     Capacitor ripple current: only for the technologies of
    //     both_unknown_cap_applies; elsewhere note only (ABT #3890)
    //   a candidate stating no physical data at all (no case /
    //     package, dimension or mount) while the original states
    //     some (owner 2026-11-14; kNoPhysicalDataPenalty)    primary    note, small penalty,
    //                                                                    cap minor_review
    //   every provenance entry of the substitute's record
    //     'inferredNotVerified' (owner 2026-11-29, ABT
    //     #2608; cand_inferred_only)                         record     note, cap minor_review
    //   a primary RATING real for the original's technology
    //     (both_unknown_cap_applies) stated by NEITHER record
    //     (owner 2026-11-14; both_unstated_primary)           primary    note, cap minor_review
    //   height-only clearance (height_fit unknown)            secondary  note only
    //   operating-temperature range (resistor, magnetic)      secondary  note only
    //   resistor TCR                                          secondary  note only
    //   diode Tj max                                          secondary  note only
    //   diode trr absent, original ultrafast / fastRecovery /
    //     switching (ABT #3442; diode_trr_unweighed)          secondary  note, demoted,
    //                                                                    direction 'unknown'
    //   diode trr (other types) / Qrr one-sided               secondary  note only
    //   diode junction capacitance absent (owner kept cap)   missing_required -> major_review
    //   diode Cj bias basis differs / unstated (cj basis)     secondary  note only
    //   resistor maximum working voltage                      secondary  note only
    //   resistor maximum overload voltage (ABT #3737)         secondary  note only
    //   capacitor ESR absent (was missing_required)           secondary  note + FAIL penalty
    //   capacitor ESR basis (esr_basis_unverified)            secondary  note only
    //   capacitance tolerance band                            secondary  note only
    //   capacitor dielectric codes not comparable             secondary  note only
    //   timing frequency tolerance / stability unstated       secondary  note only,
    //     on the substitute (original states it)                         direction 'unknown'
    //   timing technology MEMS <-> quartz XO (established,
    //     owner 2026-11-13; timebase_tech_major)              crossing   WARN, cap major_review
    //   timing technology TCXO for a quartz XO (upgrade)      crossing   WARN -> minor_review
    //   chip-bead |Z| at 100 MHz above 4x or below 0.5x the
    //     original's (owner 2026-12-03, ABT #2774;
    //     bead_impedance_far)                                 established WARN, cap major_review
    //   magnetic / bead rated current more than 100x the
    //     original's, both stated (Alf 2026-12-21, ABT #3736;
    //     magnetic_rated_current_far)                         different job WARN, cap major_review
    //   programmable blank for a fixed-frequency original
    //     (owner 2026-11-13, M0; timebase_prog_order)          ordering   cap minor_review + note
    //   MOSFET Vgs(th) max, Coss, Qg and other secondary
    //     electricals (table verdicts)                        secondary  note only
    //   MOSFET Coss Vds basis differs / unstated (coss basis) secondary  note only
    //   MOSFET Rds(on) specified above the original's Vgs max
    //     (ABT #3395; rds_on_over_gate_rating)                primary    note, cap minor_review
    //   magnetic / bead SRF, DCR one-sided                    secondary  direction 'unknown'
    //   magnetic / bead SRF stated by the substitute only
    //     (ABT #3649 item 3)                                  secondary  note only
    //   magnetic / bead application, both stated, differ
    //     (owner 2026-12-21, ABT #3649;
    //     magnetic_application_differs)                       established WARN, cap major_review
    //   bare die against a record stating no package, case
    //     or mount (ABT #3763; bare_die_unstated; a die
    //     against a stated package is a mount FAIL, rejected) WARN, cap major_review
    //   magnetic / bead application stated by one record
    //     only (magnetic_application_one_sided)               primary    note, demoted, cap
    //                                                                    minor_review, direction
    //                                                                    'unknown'
    //   analog insulation class, the substitute's lower
    //     (Alf 2026-12-24, ABT #4064; isolation_class_lower)  established FAIL, cap major_review
    //   analog insulation class stated by one record only
    //     (isolation_class_one_sided)                         primary    note, demoted, cap
    //                                                                    minor_review, direction
    //                                                                    'unknown'
    //   spread-spectrum modulation beyond the original's
    //     (decided 2026-12-25, ABT #4143;
    //     spread_spectrum_wider)                              established FAIL, cap major_review
    //   spread-spectrum modulation stated by the original
    //     only (spread_spectrum_unverified)                   primary    note, demoted, cap
    //                                                                    minor_review, direction
    //                                                                    'unknown'
    //   IGBT isolated tab stated by one record only
    //     (ABT #3245; igbt_isolation_one_sided)               primary    note, demoted, cap
    //                                                                    minor_review, direction
    //                                                                    'unknown'
    //   IGBT built-in clamp stated by the original only
    //     (ABT #3641; igbt_clamp_unverified)                  primary    note, demoted, cap
    //                                                                    minor_review, direction
    //                                                                    'unknown'
    //   capacitor flexible termination for a standard one
    //     (Alf 2026-12-03, ABT #2783;
    //     flexible_termination_lost)                          established WARN, cap major_review
    //   analog digital interface, none of the original's on the substitute
    //     (ABT #3145; digital_interface_differs)              established FAIL, cap major_review
    //   analog substitute stating only a modulator's bitstream,
    //     the original no interface (decided 2026-12-25, ABT
    //     #3304; modulator_unproven)                          primary    note, demoted, cap
    //                                                                    major_review, direction
    //                                                                    'unknown'
    //   digital potentiometer's end-to-end resistance (ABT
    //     #4107), a DAC's update rate, settling time or output
    //     type (ABT #4108), stated by one record only
    //     (analog_block_axis_one_sided)                       primary    note, demoted, cap
    //                                                                    minor_review, direction
    //                                                                    'unknown'
    //   lifecycle: the part says production, all its orderable
    //     codes say otherwise (decided 2026-12-25, ABT #4012;
    //     lifecycle_contradiction)                            primary    note, demoted, cap
    //                                                                    minor_review
    // Identity rows of a connector, the land, and the ratings in the owner's list are
    // primary; every other axis is secondary.
    // * primary, but never had a one-sided cap: "primary axes keep their caps" keeps what
    //   exists and adds none (left for the owner to decide).
    if (connector_orientation_unverified) footprint_unverified = true;
    if (connector_pitch_unverified) footprint_unverified = true;
    if (connector_pluggable_unverified) footprint_unverified = true;
    if (connector_identity_unverified) footprint_unverified = true;
    const bool primary_unverified = footprint_unverified || power_basis_unverified ||
                                    ripple_basis_unverified || ripple_temp_basis_unverified ||
                                    lead_form_unverified ||
                                    qualification_unverified || topology_unverified ||
                                    resistor_connection_unverified || resistor_count_one_sided ||
                                    mount_unverified || timebase_pin_unverified ||
                                    analog_architecture_unverified ||
                                    analog_configuration_unverified ||
                                    analog_primary_one_sided || analog_electricals_unverified ||
                                    analog_gbw_unverified ||
                                    bjt_bias_unverified ||
                                    // hFE(min) on a different / one-sided test-current basis
                                    // (decision 2026-12-22, ABT #3889).
                                    hfe_basis_unverified ||
                                    hfe_min_absent ||  // ABT #4145
                                    bjt_power_basis_lower ||  // ABT #3739
                                    bjt_darlington_unverified || tvs_polarity_unverified ||
                                    timebase_prog_order || current_rating_one_sided ||
                                    hard_rating_unverified ||
                                    cable_core_unverified || turns_ratio_unstated_both ||
                                    zener_iz_unverified || zener_vz_unverified ||
                                    crystal_cl_unverified || igbt_config_unverified ||
                                    rds_on_over_gate_rating ||
                                    !orig_unstated_primary.empty() ||
                                    !orig_withdrawn_primary.empty() ||  // ABT #4125
                                    !both_unstated_primary.empty() || cand_no_physical_data ||
                                    ac_rating_unverified || varistor_surge_waveform_unstated ||
                                    cand_inferred_only ||
                                    // Application stated by one record only (ABT #3649).
                                    magnetic_application_one_sided ||
                                    // Insulation class stated by one record only (ABT #4064).
                                    isolation_class_one_sided ||
                                    // Spread spectrum stated by the original only (ABT #4143).
                                    spread_spectrum_unverified ||
                                    // An analog primary axis of its own block, one side only
                                    // (ABT #4107, #4108).
                                    analog_block_axis_one_sided ||
                                    // An IGBT's isolated tab on one record only (ABT #3245).
                                    igbt_isolation_one_sided ||
                                    // An IGBT's clamp stated by the original only (ABT #3641).
                                    igbt_clamp_unverified ||
                                    // Production against its own codes (ABT #4012).
                                    lifecycle_contradiction;
    out["grade"] = grade_for(status, tier, any_warn, any_fail, primary_unverified,
                             missing_required_data || connector_identity_gaps_major ||
                                 timebase_tech_major || bead_impedance_far ||
                                 // Two stated, different applications (ABT #3649).
                                 magnetic_application_differs ||
                                 // No current on the substitute's record (ABT #4135).
                                 magnetic_no_current_data ||
                                 // A lower insulation class (ABT #4064).
                                 isolation_class_lower ||
                                 // A modulation beyond the original's (ABT #4143).
                                 spread_spectrum_wider ||
                                 // A flexible termination lost (ABT #2783).
                                 flexible_termination_lost ||
                                 // Different digital interfaces (ABT #3145).
                                 digital_interface_differs ||
                                 // A bare modulator against an unstated interface (ABT #3304).
                                 modulator_unproven ||
                                 // A bare die against an unstated package (ABT #3763).
                                 bare_die_unstated,
                             hfit);

    // Direction: on the directional parameters we could actually compare, did
    // the substitute come out ahead or behind? Mirrors the industry's upgrade /
    // downgrade suffix (SiliconExpert A/U vs A/D), but computed from the
    // measured ratios rather than asserted. "equivalent" when neither side
    // clearly leads — including when there was nothing comparable to judge on,
    // which is honest rather than flattering.
    // An established WARN / FAIL is behind on its axis (decision 2026-12-22, ABT #3935): rows
    // whose own block never counted it (mated height, tail length, default output state,
    // rds_on_basis, c_bias, technology, ...) are counted here, from the verdict itself. A
    // failed FEATURE row keeps its own rule just below ('mixed').
    if (worse == 0) {
        auto pair_exempt = [&](const std::string& name) {
            // A TCXO for a quartz XO is the more accurate class (one-way cross).
            if (cat == "timeBase" && name == "technology")
                return timebase_tech_cross == TimingTechCross::TcxoUpgrade;
            // Quoted at criteria that cannot be compared: 'unknown', not behind.
            if (name == "saturation_current") return isat_basis_blind;
            if (cat == "capacitor" && name == "dielectric_code") return dielectric_order_unknown;
            // A different resistance forces its own direction below.
            if (name == "value") return value_differs;
            return false;
        };
        for (const auto& p : params) {
            const std::string v = p.value("verdict", ""), name = p.value("name", "");
            if (v != WARN && v != FAIL) continue;
            if (is_direction_exempt_row(name) || pair_exempt(name)) continue;
            if (v == FAIL && is_feature_row(name)) continue;
            ++worse;
            break;
        }
    }
    std::string dir = (worse > 0 && better == 0)   ? "downgrade"
                      : (better > 0 && worse == 0) ? "upgrade"
                      : (better > 0 && worse > 0)  ? "mixed"
                                                   : "equivalent";
    // A failed FEATURE row (is_feature_row; owner 2026-12-03, ABT #2803) is a lost property:
    // ahead on the ratings, or level on them, and behind on it is 'mixed', never 'upgrade' or
    // 'equivalent'.
    if (dir == "upgrade" || dir == "equivalent")
        for (const auto& p : params)
            if (is_feature_row(p.value("name", "")) && p.value("verdict", "") == FAIL) {
                dir = "mixed";
                break;
            }
    // A higher gate charge that could not be weighed (ABT #4127; qg_higher_unverified).
    if (dir == "upgrade" && qg_higher_unverified) dir = "mixed";
    // With a hard axis unweighed (see direction_blind), the two REASSURING readings are the
    // ones that could be wrong: "upgrade" and "equivalent" both assert that nothing is behind,
    // on evidence that never covered the parameter the match turns on. A measured regression
    // stands — blindness elsewhere cannot make a regression we did see disappear — and so does
    // "mixed", which already carries one.
    out["direction"] = (cand_retracted || ((direction_blind || energy_pulse_blind || field_retraction_blind || orig_retracted_blind || isat_basis_blind || surge_blind ||
                                            current_basis_blind || !magnetic_unweighed.empty() ||
                                            // A TVS / ESD part for another diode (ABT #4124).
                                            protection_for_other ||
                                            magnetic_rated_absent || timing_accuracy_unweighed || timing_jitter_unweighed ||
                                            timing_pull_unweighed ||
                                            connector_voltage_unweighed ||
                                            timing_impedance_unweighed ||
                                            crystal_cl_unverified || capacitor_life_unweighed ||
                                            dielectric_order_unknown ||
                                            analog_electricals_unweighed ||
                                            analog_speed_unweighed || diode_trr_unweighed || bjt_power_unweighed ||
                                            // A Darlington on one record only, or two hFE minimums
                                            // on no common test current (decided 2026-12-25, ABT
                                            // #4146: NJVMJD112T4G -> PHPT610030NK-Q read
                                            // 'upgrade'), or a minimum only the original states
                                            // (decided 2026-12-26). A part against its own copy
                                            // shares all three, so no flag is set for it.
                                            bjt_darlington_unverified || hfe_basis_unverified ||
                                            hfe_min_absent ||
                                            // A fully differential amplifier on one record only
                                            // (ABT #3649): not shown to be the same kind of part.
                                            analog_fda_one_sided ||
                                            // An application stated by one record only (ABT
                                            // #3649): not shown to be the same class of magnetic.
                                            magnetic_application_one_sided ||
                                            // An insulation class stated by one record only
                                            // (ABT #4064): not shown to be level or ahead.
                                            isolation_class_one_sided ||
                                            // Spread spectrum stated by the original only
                                            // (ABT #4143).
                                            spread_spectrum_unverified ||
                                            // An analog primary axis of its own block, one side
                                            // only (ABT #4107, #4108).
                                            analog_block_axis_one_sided ||
                                            // A bare modulator against an unstated interface
                                            // (ABT #3304).
                                            modulator_unproven ||
                                            // An IGBT's isolated tab stated by one record only
                                            // (ABT #3245).
                                            igbt_isolation_one_sided ||
                                            // An IGBT's clamp stated by the original only
                                            // (ABT #3641).
                                            igbt_clamp_unverified ||
                                            // A supply range on one record only (ABT #3347): a
                                            // part that may not run on the rail is not shown to
                                            // be level or ahead (HMC674LC3C for TL391B-Q1).
                                            // Stated by neither record: unchanged.
                                            analog_supply_unverified) &&
                                           (dir == "upgrade" || dir == "equivalent")) ||
                            // Isat stated by neither record (owner, 2026-11-13): 'upgrade' and
                            // 'equivalent' would both claim the comparison the match turns on, so
                            // both read 'unknown' (87ab9dd did 'upgrade'; 'equivalent' followed
                            // with the owner's yes, N1c, and the fuzz self-copy invariant accepts
                            // 'unknown' for exactly this case).
                            (isat_unstated_both && (dir == "upgrade" || dir == "equivalent")))
                           ? "unknown"
                           : dir;
    // A different nominal resistance (see value_differs above): an alternative only. Its
    // grade is capped at major_review (a worse grade stands), and it never reads as
    // "upgrade" or "equivalent" — the value it exists for is not the original's, so it is
    // behind the exact-value parts whatever its other ratings. cross_reference ranks it
    // after every exact-value candidate on this flag.
    if (value_differs) {
        out["value_differs"] = true;
        const std::string g = out["grade"];
        if (g == "drop_in" || g == "minor_review") out["grade"] = "major_review";
        const std::string d = out["direction"];
        if (d == "upgrade" || d == "equivalent") out["direction"] = "downgrade";
    }
    // A zener off the original's nominal (see zener_off_nominal): the same sort tier, and
    // nothing else — grade and direction unchanged (owner 2026-11-13).
    if (zener_off_nominal) out["value_differs"] = true;
    // An inductance outside the original's stated tolerance (see inductance_off_band): the
    // same sort tier; grade and direction stay the WARN's (owner 2026-11-13, R1).
    if (inductance_off_band) out["value_differs"] = true;
    if (capacitance_off_band) out["value_differs"] = true;  // owner 2026-11-13, Z4
    // A varistor whose surge figure is below the original's, both unweighed for want of a
    // stated waveform: grade and verdict unchanged, ranked after the others of its tier
    // (owner 2026-12-08, ABT #3090; see cross_reference).
    if (varistor_surge_below_unweighed) out["surge_below_original_unweighed"] = true;
    // A magnetic with no current on record against an original that states one: last inside
    // major_review (Alf 2026-12-25, ABT #4135; see cross_reference).
    if (magnetic_no_current_data) out["no_current_data"] = true;
    // A magnetic / bead rated more than 100x the original's current (Alf 2026-12-21, ABT #3736;
    // see magnetic_rated_current_far): capped at major_review, a worse grade stands.
    if (magnetic_rated_current_far) {
        const std::string g = out["grade"];
        if (g == "drop_in" || g == "minor_review") out["grade"] = "major_review";
    }
    return out;
}

// ── a pair of transistors of both polarities in one package (ABT #2453) ─────────────────
// A part with both transistors carries the N / npn one in its own fields and the P / pnp one,
// a full spec of the same part, in "other_die".

// A rejection decided on what the two parts are, before any rating is compared.
enum class RejectCode { PairAgainstNonPair };
inline const char* reject_code_name(RejectCode c) {
    switch (c) {
        case RejectCode::PairAgainstNonPair: return "pair_against_non_pair";
    }
    throw std::logic_error("reject_code_name: unknown code");
}

inline const json* other_die(const json& part) {
    const auto it = part.find("other_die");
    return it != part.end() && it->is_object() ? &*it : nullptr;
}

// The polarity of a transistor, as SAS part.subType names it.
enum class DiePolarity { NChannel, PChannel, Npn, Pnp };
inline DiePolarity die_polarity(const std::string& cat, const json& transistor) {
    const std::string p = str(transistor, cat == "bjt" ? "polarity" : "channel");
    if (p == "nChannel") return DiePolarity::NChannel;
    if (p == "pChannel") return DiePolarity::PChannel;
    if (p == "npn") return DiePolarity::Npn;
    if (p == "pnp") return DiePolarity::Pnp;
    throw std::invalid_argument("cross_reference: a transistor of the pair " +
                                str(transistor, "mpn") + " states no polarity");
}
inline const char* die_polarity_name(DiePolarity p) {
    switch (p) {
        case DiePolarity::NChannel: return "nChannel";
        case DiePolarity::PChannel: return "pChannel";
        case DiePolarity::Npn: return "npn";
        case DiePolarity::Pnp: return "pnp";
    }
    throw std::logic_error("die_polarity_name: unknown polarity");
}
inline std::string die_polarity_label(DiePolarity p) {
    switch (p) {
        case DiePolarity::NChannel: return "N-channel";
        case DiePolarity::PChannel: return "P-channel";
        case DiePolarity::Npn: return "NPN";
        case DiePolarity::Pnp: return "PNP";
    }
    throw std::logic_error("die_polarity_label: unknown polarity");
}

// Rows about the package, not about one of its transistors.
inline bool is_package_row(const std::string& name) {
    static const std::set<std::string> k{
        "footprint",  "height",           "mounting",         "mounting_form",
        "lead_form",  "lifecycle",        "automotive_grade", "provenance",
        "technology", "die_configuration", "internal_connection", "package_power_dissipation"};
    return k.count(name) > 0;
}

// One direction for the package: ahead on one transistor and behind on the other is 'mixed'. An
// unknown side takes away a reassuring reading, never a regression that was seen.
inline std::string pair_direction(const std::string& a, const std::string& b) {
    if (a == b) return a;
    if (a == "unknown" || b == "unknown") {
        const std::string& known = a == "unknown" ? b : a;
        return known == "upgrade" || known == "equivalent" ? "unknown" : known;
    }
    if (a == "equivalent") return b;
    if (b == "equivalent") return a;
    return "mixed";
}

inline int grade_rank(const std::string& grade);

// score_candidate for two single transistors; for two pairs, once per polarity. The pair takes the
// worse grade and the mean penalty (a package term is the same on both sides, so it counts once).
inline json score_part(const std::string& cat, const json& original, const json& cand,
                       const Options& opt) {
    const json *o2 = other_die(original), *c2 = other_die(cand);
    if (!o2 && !c2) return score_candidate(cat, original, cand, opt);
    if (!o2 || !c2) {
        json out{{"mpn", str(cand, "mpn")},
                 {"status", "no_substitute"},
                 {"reason_code", reject_code_name(RejectCode::PairAgainstNonPair)},
                 {"reason", "a pair of transistors of both polarities against a part that is none"},
                 {"penalty", 1e9},
                 {"params", json::array({json{{"name", "die_configuration"}, {"verdict", FAIL}}})},
                 {"grade", "no_substitute"},
                 {"direction", "downgrade"}};
        const json& pair = o2 ? original : cand;
        const std::string both = die_polarity_label(die_polarity(cat, pair)) + " and " +
                                 die_polarity_label(die_polarity(cat, *other_die(pair)));
        out["notes"] = json::array();
        out["notes"].push_back(
            o2 ? "the original holds one " + both + " transistor in one package and the "
                 "substitute does not: a pair is replaced by a pair"
               : "the substitute holds one " + both + " transistor in one package and the "
                 "original does not: a pair replaces only a pair");
        if (const std::string k = str(cand, "_key"); !k.empty()) out["_key"] = k;
        return out;
    }
    const DiePolarity first = die_polarity(cat, original), second = die_polarity(cat, *o2);
    if (first == second || die_polarity(cat, cand) != first || die_polarity(cat, *c2) != second)
        throw std::invalid_argument("cross_reference: the transistors of the pairs " +
                                    str(original, "mpn") + " and " +
                                    str(cand, "mpn") + " are not in the same order");
    const json a = score_candidate(cat, original, cand, opt);
    const json b = score_candidate(cat, *o2, *c2, opt);
    const auto text = [](const json& j, const char* key) { return j.at(key).get<std::string>(); };
    const bool b_worse = grade_rank(text(b, "grade")) > grade_rank(text(a, "grade"));
    const json &worse = b_worse ? b : a, &better = b_worse ? a : b;

    json out = worse;  // its status, grade and reason
    for (const auto& [key, v] : better.items()) {
        const auto it = out.find(key);
        if (it == out.end()) {
            out[key] = v;
        } else if (v.is_boolean() && it->is_boolean()) {
            *it = it->get<bool>() || v.get<bool>();  // the flags that set a place in the list
        }
    }
    out["mpn"] = a.at("mpn");
    if (a.contains("_key")) out["_key"] = a.at("_key");
    const bool rejected = text(out, "status") == "no_substitute";
    if (rejected) {
        out["reason"] = die_polarity_label(b_worse ? second : first) + ": " + text(worse, "reason");
    } else {
        // Two sides of one grade may still differ in status.
        if (text(a, "status") != text(b, "status")) out["status"] = "partial";
        out["penalty"] = 0.5 * (a.at("penalty").get<double>() + b.at("penalty").get<double>());
        out["direction"] = pair_direction(text(a, "direction"), text(b, "direction"));
    }

    const json &pa = a.at("params"), &pb = b.at("params");
    const auto holds = [](const json& list, const json& v) {
        return std::find(list.begin(), list.end(), v) != list.end();
    };
    const auto shared = [&](const json& row) {
        return is_package_row(row.at("name").get<std::string>()) && holds(pa, row) && holds(pb, row);
    };
    json params = json::array();
    for (const json& row : pa) {
        params.push_back(row);
        if (!shared(row)) params.back()["die"] = die_polarity_name(first);
    }
    for (const json& row : pb) {
        if (shared(row)) continue;
        params.push_back(row);
        params.back()["die"] = die_polarity_name(second);
    }
    out["params"] = std::move(params);

    const json na = a.value("notes", json::array()), nb = b.value("notes", json::array());
    json notes = json::array();
    for (const json& n : na)
        notes.push_back(holds(nb, n) ? n
                                     : json(die_polarity_label(first) + ": " + n.get<std::string>()));
    for (const json& n : nb)
        if (!holds(na, n))
            notes.push_back(die_polarity_label(second) + ": " + n.get<std::string>());
    if (!notes.empty()) out["notes"] = std::move(notes);
    return out;
}

// Rank a candidate list for an original. Returns {category, original_verified,
// candidates:[...]} sorted best-first (lowest penalty); no_substitute rows sink.
//: Categories the ranker has rules for. Any other would be compared on nothing
//: and every candidate would come back "recommended" — a 300 V varistor for a
//: 30 V one did — so an unknown category is refused, not ranked.
inline bool known_category(const std::string& c) {
    static const std::set<std::string> k{"resistor", "capacitor", "magnetic", "chipBead",
                                         "mosfet", "diode", "igbt", "bjt", "connector",
                                         "analog", "timeBase", "varistor"};
    return k.count(c) > 0;
}

// ── an unverified primary rating, within a grade (owner 2026-12-03, ABT #1945) ──────────
// "Within the same grade, a candidate with an unverified primary rating (DCR, rated current,
// Isat) sorts after one where it passes." Extended to every family (owner 2026-12-03), each
// on its own primary ratings:
//   magnetic   dcr, rated_current, saturation_current (the owner's set; is_primary_rating's
//              magnetic set holds no DCR, and is not changed: it drives the grade caps)
//   any other  its is_primary_rating set: mosfet vds, rds_on; diode vrrm, power_dissipation,
//              peak_pulse_power, peak_pulse_current; igbt vces; bjt vceo, hfe_min (ABT #2939);
//              capacitor voltage,
//              ripple_current; chipBead impedance_100mhz, impedance_peak, rated_current;
//              connector rated_current_A, rated_voltage_V; varistor clamping_voltage,
//              peak_surge_current, max_continuous_dc_voltage, max_continuous_ac_voltage,
//              energy_absorption, energy_absorption_2ms; resistor power_rating
//   analog     the axes the grade treats as primary for the ORIGINAL's subtype
//              (analog_primary_axis), and the gain-bandwidth product (analog_gbw_unverified);
//              ABT #2874, orders_on_analog_primary
// timeBase has no primary set and is never reordered.
inline bool orders_on_primary_rating(const std::string& category, const std::string& name) {
    if (category == "magnetic")
        return name == "dcr" || name == "rated_current" || name == "saturation_current";
    return is_primary_rating(category, name);
}
// ABT #2874: HMC974 and ADCMP563, no supply range on record, ranked above LM293PT and LM393WDT,
// whose 2-36 V matches LM293-N's, all at minor_review. An analog part's primary axes depend on
// the original's subtype, so they are not in is_primary_rating's per-category sets.
inline bool orders_on_analog_primary(const json& original, const std::string& name) {
    return name == "gbw" || analog_primary_axis(name, str(original, "subtype")) != nullptr;
}
// Whether the ORIGINAL states the rating its row is read from: the scalar under the row's own
// name, or the rating table the row reads in its place (a magnetic's saturation_points; a
// magnetic's or chip bead's rated_current_points, magcurve::rated_at_common_rise). Every other
// primary row reads only its own scalar (a capacitor's ripple basis conversion starts from the
// original's ripple_current).
inline bool original_states_rating(const std::string& category, const json& original,
                                   const std::string& name) {
    if (detail::present(original, name)) return true;
    if (category == "magnetic" && name == "saturation_current")
        return detail::present(original, "saturation_points");
    if ((category == "magnetic" || category == "chipBead") && name == "rated_current")
        return detail::present(original, "rated_current_points");
    return false;
}
// Three tiers within a grade (owner 2026-12-03, ABT #1945 follow-up): every primary rating the
// original states passes (or warns) first, then any UNVERIFIED, then any FAILED last. A row
// counts only when the ORIGINAL states that rating: a rating the original leaves unstated is
// unverified for every candidate alike, and must not reorder them. A candidate with both an
// unverified and a failed primary rating is in the failed tier. Decided on verdicts only. A
// magnetic with no current on record goes after all three (ABT #4135; see cross_reference).
enum class PrimaryRatingTier { AllPass = 0, Unverified = 1, Failed = 2 };
inline PrimaryRatingTier primary_rating_tier(const std::string& category, const json& original,
                                             const json& scored) {
    PrimaryRatingTier tier = PrimaryRatingTier::AllPass;
    for (const json& p : scored.at("params")) {
        const std::string name = p.at("name").get<std::string>();
        if (!(category == "analog" ? orders_on_analog_primary(original, name)
                                   : orders_on_primary_rating(category, name)))
            continue;
        const std::string v = p.at("verdict").get<std::string>();
        if (v != UNVERIFIED && v != FAIL) continue;
        // A row of a pair is read from the transistor it names.
        const json* stated = &original;
        if (const json* o2 = other_die(original); o2 && p.contains("die"))
            if (p.at("die") == die_polarity_name(die_polarity(category, *o2))) stated = o2;
        if (!original_states_rating(category, *stated, name)) continue;
        if (v == FAIL) return PrimaryRatingTier::Failed;
        tier = PrimaryRatingTier::Unverified;
    }
    return tier;
}

// A BJT whose bias network is established as not the original's (decision 2026-12-24, ABT #4029):
// plain against pre-biased (configuration), or a stated R1 / R2 that differs. Decided on the
// verdicts only; an UNVERIFIED network is not a mismatch.
inline bool bjt_bias_mismatch(const json& scored) {
    for (const json& p : scored.at("params")) {
        const std::string& name = p.at("name").get_ref<const std::string&>();
        if ((name == "configuration" || name == "bias_r1" || name == "bias_r2") &&
            p.at("verdict").get_ref<const std::string&>() == FAIL)
            return true;
    }
    return false;
}

// The place of a grade in the list, best first. An unknown grade is a bug here, never "last".
inline int grade_rank(const std::string& grade) {
    if (grade == "drop_in") return 0;
    if (grade == "minor_review") return 1;
    if (grade == "major_review") return 2;
    if (grade == "redesign") return 3;
    if (grade == "no_substitute") return 4;
    throw std::logic_error("cross_reference: no list position for grade '" + grade + "'");
}

// How many rows of a scored candidate nobody could verify.
inline size_t unverified_rows(const json& scored) {
    size_t n = 0;
    for (const json& p : scored.at("params"))
        if (p.at("verdict").get_ref<const std::string&>() == UNVERIFIED) ++n;
    return n;
}

inline json cross_reference(const std::string& category, const json& original,
                            const json& candidates, const Options& opt = {}) {
    if (!known_category(category))
        throw std::invalid_argument("cross_reference: no ranking rules for category '" +
                                    category + "'");
    std::vector<json> scored;
    scored.reserve(candidates.size());
    for (const auto& c : candidates) scored.push_back(score_part(category, original, c, opt));
    // Order: viable candidates before rejects, then exact-value candidates before
    // different-value alternatives (resistors and off-nominal zeners, "value_differs"),
    // then the grade, then penalty (owner 2026-12-23: grade first, then score; a minor_review
    // part with a lower penalty was listed above a drop_in one). The
    // value tier is a sort key, not a penalty, so no combination of other penalties
    // can lift a different-value part above an exact-value one.
    // Resistors and capacitors at an equal penalty: fewer unverified rows first (decision
    // 2026-12-25, ABT #4170). An unverified secondary row still costs nothing; it only decides a
    // tie. Equal is equal to 1e-9, so the summing order of the terms (8.9e-16 against 0) is not a
    // difference; the penalty itself then decides, so the order stays a strict weak one.
    const bool ties_on_unverified = category == "resistor" || category == "capacitor";
    std::stable_sort(scored.begin(), scored.end(), [&](const json& a, const json& b) {
        const bool ra = a.value("status", "") == "no_substitute",
                   rb = b.value("status", "") == "no_substitute";
        if (ra != rb) return rb;
        const bool va = a.value("value_differs", false), vb = b.value("value_differs", false);
        if (va != vb) return vb;
        const int ga = grade_rank(a.at("grade").get_ref<const std::string&>()),
                  gb = grade_rank(b.at("grade").get_ref<const std::string&>());
        if (ga != gb) return ga < gb;
        const double pa = a.value("penalty", 1e18), pb = b.value("penalty", 1e18);
        if (ties_on_unverified) {
            const double qa = std::round(pa * 1e9), qb = std::round(pb * 1e9);
            if (qa != qb) return qa < qb;
            const size_t ua = unverified_rows(a), ub = unverified_rows(b);
            if (ua != ub) return ua < ub;
        }
        return pa < pb;
    });
    // Within one grade (owner 2026-12-03, ABT #1945): three tiers (primary_rating_tier) — every
    // primary rating the original states passes, then any unverified, then any failed. The
    // places each (reject, value tier, grade) group holds are the ones the sort above gave it,
    // so the order across grades and value tiers is untouched; inside a group the tiers follow
    // each other, each in its penalty order.
    {
        std::vector<PrimaryRatingTier> tier(scored.size());
        // Ahead of the tiers, a pre-biased BJT's network (decision 2026-12-24, ABT #4029): inside
        // one grade a part with another R1 / R2 ranks after the parts whose network matches.
        // PDTA123TMB (2.2 kOhm, R2 open) listed ten parts with a fitted R2 before DDTA123TUA,
        // the same network at 0.2 W against 0.25 W. Grades, verdicts and penalties are untouched.
        std::vector<bool> bias_mismatch(scored.size());
        if (category == "bjt")
            for (size_t i = 0; i < scored.size(); ++i)
                bias_mismatch[i] = bjt_bias_mismatch(scored[i]);
        // Inside a tier, the surge figure is a tie-break (owner 2026-12-08, ABT #3090): with
        // the surge waveform unstated the row stays UNVERIFIED (A3/A8) for every candidate,
        // but a varistor that states a LOWER figure than the original's (5 kA against 25 kA)
        // ranks after the ones stating at least the original's. Grades and verdicts are
        // untouched; only the order inside one (reject, value tier, grade, tier) group moves.
        std::vector<bool> surge_below(scored.size());
        for (size_t i = 0; i < scored.size(); ++i)
            surge_below[i] = scored[i].value("surge_below_original_unweighed", false);
        // Ahead of the tiers, a magnetic whose record states no current at all (Alf 2026-12-25,
        // ABT #4135): inside major_review, the grade it is capped at, it ranks after the parts
        // that state one, a failed one included, so missing data never outranks a known
        // shortfall. For IHDM1008BCEV3R3M30 the cap alone left four such chips in the tier of
        // SPM12565VT-3R3M-D, ahead of it on penalty.
        std::vector<bool> no_current(scored.size());
        for (size_t i = 0; i < scored.size(); ++i)
            no_current[i] = scored[i].value("no_current_data", false) &&
                            scored[i].at("grade").get_ref<const std::string&>() == "major_review";
        std::map<std::tuple<bool, bool, std::string>, std::vector<size_t>> slots;
        for (size_t i = 0; i < scored.size(); ++i) {
            const json& c = scored[i];
            tier[i] = primary_rating_tier(category, original, c);
            slots[{c.at("status").get<std::string>() == "no_substitute",
                   c.value("value_differs", false), c.at("grade").get<std::string>()}]
                .push_back(i);
        }
        std::vector<json> ordered(scored.size());
        for (const auto& [group, at] : slots) {
            std::vector<size_t> order = at;
            std::stable_sort(order.begin(), order.end(),
                             [&](size_t a, size_t b) {
                                 if (bias_mismatch[a] != bias_mismatch[b])
                                     return !bias_mismatch[a];
                                 if (no_current[a] != no_current[b]) return !no_current[a];
                                 if (tier[a] != tier[b]) return tier[a] < tier[b];
                                 return !surge_below[a] && surge_below[b];
                             });
            for (size_t j = 0; j < at.size(); ++j) ordered[at[j]] = std::move(scored[order[j]]);
        }
        scored = std::move(ordered);
    }
    json cands = json::array();
    for (size_t i = 0; i < scored.size() && i < opt.max_results; ++i) cands.push_back(scored[i]);
    return {{"category", category},
            {"original_verified",
             opt.original_verified && !flag(original, "provenance_retracted")},
            {"candidates", cands}};
}

// JSON-options wrapper shared by both bindings (PyKelvin + embind WASM).
inline json cross_reference_json(const std::string& category, const json& original,
                                 const json& candidates, const json& options) {
    // An unknown or wrong-typed option is refused with its reason, never read as "not given"
    // (ABT #3938); null = not given.
    option_check::check_cross_reference(options);
    Options opt;
    if (options.contains("original_verified") && options["original_verified"].is_boolean())
        opt.original_verified = options["original_verified"].get<bool>();
    if (options.contains("max_results") && options["max_results"].is_number())
        opt.max_results = options["max_results"].get<size_t>();
    if (options.contains("primary_weight") && options["primary_weight"].is_number())
        opt.primary_weight = options["primary_weight"].get<double>();
    if (options.contains("check_footprint") && options["check_footprint"].is_boolean())
        opt.check_footprint = options["check_footprint"].get<bool>();
    if (options.contains("check_lifecycle") && options["check_lifecycle"].is_boolean())
        opt.check_lifecycle = options["check_lifecycle"].get<bool>();
    if (options.contains("operating_voltage") && options["operating_voltage"].is_number())
        opt.operating_voltage = options["operating_voltage"].get<double>();
    if (option_check::given(options, "requirements"))
        for (const auto& [key, v] : options["requirements"].items())
            opt.requirements[key] = v.get<double>();
    return cross_reference(category, original, candidates, opt);
}

}  // namespace kelvin::crossref
