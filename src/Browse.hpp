// Kelvin browse: deterministic filter / sort / facet / paginate over one family's shard rows —
// the catalogue-browsing surface for the Kelvin web frontend (kelvin.openconverters.com).
//
// Pure shard-in / json-out, no selection semantics: a browse filter is an explicit user filter
// (a part with the datum absent is excluded when you filter on that datum), unlike the magnetic
// selector's rank-not-gate. Facet counts and numeric ranges follow the standard faceted-search
// rule: each facet is counted over the rows matching every OTHER filter, so multi-selecting
// within one facet or widening a range never zeroes its own option list.
//
// Query (all keys optional):
//   { "filters": { "<numField>": {"min":x,"max":y}, "<strField>": ["v1","v2"],
//                  "<boolField>": true, "mpn": "substr" },
//     ("mpn" matches the MPN or any of the row's orderable codes, v28; "mpnExact": "part" keeps
//      the rows whose MPN or one of whose orderable codes EQUALS it, ignoring case, ABT #3927)
//     "sort": {"field": "<numField>|mpn|manufacturer|lineno", "dir": "asc"|"desc"}
//          or {"field": "random", "seed": <integer>}
//          or {"field": "<numField>", "near": <positive number>},
//     "offset": 0, "limit": 50, "withFacets": false, "facetTop": 100,
//     "histogram": {"field": "<numField>", "buckets": 24, "log": true}, "curves": false }
// curves (v23, owner 2026-11-15): true puts each row's measured curves on it (esr_curve,
// coss_curve, inductance_curves, ...), which needs the family's curve shard loaded and THROWS
// (CurvesNotLoaded) when it is not. Without it a row of a family that has curves carries
// "curvesOmitted": true and no curve key at all, so nothing downstream can mistake an omitted
// curve for a record that states none (null).
// Unknown keys and unknown filter/sort fields throw InvalidOptions (no silent skips).
// mpn / manufacturer sort is case-insensitive (ASCII-folded); ties, including strings equal
// ignoring case, break by lineno. "random" orders rows by splitmix64(lineno ^ mix(seed)) —
// deterministic for a given seed, so paging is stable; "seed" is required (an integer) and
// "dir" is rejected for random (it has no direction). The default order stays lineno.
// "near" (ABT #2965) orders rows by |ln(value / near)|, nearest first, ties by lineno: a
// value window cut to its first N rows keeps the N parts closest to the asked value, not the
// N that come first in the file. "near" must be a positive finite number and the field a
// numeric one; "dir" is rejected with it. A row whose value is absent (NaN) or not positive
// has no log distance and sorts last, by lineno.
// histogram: bucket counts of one numeric field over the FILTERED set (log10 or linear
// edges); rows lacking the datum (and, for log, non-positive values) are reported in
// "absent" rather than silently dropped.
//
// Result:
//   { "family", "rowCount", "total", "rows": [ {mpn, manufacturer, lineno, srcOffset,
//     srcLength, orderCodes?, matchedOrderCodes?, <fields...>} ], and with withFacets: "facets": { "<strField>":
//     {"values": [[value,count]...], "omitted": N}, ... }, "ranges": { "<numField>":
//     {"min", "max", "present"} } }
#pragma once
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "Constraints.hpp"  // InvalidOptions
#include "OptionCheck.hpp"
#include "Index.hpp"

