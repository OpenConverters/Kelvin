// Typed selection constraints — C++ mirror of the selector.py *Constraints dataclasses.
// Built either from a schema designRequirements block (Requirements.cpp, the port of
// kirchhoff_fill._*_constraints) or directly (the parity harness feeds these verbatim).
#pragma once
#include <cmath>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace kelvin {

// Why a request was refused, as a fixed code (ABT #3693). Callers (PyKelvin -> the MCP's Reason)
// decide on THIS, never on the message, which is for people and may be reworded freely. A raise
// site not yet given its code is Unclassified: it says "the engine refused", nothing more, so a
// caller treats it as a generic refusal rather than guessing from the text. A new kind of refusal
// gets a new value here, never a sentence for callers to match.
enum class InvalidReason {
    Unclassified,        // a raise site with no code yet
    MissingRequirement,  // a designRequirements key or an option the selector needs is absent
    UnknownRequirement,  // a designRequirements key the selector does not read (refused, not dropped)
    UnknownOption,       // an option / query key nothing reads (refused, not dropped; ABT #3938)
    InvalidValue,        // a key is present but its value has the wrong type / form / range
};
inline const char* to_string(InvalidReason r) {
    switch (r) {
        case InvalidReason::Unclassified: return "UNCLASSIFIED";
        case InvalidReason::MissingRequirement: return "MISSING_REQUIREMENT";
        case InvalidReason::UnknownRequirement: return "UNKNOWN_REQUIREMENT";
        case InvalidReason::UnknownOption: return "UNKNOWN_OPTION";
        case InvalidReason::InvalidValue: return "INVALID_VALUE";
    }
    return "UNCLASSIFIED";
}

// Thrown for invalid options/constraints (maps Python ValueError). Distinct from NoCandidates.
struct InvalidOptions : std::runtime_error {
    InvalidReason reason = InvalidReason::Unclassified;
    using std::runtime_error::runtime_error;
    InvalidOptions(InvalidReason r, const std::string& message)
        : std::runtime_error(message), reason(r) {}
};

enum class MosfetTiebreaker {
    LowestRdsOn,
    LowestQg,
    HighestVdsMargin,
    HighestIdMargin,
    LowestTotalLoss,
    // Owner 2026-11-14: datasheet-value loss of the switch at a stated converter operating
    // point (MosfetConstraints::loss_op; method per TI SLVAEQ9 / Fairchild AN-6005 / ROHM buck
    // efficiency note). Unlike LowestTotalLoss (the Python-parity proxy, which assumes a 1 A
    // gate current, duty 0.5 and the rated Id/Vds as the operating point), every input is the
    // caller's and every datasheet value the record's — a missing one makes its term
    // UNVERIFIED, never a guessed number.
    LowestOperatingPointLoss,
};
enum class DiodeTiebreaker {
    LowestVf,
    LowestQrr,
    HighestVrrmMargin,
    HighestIfMargin,
    // Owner 2026-11-14: datasheet-value loss of the diode at a stated converter operating
    // point (DiodeConstraints::loss_op, DiodeLoss.hpp): conduction, switching (recovery or
    // capacitive charge) and leakage. A missing input makes its term UNVERIFIED.
    LowestOperatingPointLoss,
};
enum class CapacitorTiebreaker {
    LowestEsr,
    HighestRippleHeadroom,
    HighestVoltageMargin,
    HighestCapacitance,
    // Owner 2026-11-14: the capacitor's ESR loss at a stated buck operating point
    // (CapacitorConstraints::loss_op, src/CapacitorLoss.hpp), with the effective capacitance,
    // the output ripple voltage and the ripple-current rating checked there. Every input is the
    // caller's and every datasheet value the record's; a missing one is UNVERIFIED.
    LowestOperatingPointLoss,
};

const char* to_string(MosfetTiebreaker t);
const char* to_string(DiodeTiebreaker t);
const char* to_string(CapacitorTiebreaker t);
MosfetTiebreaker mosfet_tiebreaker_from_string(const std::string& s);
DiodeTiebreaker diode_tiebreaker_from_string(const std::string& s);
CapacitorTiebreaker capacitor_tiebreaker_from_string(const std::string& s);

// Where the switch sits in the converter. Only the hard-switched buck high side is modelled;
// the low side / synchronous rectifier (conduction over 1-D, body-diode dead time, Qrr) is a
// further value of this enum and a further branch in MosfetLoss.hpp, not a new path.
enum class SwitchPosition { BuckHighSide };
SwitchPosition switch_position_from_string(const std::string& s);
const char* to_string(SwitchPosition p);

