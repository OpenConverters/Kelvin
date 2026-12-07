#include "Requirements.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>

#include "DimensionJson.hpp"  // PEAS::resolve_dimensional_values

namespace kelvin {
namespace {

using R = InvalidReason;

// req[key] must be a number; throw with the field name (no silent fallback — mirrors the
// Python float(req["..."]) KeyError/TypeError surfacing as a loud failure). Absent and present-
// but-not-a-number are told apart by their reason (ABT #3693).
double req_num(const json& req, const char* key) {
    if (!req.is_object() || !req.contains(key) || req.at(key).is_null())
        throw InvalidOptions(R::MissingRequirement,
                             std::string("designRequirements missing numeric '") + key + "'");
    if (!req.at(key).is_number())
        throw InvalidOptions(R::InvalidValue, std::string("designRequirements '") + key +
                                                  "' must be a number, got " + req.at(key).dump());
    return req.at(key).get<double>();
}

// A required dimensionWithTolerance input field, collapsed with the canonical resolver (never a
// hand-read of `.nominal`). Throws if the field is absent or unresolvable (no silent fallback).
double req_dim(const json& req, const char* key) {
    if (!req.is_object() || !req.contains(key) || req.at(key).is_null())
        throw InvalidOptions(R::MissingRequirement,
                             std::string("designRequirements missing '") + key + "'");
    try {
        return PEAS::resolve_dimensional_values(req.at(key));
    } catch (const std::exception& e) {
        throw InvalidOptions(R::InvalidValue, std::string("designRequirements '") + key +
                                                  "' unresolvable: " + e.what());
    }
}

// Optional inputs. Absent or null = not given; present with the wrong type is a caller error and
// throws — never skipped silently (the timing / analog rule of 2026-11-15, applied to every
// family by ABT #3693).
std::optional<double> given_num(const json& req, const char* key) {
    if (!req.is_object() || !req.contains(key) || req.at(key).is_null()) return std::nullopt;
    if (!req.at(key).is_number())
        throw InvalidOptions(R::InvalidValue, std::string("designRequirements '") + key +
                                                  "' must be a number, got " + req.at(key).dump());
    return req.at(key).get<double>();
}
std::optional<double> given_dim(const json& req, const char* key) {
    if (!req.is_object() || !req.contains(key) || req.at(key).is_null()) return std::nullopt;
    return req_dim(req, key);
}
std::optional<std::string> given_str(const json& req, const char* key) {
    if (!req.is_object() || !req.contains(key) || req.at(key).is_null()) return std::nullopt;
    if (!req.at(key).is_string() || req.at(key).get<std::string>().empty())
        throw InvalidOptions(R::InvalidValue, std::string("designRequirements '") + key +
                                                  "' must be a non-empty string");
    return req.at(key).get<std::string>();
}

// Every designRequirements key must be one the family's selector reads (ABT #3693). A key it does
// not read — misspelt, or a limit the selector cannot apply (maximumJunctionTemperature,
// maximumEsr, ...) — is refused rather than dropped, so a limit never silently disappears from
// the ranking. Besides the keys read, only labels that impose no limit are accepted: `name`
// (designRequirementsBase's label), `role` (a label wherever it is not read) and `deviceType`,
// which must then name this family. null counts as not given.
void check_keys(const json& req, const char* family, std::initializer_list<const char*> read) {
    if (req.is_null()) return;
    if (!req.is_object())
        throw InvalidOptions(R::InvalidValue,
                             std::string("designRequirements must be an object, got ") + req.dump());
    for (const auto& [k, v] : req.items()) {
        if (v.is_null()) continue;
        if (k == "name" || k == "role") continue;
        if (k == "deviceType") {
            if (!v.is_string() || v.get<std::string>() != family)
                throw InvalidOptions(R::InvalidValue,
                                     std::string("designRequirements 'deviceType' is ") + v.dump() +
                                         ", but this is the " + family + " selector");
            continue;
        }
        bool known = false;
        for (const char* r : read)
            if (k == r) { known = true; break; }
        if (known) continue;
        std::string list;
        for (const char* r : read) list += (list.empty() ? "" : ", ") + std::string(r);
        throw InvalidOptions(R::UnknownRequirement,
                             "designRequirements '" + k + "' is not read by the " + family +
                                 " selector, so it is refused rather than ignored. It reads: " +
                                 (list.empty() ? std::string("(no keys)") : list) +
                                 " (plus the labels name, role, deviceType).");
    }
}

}  // namespace

MosfetConstraints mosfet_constraints(const json& req, std::optional<double> op_fsw) {
    check_keys(req, "mosfet", {"ratedDrainSourceVoltage", "ratedContinuousDrainCurrent",
                               "maximumOnResistance", "channel", "maximumJunctionTemperature"});
    double vds_min = req_num(req, "ratedDrainSourceVoltage");
    double id_min = req_num(req, "ratedContinuousDrainCurrent");
    double rds_on_max = req_num(req, "maximumOnResistance");
    MosfetConstraints c;
    c.vds_min = vds_min;
    c.id_min = id_min;
    c.rds_on_max = rds_on_max;
    c.qg_max = INFINITY;  // Kirchhoff emits no gate-charge limit (Python math.inf)
    if (auto ch = given_str(req, "channel")) c.channel = *ch;
    c.tj_required = given_num(req, "maximumJunctionTemperature");  // degC
    if (op_fsw && *op_fsw > 0 && vds_min > kHvSwitchingLossVds) {
        c.op_i_rms = id_min;
        c.op_vds = vds_min;
        c.op_duty = 0.5;
        c.op_fsw = *op_fsw;
    }
    return c;
}

DiodeConstraints diode_constraints(const json& req) {
    check_keys(req, "diode", {"ratedReverseVoltage", "ratedForwardCurrent",
                              "maximumForwardVoltage", "maximumReverseRecoveryTime"});
    DiodeConstraints c;
    c.vrrm_min = req_num(req, "ratedReverseVoltage");
    c.if_avg_min = req_num(req, "ratedForwardCurrent");
    c.vf_max = given_num(req, "maximumForwardVoltage");        // at ratedForwardCurrent
    c.trr_max = given_num(req, "maximumReverseRecoveryTime");
    c.validate();
    return c;
}

CapacitorConstraints capacitor_constraints(const json& req) {
    check_keys(req, "capacitor",
               {"capacitance", "ratedVoltage", "minimumRippleCurrent", "maximumEsr", "role"});
    double cnom = req_dim(req, "capacitance");
    auto ripple = given_num(req, "minimumRippleCurrent");
    double v_rated = req_num(req, "ratedVoltage");
    CapacitorConstraints c;
    c.v_rated_min = v_rated;
    c.ripple_current_min = ripple;
    c.esr_max = given_num(req, "maximumEsr");
    if (given_str(req, "role") == std::optional<std::string>("resonant")) {
        c.capacitance_min = cnom * (1.0 - kResonantCapTol);
        c.capacitance_max = cnom * (1.0 + kResonantCapTol);
    } else {
        c.capacitance_min = cnom;
        c.capacitance_max = cnom * kCapOversizeMax;
    }
    c.validate();
    return c;
}

ResistorConstraints resistor_constraints(const json& req) {
    check_keys(req, "resistor", {"resistance", "tolerance", "powerRating"});
    ResistorConstraints c;
    c.target_ohms = req_dim(req, "resistance");
    // A tolerance limit only when the caller states one (ABT #3693: no 5 % default).
    c.max_tolerance = given_num(req, "tolerance");
    // The part's stated power rating must meet the caller's (ABT #3693: it used to be dropped).
    c.power_min = given_num(req, "powerRating");
    // Ranking policy, not a default for missing data: a part whose resistance is within 20 % of
    // the nominal asked for is a candidate (nearest first). The window comes from Heaviside
    // kirchhoff_fill c039ac4, where the resistors sourced (snubber damping, bias / bleed) are
    // budget parts whose exact value the design tolerates; a caller wanting a tighter window
    // passes options.maxValueDeviation (decision 2026-12-21, ABT #3693).
    c.max_value_deviation = 0.2;
    c.validate();
    return c;
}

ControllerConstraints controller_constraints(const json& req, const std::string& topology,
                                             double vin_nom, double fsw_hz) {
    check_keys(req, "controller", {"category"});
    ControllerConstraints c;
    c.topology = topology;
    c.vin_nom = vin_nom;
    c.fsw_khz = fsw_hz / 1000.0;
    c.integrated_fet = std::nullopt;  // kirchhoff_fill passes integrated_fet=None
    if (auto cat = given_str(req, "category")) c.category = *cat;
    return c;
}

IgbtConstraints igbt_constraints(const json& req) {
    check_keys(req, "igbt", {"ratedCollectorEmitterVoltage", "ratedCollectorCurrent",
                             "maximumSaturationVoltage"});
    IgbtConstraints c;
    c.vces_min = req_num(req, "ratedCollectorEmitterVoltage");
    c.ic_min = req_num(req, "ratedCollectorCurrent");
    c.vce_sat_max = given_num(req, "maximumSaturationVoltage");
    return c;
}

BjtConstraints bjt_constraints(const json& req) {
    check_keys(req, "bjt", {"ratedCollectorEmitterVoltage", "ratedCollectorCurrent",
                            "minimumDcCurrentGain", "polarity"});
    BjtConstraints c;
    c.vceo_min = req_num(req, "ratedCollectorEmitterVoltage");
    c.ic_min = req_num(req, "ratedCollectorCurrent");
    c.hfe_min = given_num(req, "minimumDcCurrentGain");
    if (auto pol = given_str(req, "polarity")) c.polarity = *pol;
    return c;
}

VaristorConstraints varistor_constraints(const json& req) {
    check_keys(req, "varistor", {"ratedContinuousVoltage", "maximumClampingVoltage",
                                 "minimumPeakSurgeCurrent", "maximumCapacitance"});
    VaristorConstraints c;
    c.rated_continuous_voltage = req_num(req, "ratedContinuousVoltage");
    c.max_clamping_voltage = given_num(req, "maximumClampingVoltage");
    c.min_peak_surge_current = given_num(req, "minimumPeakSurgeCurrent");
    c.max_capacitance = given_num(req, "maximumCapacitance");
    return c;
}

ConnectorConstraints connector_constraints(const json& req) {
    check_keys(req, "connector", {"positions", "minimumCurrentPerContact", "ratedCurrentPerContact",
                                  "minimumRatedVoltage", "ratedVoltage", "family",
                                  "matingPolarity", "polarity"});
    ConnectorConstraints c;
    c.positions = given_num(req, "positions");
    c.current_min = given_num(req, "minimumCurrentPerContact");
    if (!c.current_min) c.current_min = given_num(req, "ratedCurrentPerContact");
    c.voltage_min = given_num(req, "minimumRatedVoltage");
    if (!c.voltage_min) c.voltage_min = given_num(req, "ratedVoltage");
    if (auto fam = given_str(req, "family")) c.family = *fam;
    auto pol = given_str(req, "matingPolarity");
    if (!pol) pol = given_str(req, "polarity");
    if (pol) c.polarity = *pol;
    return c;
}

TimingConstraints timing_constraints(const json& req) {
    check_keys(req, "timing",
               {"frequency", "maximumFrequencyDeviation", "maximumFrequencyTolerance",
                "maximumFrequencyStability", "loadCapacitance", "supplyVoltage",
                "minimumOperatingTemperature", "maximumOperatingTemperature", "maximumLength",
                "maximumWidth", "maximumHeight", "technology", "outputType"});
    TimingConstraints c;
    c.frequency = req_dim(req, "frequency");
    c.max_frequency_deviation = req_num(req, "maximumFrequencyDeviation");
    c.max_tolerance = given_num(req, "maximumFrequencyTolerance");
    c.max_stability = given_num(req, "maximumFrequencyStability");
    c.load_capacitance = given_dim(req, "loadCapacitance");
    c.supply_voltage = given_dim(req, "supplyVoltage");
    c.temp_min_c = given_num(req, "minimumOperatingTemperature");
    c.temp_max_c = given_num(req, "maximumOperatingTemperature");
    c.max_length = given_num(req, "maximumLength");
    c.max_width = given_num(req, "maximumWidth");
    c.max_height = given_num(req, "maximumHeight");
    c.technology = given_str(req, "technology");
    c.output_type = given_str(req, "outputType");
    c.validate();
    return c;
}

namespace {
// designRequirements key -> applies to which analog device types. Only quantities AnalogRow
// carries, offered for a type only where the catalogue populates them (coverage audit
// 2026-11-15 over analog_ics.ndjson: e.g. GBW 93 % of op-amps, resolution 100 % of ADC/DAC,
// on-resistance 61 % of switches / multiplexers).
const std::map<std::string, std::set<std::string>>& analog_keys_by_type() {
    static const std::map<std::string, std::set<std::string>> m{
        {"operationalAmplifier",
         {"numberOfChannels", "supplyVoltage", "maximumInputOffsetVoltage",
          "maximumInputBiasCurrent", "minimumGainBandwidthProduct", "minimumSlewRate",
          "minimumCommonModeRejectionRatio", "inputStage"}},
        {"comparator",
         {"numberOfChannels", "supplyVoltage", "maximumInputOffsetVoltage",
          "maximumInputBiasCurrent"}},
        {"instrumentationAmplifier",
         {"numberOfChannels", "supplyVoltage", "maximumInputOffsetVoltage",
          "maximumInputBiasCurrent", "minimumSlewRate", "minimumCommonModeRejectionRatio"}},
        {"programmableGainAmplifier",
         {"numberOfChannels", "supplyVoltage", "maximumInputOffsetVoltage", "minimumSlewRate"}},
        {"differenceAmplifier",
         {"numberOfChannels", "supplyVoltage", "minimumSlewRate",
          "minimumCommonModeRejectionRatio"}},
        {"buffer", {"numberOfChannels", "supplyVoltage"}},
        {"multiplier", {"numberOfChannels", "supplyVoltage"}},
        {"adc",
         {"numberOfChannels", "supplyVoltage", "minimumResolution", "minimumSampleRate",
          "architecture"}},
        {"dac", {"minimumResolution", "architecture"}},
        {"analogSwitch", {"supplyVoltage", "maximumOnResistance"}},
        {"multiplexer", {"numberOfChannels", "supplyVoltage", "maximumOnResistance"}},
    };
    return m;
}
}  // namespace

const std::set<std::string>& analog_requirement_keys(const std::string& device_type) {
    const auto& m = analog_keys_by_type();
    auto it = m.find(device_type);
    if (it != m.end()) return it->second;
    if (device_type == "digitalIsolator")
        throw InvalidOptions(R::InvalidValue,
                             "analog deviceType 'digitalIsolator' has no selector: its populated "
                             "data (channel directions, isolation rating, data rate) is not in "
                             "the analog index — browse it");
    std::string known;
    for (const auto& kv : m) known += (known.empty() ? "" : ", ") + kv.first;
    throw InvalidOptions(R::InvalidValue,
                         "unknown analog deviceType '" + device_type + "' (" + known + ")");
}

AnalogConstraints analog_constraints(const json& req) {
    auto type = given_str(req, "deviceType");
    if (!type)
        throw InvalidOptions(R::MissingRequirement,
                             "designRequirements missing 'deviceType' (analog)");
    const std::set<std::string>& keys = analog_requirement_keys(*type);
    // Every analog requirement key: one that does not apply to the asked type is refused.
    static const char* const kAll[] = {
        "numberOfChannels", "supplyVoltage", "maximumInputOffsetVoltage",
        "maximumInputBiasCurrent", "minimumGainBandwidthProduct", "minimumSlewRate",
        "minimumCommonModeRejectionRatio", "minimumResolution", "minimumSampleRate",
        "maximumOnResistance", "architecture", "inputStage"};
    // A key no analog type reads is refused too, not dropped (ABT #3693); deviceType is the
    // analog type here, so check_keys' family rule does not apply to it.
    for (const auto& [k, v] : req.items()) {
        if (v.is_null() || k == "deviceType" || k == "name" || k == "role") continue;
        bool known = false;
        for (const char* a : kAll)
            if (k == a) { known = true; break; }
        if (!known)
            throw InvalidOptions(R::UnknownRequirement,
                                 "designRequirements '" + k + "' is not read by the analog "
                                 "selector, so it is refused rather than ignored (the keys of "
                                 "deviceType '" + *type + "': describe_family analog)");
    }
    for (const char* k : kAll)
        if (req.contains(k) && !req.at(k).is_null() && !keys.count(k))
            throw InvalidOptions(R::UnknownRequirement,
                                 std::string("designRequirements '") + k +
                                     "' does not apply to analog deviceType '" + *type + "'");
    AnalogConstraints c;
    c.device_type = *type;
    c.channels = given_num(req, "numberOfChannels");
    c.supply_voltage = given_dim(req, "supplyVoltage");
    c.max_input_offset_voltage = given_num(req, "maximumInputOffsetVoltage");
    c.max_input_bias_current = given_num(req, "maximumInputBiasCurrent");
    c.min_gain_bandwidth = given_num(req, "minimumGainBandwidthProduct");
    c.min_slew_rate = given_num(req, "minimumSlewRate");
    c.min_cmrr = given_num(req, "minimumCommonModeRejectionRatio");
    c.min_resolution = given_num(req, "minimumResolution");
    c.min_sample_rate = given_num(req, "minimumSampleRate");
    c.max_on_resistance = given_num(req, "maximumOnResistance");
    c.architecture = given_str(req, "architecture");
    c.input_stage = given_str(req, "inputStage");
    c.validate();
    return c;
}

MagneticConstraints magnetic_constraints(const json& req) {
    check_keys(req, "magnetic", {"magnetizingInductance", "inductance", "desiredInductance",
                                 "peakCurrent", "maximumCurrent", "rmsCurrent", "ratedCurrent",
                                 "turnsRatios"});
    MagneticConstraints c;
    // Target inductance (dimensionWithTolerance -> nominal): the MAS requirement is
    // `magnetizingInductance` for both inductors and transformers; accept a couple of aliases.
    // An inductance that is given but cannot be read is refused (ABT #3693): it used to be
    // skipped, so the part was ranked as if no inductance had been asked for.
    for (const char* k : {"magnetizingInductance", "inductance", "desiredInductance"}) {
        if (auto l = given_dim(req, k)) {
            if (!(*l > 0))
                throw InvalidOptions(R::InvalidValue, std::string("designRequirements '") + k +
                                                          "' must be a positive inductance (H)");
            c.target_inductance = *l;
            break;
        }
    }
    // Operating-point currents (absent -> those ranking terms stay neutral; given but not a
    // number -> refused).
    c.peak_current = given_num(req, "peakCurrent");
    if (!c.peak_current) c.peak_current = given_num(req, "maximumCurrent");
    c.rms_current = given_num(req, "rmsCurrent");
    if (!c.rms_current) c.rms_current = given_num(req, "ratedCurrent");
    // kind hint (annotation only): a non-empty turnsRatios array reads as a transformer. Its first entry
    // is the primary:secondary ratio select_magnetic ranks catalog transformers against. A ratio
    // that is given but unreadable is refused, as the inductance (ABT #3693).
    const bool has_ratios = req.is_object() && req.contains("turnsRatios") &&
                            !req.at("turnsRatios").is_null();
    if (has_ratios && !req.at("turnsRatios").is_array())
        throw InvalidOptions(R::InvalidValue,
                             "designRequirements 'turnsRatios' must be an array, got " +
                                 req.at("turnsRatios").dump());
    if (has_ratios && !req.at("turnsRatios").empty()) {
        c.kind = "transformer";
        c.secondary_windings = static_cast<int>(req.at("turnsRatios").size());
        double tr;
        try {
            tr = PEAS::resolve_dimensional_values(req.at("turnsRatios").at(0));
        } catch (const std::exception& e) {
            throw InvalidOptions(R::InvalidValue,
                                 std::string("designRequirements 'turnsRatios'[0] unresolvable: ") +
                                     e.what());
        }
        if (!(tr > 0))
            throw InvalidOptions(R::InvalidValue,
                                 "designRequirements 'turnsRatios'[0] must be positive");
        c.target_turns_ratio = tr;
    } else {
        c.kind = "inductor";
        if (c.target_inductance) c.secondary_windings = 0;
    }
    return c;
}

// ---- tiebreaker <-> string -------------------------------------------------
const char* to_string(IgbtTiebreaker t) {
    switch (t) {
        case IgbtTiebreaker::LowestVceSat: return "lowest_vce_sat";
        case IgbtTiebreaker::HighestVcesMargin: return "highest_vces_margin";
        case IgbtTiebreaker::HighestIcMargin: return "highest_ic_margin";
    }
    return "";
}
const char* to_string(BjtTiebreaker t) {
    switch (t) {
        case BjtTiebreaker::HighestHfe: return "highest_hfe";
        case BjtTiebreaker::HighestVceoMargin: return "highest_vceo_margin";
        case BjtTiebreaker::HighestIcMargin: return "highest_ic_margin";
    }
    return "";
}
const char* to_string(VaristorTiebreaker t) {
    switch (t) {
        case VaristorTiebreaker::LowestClampingVoltage: return "lowest_clamping_voltage";
        case VaristorTiebreaker::HighestSurge: return "highest_surge";
        case VaristorTiebreaker::LowestCapacitance: return "lowest_capacitance";
    }
    return "";
}
IgbtTiebreaker igbt_tiebreaker_from_string(const std::string& s) {
    if (s == "lowest_vce_sat") return IgbtTiebreaker::LowestVceSat;
    if (s == "highest_vces_margin") return IgbtTiebreaker::HighestVcesMargin;
    if (s == "highest_ic_margin") return IgbtTiebreaker::HighestIcMargin;
    throw InvalidOptions("unknown igbt tiebreaker: " + s);
}
BjtTiebreaker bjt_tiebreaker_from_string(const std::string& s) {
    if (s == "highest_hfe") return BjtTiebreaker::HighestHfe;
    if (s == "highest_vceo_margin") return BjtTiebreaker::HighestVceoMargin;
    if (s == "highest_ic_margin") return BjtTiebreaker::HighestIcMargin;
    throw InvalidOptions("unknown bjt tiebreaker: " + s);
}
VaristorTiebreaker varistor_tiebreaker_from_string(const std::string& s) {
    if (s == "lowest_clamping_voltage") return VaristorTiebreaker::LowestClampingVoltage;
    if (s == "highest_surge") return VaristorTiebreaker::HighestSurge;
    if (s == "lowest_capacitance") return VaristorTiebreaker::LowestCapacitance;
    throw InvalidOptions("unknown varistor tiebreaker: " + s);
}
const char* to_string(ConnectorTiebreaker t) {
    switch (t) {
        case ConnectorTiebreaker::HighestCurrentMargin: return "highest_current_margin";
        case ConnectorTiebreaker::HighestVoltageMargin: return "highest_voltage_margin";
    }
    return "";
}
ConnectorTiebreaker connector_tiebreaker_from_string(const std::string& s) {
    if (s == "highest_current_margin") return ConnectorTiebreaker::HighestCurrentMargin;
    if (s == "highest_voltage_margin") return ConnectorTiebreaker::HighestVoltageMargin;
    throw InvalidOptions("unknown connector tiebreaker: " + s);
}

// ---- switch position <-> string -------------------------------------------
SwitchPosition switch_position_from_string(const std::string& s) {
    if (s == "buckHighSide") return SwitchPosition::BuckHighSide;
    if (s == "buckLowSide" || s == "synchronousRectifier")
        throw InvalidOptions(R::InvalidValue,
                             "lossOperatingPoint.position '" + s +
                             "' is not modelled yet (only buckHighSide): its conduction over 1-D, "
                             "dead-time body-diode and Qrr terms are not implemented");
    throw InvalidOptions(R::InvalidValue,
                         "unknown lossOperatingPoint.position: " + s);
}
const char* to_string(SwitchPosition p) {
    switch (p) {
        case SwitchPosition::BuckHighSide: return "buckHighSide";
    }
    return "";
}

// ---- magnetic tiebreaker / inductor position <-> string --------------------
const char* to_string(MagneticTiebreaker t) {
    switch (t) {
        case MagneticTiebreaker::BestFit: return "best_fit";
        case MagneticTiebreaker::LowestOperatingPointLoss: return "lowest_operating_point_loss";
    }
    return "";
}
MagneticTiebreaker magnetic_tiebreaker_from_string(const std::string& s) {
    if (s == "best_fit") return MagneticTiebreaker::BestFit;
    if (s == "lowest_operating_point_loss") return MagneticTiebreaker::LowestOperatingPointLoss;
    throw InvalidOptions("unknown magnetic tiebreaker: " + s);
}
InductorPosition inductor_position_from_string(const std::string& s) {
    if (s == "buckInductor") return InductorPosition::BuckInductor;
    throw InvalidOptions(R::InvalidValue,
                         "unknown magnetic lossOperatingPoint.position: " + s +
                         " (only buckInductor is modelled)");
}
const char* to_string(InductorPosition p) {
    switch (p) {
        case InductorPosition::BuckInductor: return "buckInductor";
    }
    return "";
}
ConductionMode conduction_mode_from_string(const std::string& s) {
    if (s == "ccm") return ConductionMode::Ccm;
    if (s == "dcm") return ConductionMode::Dcm;
    if (s == "crm") return ConductionMode::Crm;
    throw InvalidOptions(R::InvalidValue,
                         "unknown magnetic lossOperatingPoint.conductionMode: " + s +
                         " (ccm, dcm or crm)");
}
const char* to_string(ConductionMode m) {
    switch (m) {
        case ConductionMode::Ccm: return "ccm";
        case ConductionMode::Dcm: return "dcm";
        case ConductionMode::Crm: return "crm";
    }
    return "";
}
// ---- diode position <-> string (owner 2026-11-14) -------------------------
DiodePosition diode_position_from_string(const std::string& s) {
    if (s == "buckFreewheel") return DiodePosition::BuckFreewheel;
    if (s == "boostOutput" || s == "flybackRectifier" || s == "forwardRectifier" ||
        s == "forwardFreewheel" || s == "buckHighSide" || s == "buckLowSide" ||
        s == "synchronousRectifier")
        throw InvalidOptions(R::InvalidValue,
                             "lossOperatingPoint.position '" + s +
                             "' is not modelled for a diode (only buckFreewheel)");
    throw InvalidOptions(R::InvalidValue,
                         "unknown diode lossOperatingPoint.position: " + s);
}
const char* to_string(DiodePosition p) {
    switch (p) {
        case DiodePosition::BuckFreewheel: return "buckFreewheel";
    }
    return "";
}

// ---- original tiebreaker <-> string ----------------------------------------
const char* to_string(MosfetTiebreaker t) {
    switch (t) {
        case MosfetTiebreaker::LowestRdsOn: return "lowest_rds_on";
        case MosfetTiebreaker::LowestQg: return "lowest_qg";
        case MosfetTiebreaker::HighestVdsMargin: return "highest_vds_margin";
        case MosfetTiebreaker::HighestIdMargin: return "highest_id_margin";
        case MosfetTiebreaker::LowestTotalLoss: return "lowest_total_loss";
        case MosfetTiebreaker::LowestOperatingPointLoss: return "lowest_operating_point_loss";
    }
    return "";
}
const char* to_string(DiodeTiebreaker t) {
    switch (t) {
        case DiodeTiebreaker::LowestVf: return "lowest_vf";
        case DiodeTiebreaker::LowestQrr: return "lowest_qrr";
        case DiodeTiebreaker::HighestVrrmMargin: return "highest_vrrm_margin";
        case DiodeTiebreaker::HighestIfMargin: return "highest_if_margin";
        case DiodeTiebreaker::LowestOperatingPointLoss: return "lowest_operating_point_loss";
    }
    return "";
}
const char* to_string(CapacitorTiebreaker t) {
    switch (t) {
        case CapacitorTiebreaker::LowestEsr: return "lowest_esr";
        case CapacitorTiebreaker::HighestRippleHeadroom: return "highest_ripple_headroom";
        case CapacitorTiebreaker::HighestVoltageMargin: return "highest_voltage_margin";
        case CapacitorTiebreaker::HighestCapacitance: return "highest_capacitance";
        case CapacitorTiebreaker::LowestOperatingPointLoss: return "lowest_operating_point_loss";
    }
    return "";
}
MosfetTiebreaker mosfet_tiebreaker_from_string(const std::string& s) {
    if (s == "lowest_rds_on") return MosfetTiebreaker::LowestRdsOn;
    if (s == "lowest_qg") return MosfetTiebreaker::LowestQg;
    if (s == "highest_vds_margin") return MosfetTiebreaker::HighestVdsMargin;
    if (s == "highest_id_margin") return MosfetTiebreaker::HighestIdMargin;
    if (s == "lowest_total_loss") return MosfetTiebreaker::LowestTotalLoss;
    if (s == "lowest_operating_point_loss") return MosfetTiebreaker::LowestOperatingPointLoss;
    throw InvalidOptions("unknown mosfet tiebreaker: " + s);
}
DiodeTiebreaker diode_tiebreaker_from_string(const std::string& s) {
    if (s == "lowest_vf") return DiodeTiebreaker::LowestVf;
    if (s == "lowest_qrr") return DiodeTiebreaker::LowestQrr;
    if (s == "highest_vrrm_margin") return DiodeTiebreaker::HighestVrrmMargin;
    if (s == "highest_if_margin") return DiodeTiebreaker::HighestIfMargin;
    if (s == "lowest_operating_point_loss") return DiodeTiebreaker::LowestOperatingPointLoss;
    throw InvalidOptions("unknown diode tiebreaker: " + s);
}
CapacitorTiebreaker capacitor_tiebreaker_from_string(const std::string& s) {
    if (s == "lowest_esr") return CapacitorTiebreaker::LowestEsr;
    if (s == "highest_ripple_headroom") return CapacitorTiebreaker::HighestRippleHeadroom;
    if (s == "highest_voltage_margin") return CapacitorTiebreaker::HighestVoltageMargin;
    if (s == "highest_capacitance") return CapacitorTiebreaker::HighestCapacitance;
    if (s == "lowest_operating_point_loss") return CapacitorTiebreaker::LowestOperatingPointLoss;
    throw InvalidOptions("unknown capacitor tiebreaker: " + s);
}

// ---- capacitor position <-> string (owner 2026-11-14) ------------------------
CapacitorPosition capacitor_position_from_string(const std::string& s) {
    if (s == "buckOutput") return CapacitorPosition::BuckOutput;
    if (s == "buckInput") return CapacitorPosition::BuckInput;
    throw InvalidOptions(R::InvalidValue,
                         "unknown capacitor lossOperatingPoint.position: " + s +
                         " (buckOutput or buckInput)");
}
const char* to_string(CapacitorPosition p) {
    switch (p) {
        case CapacitorPosition::BuckOutput: return "buckOutput";
        case CapacitorPosition::BuckInput: return "buckInput";
    }
    return "";
}

// ---- gate driver (Shannon proposal D23) ------------------------------------
const char* to_string(GateDriverRequestError e) {
    switch (e) {
        case GateDriverRequestError::UnknownKey: return "unknownKey";
        case GateDriverRequestError::WrongType: return "wrongType";
        case GateDriverRequestError::InvalidValue: return "invalidValue";
        case GateDriverRequestError::UnknownEnumValue: return "unknownEnumValue";
        case GateDriverRequestError::IncompleteRail: return "incompleteRail";
        case GateDriverRequestError::TiebreakerRefused: return "tiebreakerRefused";
    }
    return "";
}

const char* to_string(GateDriverRejection r) {
    switch (r) {
        case GateDriverRejection::Unreadable: return "unreadable_row";
        case GateDriverRejection::Discontinued: return "discontinued";
        case GateDriverRejection::NotGateDriver: return "not_gate_driver";
        case GateDriverRejection::ChannelConfigurationNotStated: return "channel_configuration_not_stated";
        case GateDriverRejection::ChannelConfigurationMismatch: return "channel_configuration_mismatch";
        case GateDriverRejection::IsolationNotStated: return "isolation_not_stated";
        case GateDriverRejection::IsolationContradictory: return "isolation_contradictory";
        case GateDriverRejection::IsolationMismatch: return "isolation_mismatch";
        case GateDriverRejection::IsolationTypeNotStated: return "isolation_type_not_stated";
        case GateDriverRejection::IsolationTypeBelowRequired: return "isolation_type_below_required";
        case GateDriverRejection::IsolationWithstandNotStated: return "isolation_withstand_not_stated";
        case GateDriverRejection::IsolationWithstandBelowRequired: return "isolation_withstand_below_required";
        case GateDriverRejection::IsolationWorkingVoltageNotStated: return "isolation_working_voltage_not_stated";
        case GateDriverRejection::IsolationWorkingVoltageBelowRequired: return "isolation_working_voltage_below_required";
        case GateDriverRejection::SourceCurrentNotStated: return "source_current_not_stated";
        case GateDriverRejection::SourceCurrentBelowRequired: return "source_current_below_required";
        case GateDriverRejection::SinkCurrentNotStated: return "sink_current_not_stated";
        case GateDriverRejection::SinkCurrentBelowRequired: return "sink_current_below_required";
        case GateDriverRejection::DriveVoltageRangeNotStated: return "drive_voltage_range_not_stated";
        case GateDriverRejection::GateRailOutsideDriveVoltageRange: return "gate_rail_outside_drive_voltage_range";
        case GateDriverRejection::NegativeRailNotSupported: return "negative_rail_not_supported";
        case GateDriverRejection::NegativeRailBelowNegativeBiasMin: return "negative_rail_below_negative_bias_min";
        case GateDriverRejection::ChannelCountNotStated: return "channel_count_not_stated";
        case GateDriverRejection::ChannelCountBelowRequired: return "channel_count_below_required";
        case GateDriverRejection::PropagationDelayNotStated: return "propagation_delay_not_stated";
        case GateDriverRejection::PropagationDelayAboveMaximum: return "propagation_delay_above_maximum";
        case GateDriverRejection::OutputLevelsNotStated: return "output_levels_not_stated";
        case GateDriverRejection::OutputLevelsKindMismatch: return "output_levels_kind_mismatch";
        case GateDriverRejection::OutputKindNotStated: return "output_kind_not_stated";
        case GateDriverRejection::OutputKindMismatch: return "output_kind_mismatch";
    }
    return "";
}

const char* to_string(GateRailBasis b) {
    switch (b) {
        case GateRailBasis::NotRequested: return "notRequested";
        case GateRailBasis::Unipolar: return "unipolar";
        case GateRailBasis::BipolarOutput: return "bipolarOutput";
        case GateRailBasis::FloatingOutputReference: return "floatingOutputReference";
    }
    return "";
}

namespace {
// The CTAS / PEAS enums the gate-driver keys name (CTAS controller.json $defs/gateDrive,
// $defs/gateDriveOutput; PEAS utils.json $defs/isolationClass).
const std::set<std::string>& kChannelConfigurations() {
    static const std::set<std::string> s{"singleLow", "isolatedSingle", "singleHigh", "dualLow", "dualHigh",
                                         "halfBridge"};
    return s;
}
const std::set<std::string>& kOutputLevelsKinds() {
    static const std::set<std::string> s{"railToRail", "belowSupply", "regulated",
                                         "regulatedCappedBySupply"};
    return s;
}
const std::set<std::string>& kOutputKinds() {
    static const std::set<std::string> s{"single", "split"};
    return s;
}

[[noreturn]] void gd_fail(GateDriverRequestError r, const std::string& key, const std::string& msg) {
    throw InvalidGateDriverRequest(r, key, "gate driver: " + msg);
}

std::optional<double> gd_num(const json& req, const char* key) {
    if (!req.contains(key) || req.at(key).is_null()) return std::nullopt;
    const json& v = req.at(key);
    if (!v.is_number() || v.is_boolean())
        gd_fail(GateDriverRequestError::WrongType, key, std::string("'") + key + "' must be a number");
    const double x = v.get<double>();
    if (!std::isfinite(x))
        gd_fail(GateDriverRequestError::InvalidValue, key, std::string("'") + key + "' must be finite");
    return x;
}

std::optional<double> gd_positive(const json& req, const char* key) {
    auto v = gd_num(req, key);
    if (v && !(*v > 0))
        gd_fail(GateDriverRequestError::InvalidValue, key, std::string("'") + key + "' must be > 0");
    return v;
}

// A string or a non-empty array of strings, every one inside `allowed`.
std::vector<std::string> gd_enum_list(const json& req, const char* key,
                                      const std::set<std::string>& allowed) {
    std::vector<std::string> out;
    if (!req.contains(key) || req.at(key).is_null()) return out;
    const json& v = req.at(key);
    auto take = [&](const json& e) {
        if (!e.is_string())
            gd_fail(GateDriverRequestError::WrongType, key,
                    std::string("'") + key + "' must be a string or an array of strings");
        const std::string s = e.get<std::string>();
        if (!allowed.count(s))
            gd_fail(GateDriverRequestError::UnknownEnumValue, key,
                    std::string("'") + key + "' value '" + s + "' is not in its CTAS enum");
        if (std::find(out.begin(), out.end(), s) == out.end()) out.push_back(s);
    };
    if (v.is_array()) {
        if (v.empty())
            gd_fail(GateDriverRequestError::InvalidValue, key,
                    std::string("'") + key + "' must not be an empty array");
        for (const json& e : v) take(e);
    } else {
        take(v);
    }
    return out;
}
}  // namespace

int isolation_class_rank(const std::string& cls) {
    if (cls == "functional") return 0;
    if (cls == "basic" || cls == "supplementary") return 1;
    if (cls == "double" || cls == "reinforced") return 2;
    return -1;
}

void GateDriverConstraints::validate() const {
    if (rail_high.has_value() != rail_low.has_value())
        gd_fail(GateDriverRequestError::IncompleteRail, "gateDriveRail",
                "gateDriveRail needs both high and low");
    if (rail_high && !(*rail_high > 0))
        gd_fail(GateDriverRequestError::InvalidValue, "gateDriveRail",
                "gateDriveRail.high must be > 0 V");
    if (rail_low && *rail_low > 0)
        gd_fail(GateDriverRequestError::InvalidValue, "gateDriveRail",
                "gateDriveRail.low must be <= 0 V (the turn-off level relative to the source)");
    if (minimum_isolation_class && isolation_class_rank(*minimum_isolation_class) < 0)
        gd_fail(GateDriverRequestError::UnknownEnumValue, "minimumIsolationClass",
                "minimumIsolationClass '" + *minimum_isolation_class +
                    "' is not a PEAS isolationClass");
    const bool asks_isolation_rating = minimum_isolation_class || min_isolation_withstand_rms ||
                                       min_isolation_working_voltage ||
                                       min_isolation_working_voltage_rms;
    if (asks_isolation_rating && isolated && !*isolated)
        gd_fail(GateDriverRequestError::InvalidValue, "isolated",
                "an isolation rating is asked of a part requested as not isolated");
    for (const auto& v : channel_configurations)
        if (!kChannelConfigurations().count(v))
            gd_fail(GateDriverRequestError::UnknownEnumValue, "channelConfiguration", v);
    for (const auto& v : output_levels_kinds)
        if (!kOutputLevelsKinds().count(v))
            gd_fail(GateDriverRequestError::UnknownEnumValue, "outputLevelsKind", v);
    for (const auto& v : output_kinds)
        if (!kOutputKinds().count(v))
            gd_fail(GateDriverRequestError::UnknownEnumValue, "outputKind", v);
}

GateDriverConstraints gate_driver_constraints(const json& req) {
    if (!req.is_object())
        gd_fail(GateDriverRequestError::WrongType, "", "requirements must be an object");
    static const std::set<std::string> kKeys = {
        "category",
        "channelConfiguration",
        "isolated",
        "minimumIsolationClass",
        "minimumIsolationWithstandVoltageRms",
        "minimumIsolationWorkingVoltage",
        "minimumIsolationWorkingVoltageRms",
        "minimumSourceCurrentPeak",
        "minimumSinkCurrentPeak",
        "gateDriveRail",
        "minimumChannelCount",
        "maximumPropagationDelay",
        "outputLevelsKind",
        "outputKind"};
    for (auto it = req.begin(); it != req.end(); ++it)
        if (!kKeys.count(it.key()))
            gd_fail(GateDriverRequestError::UnknownKey, it.key(),
                    "unknown requirement '" + it.key() + "'");
    GateDriverConstraints c;
    if (req.contains("category") && !req.at("category").is_null()) {
        const json& v = req.at("category");
        if (!v.is_string())
            gd_fail(GateDriverRequestError::WrongType, "category", "'category' must be a string");
        if (v.get<std::string>() != "gateDriver")
            gd_fail(GateDriverRequestError::InvalidValue, "category",
                    "the gate-driver selector reads category 'gateDriver' only, not '" +
                        v.get<std::string>() + "'");
    }
    c.channel_configurations = gd_enum_list(req, "channelConfiguration", kChannelConfigurations());
    if (req.contains("isolated") && !req.at("isolated").is_null()) {
        if (!req.at("isolated").is_boolean())
            gd_fail(GateDriverRequestError::WrongType, "isolated", "'isolated' must be a boolean");
        c.isolated = req.at("isolated").get<bool>();
    }
    if (req.contains("minimumIsolationClass") && !req.at("minimumIsolationClass").is_null()) {
        if (!req.at("minimumIsolationClass").is_string())
            gd_fail(GateDriverRequestError::WrongType, "minimumIsolationClass",
                    "'minimumIsolationClass' must be a string");
        c.minimum_isolation_class = req.at("minimumIsolationClass").get<std::string>();
    }
    c.min_isolation_withstand_rms = gd_positive(req, "minimumIsolationWithstandVoltageRms");
    c.min_isolation_working_voltage = gd_positive(req, "minimumIsolationWorkingVoltage");
    c.min_isolation_working_voltage_rms = gd_positive(req, "minimumIsolationWorkingVoltageRms");
    c.min_source_peak = gd_positive(req, "minimumSourceCurrentPeak");
    c.min_sink_peak = gd_positive(req, "minimumSinkCurrentPeak");
    c.min_channel_count = gd_positive(req, "minimumChannelCount");
    if (c.min_channel_count && std::floor(*c.min_channel_count) != *c.min_channel_count)
        gd_fail(GateDriverRequestError::InvalidValue, "minimumChannelCount",
                "'minimumChannelCount' must be an integer");
    c.max_propagation_delay = gd_positive(req, "maximumPropagationDelay");
    if (req.contains("gateDriveRail") && !req.at("gateDriveRail").is_null()) {
        const json& r = req.at("gateDriveRail");
        if (!r.is_object())
            gd_fail(GateDriverRequestError::WrongType, "gateDriveRail",
                    "'gateDriveRail' must be an object {high, low} in V");
        for (auto it = r.begin(); it != r.end(); ++it)
            if (it.key() != "high" && it.key() != "low")
                gd_fail(GateDriverRequestError::UnknownKey, "gateDriveRail." + it.key(),
                        "unknown gateDriveRail key '" + it.key() + "'");
        c.rail_high = gd_num(r, "high");
        c.rail_low = gd_num(r, "low");
    }
    c.output_levels_kinds = gd_enum_list(req, "outputLevelsKind", kOutputLevelsKinds());
    c.output_kinds = gd_enum_list(req, "outputKind", kOutputKinds());
    c.validate();
    return c;
}

}  // namespace kelvin