namespace kelvin {
namespace browse {

using json = nlohmann::json;

// ---- per-family field tables (pointer-to-member, so one engine walks every family) ----------
// A yes/no field: a member of the row, or a value computed from the row.
template <class Row>
class BoolField {
public:
    BoolField(bool Row::*member) : member_(member) {}
    BoolField(bool (*value)(const Row&)) : value_(value) {}
    bool operator()(const Row& r) const { return member_ ? r.*member_ : value_(r); }

private:
    bool Row::*member_ = nullptr;
    bool (*value_)(const Row&) = nullptr;
};

// The stated polarity of a transistor row.
inline const std::string& die_polarity_of(const MosfetRow& r) { return r.channel; }
inline const std::string& die_polarity_of(const BjtRow& r) { return r.polarity; }

template <class Row>
struct FieldTable {
    std::vector<std::pair<const char*, double Row::*>> nums;
    std::vector<std::pair<const char*, std::string Row::*>> strs;   // facetable
    std::vector<std::pair<const char*, BoolField<Row>>> bools;
    std::vector<std::pair<const char*, std::vector<std::string> Row::*>> lists;  // facetable
};

template <class Row>
const FieldTable<Row>& fields();

template <>
inline const FieldTable<MosfetRow>& fields<MosfetRow>() {
    static const FieldTable<MosfetRow> t{
        {{"vds_rated", &MosfetRow::vds_rated},
         {"id_continuous", &MosfetRow::id_continuous},
         {"rds_on", &MosfetRow::rds_on},
         {"qg_total", &MosfetRow::qg_total},
         {"coss", &MosfetRow::coss},
         {"coss_vds", &MosfetRow::coss_vds},
         {"vgs_threshold_max", &MosfetRow::vgs_threshold_max},
         {"vgs_threshold_typ", &MosfetRow::vgs_threshold_typ},
         {"rds_on_vgs", &MosfetRow::rds_on_vgs},
         {"qg_vgs", &MosfetRow::qg_vgs},  // the Vgs the stated Qg is at (ABT #3100)
         {"vgs_max", &MosfetRow::vgs_max},
         {"rth_ja", &MosfetRow::rth_ja},
         {"rth_jc", &MosfetRow::rth_jc},
         {"tj_max", &MosfetRow::tj_max},
         {"power_dissipation", &MosfetRow::power_dissipation},  // v27 (ABT #2845)
         {"qrr", &MosfetRow::qrr},  // body-diode reverse recovery (ABT #3133)
         {"trr", &MosfetRow::trr},
         {"body_length", &MosfetRow::length_m},
         {"body_width", &MosfetRow::width_m},
         {"body_height", &MosfetRow::height_m}},
        {{"technology", &MosfetRow::technology},
         {"channel", &MosfetRow::channel},
         {"die_configuration", &MosfetRow::die_configuration},
         {"internal_connection", &MosfetRow::internal_connection},
         {"qualification", &MosfetRow::qualification}},
        {{"is_production", &MosfetRow::is_production},
         {"datasheet_usable", &MosfetRow::datasheet_usable},
         // an N- and a P-channel transistor in one package (v37, ABT #2453)
         {"complementary_pair", +[](const MosfetRow& r) { return r.complementary_pair(); }}},
        {}};
    return t;
}
template <>
inline const FieldTable<DiodeRow>& fields<DiodeRow>() {
    static const FieldTable<DiodeRow> t{
        {{"vrrm_rated", &DiodeRow::vrrm_rated},
         {"if_avg_rated", &DiodeRow::if_avg_rated},
         {"vf_typ", &DiodeRow::vf_typ},
         {"qrr", &DiodeRow::qrr},
         {"trr", &DiodeRow::trr},
         {"vz_min", &DiodeRow::vz_min},
         {"vz_max", &DiodeRow::vz_max},
         {"vz_tolerance", &DiodeRow::vz_tolerance},
         {"power_dissipation", &DiodeRow::power_dissipation},
         {"rth_ja", &DiodeRow::rth_ja},
         {"rth_jc", &DiodeRow::rth_jc},
         {"tj_max", &DiodeRow::tj_max},
         {"clamping_voltage", &DiodeRow::clamping_voltage},
         {"clamping_current", &DiodeRow::clamping_current},
         {"peak_pulse_power", &DiodeRow::peak_pulse_power},
         {"peak_pulse_current", &DiodeRow::peak_pulse_current},
         {"junction_capacitance", &DiodeRow::junction_capacitance},
         {"junction_capacitance_vr", &DiodeRow::junction_capacitance_vr},
         {"number_of_elements", &DiodeRow::number_of_elements},
         {"vf_test_current", &DiodeRow::vf_test_current},
         {"vz_test_current", &DiodeRow::vz_test_current},
         {"surge_current", &DiodeRow::surge_current},
         {"reverse_leakage", &DiodeRow::reverse_leakage},  // ABT #3166 (in the shard since v22)
         {"rectified_output_current", &DiodeRow::rectified_output_current},  // v27 (ABT #2768)
         {"esd_voltage_contact", &DiodeRow::esd_voltage_contact},  // v27 (ABT #2855)
         {"esd_voltage_air", &DiodeRow::esd_voltage_air},          // v27 (ABT #2855)
         {"body_length", &DiodeRow::length_m},
         {"body_width", &DiodeRow::width_m},
         {"body_height", &DiodeRow::height_m}},
        {{"technology", &DiodeRow::technology},
         {"die_configuration", &DiodeRow::die_configuration},
         {"internal_connection", &DiodeRow::internal_connection},
         {"clamping_waveform", &DiodeRow::clamping_waveform},
         {"peak_pulse_power_waveform", &DiodeRow::peak_pulse_power_waveform},
         {"peak_pulse_current_waveform", &DiodeRow::peak_pulse_current_waveform},
         {"qualification", &DiodeRow::qualification},
         {"tvs_polarity", &DiodeRow::tvs_polarity}},
        {{"is_production", &DiodeRow::is_production}},
        {}};
    return t;
}
template <>
inline const FieldTable<CapacitorRow>& fields<CapacitorRow>() {
    static const FieldTable<CapacitorRow> t{
        {{"capacitance", &CapacitorRow::capacitance},
         {"v_rated", &CapacitorRow::v_rated},
         {"v_rated_ac", &CapacitorRow::v_rated_ac},
         {"ripple_current_rms", &CapacitorRow::ripple_current_rms},
         {"esr", &CapacitorRow::esr},
         {"esl", &CapacitorRow::esl},
         {"rth", &CapacitorRow::rth},
         {"esr_frequency", &CapacitorRow::esr_frequency},
         {"ripple_current_frequency", &CapacitorRow::ripple_current_frequency},
         {"ripple_current_temperature", &CapacitorRow::ripple_current_temperature},
         {"capacitance_min", &CapacitorRow::capacitance_min},
         {"capacitance_max", &CapacitorRow::capacitance_max},
         {"qualified_failure_rate", &CapacitorRow::qualified_failure_rate},
         {"temp_min_c", &CapacitorRow::temp_min_c},
         {"temp_max_c", &CapacitorRow::temp_max_c},
         {"height_max", &CapacitorRow::height_max},
         {"lifetime_endurance", &CapacitorRow::lifetime_endurance},
         // ABT #3217: the stated tan delta and its test frequency (in the shard since v22).
         {"dissipation_factor", &CapacitorRow::dissipation_factor},
         {"dissipation_factor_frequency", &CapacitorRow::dissipation_factor_frequency},
         {"body_length", &CapacitorRow::length_m},
         {"body_width", &CapacitorRow::width_m},
         {"body_height", &CapacitorRow::height_m}},
        {{"technology", &CapacitorRow::technology},
         {"dielectric_code", &CapacitorRow::dielectric_code},
         {"family", &CapacitorRow::family},
         {"safety_class", &CapacitorRow::safety_class},
         {"lead_form", &CapacitorRow::lead_form},
         {"qualified_spec", &CapacitorRow::qualified_spec},
         {"qualified_grade", &CapacitorRow::qualified_grade},
         {"qualification", &CapacitorRow::qualification}},  // ABT #3392
        {{"is_production", &CapacitorRow::is_production},
         // v32 (Alf ruling 193): the stated dissipation factor is a printed maximum only
         {"dissipation_factor_is_maximum", &CapacitorRow::dissipation_factor_is_maximum}},
        {}};
    return t;
}
template <>
inline const FieldTable<ResistorRow>& fields<ResistorRow>() {
    static const FieldTable<ResistorRow> t{
        {{"resistance", &ResistorRow::resistance},
         {"tolerance", &ResistorRow::tolerance},
         {"power_rating", &ResistorRow::power_rating},
         {"power_rating_temperature", &ResistorRow::power_rating_temperature},
         {"tcr", &ResistorRow::tcr},
         {"temp_min_c", &ResistorRow::temp_min_c},
         {"temp_max_c", &ResistorRow::temp_max_c},
         {"max_voltage", &ResistorRow::max_voltage},
         {"max_overload_voltage", &ResistorRow::max_overload_voltage},  // ABT #3737
         {"number_of_elements", &ResistorRow::number_of_elements},
         {"body_length", &ResistorRow::length_m},
         {"body_width", &ResistorRow::width_m},
         {"body_height", &ResistorRow::height_m}},
        {{"family", &ResistorRow::family},
         {"technology", &ResistorRow::technology},
         {"internal_connection", &ResistorRow::internal_connection},
         {"qualification", &ResistorRow::qualification}},  // ABT #3327
        {{"is_production", &ResistorRow::is_production},
         {"current_sense", &ResistorRow::current_sense},
         {"pulse_withstanding", &ResistorRow::pulse_withstanding}},
        {}};
    return t;
}
template <>
inline const FieldTable<ControllerRow>& fields<ControllerRow>() {
    static const FieldTable<ControllerRow> t{
        {{"vref", &ControllerRow::vref},
         {"body_length", &ControllerRow::length_m},
         {"body_width", &ControllerRow::width_m},
         {"body_height", &ControllerRow::height_m},
         // v38 (Shannon D23): gate-drive output stage and isolation, as the record states them.
         {"source_current_peak", &ControllerRow::gd_source_peak},
         {"sink_current_peak", &ControllerRow::gd_sink_peak},
         {"drive_voltage_min", &ControllerRow::gd_drive_v_min},
         {"drive_voltage_max", &ControllerRow::gd_drive_v_max},
         {"negative_bias_min", &ControllerRow::gd_negative_bias_min},
         {"propagation_delay", &ControllerRow::gd_propagation_delay},
         {"channel_count", &ControllerRow::channel_count},
         {"isolation_withstand_rms", &ControllerRow::isolation_withstand_rms},
         {"isolation_working_voltage", &ControllerRow::isolation_working_voltage},
         {"isolation_working_voltage_rms", &ControllerRow::isolation_working_voltage_rms}},
        {{"category", &ControllerRow::category},
         {"channel_configuration", &ControllerRow::gd_channel_configuration},
         {"isolation", &ControllerRow::isolation},
         {"isolation_type", &ControllerRow::isolation_type}},
        {{"integrated_fet", &ControllerRow::integrated_fet},
         {"integrated_driver", &ControllerRow::integrated_driver},
         // Computed: the controller row carries the status as text only (ABT #4307).
         {"is_production", +[](const ControllerRow& r) { return r.status == "production"; }},
         {"has_isolation_rating", &ControllerRow::has_isolation_rating}},
        {{"topologies", &ControllerRow::topologies},
         {"output_levels_kinds", &ControllerRow::gd_output_levels_kinds},
         {"output_kinds", &ControllerRow::gd_output_kinds}}};
    return t;
}
template <>
inline const FieldTable<IgbtRow>& fields<IgbtRow>() {
    static const FieldTable<IgbtRow> t{
        {{"vces_rated", &IgbtRow::vces_rated},
         {"ic_continuous", &IgbtRow::ic_continuous},
         {"vce_sat", &IgbtRow::vce_sat},
         {"rth_jc", &IgbtRow::rth_jc},
         {"tj_max", &IgbtRow::tj_max},
         {"vce_sat_ic", &IgbtRow::vce_sat_ic},
         {"eoff", &IgbtRow::eoff},
         {"short_circuit_time", &IgbtRow::short_circuit_time},
         {"gate_voltage_max", &IgbtRow::gate_voltage_max},  // ABT #4011
         {"qg", &IgbtRow::qg},                              // ABT #4011
         {"eon", &IgbtRow::eon},                            // ABT #4011
         {"isolation_voltage", &IgbtRow::isolation_voltage},  // ABT #3245
         {"clamp_voltage", &IgbtRow::clamp_voltage},          // ABT #3641
         {"body_length", &IgbtRow::length_m},
         {"body_width", &IgbtRow::width_m},
         {"body_height", &IgbtRow::height_m}},
        {{"technology", &IgbtRow::technology}},
        {{"is_production", &IgbtRow::is_production},
         {"anti_parallel_diode", &IgbtRow::anti_parallel_diode},              // R7 (ABT #3089)
         {"anti_parallel_diode_stated", &IgbtRow::anti_parallel_diode_stated},
         {"isolated_package", &IgbtRow::isolated_package},                    // ABT #3245
         {"isolated_package_stated", &IgbtRow::isolated_package_stated}},
        {}};
    return t;
}
template <>
inline const FieldTable<BjtRow>& fields<BjtRow>() {
    static const FieldTable<BjtRow> t{
        {{"vceo_rated", &BjtRow::vceo_rated},
         {"ic_continuous", &BjtRow::ic_continuous},
         {"hfe_min", &BjtRow::hfe_min},
         {"power_dissipation", &BjtRow::power_dissipation},
         {"tj_max", &BjtRow::tj_max},
         {"transition_frequency", &BjtRow::transition_frequency},
         {"vce_sat", &BjtRow::vce_sat},
         {"vce_sat_ic", &BjtRow::vce_sat_ic},
         {"hfe_ic", &BjtRow::hfe_ic},
         {"bias_r1", &BjtRow::bias_r1},   // v25 (ABT #2445)
         {"bias_r2", &BjtRow::bias_r2},
         {"vcbo_rated", &BjtRow::vcbo_rated},  // v27 (ABT #3093)
         {"hfe_max", &BjtRow::hfe_max},        // v27 (ABT #3187)
         {"input_voltage_max", &BjtRow::input_voltage_max},  // v34 (ABT #4026)
         {"input_reverse_voltage_max", &BjtRow::input_reverse_voltage_max},
         {"package_power_dissipation", &BjtRow::package_power_dissipation},  // v34 (ABT #3652)
         {"body_length", &BjtRow::length_m},
         {"body_width", &BjtRow::width_m},
         {"body_height", &BjtRow::height_m}},  // v25
        {{"technology", &BjtRow::technology},
         {"polarity", &BjtRow::polarity},
         {"qualification", &BjtRow::qualification},  // v27 (ABT #2990)
         {"die_configuration", &BjtRow::die_configuration},  // v29 (duals read from dies)
         {"internal_connection", &BjtRow::internal_connection}},  // v29
        {{"is_production", &BjtRow::is_production},
         {"complementary_pair", +[](const BjtRow& r) { return r.complementary_pair(); }},  // v37
         {"prebiased", &BjtRow::prebiased},         // v25
         {"bias_r2_open", &BjtRow::bias_r2_open},   // v25
         {"darlington", &BjtRow::darlington},       // v30 (ABT #3032)
         {"darlington_stated", &BjtRow::darlington_stated}},  // v30
        {}};
    return t;
}
template <>
inline const FieldTable<VaristorRow>& fields<VaristorRow>() {
    static const FieldTable<VaristorRow> t{
        {{"varistor_voltage", &VaristorRow::varistor_voltage},
         {"clamping_voltage", &VaristorRow::clamping_voltage},
         {"peak_surge_current", &VaristorRow::peak_surge_current},
         {"max_continuous_dc_voltage", &VaristorRow::max_continuous_dc_voltage},
         {"capacitance", &VaristorRow::capacitance},
         {"max_continuous_ac_voltage", &VaristorRow::max_continuous_ac_voltage},
         {"energy_absorption", &VaristorRow::energy_absorption},
         {"energy_absorption_2ms", &VaristorRow::energy_absorption_2ms},  // v34
         {"clamping_current", &VaristorRow::clamping_current},
         {"temp_min_c", &VaristorRow::temp_min_c},
         {"temp_max_c", &VaristorRow::temp_max_c},
         {"body_length", &VaristorRow::length_m},
         {"body_width", &VaristorRow::width_m},
         {"body_height", &VaristorRow::height_m}},
        {{"technology", &VaristorRow::technology}, {"surge_waveform", &VaristorRow::surge_waveform}},
        {{"is_production", &VaristorRow::is_production}},
        {}};
    return t;
}
template <>
inline const FieldTable<MagneticRow>& fields<MagneticRow>() {
    static const FieldTable<MagneticRow> t{
        {{"inductance", &MagneticRow::inductance},
         {"saturation_current", &MagneticRow::saturation_current},
         {"saturation_percent_drop", &MagneticRow::saturation_percent_drop},
         {"rated_current", &MagneticRow::rated_current},
         {"dcr", &MagneticRow::dcr},
         {"srf", &MagneticRow::srf},
         {"turns_ratio", &MagneticRow::turns_ratio},
         {"inductance_tol_minus_pct", &MagneticRow::inductance_tol_minus_pct},
         {"inductance_tol_plus_pct", &MagneticRow::inductance_tol_plus_pct},
         {"impedance_100mhz", &MagneticRow::impedance_100mhz},
         {"impedance_peak", &MagneticRow::impedance_peak},
         {"impedance_peak_freq", &MagneticRow::impedance_peak_freq},
         {"impedance_spot", &MagneticRow::impedance_spot},            // v29 (ABT #3077)
         {"impedance_spot_freq", &MagneticRow::impedance_spot_freq},  // v29
         {"dm_impedance_100mhz", &MagneticRow::dm_impedance_100mhz},
         {"dm_impedance_peak", &MagneticRow::dm_impedance_peak},
         {"dm_impedance_peak_freq", &MagneticRow::dm_impedance_peak_freq},
         {"cable_max_diameter", &MagneticRow::cable_max_diameter},
         {"number_turns", &MagneticRow::number_turns},
         {"temp_min_c", &MagneticRow::temp_min_c},
         {"temp_max_c", &MagneticRow::temp_max_c},
         {"body_length", &MagneticRow::length_m},
         {"body_width", &MagneticRow::width_m},
         {"body_height", &MagneticRow::height_m}},
        {{"device_type", &MagneticRow::device_type}, {"family", &MagneticRow::family},
         {"shielded", &MagneticRow::shielded},  // v26: "yes" / "no" / "" unstated
         {"automotive", &MagneticRow::automotive}},  // v29 (ABT #3199): "yes" / "no" / ""
        {{"is_production", &MagneticRow::is_production}},
        {}};
    return t;
}

template <>
inline const FieldTable<AnalogRow>& fields<AnalogRow>() {
    static const FieldTable<AnalogRow> t{
        {{"channels", &AnalogRow::channels},
         {"input_offset_voltage", &AnalogRow::input_offset_voltage},
         {"input_bias_current", &AnalogRow::input_bias_current},
         {"gain_bandwidth", &AnalogRow::gain_bandwidth},
         {"slew_rate", &AnalogRow::slew_rate},
         {"cmrr", &AnalogRow::cmrr},
         {"vsupply_min", &AnalogRow::vsupply_min},
         {"vsupply_max", &AnalogRow::vsupply_max},
         {"resolution", &AnalogRow::resolution},
         {"sample_rate", &AnalogRow::sample_rate},
         {"on_resistance", &AnalogRow::on_resistance},
         {"offset_drift", &AnalogRow::offset_drift},
         {"quiescent_current", &AnalogRow::quiescent_current},
         {"propagation_delay", &AnalogRow::propagation_delay},
         {"forward_channels", &AnalogRow::forward_channels},
         {"reverse_channels", &AnalogRow::reverse_channels},
         {"minimum_gain", &AnalogRow::minimum_gain},
         {"maximum_gain", &AnalogRow::maximum_gain},
         {"isolation_voltage_rms", &AnalogRow::isolation_voltage_rms},
         {"isolation_duration_s", &AnalogRow::isolation_duration_s},
         {"temp_min_c", &AnalogRow::temp_min_c},
         {"temp_max_c", &AnalogRow::temp_max_c},
         {"fixed_gain", &AnalogRow::fixed_gain},
         {"snr", &AnalogRow::snr_db},
         {"snr_frequency", &AnalogRow::snr_frequency},
         {"data_rate", &AnalogRow::data_rate},  // v27 (ABT #2933)
         {"bandwidth", &AnalogRow::bandwidth},  // v27 (ABT #2977)
         {"charge_injection", &AnalogRow::charge_injection},  // v27 (ABT #2931)
         {"shutdown_pins", &AnalogRow::shutdown_pins},        // v27 (ABT #2949)
         {"sfdr", &AnalogRow::sfdr_db},                       // v27 (ABT #3146)
         {"pinout_pins", &AnalogRow::pinout_pins},            // v27 (ABT #3125)
         {"isolated_power_current", &AnalogRow::isolated_power_current},    // v27 (ABT #3169)
         {"isolated_power_vout_min", &AnalogRow::isolated_power_vout_min},  // v27 (ABT #3169)
         {"isolated_power_vout_max", &AnalogRow::isolated_power_vout_max},  // v27 (ABT #3169)
         {"cmti", &AnalogRow::cmti},                          // v27 (ABT #3171)
         {"output_current", &AnalogRow::output_current},      // ABT #3731
         {"integral_nonlinearity", &AnalogRow::integral_nonlinearity},  // v34 (ABT #4065), LSB
         {"surge_isolation_voltage", &AnalogRow::surge_isolation_voltage},  // v34 (ABT #3652)
         {"creepage", &AnalogRow::creepage},                  // v34 (ABT #3652)
         {"clearance", &AnalogRow::clearance},                // v34 (ABT #3652)
         {"total_resistance", &AnalogRow::total_resistance},  // v34 (ABT #4107)
         {"wiper_positions", &AnalogRow::wiper_positions},    // v34 (ABT #4107)
         {"resistance_tolerance", &AnalogRow::resistance_tolerance},        // v34 (ABT #4107)
         {"temperature_coefficient", &AnalogRow::temperature_coefficient},  // v34 (ABT #4107)
         {"update_rate", &AnalogRow::update_rate},            // v34 (ABT #4108), a DAC's
         {"settling_time", &AnalogRow::settling_time},        // v34 (ABT #4108), a DAC's
         {"body_length", &AnalogRow::length_m},
         {"body_width", &AnalogRow::width_m},
         {"body_height", &AnalogRow::height_m}},
        {{"device_type", &AnalogRow::device_type},
         {"architecture", &AnalogRow::architecture},
         {"input_stage", &AnalogRow::input_stage},
         {"rail_to_rail_input", &AnalogRow::rail_to_rail_input},
         {"rail_to_rail_output", &AnalogRow::rail_to_rail_output},
         {"output_stage", &AnalogRow::output_stage},
         {"configuration", &AnalogRow::configuration},
         {"qualification", &AnalogRow::qualification},  // v27 (ABT #2875)
         {"default_output_state", &AnalogRow::default_output_state},  // v27 (ABT #2932)
         {"output_enable", &AnalogRow::output_enable}},  // v27 (ABT #3170)
        {{"is_production", &AnalogRow::is_production}},
        {}};
    return t;
}
template <>
inline const FieldTable<TimingRow>& fields<TimingRow>() {
    static const FieldTable<TimingRow> t{
        {{"frequency", &TimingRow::frequency},
         {"frequency_tolerance", &TimingRow::frequency_tolerance},
         {"frequency_stability", &TimingRow::frequency_stability},
         {"load_capacitance", &TimingRow::load_capacitance},
         {"esr", &TimingRow::esr},
         {"rms_phase_jitter", &TimingRow::rms_phase_jitter},
         {"vsupply_min", &TimingRow::vsupply_min},
         {"vsupply_max", &TimingRow::vsupply_max},
         {"temp_min_c", &TimingRow::temp_min_c},
         {"temp_max_c", &TimingRow::temp_max_c},
         {"built_in_capacitance", &TimingRow::built_in_capacitance},
         {"frequency_min", &TimingRow::frequency_min},   // v22: programmable range
         {"frequency_max", &TimingRow::frequency_max},
         {"current_consumption", &TimingRow::current_consumption},
         {"resonant_impedance", &TimingRow::resonant_impedance},  // v30 (ABT #3426)
         {"pull_range", &TimingRow::pull_range},  // v34 (ABT #3652)
         {"spread_bandwidth", &TimingRow::spread_bandwidth},  // v34 (ABT #4143)
         {"body_length", &TimingRow::length_m},
         {"body_width", &TimingRow::width_m},
         {"body_height", &TimingRow::height_m}},  // v22: supply current
        {{"device_type", &TimingRow::device_type},
         {"technology", &TimingRow::technology},
         {"output_type", &TimingRow::output_type},
         {"mode", &TimingRow::mode},
         {"enable_function", &TimingRow::enable_function}},
        {{"is_production", &TimingRow::is_production}},
        {}};
    return t;
}

template <>
inline const FieldTable<ConnectorRow>& fields<ConnectorRow>() {
    static const FieldTable<ConnectorRow> t{
        {{"rated_current", &ConnectorRow::rated_current},
         {"rated_voltage", &ConnectorRow::rated_voltage},
         {"positions", &ConnectorRow::positions},
         {"pitch", &ConnectorRow::pitch},
         {"rows", &ConnectorRow::rows},
         {"temp_min_c", &ConnectorRow::temp_min_c},
         {"temp_max_c", &ConnectorRow::temp_max_c},
         {"mating_cycles", &ConnectorRow::mating_cycles},
         {"tail_length", &ConnectorRow::tail_length},  // v29 (ABT #3070)
         {"dielectric_withstanding_voltage",
          &ConnectorRow::dielectric_withstanding_voltage},  // v29 (ABT #3085)
         {"levels", &ConnectorRow::levels},  // v29 (ABT #3101)
         {"stack_height", &ConnectorRow::stack_height},  // v29 (ABT #3102)
         {"wire_area_min", &ConnectorRow::wire_area_min},  // v34 (ABT #3652)
         {"wire_area_max", &ConnectorRow::wire_area_max},
         {"wire_awg_min", &ConnectorRow::wire_awg_min},
         {"wire_awg_max", &ConnectorRow::wire_awg_max},
         {"body_length", &ConnectorRow::length_m},
         {"body_width", &ConnectorRow::width_m},
         {"body_height", &ConnectorRow::height_m}},
        {{"family", &ConnectorRow::family},
         {"interface_standard", &ConnectorRow::interface_standard},
         {"polarity", &ConnectorRow::polarity},
         {"series", &ConnectorRow::series},
         {"contact_plating", &ConnectorRow::contact_plating},
         {"termination", &ConnectorRow::termination},
         {"orientation", &ConnectorRow::orientation},
         {"pluggable", &ConnectorRow::pluggable},
         {"actuator_type", &ConnectorRow::actuator_type},
         {"shell_size", &ConnectorRow::shell_size},
         {"coding", &ConnectorRow::coding},
         {"coupling_type", &ConnectorRow::coupling_type}},
        {{"is_production", &ConnectorRow::is_production},
         {"wire_area_unusable", &ConnectorRow::wire_area_unusable},  // v34 (ABT #3652)
         {"wire_awg_unusable", &ConnectorRow::wire_awg_unusable}},
        {}};
    return t;
}

// ---- field introspection ----------------------------------------------------------------------
// The query language above names fields, and a caller that cannot see this header has no way to
// learn them except by guessing and reading the InvalidOptions message. Emit the table itself:
//   { "numeric": [...], "string": [...], "boolean": [...], "list": [...] }
// numeric fields take {min,max} filters, sort and histogram; string/list fields take an array of
// values and are facetable; boolean fields take true/false. `mpn` (substring),
// `mpnExact` (the whole part number) and `manufacturer` (value array) are implicit on every
// family and are NOT repeated here — they come from the row header, not the per-family table.
// Generated FROM fields<Row>(), so it cannot drift from what parse_query actually accepts.
template <class Row>
json field_names() {
    const FieldTable<Row>& t = fields<Row>();
    json nums = json::array(), strs = json::array(), bools = json::array(), lists = json::array();
    for (const auto& [name, mem] : t.nums) nums.push_back(name);
    for (const auto& [name, mem] : t.strs) strs.push_back(name);
    for (const auto& [name, mem] : t.bools) bools.push_back(name);
    for (const auto& [name, mem] : t.lists) lists.push_back(name);
    return json{{"numeric", std::move(nums)},
                {"string", std::move(strs)},
                {"boolean", std::move(bools)},
                {"list", std::move(lists)}};
}

// ---- per-family row fields that are not scalars (not filterable, not sortable) -----------------
// Emitted with the row so the cross-reference can read them without a second fetch.
inline void scalar_extra_json(const RowBase&, json&) {}
// An analog part's stated insulation class (v33, ABT #4064) as the schema's enum string, null when
// the record states none. Emitted for the cross-reference, not a filter field.
inline void scalar_extra_json(const AnalogRow& r, json& o) {
    o["isolation_class"] = r.isolation_class == IsolationClass::Unstated
                               ? json(nullptr)
                               : json(isolation_class_name(r.isolation_class));
    // The stated digital interfaces (v34, ABT #3145) as the schema's enum strings, null when the
    // record states none. For the cross-reference, not a filter field.
    json interfaces = json::array();
    for (uint32_t i = 0; i < kDigitalInterfaceCount; ++i)
        if (r.digital_interface & digital_interface_bit(static_cast<DigitalInterface>(i)))
            interfaces.push_back(digital_interface_name(static_cast<DigitalInterface>(i)));
    o["digital_interface"] = interfaces.empty() ? json(nullptr) : std::move(interfaces);
    // A digital potentiometer's configuration (v34, ABT #4107), null when unstated.
    o["potentiometer_configuration"] =
        r.potentiometer_configuration == PotentiometerConfiguration::Unstated
            ? json(nullptr)
            : json(potentiometer_configuration_name(r.potentiometer_configuration));
    // A DAC's output stage (v34, ABT #4108), null when unstated.
    o["dac_output_type"] = r.dac_output_type == DacOutputType::Unstated
                               ? json(nullptr)
                               : json(dac_output_type_name(r.dac_output_type));
}
// The basis a BJT's power rating is stated at (v34, ABT #3739) as the schema's enum string, null
// when the record states none. Not a filter field.
inline void scalar_extra_json(const BjtRow& r, json& o) {
    o["power_dissipation_basis"] = r.power_dissipation_basis == PowerBasis::Unstated
                                       ? json(nullptr)
                                       : json(power_basis_name(r.power_dissipation_basis));
}
// A spread-spectrum oscillator's modulation mode (v34, ABT #4143) as the schema's enum string, null
// when the record states none. Not a filter field.
inline void scalar_extra_json(const TimingRow& r, json& o) {
    o["spread_mode"] = r.spread_mode == SpreadMode::Unstated ? json(nullptr)
                                                             : json(spread_mode_name(r.spread_mode));
}
// Which figure a varistor's body diameter is (v34, ABT #4023) by name, null when the record states
// no diameter, and the minimum diameter (m) stated beside it. Not filter fields.
inline void scalar_extra_json(const VaristorRow& r, json& o) {
    o["diameter_kind"] = r.diameter_kind == DiameterKind::Unstated
                             ? json(nullptr)
                             : json(diameter_kind_name(r.diameter_kind));
    o["diameter_min"] = present(r.diameter_min) ? json(r.diameter_min) : json(nullptr);
}
// A resistor's stated derating curve (v18) as two parallel arrays, or null when the record
// states none — never an empty curve, which would read as "derates to nothing".
inline void scalar_extra_json(const ResistorRow& r, json& o) {
    if (r.derating_temperature.empty()) {
        o["derating_temperature"] = nullptr;
        o["derating_amplitude"] = nullptr;
    } else {
        o["derating_temperature"] = r.derating_temperature;
        o["derating_amplitude"] = r.derating_amplitude;
    }
}
// A row curve (v22, owner 2026-11-14) as the ranker's spec shape: {x: [...], y: [...]} plus the
// measurement conditions the record states (temperature degC, dc_bias V, frequency Hz; absent
// when not stated). null when the record carries no usable curve.
inline json curve_json(const CurvePts& c) {
    // A stated curve whose axes carry no units: no points, only the marker
    // (curve_checks::view_curve reads it as "stated, not readable").
    if (c.unit_unstated) {
        json m{{"unit_unstated", true}};
        if (!c.unit_note.empty()) m["unit_note"] = c.unit_note;  // why it was not read
        return m;
    }
    if (c.empty()) return nullptr;
    json o{{"x", *c.x}, {"y", *c.y}};
    if (!std::isnan(c.temperature)) o["temperature"] = c.temperature;
    if (!std::isnan(c.dc_bias)) o["dc_bias"] = c.dc_bias;
    if (!std::isnan(c.frequency)) o["frequency"] = c.frequency;
    if (!c.cond_keys.empty()) {  // further named conditions (MOSFET / diode / connector)
        json cond = json::object();
        for (size_t i = 0; i < c.cond_keys.size(); ++i) cond[c.cond_keys[i]] = c.cond_vals.at(i);
        o["conditions"] = std::move(cond);
    }
    if (!c.cond_text.empty()) o["condition_text"] = c.cond_text;
    // Units inferred from the record's own scalar (owner 2026-11-14): the note names it.
    if (c.unit_inferred) o["unit_inferred"] = c.unit_note;
    return o;
}
// A curve slot (owner 2026-12-07, PEAS curveOrFamily): its single curve as curve_json, or its
// family as a list of curve_json members (each member's conditions included, also when its
// points are not readable: they tell the members apart). null when the slot states nothing.
inline json member_json(const CurvePts& c) {
    json o = curve_json(c);
    if (o.is_null()) o = json::object();
    if (!o.contains("x")) {  // stated, not readable: the marker plus its conditions
        if (!std::isnan(c.temperature)) o["temperature"] = c.temperature;
        if (!std::isnan(c.dc_bias)) o["dc_bias"] = c.dc_bias;
        if (!std::isnan(c.frequency)) o["frequency"] = c.frequency;
        if (!c.cond_keys.empty()) {
            json cond = json::object();
            for (size_t i = 0; i < c.cond_keys.size(); ++i) cond[c.cond_keys[i]] = c.cond_vals.at(i);
            o["conditions"] = std::move(cond);
        }
        if (!c.cond_text.empty()) o["condition_text"] = c.cond_text;
        o["not_readable"] = true;
    }
    return o;
}
inline json slot_json(const CurvePts& single, const std::vector<CurvePts>& family) {
    if (family.empty()) return curve_json(single);
    json a = json::array();
    for (const CurvePts& c : family) a.push_back(member_json(c));
    return a;
}
// v23: the measured curves of a row (curve_row_json) are emitted apart from its other
// non-scalar fields (extra_row_json): they live in the curve shard and need it loaded.
inline void curve_row_json(const RowBase&, json&) {}
inline void curve_row_json(const CapacitorRow& r, json& o) {
    o["esr_curve"] = curve_json(r.curves->esr_curve);
    o["impedance_curve"] = curve_json(r.curves->z_curve);
    o["capacitance_frequency_curve"] = curve_json(r.curves->cf_curve);
    o["esl_curve"] = curve_json(r.curves->esl_curve);
    o["capacitance_bias_curve"] = curve_json(r.curves->bias_curve);
    o["ripple_f_curve"] = curve_json(r.curves->ripple_f_curve);  // ripple tables (owner 2026-11-14)
    o["ripple_t_curve"] = curve_json(r.curves->ripple_t_curve);
}
// An IGBT's stated Ic points (v29, ABT #3183) as the ranker's spec shape: two parallel arrays
// (case temperature degC, current A), or null when the record states a bare 25 degC number.
inline void scalar_extra_json(const IgbtRow& r, json& o) {
    if (r.ic_points_tc.empty()) {
        o["ic_points_tc"] = nullptr;
        o["ic_points_a"] = nullptr;
    } else {
        o["ic_points_tc"] = r.ic_points_tc;
        o["ic_points_a"] = r.ic_points_a;
    }
}
// A T_A-only MOSFET's ambient-referred drain currents (Alf 2026-12-09) as the ranker's spec
// shape: two parallel arrays (ambient temperature degC, |Id| A), or null when the record states a
// case-referred Id or no ambient one. Never folded into id_continuous.
inline void scalar_extra_json(const MosfetRow& r, json& o) {
    if (r.id_ambient_ta.empty()) {
        o["id_ambient_ta"] = nullptr;
        o["id_ambient_a"] = nullptr;
    } else {
        o["id_ambient_ta"] = r.id_ambient_ta;
        o["id_ambient_a"] = r.id_ambient_a;
    }
    // v34 (ABT #4046): the time-limited Id and the ambient-only Pd, for the ranker's notes.
    auto put = [&](const char* k, double v) { o[k] = std::isnan(v) ? json(nullptr) : json(v); };
    put("id_transient_ta", r.id_transient_ta);
    put("id_transient_a", r.id_transient_a);
    put("id_transient_s", r.id_transient_s);
    put("pd_ambient_ta", r.pd_ambient_ta);
    put("pd_ambient_w", r.pd_ambient_w);
    put("pd_ambient_limit_s", r.pd_ambient_limit_s);
    put("id_pulsed", r.id_pulsed);  // v34 (ABT #4127)
    put("vds_withdrawn", r.vds_withdrawn);  // v34 (ABT #4125)
    // v34 (ABT #4196): the stated Id points by case temperature, as the IGBT's Ic ones.
    if (r.id_points_tc.empty()) {
        o["id_points_tc"] = nullptr;
        o["id_points_a"] = nullptr;
    } else {
        o["id_points_tc"] = r.id_points_tc;
        o["id_points_a"] = r.id_points_a;
    }
    put("id_100c", r.id_100c);
}
// A diode's withdrawn reverse voltage rating (v34, ABT #4125), for the ranker's note.
inline void scalar_extra_json(const DiodeRow& r, json& o) {
    o["vrrm_withdrawn"] = std::isnan(r.vrrm_withdrawn) ? json(nullptr) : json(r.vrrm_withdrawn);
}
inline void scalar_extra_json(const CapacitorRow& r, json& o) {
    o["esr_from_curve"] = r.esr_from_curve;  // the ESR / its 100 kHz were read off the curve
    o["terminal_form"] = terminal_form_token(r.terminal_form);  // "" = not stated (ABT #3339)
    // The schema's enum string, null when the record states none (ABT #2783).
    o["termination"] = r.termination == CapacitorTermination::Unstated
                           ? json(nullptr)
                           : json(capacitor_termination_name(r.termination));
}
inline void curve_row_json(const MosfetRow& r, json& o) {
    o["ciss_curve"] = slot_json(r.curves->ciss_curve, r.curves->ciss_family);
    o["coss_curve"] = slot_json(r.curves->coss_curve, r.curves->coss_family);
    o["crss_curve"] = slot_json(r.curves->crss_curve, r.curves->crss_family);
    o["rds_on_id_curve"] = slot_json(r.curves->rds_on_id_curve, r.curves->rds_on_id_family);
    o["rds_on_tj_curve"] = slot_json(r.curves->rds_on_tj_curve, r.curves->rds_on_tj_family);
    o["qg_curve"] = slot_json(r.curves->qg_curve, r.curves->qg_family);
    if (r.curves->id_ambient_curves.empty()) {
        o["id_ambient_curves"] = nullptr;
    } else {
        json a = json::array();
        for (const auto& c : r.curves->id_ambient_curves) a.push_back(curve_json(c));
        o["id_ambient_curves"] = std::move(a);
    }
}
inline void curve_row_json(const DiodeRow& r, json& o) {
    o["vf_curve"] = slot_json(r.curves->vf_curve, r.curves->vf_family);
    o["ir_curve"] = slot_json(r.curves->ir_curve, r.curves->ir_family);
    o["cj_curve"] = slot_json(r.curves->cj_curve, r.curves->cj_family);
}
// A connector's mated stack heights (v30, ABT #3284), m, or null when the record states none.
inline void scalar_extra_json(const ConnectorRow& r, json& o) {
    o["mated_heights"] = r.mated_heights.empty() ? json(nullptr) : json(r.mated_heights);
}
inline void curve_row_json(const ConnectorRow& r, json& o) {
    o["current_ambient_curve"] = curve_json(r.curves->current_ambient_curve);
}

inline void curve_row_json(const MagneticRow& r, json& o) {
    // Every L(I) curve (v22, owner 2026-11-14) in the shared curve shape, null when none.
    if (r.curves->l_curves.empty()) {
        o["inductance_curves"] = nullptr;
    } else {
        o["inductance_curves"] = json::array();
        for (const CurvePts& c : r.curves->l_curves) o["inductance_curves"].push_back(curve_json(c));
    }
    // The rated currents per temperature rise (v22, owner 2026-11-14): {x: [K], y: [A],
    // temperature?: ambient degC}, possibly ONE point; null when not stated / not readable.
    o["rated_current_points"] = curve_json(r.curves->rated_points);
    // Measured curves (v22, owner 2026-11-14) in the spec block's shape {x: [...], y: [...]},
    // null when the record states none. A CMC's |Z|(f) is its common-mode curve ("mode").
    o["impedance_curve"] = curve_json(r.curves->z_curve);
    if (!r.curves->z_curve.empty() && r.device_type == "commonModeChoke")
        o["impedance_curve"]["mode"] = "common";
    o["resistance_curve"] = curve_json(r.curves->r_curve);
    o["reactance_curve"] = curve_json(r.curves->x_curve);
    o["dm_impedance_curve"] = curve_json(r.curves->dm_z_curve);
    o["cm_insertion_loss_curve"] = curve_json(r.curves->cm_il_curve);
    o["dm_insertion_loss_curve"] = curve_json(r.curves->dm_il_curve);
}

// A magnetic's whole saturation table (v20) as the ranker's saturation_points shape:
// [{current, percent_drop, temperature}], a criterion or temperature the record does not state
// is null. null when the record states no Isat at all — never an empty table.
inline void scalar_extra_json(const MagneticRow& r, json& o) {
    // The stated application (v33, owner 2026-12-21, ABT #3649) as the schema's enum string, null
    // when the record states none. Emitted for the cross-reference, not a filter field.
    o["application"] = r.application == MagneticApplication::Unstated
                           ? json(nullptr)
                           : json(magnetic_application_name(r.application));
    // Which kinds of DCR the record states (v34, Alf 2026-12-24, ABT #2779), null when not that
    // kind. Emitted for the cross-reference, not filter fields: `dcr` stays the one to filter on.
    o["dcr_maximum"] = present(r.dcr) && r.dcr_is_maximum ? json(r.dcr) : json(nullptr);
    o["dcr_typical"] = present(r.dcr_typical) ? json(r.dcr_typical) : json(nullptr);
    // The winding count (v34, Alf 2026-12-25, ABT #4134), null when unstated. Emitted for the
    // cross-reference, not a filter field.
    o["number_of_windings"] =
        present(r.number_of_windings) ? json(r.number_of_windings) : json(nullptr);
    // A cable core's mounting form (v34, Alf 2026-12-25, ABT #4138) as the schema's enum string,
    // null when unstated. Emitted for the cross-reference, not a filter field.
    o["mounting_form"] = r.mounting_form == CableCoreMountingForm::Unstated
                             ? json(nullptr)
                             : json(cable_core_mounting_form_name(r.mounting_form));
    // The whole turns-ratio array (v22), null when the record states none.
    o["turns_ratios"] = r.turns_ratios.empty() ? json(nullptr) : json(r.turns_ratios);
    // Every wiring configuration's ratios (v22, owner 2026-11-13 W4), null when none states one.
    o["turns_ratio_configs"] =
        r.turns_ratio_configs.empty() ? json(nullptr) : json(r.turns_ratio_configs);
    // The L(I) curve (v22, owner 2026-11-13 Z5): {current: [A...], ratio: [L/L0...]}, null
    // when the record states none; saturation_from_curve marks a table read off it.
    if (r.bias_curve_current.empty())
        o["bias_curve"] = nullptr;
    else
        o["bias_curve"] = {{"current", r.bias_curve_current}, {"ratio", r.bias_curve_ratio}};
    if (!r.bias_curve_current.empty() && !std::isnan(r.bias_curve_temperature))
        o["bias_curve"]["temperature"] = r.bias_curve_temperature;
    o["saturation_from_curve"] = r.sat_table_from_curve;
    if (r.sat_table_current.empty()) {
        o["saturation_points"] = nullptr;
        return;
    }
    json pts = json::array();
    for (size_t i = 0; i < r.sat_table_current.size(); ++i) {
        json p = {{"current", r.sat_table_current[i]}};
        const double pd = r.sat_table_percent_drop.at(i), t = r.sat_table_temperature.at(i);
        p["percent_drop"] = std::isnan(pd) ? json(nullptr) : json(pd);
        p["temperature"] = std::isnan(t) ? json(nullptr) : json(t);
        pts.push_back(std::move(p));
    }
    o["saturation_points"] = std::move(pts);
}

// Every non-scalar field of a row, its curves included (the v22 browse row; tests build the
// ranker spec from it). Needs the curve shard for a family with curves.
template <class Row>
void extra_row_json(const Row& r, json& o) {
    scalar_extra_json(r, o);
    curve_row_json(r, o);
}

// ---- parsed query -----------------------------------------------------------------------------
namespace detail {

struct NumRange {
    double min = -std::numeric_limits<double>::infinity();
    double max = std::numeric_limits<double>::infinity();
};

inline std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

template <class Row>
struct Query {
    std::map<size_t, NumRange> num_filters;                    // index into table.nums
    std::map<size_t, std::vector<std::string>> str_filters;    // index into table.strs
    std::map<size_t, bool> bool_filters;                       // index into table.bools
    std::map<size_t, std::vector<std::string>> list_filters;   // index into table.lists
    std::vector<std::string> manufacturers;                    // exact values, empty = all
    std::string mpn_substr;                                    // lowercased, empty = none
    std::optional<std::string> mpn_exact;                      // lowercased, nullopt = none
    int sort_num = -1;                                         // index into table.nums, or:
    enum class SortKey { Lineno, Mpn, Manufacturer, Num, Random, Near } sort_key = SortKey::Lineno;
    bool sort_desc = false;
    uint64_t sort_seed = 0;  // only meaningful (and always set) for SortKey::Random
    double sort_near = 0;    // only meaningful (and always set) for SortKey::Near
    size_t offset = 0;
    size_t limit = 50;
    bool with_facets = false;
    size_t facet_top = 100;
    int histogram_field = -1;  // index into table.nums, -1 = none
    size_t histogram_buckets = 24;
    bool histogram_log = false;
    bool curves = false;  // v23: put the rows' measured curves on them (needs the curve shard)
};

template <class Row>
Query<Row> parse_query(const json& q) {
    const FieldTable<Row>& t = fields<Row>();
    Query<Row> out;
    if (!q.is_object() && !q.is_null())
        throw InvalidOptions(InvalidReason::InvalidValue,
                             "browse: query must be an object");
    if (q.is_null()) return out;
    // A key nothing reads is refused, never dropped (ABT #3938). filters' own keys are checked
    // against the field table below.
    option_check::check_keys(q, "browse query",
                             {{"filters", "sort", "offset", "limit", "curves", "withFacets",
                               "facetTop", "histogram"}});

    auto num_index = [&](const std::string& name) -> int {
        for (size_t i = 0; i < t.nums.size(); ++i)
            if (name == t.nums[i].first) return static_cast<int>(i);
        return -1;
    };
    auto str_index = [&](const std::string& name) -> int {
        for (size_t i = 0; i < t.strs.size(); ++i)
            if (name == t.strs[i].first) return static_cast<int>(i);
        return -1;
    };
    auto bool_index = [&](const std::string& name) -> int {
        for (size_t i = 0; i < t.bools.size(); ++i)
            if (name == t.bools[i].first) return static_cast<int>(i);
        return -1;
    };
    auto list_index = [&](const std::string& name) -> int {
        for (size_t i = 0; i < t.lists.size(); ++i)
            if (name == t.lists[i].first) return static_cast<int>(i);
        return -1;
    };
    auto str_values = [](const json& v, const std::string& key) {
        if (!v.is_array())
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "browse: filter '" + key + "' must be an array");
        std::vector<std::string> vals;
        for (const auto& e : v) {
            if (!e.is_string())
                throw InvalidOptions(InvalidReason::InvalidValue,
                                     "browse: filter '" + key + "' values must be strings");
            vals.push_back(e.get<std::string>());
        }
        return vals;
    };