// The converter operating point the switch is ranked at (owner 2026-11-14). SI units.
// Required: position, vin, iout, fsw and the duty (stated, or derived as Vout/Vin — the ideal
// CCM buck — when only vout is given). Optional, each enabling or refining ONE term:
// ripple_pp (inductor peak-to-peak ripple -> Irms), vdrive (gate-drive voltage -> gate-drive
// term and the Qg read), idrive (gate-drive current -> switching term), tj (junction
// temperature -> Rds(on) read off the record's Rds(on)(Tj) curve).
struct LossOperatingPoint {
    SwitchPosition position = SwitchPosition::BuckHighSide;
    double vin = 0, iout = 0, fsw = 0;
    std::optional<double> duty, vout, ripple_pp, vdrive, idrive, tj;
    void validate() const {
        auto pos = [](double v, const char* n) {
            if (!(v > 0))
                throw InvalidOptions(InvalidReason::InvalidValue,
                                     std::string("lossOperatingPoint.") + n +
                                     " must be a positive number");
        };
        pos(vin, "inputVoltage");
        pos(iout, "outputCurrent");
        pos(fsw, "switchingFrequency");
        if (!duty && !vout)
            throw InvalidOptions(InvalidReason::MissingRequirement,
                                 "lossOperatingPoint needs dutyCycle or outputVoltage");
        if (duty && !(*duty > 0 && *duty < 1))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "lossOperatingPoint.dutyCycle must be in (0, 1)");
        if (!duty && !(*vout > 0 && *vout < vin))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "lossOperatingPoint.outputVoltage must be in (0, inputVoltage) "
                                 "for a buck");
        if (ripple_pp && !(*ripple_pp >= 0))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "lossOperatingPoint.inductorRippleCurrent must be >= 0");
        if (vdrive && !(*vdrive > 0))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "lossOperatingPoint.gateDriveVoltage must be positive");
        if (idrive && !(*idrive > 0))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "lossOperatingPoint.gateDriveCurrent must be positive");
    }
    // The duty used, and where it came from.
    double duty_value() const { return duty ? *duty : *vout / vin; }
};

struct MosfetConstraints {
    double vds_min = 0, id_min = 0, rds_on_max = 0, qg_max = 0;
    std::set<std::string> technology_allowed{"Si", "SiC", "GaN"};
    // SAS designRequirements.channel (nChannel / pChannel). Absent = either channel; when
    // set, a part of the other channel — or one whose record names none — is refused.
    std::optional<std::string> channel;
    // A multi-die part (part.dieConfiguration dual / complementary / array: separate switches in
    // one package) does not fill a one-switch slot (owner 2026-11-29, ABT #2508): it is rejected
    // as "multi_die" unless the request sets allowMultiDie, and is then offered labelled with its
    // configuration (owner 2026-11-13 V3). Kelvin option, not a SAS designRequirements field.
    bool allow_multi_die = false;
    bool exclude_discontinued = true;
    std::optional<double> op_i_rms, op_vds, op_duty, op_fsw;
    std::optional<LossOperatingPoint> loss_op;  // LowestOperatingPointLoss's operating point
    // Gross over-rating (owner 2026-11-14, the cross-reference's kGrossOverRatingFactor rule
    // applied to recommendations): a candidate whose Vds or Id is more than 3x the requirement
    // sinks below the candidates of its evidence tier that are not, with a note; never
    // excluded. On for every recommendation the Engine serves; the Python-parity harness
    // (selector.py has no such rule) runs the core with it off. Under
    // lowest_operating_point_loss, highest_vds_margin and highest_id_margin it is a flag and a
    // note only, not a tier (owner 2026-11-14).
    // Price at this quantity (options.priceQuantity), echoed per candidate; nullopt = none asked.
    std::optional<double> price_quantity;
    bool over_rating_tier = false;
    // SAS designRequirements.maximumJunctionTemperature (degC, the junction temperature the
    // design runs the part to): the part's stated Tj max (MosfetRow::tj_max) must be >= it.
    // Absent = no limit. A record stating no Tj max cannot be shown to meet it and is rejected
    // as tj_max_unstated, never passed (ABT #3693).
    std::optional<double> tj_required;
    void validate() const {
        auto pos = [](double v, const char* n) {
            if (!(v > 0))
                throw InvalidOptions(InvalidReason::InvalidValue,
                                     std::string("MosfetConstraints.") + n +
                                     " must be a positive number");
        };
        if (tj_required && !std::isfinite(*tj_required))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "MosfetConstraints.tj_required (maximumJunctionTemperature) "
                                 "must be a finite temperature in degC");
        pos(vds_min, "vds_min");
        pos(id_min, "id_min");
        pos(rds_on_max, "rds_on_max");
        pos(qg_max, "qg_max");
        if (technology_allowed.empty())
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "MosfetConstraints.technology_allowed cannot be empty");
        if (channel && *channel != "nChannel" && *channel != "pChannel")
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "MosfetConstraints.channel must be nChannel or pChannel, got '" +
                                 *channel + "'");
    }
};

// Where the diode sits in the converter. Only the buck freewheel (catch) diode is modelled;
// a boost output diode or a flyback rectifier is a further value here and a further branch in
// DiodeLoss.hpp, not a new path.
enum class DiodePosition { BuckFreewheel };
DiodePosition diode_position_from_string(const std::string& s);
const char* to_string(DiodePosition p);

