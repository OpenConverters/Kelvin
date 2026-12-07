// designRequirements (SAS/CAS/RAS/CTAS schema block) -> typed constraints.
// Faithful port of heaviside/catalogue/kirchhoff_fill.py `_*_constraints`, including its
// selection policies (HV -> total-loss op-point attach, resonant-cap ±15% band, cap 2x
// oversize cap, control-resistor exact-value handling is done at stamp time, not here).
#pragma once
#include <optional>
#include <string>

#include <nlohmann/json.hpp>

#include "Constraints.hpp"

namespace kelvin {

using json = nlohmann::json;

// Above this rated Vds, attach an operating point so the MOSFET is ranked by total loss
// (kirchhoff_fill._HV_SWITCHING_LOSS_VDS = 100 V).
inline constexpr double kHvSwitchingLossVds = 100.0;
inline constexpr double kCapOversizeMax = 2.0;    // kirchhoff_fill._CAP_OVERSIZE_MAX
inline constexpr double kResonantCapTol = 0.15;   // kirchhoff_fill._RESONANT_CAP_TOL

// op_fsw: the converter switching frequency (Hz), supplied by the caller (KH/HS). When >0 and
// the stage is high-voltage, the returned constraints carry the op-point and the caller must
// use LOWEST_TOTAL_LOSS (mirrors kirchhoff_fill.fill_kirchhoff_bom's tiebreaker choice).
MosfetConstraints mosfet_constraints(const json& req, std::optional<double> op_fsw);
DiodeConstraints diode_constraints(const json& req);
CapacitorConstraints capacitor_constraints(const json& req);
ResistorConstraints resistor_constraints(const json& req);
ControllerConstraints controller_constraints(const json& req, const std::string& topology,
                                             double vin_nom, double fsw_hz);
IgbtConstraints igbt_constraints(const json& req);
BjtConstraints bjt_constraints(const json& req);
VaristorConstraints varistor_constraints(const json& req);

// Connector requirements -> constraints. Keys: positions (exact contact count),
// minimumCurrentPerContact|ratedCurrentPerContact, minimumRatedVoltage|ratedVoltage,
// family, matingPolarity|polarity. At least one gating key is required (validate()).
ConnectorConstraints connector_constraints(const json& req);

// Timing requirements -> constraints (owner-approved 2026-11-15). Required: frequency
// (dimensionWithTolerance, resolved) and maximumFrequencyDeviation (fraction, 0 = exact).
// Optional: maximumFrequencyTolerance, maximumFrequencyStability (fractions), loadCapacitance
// (F), supplyVoltage (V), minimumOperatingTemperature / maximumOperatingTemperature (degC),
// maximumLength + maximumWidth (m, together), maximumHeight (m), technology, outputType.
TimingConstraints timing_constraints(const json& req);

// Analog requirements -> constraints (owner-approved 2026-11-15). Required: deviceType; the
// rest per type (analog_requirement_keys); a key that does not apply to the type throws.
AnalogConstraints analog_constraints(const json& req);

// Gate-driver requirements -> constraints (Shannon proposal D23). Every key optional; a key the
// selector does not read, a wrong type, an out-of-range number or a value outside its CTAS /
// PEAS enum throws InvalidGateDriverRequest with its reason enum. Keys: category ("gateDriver"
// only), channelConfiguration (string or array), isolated (bool), minimumIsolationClass,
// minimumIsolationWithstandVoltageRms, minimumIsolationWorkingVoltage,
// minimumSourceCurrentPeak, minimumSinkCurrentPeak, gateDriveRail {high, low},
// minimumChannelCount, maximumPropagationDelay, outputLevelsKind, outputKind (string or array).
GateDriverConstraints gate_driver_constraints(const json& req);

// Magnetic design requirements -> targets. Target inductance is the MAS `magnetizingInductance`
// (falling back to `inductance` / `desiredInductance`), resolved from a dimensionWithTolerance.
// Every field is optional (the magnetic path returns ranked matches even for a spec-less seed),
// but one that is given must be readable: an unresolvable inductance or turns ratio, a current
// that is not a number, or a key the selector does not read is refused (ABT #3693).
//
// Every *_constraints reader refuses a designRequirements key its selector does not read
// (InvalidReason::UnknownRequirement) instead of dropping it; the labels name, role and
// deviceType (which must name the family) are accepted.
MagneticConstraints magnetic_constraints(const json& req);

}  // namespace kelvin