    if (q.contains("filters")) {
        const json& f = q.at("filters");
        if (!f.is_object())
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "browse: filters must be an object");
        for (auto it = f.begin(); it != f.end(); ++it) {
            const std::string& key = it.key();
            const json& v = it.value();
            if (key == "mpn") {
                if (!v.is_string())
                    throw InvalidOptions(InvalidReason::InvalidValue,
                                         "browse: filter 'mpn' must be a string");
                out.mpn_substr = lower(v.get<std::string>());
            } else if (key == "mpnExact") {
                if (!v.is_string())
                    throw InvalidOptions(InvalidReason::InvalidValue,
                                         "browse: filter 'mpnExact' must be a string");
                out.mpn_exact = lower(v.get<std::string>());
            } else if (key == "manufacturer") {
                out.manufacturers = str_values(v, key);
            } else if (int i = num_index(key); i >= 0) {
                if (!v.is_object())
                    throw InvalidOptions(InvalidReason::InvalidValue,
                                         "browse: filter '" + key + "' must be {min,max}");
                option_check::check_keys(v, "browse filter '" + key + "'", {{"min", "max"}});
                NumRange r;
                if (v.contains("min")) {
                    if (!v.at("min").is_number() || std::isnan(v.at("min").get<double>()))
                        throw InvalidOptions(InvalidReason::InvalidValue,
                                             "browse: filter '" + key + "'.min must be a number");
                    r.min = v.at("min").get<double>();
                }
                if (v.contains("max")) {
                    if (!v.at("max").is_number() || std::isnan(v.at("max").get<double>()))
                        throw InvalidOptions(InvalidReason::InvalidValue,
                                             "browse: filter '" + key + "'.max must be a number");
                    r.max = v.at("max").get<double>();
                }
                out.num_filters[static_cast<size_t>(i)] = r;
            } else if (int i2 = str_index(key); i2 >= 0) {
                out.str_filters[static_cast<size_t>(i2)] = str_values(v, key);
            } else if (int i3 = bool_index(key); i3 >= 0) {
                if (!v.is_boolean())
                    throw InvalidOptions(InvalidReason::InvalidValue,
                                         "browse: filter '" + key + "' must be a boolean");
                out.bool_filters[static_cast<size_t>(i3)] = v.get<bool>();
            } else if (int i4 = list_index(key); i4 >= 0) {
                out.list_filters[static_cast<size_t>(i4)] = str_values(v, key);
            } else {
                throw InvalidOptions(InvalidReason::UnknownOption,
                                     "browse: unknown filter field '" + key + "'");
            }
        }
    }
    if (q.contains("sort")) {
        const json& s = q.at("sort");
        if (!s.is_object() || !s.contains("field") || !s.at("field").is_string())
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "browse: sort must be {field, dir}");
        option_check::check_keys(s, "browse sort", {{"field", "dir", "seed", "near"}});
        std::string fname = s.at("field").get<std::string>();
        if (s.contains("dir")) {
            std::string dir = s.at("dir").is_string() ? s.at("dir").get<std::string>() : "";
            if (dir != "asc" && dir != "desc")
                throw InvalidOptions(InvalidReason::InvalidValue,
                                     "browse: sort.dir must be 'asc' or 'desc'");
            out.sort_desc = dir == "desc";
        }
        using SK = typename Query<Row>::SortKey;
        if (fname == "lineno") out.sort_key = SK::Lineno;
        else if (fname == "mpn") out.sort_key = SK::Mpn;
        else if (fname == "manufacturer") out.sort_key = SK::Manufacturer;
        else if (fname == "random") {
            if (s.contains("dir"))
                throw InvalidOptions(InvalidReason::InvalidValue,
                                     "browse: sort.dir is not allowed with field 'random'");
            if (!s.contains("seed") || !s.at("seed").is_number_integer())
                throw InvalidOptions("browse: sort 'random' requires an integer 'seed'");
            out.sort_key = SK::Random;
            out.sort_seed = s.at("seed").is_number_unsigned()
                                ? s.at("seed").get<uint64_t>()
                                : static_cast<uint64_t>(s.at("seed").get<int64_t>());
        }
        else if (int i = num_index(fname); i >= 0) {
            out.sort_num = i;
            out.sort_key = SK::Num;
            if (s.contains("near")) {
                if (s.contains("dir"))
                    throw InvalidOptions(InvalidReason::InvalidValue,
                                         "browse: sort.dir is not allowed with 'near'");
                const json& nv = s.at("near");
                if (!nv.is_number() || !std::isfinite(nv.get<double>()) || nv.get<double>() <= 0)
                    throw InvalidOptions(InvalidReason::InvalidValue,
                                         "browse: sort.near must be a positive finite number");
                out.sort_key = SK::Near;
                out.sort_near = nv.get<double>();
            }
        }
        else
            throw InvalidOptions(InvalidReason::UnknownOption,
                                 "browse: unknown sort field '" + fname + "'");
        if (s.contains("near") && out.sort_key != SK::Near)
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "browse: sort.near needs a numeric field");
    }
    if (q.contains("offset")) {
        if (!q.at("offset").is_number_integer() || q.at("offset").get<int64_t>() < 0)
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "browse: offset must be a non-negative integer");
        out.offset = q.at("offset").get<size_t>();
    }
    if (q.contains("limit")) {
        if (!q.at("limit").is_number_integer() || q.at("limit").get<int64_t>() < 0)
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "browse: limit must be a non-negative integer");
        out.limit = std::min<size_t>(q.at("limit").get<size_t>(), 1000);
    }
    if (q.contains("curves")) {
        if (!q.at("curves").is_boolean())
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "browse: curves must be a boolean");
        out.curves = q.at("curves").get<bool>();
    }
    if (q.contains("withFacets")) {
        if (!q.at("withFacets").is_boolean())
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "browse: withFacets must be a boolean");
        out.with_facets = q.at("withFacets").get<bool>();
    }
    if (q.contains("facetTop")) {
        if (!q.at("facetTop").is_number_integer() || q.at("facetTop").get<int64_t>() < 1)
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "browse: facetTop must be a positive integer");
        out.facet_top = q.at("facetTop").get<size_t>();
    }
    if (q.contains("histogram")) {
        const json& h = q.at("histogram");
        if (!h.is_object() || !h.contains("field") || !h.at("field").is_string())
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "browse: histogram must be {field, buckets?, log?}");
        option_check::check_keys(h, "browse histogram", {{"field", "buckets", "log"}});
        int i = num_index(h.at("field").get<std::string>());
        if (i < 0)
            throw InvalidOptions(InvalidReason::UnknownOption,
                                 "browse: unknown histogram field '" +
                                 h.at("field").get<std::string>() + "'");
        out.histogram_field = i;
        if (h.contains("buckets")) {
            if (!h.at("buckets").is_number_integer() || h.at("buckets").get<int64_t>() < 1 ||
                h.at("buckets").get<int64_t>() > 512)
                throw InvalidOptions(InvalidReason::InvalidValue,
                                     "browse: histogram.buckets must be in [1,512]");
            out.histogram_buckets = h.at("buckets").get<size_t>();
        }
        if (h.contains("log")) {
            if (!h.at("log").is_boolean())
                throw InvalidOptions(InvalidReason::InvalidValue,
                                     "browse: histogram.log must be a boolean");
            out.histogram_log = h.at("log").get<bool>();
        }
    }
    return out;
}