// The converter operating point the diode is ranked at (owner 2026-11-14). SI units.
// Required: position, vin, iout, fsw and the duty of the SWITCH (stated, or Vout/Vin — the
// ideal CCM buck — when only vout is given); the diode conducts for 1-D. Optional:
// ripple_pp (inductor peak-to-peak ripple: the conduction term then follows the current ramp
// on the Vf(If) curve) and tj (junction temperature: compared with the conditions the
// record's curves state, in the basis).
struct DiodeLossOperatingPoint {
    DiodePosition position = DiodePosition::BuckFreewheel;
    double vin = 0, iout = 0, fsw = 0;
    std::optional<double> duty, vout, ripple_pp, tj;
    void validate() const {
        auto pos = [](double v, const char* n) {
            if (!(v > 0))
                throw InvalidOptions(InvalidReason::InvalidValue,
                                     std::string("lossOperatingPoint.") + n +
                                     " must be a positive number");
        };
        pos(vin, "inputVoltage");
        pos(iout, "outputCurrent");
        pos(fsw, "switchingFrequency");
        if (!duty && !vout)
            throw InvalidOptions(InvalidReason::MissingRequirement,
                                 "lossOperatingPoint needs dutyCycle or outputVoltage");
        if (duty && !(*duty > 0 && *duty < 1))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "lossOperatingPoint.dutyCycle must be in (0, 1)");
        if (!duty && !(*vout > 0 && *vout < vin))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "lossOperatingPoint.outputVoltage must be in (0, inputVoltage) "
                                 "for a buck");
        if (ripple_pp && !(*ripple_pp >= 0))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "lossOperatingPoint.inductorRippleCurrent must be >= 0");
        // The freewheel current ramps from Iout + dIpp/2 down to Iout - dIpp/2; below zero
        // the converter is in DCM, which this model does not describe.
        if (ripple_pp && *ripple_pp > 2 * iout)
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "lossOperatingPoint.inductorRippleCurrent above 2 x outputCurrent "
                                 "is discontinuous conduction, which is not modelled");
    }
    double duty_value() const { return duty ? *duty : *vout / vin; }
};

struct DiodeConstraints {
    double vrrm_min = 0, if_avg_min = 0;
    std::optional<double> qrr_max;  // absent = no Qrr filter
    // SAS designRequirements.maximumForwardVoltage (V): Vf "at the rated current", i.e. at
    // if_avg_min. The row's Vf (DiodeRow::vf_typ, electrical.forwardVoltage) is stated at its
    // own test current (vf_test_current), and Vf rises with If, so (ABT #3693):
    //   stated Vf <= limit at a test current >= if_avg_min  -> meets it (pass);
    //   stated Vf >  limit at a test current <= if_avg_min  -> fails it (vf_high);
    //   any other pair is not on the requirement's basis   -> vf_basis_mismatch;
    //   no stated test current                              -> vf_basis_unstated;
    //   no stated Vf                                        -> vf_unstated.
    // Only a proven pass passes. Absent = no limit.
    std::optional<double> vf_max;
    // SAS designRequirements.maximumReverseRecoveryTime (s): the row's stated trr must be <= it.
    // A stated 0 (Schottky / SiC) is a value; a record stating none is trr_unstated. SAS states
    // no trr test conditions, so two values compare as stated. Absent = no limit (ABT #3693).
    // The row's trr is the record's printed maximum when it states one, else its nominal
    // (DiodeRow::trr; Alf ruling 218, proposal Q4).
    std::optional<double> trr_max;
    bool exclude_discontinued = true;
    std::optional<DiodeLossOperatingPoint> loss_op;  // LowestOperatingPointLoss's point
    // Gross over-rating (owner 2026-11-14, as MosfetConstraints): Vrrm or If(avg) more than
    // 3x the requirement. On for every Engine recommendation; a tier under lowest_vf /
    // lowest_qrr, a flag and a note under lowest_operating_point_loss and the margin rankings.
    // Off in the core default (selector.py parity).
    bool over_rating_tier = false;
    std::optional<double> price_quantity;  // options.priceQuantity, echoed per candidate
    void validate() const {
        if (!(vrrm_min > 0))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "DiodeConstraints.vrrm_min must be positive");
        if (!(if_avg_min > 0))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "DiodeConstraints.if_avg_min must be positive");
        if (qrr_max && *qrr_max < 0)
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "DiodeConstraints.qrr_max must be non-negative");
        if (vf_max && !(*vf_max > 0))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "DiodeConstraints.vf_max (maximumForwardVoltage) must be positive (V)");
        if (trr_max && !(*trr_max >= 0))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "DiodeConstraints.trr_max (maximumReverseRecoveryTime) must be >= 0 (s)");
    }
};

// Where the capacitor sits in the buck (owner 2026-11-14): the output capacitor carries the
// inductor ripple, the input capacitor the chopped input current.
enum class CapacitorPosition { BuckOutput, BuckInput };
CapacitorPosition capacitor_position_from_string(const std::string& s);
const char* to_string(CapacitorPosition p);

// The converter operating point a capacitor is ranked at (owner 2026-11-14). SI units.
// Required: position, vin, vout (0 < vout < vin: D = Vout/Vin, the ideal CCM buck), iout, fsw;
// ripple_pp (inductor peak-to-peak ripple) for the output position. Optional: max_ripple_v
// (ripple-voltage limit at either position — the input one by the standard buck input model,
// owner 2026-11-14; a candidate over it is flagged and ranks after those that meet it) and
// ambient (degC; the ripple-current rating is moved to it on the record's own table).
struct CapacitorOperatingPoint {
    CapacitorPosition position = CapacitorPosition::BuckOutput;
    double vin = 0, vout = 0, iout = 0, fsw = 0;
    std::optional<double> ripple_pp, max_ripple_v, ambient;
    void validate() const {
        auto pos = [](double v, const char* n) {
            if (!(v > 0))
                throw InvalidOptions(InvalidReason::InvalidValue,
                                     std::string("lossOperatingPoint.") + n +
                                     " must be a positive number");
        };
        pos(vin, "inputVoltage");
        pos(vout, "outputVoltage");
        pos(iout, "outputCurrent");
        pos(fsw, "switchingFrequency");
        if (!(vout < vin))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "lossOperatingPoint.outputVoltage must be below inputVoltage "
                                 "for a buck");
        if (position == CapacitorPosition::BuckOutput && !ripple_pp)
            throw InvalidOptions(InvalidReason::MissingRequirement,
                                 "lossOperatingPoint.inductorRippleCurrent is required for "
                                 "position buckOutput");
        if (ripple_pp && !(*ripple_pp > 0))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "lossOperatingPoint.inductorRippleCurrent must be positive");
        if (max_ripple_v && !(*max_ripple_v > 0))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "lossOperatingPoint.maxRippleVoltage must be positive");
        if (ambient && !std::isfinite(*ambient))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "lossOperatingPoint.ambientTemperature must be a number");
    }
    double duty() const { return vout / vin; }
};

struct CapacitorConstraints {
    double capacitance_min = 0, capacitance_max = 0, v_rated_min = 0;
    std::optional<double> ripple_current_min;  // absent = skip filter (MLCC)
    // CAS designRequirements.maximumEsr (ohm): the row's stated ESR must be <= it. The
    // requirement states no frequency, so the record's ESR is compared as stated (as the ripple
    // rating is); a record stating no ESR is esr_unstated, never passed. Absent = no limit
    // (ABT #3693).
    std::optional<double> esr_max;
    std::set<std::string> technology_allowed;  // empty = any
    bool exclude_discontinued = true;
    std::optional<CapacitorOperatingPoint> loss_op;  // LowestOperatingPointLoss's operating point
    // Price at this quantity (options.priceQuantity), echoed per candidate; nullopt = none asked.
    std::optional<double> price_quantity;
    // Gross over-rating (owner 2026-11-14, as for MOSFETs): rated voltage, or ripple-current
    // rating, more than 3x the requirement. On for every recommendation the Engine serves; the
    // Python-parity harness runs the core with it off. A tier under lowest_esr and
    // highest_capacitance; a flag and a note only under lowest_operating_point_loss,
    // highest_voltage_margin and highest_ripple_headroom.
    bool over_rating_tier = false;
    void validate() const {
        if (!(capacitance_min > 0))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "CapacitorConstraints.capacitance_min must be positive");
        if (!(capacitance_max > 0))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "CapacitorConstraints.capacitance_max must be positive");
        if (!(v_rated_min > 0))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "CapacitorConstraints.v_rated_min must be positive");
        if (ripple_current_min && *ripple_current_min < 0)
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "CapacitorConstraints.ripple_current_min must be non-negative");
        if (esr_max && !(*esr_max > 0))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "CapacitorConstraints.esr_max (maximumEsr) must be positive (ohm)");
        if (capacitance_min > capacitance_max)
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "CapacitorConstraints.capacitance_min > capacitance_max");
    }
};

struct ControllerConstraints {
    std::string topology;
    double vin_nom = 0, fsw_khz = 0;
    std::optional<bool> integrated_fet;  // absent = don't care
    std::optional<std::string> category;  // absent = any
    // Lifecycle (owner 2026-11-15, every family; ABT #2507): a stated non-production status
    // drops the part, an unstated one is one UNVERIFIED item that ranks after the stated ones.
    bool exclude_discontinued = true;
    void validate() const {}  // Python ControllerConstraints has no __post_init__
};

// ---- Gate driver (Shannon proposal D23, 2026-12-07) --------------------------
// Why a gate-driver request was refused before any part was looked at. Callers switch on this,
// never on the message (Alf 2026-11-24: answers between components are enums).
enum class GateDriverRequestError {
    UnknownKey,         // a requirement / option key the selector does not read
    WrongType,          // a key present with the wrong JSON type
    InvalidValue,       // a number out of its physical range (negative current, high <= low, ...)
    UnknownEnumValue,   // a value outside the CTAS / PEAS enum the key names
    IncompleteRail,     // gateDriveRail without both high and low
    TiebreakerRefused,  // the gate-driver selector has one order
};
const char* to_string(GateDriverRequestError e);

struct InvalidGateDriverRequest : InvalidOptions {
    GateDriverRequestError reason;
    std::string key;  // the offending key ("" when none applies)
    InvalidGateDriverRequest(GateDriverRequestError r, std::string k, const std::string& msg)
        : InvalidOptions(msg), reason(r), key(std::move(k)) {}
};