// Skip codes for the counted-over-all-other-filters facet rule. kSkipNone applies every filter.
enum : int { kSkipNone = -1 };
struct Skip {
    // exactly one of these is >= 0 (or none for full matching); kind: 0 num, 1 str, 2 list, 3 mfr
    int kind = -1;
    size_t index = 0;
};

// The row's orderable codes (v28, RowBase.order_codes) that contain the lowercased `substr`,
// compared case-insensitively like the MPN, punctuation kept: as printed, in record order.
inline std::vector<std::string> order_codes_containing(const std::vector<std::string>& codes,
                                                       const std::string& substr) {
    std::vector<std::string> hit;
    for (const auto& c : codes)
        if (lower(c).find(substr) != std::string::npos) hit.push_back(c);
    return hit;
}

// The row's orderable codes equal to the lowercased `code`, ignoring case (ABT #3927).
inline std::vector<std::string> order_codes_equal(const std::vector<std::string>& codes,
                                                  const std::string& code) {
    std::vector<std::string> hit;
    for (const auto& c : codes)
        if (lower(c) == code) hit.push_back(c);
    return hit;
}

template <class Row>
bool matches(const Row& row, const FieldTable<Row>& t, const Query<Row>& q, const Skip& skip) {
    // The mpn filter finds a part by its MPN or by one of the orderable codes its maker lists
    // under it (v28): the base part is the row, and the row says which code matched.
    if (!q.mpn_substr.empty()) {
        if (lower(row.mpn).find(q.mpn_substr) == std::string::npos) {
            bool code_hit = false;
            for (const auto& c : row.order_codes)
                if (lower(c).find(q.mpn_substr) != std::string::npos) { code_hit = true; break; }
            if (!code_hit) return false;
        }
    }
    if (q.mpn_exact && lower(row.mpn) != *q.mpn_exact &&
        order_codes_equal(row.order_codes, *q.mpn_exact).empty())
        return false;
    if (!(skip.kind == 3) && !q.manufacturers.empty()) {
        bool any = false;
        for (const auto& m : q.manufacturers)
            if (row.manufacturer == m) { any = true; break; }
        if (!any) return false;
    }
    for (const auto& [i, r] : q.num_filters) {
        if (skip.kind == 0 && skip.index == i) continue;
        double v = row.*(t.nums[i].second);
        if (std::isnan(v) || v < r.min || v > r.max) return false;
    }
    for (const auto& [i, vals] : q.str_filters) {
        if (skip.kind == 1 && skip.index == i) continue;
        const std::string& v = row.*(t.strs[i].second);
        bool any = false;
        for (const auto& s : vals)
            if (v == s) { any = true; break; }
        if (!any) return false;
    }
    for (const auto& [i, want] : q.bool_filters) {
        if (t.bools[i].second(row) != want) return false;
    }
    for (const auto& [i, vals] : q.list_filters) {
        if (skip.kind == 2 && skip.index == i) continue;
        const std::vector<std::string>& have = row.*(t.lists[i].second);
        bool any = false;
        for (const auto& s : vals)
            if (std::find(have.begin(), have.end(), s) != have.end()) { any = true; break; }
        if (!any) return false;
    }
    return true;
}