// Why one catalogue part was not offered. Its to_string is the rejection-histogram key, so the
// histogram keys are a fixed vocabulary. Every "*NotStated" reason is a part EXCLUDED because
// its record lacks a field the request filters on (never read as 0).
enum class GateDriverRejection {
    Unreadable,
    Discontinued,
    NotGateDriver,
    ChannelConfigurationNotStated,
    ChannelConfigurationMismatch,
    IsolationNotStated,
    IsolationContradictory,
    IsolationMismatch,
    IsolationTypeNotStated,
    IsolationTypeBelowRequired,
    IsolationWithstandNotStated,
    IsolationWithstandBelowRequired,
    IsolationWorkingVoltageNotStated,
    IsolationWorkingVoltageBelowRequired,
    SourceCurrentNotStated,
    SourceCurrentBelowRequired,
    SinkCurrentNotStated,
    SinkCurrentBelowRequired,
    DriveVoltageRangeNotStated,
    GateRailOutsideDriveVoltageRange,
    NegativeRailNotSupported,
    NegativeRailBelowNegativeBiasMin,
    ChannelCountNotStated,
    ChannelCountBelowRequired,
    PropagationDelayNotStated,
    PropagationDelayAboveMaximum,
    OutputLevelsNotStated,
    OutputLevelsKindMismatch,
    OutputKindNotStated,
    OutputKindMismatch,
};
const char* to_string(GateDriverRejection r);

// How a part's stated drive range covers the requested rail.
enum class GateRailBasis {
    NotRequested,             // no gateDriveRail in the request
    Unipolar,                 // low == 0: high inside driveVoltage [min, max]
    BipolarOutput,            // low < 0, the part states negativeBiasMin: high inside the range
                              // and low >= negativeBiasMin
    FloatingOutputReference,  // low < 0, no negativeBiasMin, an isolated part: its output return
                              // tied to the negative rail, so the swing high - low must lie inside
                              // driveVoltage [min, max]
};
const char* to_string(GateRailBasis b);

// PEAS isolationClass order: functional 0 < basic = supplementary 1 < double = reinforced 2;
// -1 for a value outside the enum.
int isolation_class_rank(const std::string& cls);

// Every field optional: an absent one does not filter. A present one EXCLUDES every part whose
// record does not state the datum (its own *NotStated rejection).
struct GateDriverConstraints {
    // CTAS gateDrive.channelConfiguration, any of (singleLow, singleHigh, dualLow, dualHigh, isolatedSingle,
    // halfBridge).
    std::vector<std::string> channel_configurations;
    // true: function.isolation primaryToSecondary or an electrical.isolation block; false: a
    // stated non-isolated position (function.isolation none / primarySide / secondarySide) and
    // no electrical.isolation block.
    std::optional<bool> isolated;
    // PEAS isolationClass, at least: functional < basic = supplementary < double = reinforced
    // (IEC 60664-1: reinforced insulation is equivalent to double insulation).
    std::optional<std::string> minimum_isolation_class;
    std::optional<double> min_isolation_withstand_rms;    // V rms
    // V peak across the barrier. A record states V peak or V rms or both: one that reaches the number
    // is enough. An rms rating is compared as it stands, so a part is never given more than it states.
    std::optional<double> min_isolation_working_voltage;
    // V rms of a sine (TAS designRequirements.isolationVoltage): an rms rating as it stands, a peak
    // rating over the square root of 2.
    std::optional<double> min_isolation_working_voltage_rms;
    std::optional<double> min_source_peak;                // A
    std::optional<double> min_sink_peak;                  // A
    // The gate rail per switch technology (Shannon D14), V relative to the switch source:
    // high > 0, low <= 0 (e.g. +18 / -3 SiC). Both or neither.
    std::optional<double> rail_high, rail_low;
    std::optional<double> min_channel_count;
    std::optional<double> max_propagation_delay;  // s
    // CTAS gateDrive.outputLevels[].kind (railToRail, belowSupply, regulated,
    // regulatedCappedBySupply), any of; every stated output must be one of them.
    std::vector<std::string> output_levels_kinds;
    // CTAS gateDriveOutput kind (single, split), any of; every stated output must be one.
    std::vector<std::string> output_kinds;
    bool exclude_discontinued = true;
    void validate() const;
};

struct ResistorConstraints {
    double target_ohms = 0;
    // The loosest tolerance accepted (fraction). Absent = the caller set no tolerance limit, so
    // none is applied (ABT #3693: it used to default to 5 % in resistor_constraints). The
    // ranking still prefers the tightest stated tolerance.
    std::optional<double> max_tolerance;
    double max_value_deviation = 0.05;
    // designRequirements.powerRating (W): the part's stated power rating must be >= it. Absent =
    // no power limit. A record stating no rating cannot be shown to meet it and is rejected
    // under its own reason, as an unstated tolerance is (ABT #3693).
    std::optional<double> power_min;
    // Lifecycle (owner 2026-11-15, every family; ABT #2507) — as ControllerConstraints.
    bool exclude_discontinued = true;
    void validate() const {
        if (!(target_ohms > 0))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "ResistorConstraints.target_ohms must be positive");
        if (max_tolerance && !(*max_tolerance >= 0))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "ResistorConstraints.max_tolerance must be >= 0 (a fraction)");
        if (power_min && !(*power_min > 0))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "ResistorConstraints.power_min (powerRating) must be positive (W)");
    }
};