// The transistors of a part, each against EVERY filter (ABT #2453): a pair is a hit when one of its
// two meets them all, never when each meets some of them. fn is called once per matching one.
template <class Row, class Fn>
void for_matching_dies(const Row& row, const FieldTable<Row>& t, const Query<Row>& q,
                       const Skip& skip, Fn&& fn) {
    if (matches(row, t, q, skip)) fn(row);
    if constexpr (row_has_other_die<Row>)
        if (row.other_die && matches(*row.other_die, t, q, skip)) fn(*row.other_die);
}
// The first of them, null when the part is no hit. Every other part is its own one.
template <class Row>
const Row* matching_die(const Row& row, const FieldTable<Row>& t, const Query<Row>& q,
                        const Skip& skip) {
    const Row* first = nullptr;
    for_matching_dies(row, t, q, skip, [&](const Row& die) { if (!first) first = &die; });
    return first;
}

// value->count, emitted as [[value,count]...] sorted count desc then value asc, capped at top
// with the number of omitted DISTINCT values reported (never silently truncated).
inline json facet_json(const std::map<std::string, uint64_t>& counts, size_t top) {
    std::vector<std::pair<std::string, uint64_t>> v(counts.begin(), counts.end());
    std::stable_sort(v.begin(), v.end(), [](const auto& a, const auto& b) {
        if (a.second != b.second) return a.second > b.second;
        return a.first < b.first;
    });
    json values = json::array();
    size_t n = std::min(v.size(), top);
    for (size_t i = 0; i < n; ++i) values.push_back(json::array({v[i].first, v[i].second}));
    return json{{"values", values}, {"omitted", v.size() - n}};
}