// ---- Phase 5 (no HS reference; physics-sensible bounds) ---------------------
enum class IgbtTiebreaker { LowestVceSat, HighestVcesMargin, HighestIcMargin };
enum class BjtTiebreaker { HighestHfe, HighestVceoMargin, HighestIcMargin };
enum class VaristorTiebreaker { LowestClampingVoltage, HighestSurge, LowestCapacitance };

const char* to_string(IgbtTiebreaker t);
const char* to_string(BjtTiebreaker t);
const char* to_string(VaristorTiebreaker t);
IgbtTiebreaker igbt_tiebreaker_from_string(const std::string& s);
BjtTiebreaker bjt_tiebreaker_from_string(const std::string& s);
VaristorTiebreaker varistor_tiebreaker_from_string(const std::string& s);

struct IgbtConstraints {
    double vces_min = 0, ic_min = 0;
    std::optional<double> vce_sat_max;  // maximumSaturationVoltage
    bool exclude_discontinued = true;
    void validate() const {
        if (!(vces_min > 0))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "IgbtConstraints.vces_min must be positive");
        if (!(ic_min > 0))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "IgbtConstraints.ic_min must be positive");
    }
};

struct BjtConstraints {
    double vceo_min = 0, ic_min = 0;
    std::optional<double> hfe_min;  // minimumDcCurrentGain
    std::optional<std::string> polarity;  // SAS designRequirements.polarity (npn / pnp); absent = either
    // A stated multi-die configuration (a dual read from its dies, Alf 2026-12-09) does not fill
    // a one-transistor slot unless the request sets allowMultiDie: the MOSFET rule (ABT #2508).
    bool allow_multi_die = false;
    bool exclude_discontinued = true;
    void validate() const {
        if (!(vceo_min > 0))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "BjtConstraints.vceo_min must be positive");
        if (!(ic_min > 0))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "BjtConstraints.ic_min must be positive");
        if (polarity && *polarity != "npn" && *polarity != "pnp")
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "BjtConstraints.polarity must be npn or pnp, got '" + *polarity +
                                 "'");
    }
};

struct VaristorConstraints {
    double rated_continuous_voltage = 0;  // part maxContinuousDcVoltage must be >= this
    std::optional<double> max_clamping_voltage, min_peak_surge_current, max_capacitance;
    bool exclude_discontinued = true;
    void validate() const {
        if (!(rated_continuous_voltage > 0))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "VaristorConstraints.rated_continuous_voltage must be positive");
    }
};

// ---- Connector (browse family graduating to a selector; no HS reference) ---
// Gates are the physically disqualifying axes (position count, family, polarity);
// electrical ratings gate as minimums and rank as headroom.
enum class ConnectorTiebreaker { HighestCurrentMargin, HighestVoltageMargin };

const char* to_string(ConnectorTiebreaker t);
ConnectorTiebreaker connector_tiebreaker_from_string(const std::string& s);

struct ConnectorConstraints {
    std::optional<double> positions;        // exact contact count (a 10-pos is no 26-pos substitute)
    std::optional<double> current_min;      // A per contact, part rating must be >=
    std::optional<double> voltage_min;      // V, part rating must be >=
    std::optional<std::string> family;      // boardToBoard / terminalBlock / ... (exact)
    std::optional<std::string> polarity;    // male / female / hermaphroditic (exact)
    bool exclude_discontinued = true;
    void validate() const {
        if (!positions && !current_min && !voltage_min && !family)
            throw InvalidOptions(InvalidReason::MissingRequirement,
                                 "ConnectorConstraints: need at least one of positions / current_min / "
                                 "voltage_min / family");
        if (positions && !(*positions > 0))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "ConnectorConstraints.positions must be positive");
        if (current_min && !(*current_min > 0))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "ConnectorConstraints.current_min must be positive");
        if (voltage_min && !(*voltage_min > 0))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "ConnectorConstraints.voltage_min must be positive");
    }
};

// ---- Magnetic operating-point ranking (owner 2026-11-14) ------------------------------
// best_fit is the legacy rank-not-gate order (closest inductance, soft current penalties).
// lowest_operating_point_loss ranks power inductors at a stated converter operating point:
// the record's own L (read at Ipk off its L(I) curve when it states one) sets the ripple,
// saturation and the rated (temperature-rise) current are hard gates, and the DCR loss orders.
enum class MagneticTiebreaker { BestFit, LowestOperatingPointLoss };
const char* to_string(MagneticTiebreaker t);
MagneticTiebreaker magnetic_tiebreaker_from_string(const std::string& s);

// Where the magnetic sits in the converter. Only the buck output inductor is modelled; another
// position (boost inductor, flyback transformer) is a further value and a further branch in
// MagneticLoss.hpp (its waveform per conduction mode and its DCM boundary), not a new path.
enum class InductorPosition { BuckInductor };
InductorPosition inductor_position_from_string(const std::string& s);
const char* to_string(InductorPosition p);

// The conduction mode the converter is designed for (owner 2026-11-14). It decides the
// inductance gate and the current waveform: CCM (nominal >= the required L), DCM (the
// guaranteed maximum L at or below the CCM/DCM boundary), CrM / quasi-resonant (the tolerance
// band inside a stated window). Required: nothing defaults.
enum class ConductionMode { Ccm, Dcm, Crm };
ConductionMode conduction_mode_from_string(const std::string& s);
const char* to_string(ConductionMode m);

// The converter operating point a magnetic is ranked at (SI units). Every value is the
// caller's; nothing is defaulted.
//   ccm  inputVoltage, outputVoltage, outputCurrent, switchingFrequency
//   dcm  the same plus minimumInputVoltage (the DCM boundary is taken there, at full load)
//   crm  inputVoltage, outputVoltage, outputCurrent and the window {minimumInductance,
//        maximumInductance}; the switching frequency follows from L and is not an input
struct InductorOperatingPoint {
    InductorPosition position = InductorPosition::BuckInductor;
    ConductionMode mode = ConductionMode::Ccm;
    double vin = 0, vout = 0, iout = 0;
    std::optional<double> fsw;             // Hz: ccm / dcm
    std::optional<double> vin_min;         // V: dcm
    std::optional<double> window_min_l;    // H: crm
    std::optional<double> window_max_l;    // H: crm
    std::optional<double> ambient;  // degC; stated in the basis, never assumed
    void validate() const {
        auto pos = [&](std::optional<double> v, const char* n) {
            if (!v)
                throw InvalidOptions(InvalidReason::MissingRequirement,
                                     std::string("lossOperatingPoint.") + n +
                                     " is required in conductionMode " + to_string(mode));
            if (!(*v > 0))
                throw InvalidOptions(InvalidReason::InvalidValue,
                                     std::string("lossOperatingPoint.") + n +
                                     " must be a positive number");
        };
        auto none = [&](const std::optional<double>& v, const char* n) {
            if (v)
                throw InvalidOptions(InvalidReason::UnknownOption,
                                     std::string("lossOperatingPoint.") + n +
                                     " is not an input in conductionMode " + to_string(mode));
        };
        pos(vin, "inputVoltage");
        pos(vout, "outputVoltage");
        pos(iout, "outputCurrent");
        if (!(vout < vin))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "lossOperatingPoint.outputVoltage must be below inputVoltage "
                                 "for a buck");
        switch (mode) {
            case ConductionMode::Ccm:
                pos(fsw, "switchingFrequency");
                none(vin_min, "minimumInputVoltage");
                none(window_min_l, "minimumInductance");
                none(window_max_l, "maximumInductance");
                break;
            case ConductionMode::Dcm:
                pos(fsw, "switchingFrequency");
                pos(vin_min, "minimumInputVoltage");
                if (!(*vin_min <= vin && *vin_min > vout))
                    throw InvalidOptions(InvalidReason::InvalidValue,
                                         "lossOperatingPoint.minimumInputVoltage must lie above "
                                         "outputVoltage and at or below inputVoltage");
                none(window_min_l, "minimumInductance");
                none(window_max_l, "maximumInductance");
                break;
            case ConductionMode::Crm:
                none(fsw, "switchingFrequency");
                none(vin_min, "minimumInputVoltage");
                pos(window_min_l, "minimumInductance");
                pos(window_max_l, "maximumInductance");
                if (!(*window_min_l < *window_max_l))
                    throw InvalidOptions(InvalidReason::InvalidValue,
                                         "lossOperatingPoint.minimumInductance must be below "
                                         "maximumInductance");
                break;
        }
    }
};

// Magnetic constraints — deliberately ALL-OPTIONAL and never-throwing. The magnetic selector
// ranks the whole catalogue toward these targets and returns the top-N even if none satisfy them
// (the "magnetic-first fallback" the caller needs), so there is nothing to hard-validate: a
// missing target simply makes that scoring term neutral. None of these fields gate a candidate.
struct MagneticConstraints {
    std::optional<double> target_inductance;  // H — magnetizingInductance / inductance / desiredInductance
    std::optional<double> peak_current;       // A — operating-point peak (saturation-current headroom)
    std::optional<double> rms_current;        // A — operating-point rms (rated-current headroom)
    std::optional<double> target_turns_ratio; // — designRequirements.turnsRatios[0] (transformers)
    // Windings besides the primary the circuit wires: designRequirements.turnsRatios.size(), or 0 for a
    // single-winding inductor spec. Unset for a spec-less seed (nothing to judge structure against).
    std::optional<int> secondary_windings;
    std::string kind;                          // "inductor"/"transformer" hint — annotation only
    // lowest_operating_point_loss only (owner 2026-11-14). The legacy best_fit order reads none
    // of these: it stays rank-not-gate and never throws.
    std::optional<InductorOperatingPoint> loss_op;
    std::optional<double> price_quantity;  // options.priceQuantity, echoed per candidate
    bool exclude_discontinued = true;
    void validate() const {}                   // never throws — imperfect matches are still returned
};