// Case-insensitive (ASCII tolower) three-way compare: -1, 0, 1.
inline int compare_ci(const std::string& a, const std::string& b) {
    const size_t n = std::min(a.size(), b.size());
    for (size_t i = 0; i < n; ++i) {
        const int ca = std::tolower(static_cast<unsigned char>(a[i]));
        const int cb = std::tolower(static_cast<unsigned char>(b[i]));
        if (ca != cb) return ca < cb ? -1 : 1;
    }
    return a.size() < b.size() ? -1 : (a.size() == b.size() ? 0 : 1);
}

// splitmix64 finaliser: a full-avalanche 64-bit mix.
inline uint64_t splitmix64(uint64_t x) {
    x += 0x9E3779B97F4A7C15ULL;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    return x ^ (x >> 31);
}

}  // namespace detail

// ---- the browse engine ------------------------------------------------------------------------
// The row at a lineno (shard rows are in lineno order; browse's default order relies on it).
// Throws InvalidOptions when the shard has no such row.
template <class Row>
const Row& row_at_lineno(const Shard<Row>& shard, const json& lineno) {
    if (!lineno.is_number_unsigned())
        throw InvalidOptions(InvalidReason::InvalidValue,
                             "cross-reference curves: " + lineno.dump() + " is not a row lineno");
    const auto ln = lineno.get<uint64_t>();
    const auto& rows = shard.rows;
    auto it = std::lower_bound(rows.begin(), rows.end(), ln,
                               [](const Row& r, uint64_t v) { return r.lineno < v; });
    if (it == rows.end() || it->lineno != ln)
        throw InvalidOptions(InvalidReason::InvalidValue,
                             "cross-reference curves: no " +
                             std::string(family_name(shard.meta.family)) + " row at lineno " +
                             std::to_string(ln));
    return *it;
}

// The part a matched transistor belongs to.
template <class Row>
const Row& part_of(const Shard<Row>& shard, const Row& die) {
    if constexpr (row_has_other_die<Row>)
        if (die.second_of_pair) return row_at_lineno(shard, json(die.lineno));
    return die;
}

template <class Row>
json browse_rows(const Shard<Row>& shard, const json& query) {
    const FieldTable<Row>& t = fields<Row>();
    detail::Query<Row> q = detail::parse_query<Row>(query);

    std::vector<const Row*> matched;  // of a pair, the transistor that meets the filters
    matched.reserve(shard.rows.size() / 4 + 16);
    for (const auto& r : shard.rows)
        if (const Row* die = detail::matching_die(r, t, q, detail::Skip{})) matched.push_back(die);

    using SK = typename detail::Query<Row>::SortKey;
    if (q.sort_key == SK::Near) {
        // Keys computed once per matched row; NaN = no log distance (absent / non-positive).
        std::vector<std::pair<double, const Row*>> keyed;
        keyed.reserve(matched.size());
        const double ln0 = std::log(q.sort_near);
        for (const Row* r : matched) {
            const double v = r->*(t.nums[q.sort_num].second);
            keyed.emplace_back(v > 0 ? std::fabs(std::log(v) - ln0)
                                     : std::numeric_limits<double>::quiet_NaN(),
                               r);
        }
        std::stable_sort(keyed.begin(), keyed.end(), [&](const auto& a, const auto& b) {
            const bool na = std::isnan(a.first), nb = std::isnan(b.first);
            if (na != nb) return nb;
            if (!na && a.first != b.first) return a.first < b.first;
            return a.second->lineno < b.second->lineno;
        });
        for (size_t k = 0; k < keyed.size(); ++k) matched[k] = keyed[k].second;
    } else if (q.sort_key != SK::Lineno || q.sort_desc) {
        std::stable_sort(matched.begin(), matched.end(), [&](const Row* a, const Row* b) {
            const Row& ra = *a;
            const Row& rb = *b;
            int cmp = 0;
            if (q.sort_key == SK::Num) {
                double va = ra.*(t.nums[q.sort_num].second);
                double vb = rb.*(t.nums[q.sort_num].second);
                bool na = std::isnan(va), nb = std::isnan(vb);
                if (na != nb) return nb;  // NaN sorts last regardless of direction
                if (!na) cmp = va < vb ? -1 : (va > vb ? 1 : 0);
            } else if (q.sort_key == SK::Mpn) {
                cmp = detail::compare_ci(ra.mpn, rb.mpn);
            } else if (q.sort_key == SK::Manufacturer) {
                cmp = detail::compare_ci(ra.manufacturer, rb.manufacturer);
            } else if (q.sort_key == SK::Random) {
                const uint64_t ka = detail::splitmix64(
                    static_cast<uint64_t>(ra.lineno) ^ detail::splitmix64(q.sort_seed));
                const uint64_t kb = detail::splitmix64(
                    static_cast<uint64_t>(rb.lineno) ^ detail::splitmix64(q.sort_seed));
                cmp = ka < kb ? -1 : (ka == kb ? 0 : 1);
            } else {  // Lineno desc
                cmp = ra.lineno < rb.lineno ? -1 : (ra.lineno == rb.lineno ? 0 : 1);
            }
            if (q.sort_desc) cmp = -cmp;
            if (cmp != 0) return cmp < 0;
            return ra.lineno < rb.lineno;
        });
    }

    // The fields of one transistor: of a pair, each has its own set.
    const auto transistor_json = [&](const Row& r, json& o) {
        for (const auto& [name, mem] : t.nums) {
            double v = r.*mem;
            if (std::isnan(v)) o[name] = nullptr;
            else o[name] = v;
        }
        for (const auto& [name, mem] : t.strs) o[name] = r.*mem;
        for (const auto& [name, value] : t.bools) o[name] = value(r);
        for (const auto& [name, mem] : t.lists) o[name] = r.*mem;
        scalar_extra_json(r, o);
        if constexpr (row_has_curves<Row>) {
            // v23: curves only when asked for (they need the curve shard; a detached row
            // throws CurvesNotLoaded here). Otherwise the row says they were left off.
            if (q.curves) curve_row_json(r, o);
            else o["curvesOmitted"] = true;
        }
    };

    json rows = json::array();
    for (size_t k = q.offset; k < matched.size() && rows.size() < q.limit; ++k) {
        const Row& r = part_of(shard, *matched[k]);
        json o{{"mpn", r.mpn},
               {"manufacturer", r.manufacturer},
               {"lineno", r.lineno},
               {"srcOffset", r.src_offset},
               {"srcLength", r.src_length}};
        // Physical size travels with every row (all families) so the caller can
        // run the cross-reference footprint check without a second fetch. Absent
        // stays null — never 0, which would read as a real dimension.
        o["lengthM"] = std::isnan(r.length_m) ? json(nullptr) : json(r.length_m);
        o["widthM"] = std::isnan(r.width_m) ? json(nullptr) : json(r.width_m);
        o["heightM"] = std::isnan(r.height_m) ? json(nullptr) : json(r.height_m);
        if (!r.case_code.empty()) o["caseCode"] = r.case_code;
        if (!r.mount.empty()) o["mount"] = r.mount;
        // A leaded body's lead pitch (m), its land datum; absent when unstated (v19).
        if (!std::isnan(r.lead_pitch_m)) o["leadPitchM"] = r.lead_pitch_m;
        if (r.provenance_retracted) o["provenanceRetracted"] = true;  // ABT #2035
        // v26 (ABT #2608): every provenance entry is 'inferredNotVerified'.
        if (r.provenance_inferred_only) o["provenanceInferredOnly"] = true;
        // v22 (owner 2026-11-13, S1): the fields resting only on retracted provenance.
        if (!r.retracted_fields.empty()) {
            o["provenanceRetractedFields"] = r.retracted_fields;
        }
        // The reason, for a per-field and for a whole-record retraction alike.
        if (!r.retraction_reason.empty()) o["provenanceRetractionReason"] = r.retraction_reason;
    if (r.box_axes_ambiguous) o["boxAxesAmbiguous"] = true;       // v20, see RowBase
        // v28: the orderable codes the maker lists under this part, as printed; absent when
        // the record lists none. Under an mpn filter, matchedOrderCodes names the codes that
        // contain it (absent when none does): the row is the base part either way.
        if (!r.order_codes.empty()) {
            o["orderCodes"] = r.order_codes;
            if (q.mpn_exact || !q.mpn_substr.empty()) {
                // Under mpnExact only the code equal to it is named (ABT #3927).
                auto hit = q.mpn_exact ? detail::order_codes_equal(r.order_codes, *q.mpn_exact)
                                       : detail::order_codes_containing(r.order_codes, q.mpn_substr);
                if (!hit.empty()) o["matchedOrderCodes"] = std::move(hit);
            }
        }
        // v34: the distinct statuses and packages those codes state, "" among them when some code
        // states none; absent when no code states one (ABT #4012, #3642).
        if (!r.order_code_statuses.empty()) o["orderCodeStatuses"] = r.order_code_statuses;
        if (!r.order_code_packages.empty()) o["orderCodePackages"] = r.order_code_packages;
        // manufacturerInfo.status as stated, null when the record states none (v24, owner
        // 2026-11-15): the cross-reference tells "status not stated" from a stated
        // non-production status, which is_production cannot. Not "status": that name is the
        // cross-reference verdict in the MCP contract.
        o["lifecycleStatus"] = r.status.empty() ? json(nullptr) : json(r.status);
        transistor_json(r, o);
        if constexpr (row_has_other_die<Row>)
            if (r.other_die) {  // the row's own fields are the N / npn transistor's
                json other = json::object();
                transistor_json(*r.other_die, other);
                o["other_die"] = std::move(other);
                json hit = json::array();
                detail::for_matching_dies(r, t, q, detail::Skip{}, [&](const Row& die) {
                    hit.push_back(die_polarity_of(die));
                });
                o["matchedDies"] = std::move(hit);
            }
        rows.push_back(std::move(o));
    }

    json out{{"family", family_name(shard.meta.family)},
             {"rowCount", shard.meta.row_count},
             {"total", matched.size()},
             {"rows", std::move(rows)}};

    if (q.with_facets) {
        json facets = json::object();
        {  // manufacturer facet (counted over all other filters)
            std::map<std::string, uint64_t> counts;
            for (const auto& r : shard.rows)
                if (detail::matching_die(r, t, q, detail::Skip{3, 0})) ++counts[r.manufacturer];
            facets["manufacturer"] = detail::facet_json(counts, q.facet_top);
        }
        for (size_t i = 0; i < t.strs.size(); ++i) {
            std::map<std::string, uint64_t> counts;
            const auto mem = t.strs[i].second;
            for (const auto& r : shard.rows) {
                const Row* counted = nullptr;  // one value of both transistors counts once
                detail::for_matching_dies(r, t, q, detail::Skip{1, i}, [&](const Row& die) {
                    if (!counted || die.*mem != counted->*mem) ++counts[die.*mem];
                    counted = &die;
                });
            }
            facets[t.strs[i].first] = detail::facet_json(counts, q.facet_top);
        }
        for (size_t i = 0; i < t.lists.size(); ++i) {
            std::map<std::string, uint64_t> counts;
            for (const auto& r : shard.rows)
                if (detail::matching_die(r, t, q, detail::Skip{2, i}))
                    for (const auto& v : r.*(t.lists[i].second)) ++counts[v];
            facets[t.lists[i].first] = detail::facet_json(counts, q.facet_top);
        }
        out["facets"] = std::move(facets);

        json ranges = json::object();
        for (size_t i = 0; i < t.nums.size(); ++i) {
            double lo = std::numeric_limits<double>::infinity();
            double hi = -std::numeric_limits<double>::infinity();
            uint64_t present = 0;
            for (const auto& r : shard.rows) {
                bool stated = false;
                detail::for_matching_dies(r, t, q, detail::Skip{0, i}, [&](const Row& die) {
                    const double v = die.*(t.nums[i].second);
                    if (std::isnan(v)) return;
                    stated = true;
                    if (v < lo) lo = v;
                    if (v > hi) hi = v;
                });
                if (stated) ++present;
            }
            json entry{{"present", present}};
            if (present > 0) {
                entry["min"] = lo;
                entry["max"] = hi;
            }
            ranges[t.nums[i].first] = std::move(entry);
        }
        out["ranges"] = std::move(ranges);
    }

    if (q.histogram_field >= 0) {
        auto mem = t.nums[q.histogram_field].second;
        // pass 1: bounds over the matched set
        double lo = std::numeric_limits<double>::infinity();
        double hi = -std::numeric_limits<double>::infinity();
        uint64_t absent = 0, present = 0;
        for (const Row* r : matched) {
            double v = r->*mem;
            if (std::isnan(v) || (q.histogram_log && v <= 0)) { ++absent; continue; }
            ++present;
            if (v < lo) lo = v;
            if (v > hi) hi = v;
        }
        json hist{{"field", t.nums[q.histogram_field].first},
                  {"log", q.histogram_log},
                  {"present", present},
                  {"absent", absent}};
        if (present > 0) {
            double e0 = q.histogram_log ? std::log10(lo) : lo;
            double e1 = q.histogram_log ? std::log10(hi) : hi;
            if (e1 <= e0) e1 = e0 + 1e-9;  // all-equal values: one degenerate bucket
            size_t n = q.histogram_buckets;
            std::vector<uint64_t> counts(n, 0);
            for (const Row* r : matched) {
                double v = r->*mem;
                if (std::isnan(v) || (q.histogram_log && v <= 0)) continue;
                double e = q.histogram_log ? std::log10(v) : v;
                size_t b = static_cast<size_t>((e - e0) / (e1 - e0) * n);
                if (b >= n) b = n - 1;  // v == hi lands in the last bucket
                ++counts[b];
            }
            json edges = json::array();
            for (size_t b = 0; b <= n; ++b) {
                double e = e0 + (e1 - e0) * static_cast<double>(b) / n;
                edges.push_back(q.histogram_log ? std::pow(10.0, e) : e);
            }
            hist["edges"] = std::move(edges);
            hist["counts"] = counts;
        }
        out["histogram"] = std::move(hist);
    }
    return out;
}