// ---- Timing (crystals / resonators / XO / TCXO / MEMS; owner-approved 2026-11-15) -------------
// The frequency is the part's identity: a part matches when its stated nominal frequency lies
// within the caller's stated deviation of the target (maximumFrequencyDeviation, a fraction —
// 0 asks for the exact value). Every other requirement is optional and judged three ways: a part
// whose record states the value and fails it is rejected (counted); one whose record does not
// state it passes UNVERIFIED and ranks after every part that states it and passes.
struct TimingConstraints {
    std::optional<double> frequency;                // Hz (required)
    std::optional<double> max_frequency_deviation;  // fraction, |f_part - f| / f (required, >= 0)
    std::optional<double> max_tolerance;            // fraction — frequencyTolerance must be <=
    std::optional<double> max_stability;            // fraction — frequencyStability must be <=
    std::optional<double> load_capacitance;         // F — loadCapacitance must equal
    std::optional<double> supply_voltage;           // V — inside [min, max] supply
    std::optional<double> temp_min_c, temp_max_c;   // degC — the part's range must cover these
    // m — the part's land (rotation-free: longer side vs the longer limit) and drawn height
    std::optional<double> max_length, max_width, max_height;
    std::optional<std::string> technology;          // exact (quartzCrystal, mems, tcxo, ...)
    std::optional<std::string> output_type;         // exact (cmos, lvds, none, ...)
    bool exclude_discontinued = true;
    void validate() const {
        if (!frequency || !(*frequency > 0))
            throw InvalidOptions(frequency ? InvalidReason::InvalidValue
                                         : InvalidReason::MissingRequirement,
                                 "TimingConstraints.frequency is required and must be positive");
        if (!max_frequency_deviation || !(*max_frequency_deviation >= 0))
            throw InvalidOptions(max_frequency_deviation ? InvalidReason::InvalidValue
                                         : InvalidReason::MissingRequirement,
                                 "TimingConstraints.max_frequency_deviation is required and must "
                                 "be >= 0 (a fraction: 0 = the exact frequency)");
        for (auto [v, name] : {std::pair{&max_tolerance, "max_tolerance"},
                               std::pair{&max_stability, "max_stability"},
                               std::pair{&load_capacitance, "load_capacitance"},
                               std::pair{&supply_voltage, "supply_voltage"},
                               std::pair{&max_length, "max_length"},
                               std::pair{&max_width, "max_width"},
                               std::pair{&max_height, "max_height"}})
            if (*v && !(**v > 0))
                throw InvalidOptions(InvalidReason::InvalidValue,
                                     std::string("TimingConstraints.") + name + " must be positive");
        if (max_length.has_value() != max_width.has_value())
            throw InvalidOptions(InvalidReason::MissingRequirement,
                                 "TimingConstraints: maximumLength and maximumWidth go together "
                                 "(a footprint is judged on both sides)");
        if (temp_min_c && temp_max_c && !(*temp_min_c < *temp_max_c))
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "TimingConstraints: minimumOperatingTemperature must be below "
                                 "maximumOperatingTemperature");
    }
};

// ---- Analog ICs (owner-approved 2026-11-15) ------------------------------------------------------
// The family is mixed, so the device type (the analog.<subtype> key) is required and decides
// which requirements apply: only quantities the index carries for that type are offered
// (analog_requirement_keys). A key that does not apply to the asked type is refused, never
// ignored. Judged like timing: stated-and-failing rejects, unstated passes UNVERIFIED.
struct AnalogConstraints {
    std::string device_type;                        // required (operationalAmplifier, adc, ...)
    std::optional<double> channels;                 // exact count (numberOfChannels)
    std::optional<double> supply_voltage;           // V — inside [min, max] supply
    std::optional<double> max_input_offset_voltage; // V
    std::optional<double> max_input_bias_current;   // A
    std::optional<double> min_gain_bandwidth;       // Hz
    std::optional<double> min_slew_rate;            // V/s
    std::optional<double> min_cmrr;                 // dB
    std::optional<double> min_resolution;           // bits
    std::optional<double> min_sample_rate;          // S/s
    std::optional<double> max_on_resistance;        // ohm
    std::optional<std::string> architecture;        // exact
    std::optional<std::string> input_stage;         // exact
    bool exclude_discontinued = true;
    void validate() const {
        if (device_type.empty())
            throw InvalidOptions(InvalidReason::MissingRequirement,
                                 "AnalogConstraints.device_type is required");
        for (auto [v, name] : {std::pair{&channels, "channels"},
                               std::pair{&supply_voltage, "supply_voltage"},
                               std::pair{&max_input_offset_voltage, "max_input_offset_voltage"},
                               std::pair{&max_input_bias_current, "max_input_bias_current"},
                               std::pair{&min_gain_bandwidth, "min_gain_bandwidth"},
                               std::pair{&min_slew_rate, "min_slew_rate"},
                               std::pair{&min_resolution, "min_resolution"},
                               std::pair{&min_sample_rate, "min_sample_rate"},
                               std::pair{&max_on_resistance, "max_on_resistance"}})
            if (*v && !(**v > 0))
                throw InvalidOptions(InvalidReason::InvalidValue,
                                     std::string("AnalogConstraints.") + name + " must be positive");
    }
};

// The designRequirements keys the analog selector reads for one device type — only quantities the
// analog index (AnalogRow) carries and the catalogue populates for that type. Throws for a type
// with no selector (unknown, or one whose populated data the index does not carry).
const std::set<std::string>& analog_requirement_keys(const std::string& device_type);

}  // namespace kelvin