// The cross-reference candidates' measured curves, attached from the loaded curve shard instead
// of travelling through JSON (owner 2026-11-20: ~800 capacitor candidates with their ESR / |Z| /
// C(f) curves were 19 MB of JSON per call, most of the call spent parsing it). The caller builds
// each candidate's ranker spec off a browse row WITHOUT curves, so every curve key its family's
// projection names (esr_curve: r.esr_curve ?? null, ...) holds null; linenos[i] is candidates[i]'s
// row. Each curve key the spec carries is replaced with that row's curve, exactly as
// curve_row_json emits it for a browse with curves: true — and only the keys the spec carries,
// so a projection that leaves a curve out (the bead model has no inductance_curves) still leaves
// it out. Throws: CurvesNotLoaded when the curve shard is not attached; InvalidOptions when a
// lineno names no row, the row's MPN is not the candidate's, or a curve key already holds a value
// (a projection that computed something there would be silently overwritten).
template <class Row>
void attach_candidate_curves(const Shard<Row>& shard, json& candidates, const json& linenos) {
    if (!candidates.is_array() || !linenos.is_array() || candidates.size() != linenos.size())
        throw InvalidOptions(InvalidReason::InvalidValue,
                             "cross-reference curves: candidates and linenos must be arrays of "
                             "one length (" + std::to_string(candidates.size()) + " vs " +
                             std::to_string(linenos.size()) + ")");
    if constexpr (row_has_curves<Row>) {
        for (size_t i = 0; i < candidates.size(); ++i) {
            const Row& row = row_at_lineno(shard, linenos[i]);
            json& c = candidates[i];
            const auto mpn = c.find("mpn");
            if (mpn == c.end() || !mpn->is_string() || mpn->get<std::string>() != row.mpn)
                throw InvalidOptions(InvalidReason::InvalidValue,
                                     "cross-reference curves: candidate " + std::to_string(i) +
                                     " is not the row at lineno " + std::to_string(row.lineno) +
                                     " (" + row.mpn + ")");
            const auto attach = [](const Row& of, json& spec) {
                json curves = json::object();
                curve_row_json(of, curves);
                for (auto cv = curves.begin(); cv != curves.end(); ++cv) {
                    auto slot = spec.find(cv.key());
                    if (slot == spec.end()) continue;  // the family's projection does not carry it
                    if (!slot->is_null())
                        throw InvalidOptions(InvalidReason::InvalidValue,
                                             "cross-reference curves: candidate " + of.mpn +
                                             " already carries a value for '" + cv.key() +
                                             "' — its spec must be built from a row without curves");
                    *slot = std::move(cv.value());
                }
            };
            attach(row, c);
            if constexpr (row_has_other_die<Row>)
                if (const auto other = c.find("other_die");
                    row.other_die && other != c.end() && other->is_object())
                    attach(*row.other_die, *other);
        }
    }
}

// Every measured curve of the row at a lineno, as a browse with curves: true puts them on it
// (curve_row_json); {} for a family without curves. CurvesNotLoaded when not attached.
template <class Row>
json row_curves_json(const Shard<Row>& shard, const json& lineno) {
    const Row& row = row_at_lineno(shard, lineno);
    json o = json::object();
    if constexpr (row_has_curves<Row>) {
        curve_row_json(row, o);
        if constexpr (row_has_other_die<Row>)
            if (row.other_die) {
                json other = json::object();
                curve_row_json(*row.other_die, other);
                o["other_die"] = std::move(other);
            }
    }
    return o;
}

}  // namespace browse
}  // namespace kelvin
