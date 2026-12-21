// Qarlos round 48, wave 4 (fix agent w4a): ABT #3731 (an op-amp's output current), ABT #3732 (the
// JEITA SC-xx outlines are SMD), ABT #3733 (a non-hard FAIL names both values), ABT #3734 (an
// oscillator output type stated on one side only is noted). Real catalogue records, copied
// verbatim from TAS main 3734165 into tests/fixtures/qarlos_<ticket>_*.ndjson. Each is extracted
// into a shard, serialised and read back, browsed (the row the web receives), turned into the
// ranker spec the way web/src/crossref.js builds it, and ranked.
#include <stdexcept>
#include <string>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "CrossRefDimensions.hpp"
#include "Index.hpp"

using nlohmann::json;

namespace {
std::string fixture(const char* f) { return std::string(KELVIN_TEST_DIR) + "/fixtures/" + f; }

json nz(const json& v) { return v.is_number() && v.get<double>() > 0 ? v : json(nullptr); }
json num_at(const json& r, const char* k) { return r.contains(k) ? nz(r[k]) : json(nullptr); }
json raw(const json& r, const char* k) {
    return r.contains(k) && !r[k].is_null() ? r[k] : json(nullptr);
}
json str_or_null(const json& r, const char* k) {
    const std::string v = r.contains(k) && r[k].is_string() ? r[k].get<std::string>() : "";
    return v.empty() ? json(nullptr) : json(v);
}

// web/src/crossref.js base().
json base(const json& r) {
    json s;
    s["mpn"] = r.at("mpn");
    s["length_m"] = num_at(r, "lengthM");
    s["width_m"] = num_at(r, "widthM");
    s["height_m"] = num_at(r, "heightM");
    s["case_code"] = r.value("caseCode", "");
    s["mount"] = r.value("mount", "");
    s["lead_pitch_m"] = num_at(r, "leadPitchM");
    s["is_production"] = raw(r, "is_production");
    s["lifecycle_status"] = raw(r, "lifecycleStatus");
    s["provenance_retracted"] = r.value("provenanceRetracted", false);
    s["provenance_inferred_only"] = r.value("provenanceInferredOnly", false);
    s["retracted_fields"] = r.contains("provenanceRetractedFields") &&
                                    r["provenanceRetractedFields"].is_array()
                                ? r["provenanceRetractedFields"]
                                : json::array();
    s["retraction_reason"] = r.value("provenanceRetractionReason", "");
    s["box_axes_ambiguous"] = r.value("boxAxesAmbiguous", false);
    return s;
}

// web/src/crossref.js XREF bjt spec().
json bjt_spec(const json& r) {
    json s = base(r);
    s["vceo"] = num_at(r, "vceo_rated");
    s["ic"] = num_at(r, "ic_continuous");
    s["hfe_min"] = num_at(r, "hfe_min");
    s["hfe_ic"] = num_at(r, "hfe_ic");
    s["transition_frequency"] = num_at(r, "transition_frequency");
    s["power_dissipation"] = num_at(r, "power_dissipation");
    s["polarity"] = str_or_null(r, "polarity");
    s["vce_sat"] = num_at(r, "vce_sat");
    s["vce_sat_ic"] = num_at(r, "vce_sat_ic");
    s["tj_max"] = raw(r, "tj_max");
    s["technology"] = r.value("technology", "");
    s["prebiased"] = r.contains("prebiased") && r["prebiased"].is_boolean() ? r["prebiased"]
                                                                           : json(nullptr);
    s["bias_r1"] = num_at(r, "bias_r1");
    s["bias_r2"] = num_at(r, "bias_r2");
    s["bias_r2_open"] = r.value("bias_r2_open", false) == true;
    return s;
}

// web/src/crossref.js XREF connector spec().
json connector_spec(const json& r) {
    json s = base(r);
    s["family"] = r.value("family", "");
    s["positions"] = num_at(r, "positions");
    s["polarity"] = str_or_null(r, "polarity");
    s["interface_standard"] = str_or_null(r, "interface_standard");
    s["pitch_mm"] = r.contains("pitch") && r["pitch"].is_number() && r["pitch"].get<double>() > 0
                        ? json(r["pitch"].get<double>() * 1e3)
                        : json(nullptr);
    s["rows"] = num_at(r, "rows");
    s["rated_current_A"] = num_at(r, "rated_current");
    s["rated_voltage_V"] = num_at(r, "rated_voltage");
    s["current_ambient_curve"] = raw(r, "current_ambient_curve");
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["contact_plating"] = str_or_null(r, "contact_plating");
    s["termination"] = str_or_null(r, "termination");
    s["mounting"] = str_or_null(r, "mount");
    s["orientation"] = str_or_null(r, "orientation");
    const std::string pl = r.value("pluggable", "");
    s["pluggable"] = pl == "true" ? json(true) : pl == "false" ? json(false) : json(nullptr);
    for (const char* k : {"actuator_type", "shell_size", "coding", "coupling_type"})
        s[k] = str_or_null(r, k);
    s["mating_cycles"] = num_at(r, "mating_cycles");
    s["tail_length_m"] = num_at(r, "tail_length");
    s["dielectric_withstanding_V"] = num_at(r, "dielectric_withstanding_voltage");
    s["levels"] = num_at(r, "levels");
    s["stack_height_m"] = num_at(r, "stack_height");
    s["mated_heights_m"] = raw(r, "mated_heights");
    return s;
}

// web/src/crossref.js XREF timing spec().
json timing_spec(const json& r) {
    json s = base(r);
    const auto scaled = [&](const char* k, double f) {
        const json v = raw(r, k);
        return v.is_null() ? v : json(v.get<double>() * f);
    };
    s["subtype"] = r.value("device_type", "");
    s["technology"] = r.value("technology", "");
    s["device_type"] = r.value("device_type", "");
    s["frequency"] = num_at(r, "frequency");
    s["frequency_range_min"] = num_at(r, "frequency_min");
    s["frequency_range_max"] = num_at(r, "frequency_max");
    s["load_capacitance"] = num_at(r, "load_capacitance");
    s["load_capacitance_pF"] = scaled("load_capacitance", 1e12);
    s["built_in_capacitance"] = num_at(r, "built_in_capacitance");
    s["esr"] = num_at(r, "esr");
    s["resonant_impedance"] = num_at(r, "resonant_impedance");
    s["output_type"] = str_or_null(r, "output_type");
    s["mode"] = str_or_null(r, "mode");
    s["enable_function"] = str_or_null(r, "enable_function");
    s["supply_min_V"] = num_at(r, "vsupply_min");
    s["supply_max_V"] = num_at(r, "vsupply_max");
    s["current_consumption"] = num_at(r, "current_consumption");
    s["tolerance_ppm"] = scaled("frequency_tolerance", 1e6);
    s["stability_ppm"] = scaled("frequency_stability", 1e6);
    s["rms_phase_jitter"] = num_at(r, "rms_phase_jitter");
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    return s;
}

// web/src/crossref.js XREF analog spec().
json analog_spec(const json& r) {
    json s = base(r);
    s["subtype"] = str_or_null(r, "device_type");
    s["channels"] = num_at(r, "channels");
    s["supply_min_V"] = num_at(r, "vsupply_min");
    s["supply_max_V"] = num_at(r, "vsupply_max");
    s["gbw"] = num_at(r, "gain_bandwidth");
    s["slew_rate"] = num_at(r, "slew_rate");
    s["input_offset_voltage"] = raw(r, "input_offset_voltage");
    s["input_bias_current"] = raw(r, "input_bias_current");
    s["cmrr_db"] = num_at(r, "cmrr");
    s["resolution"] = num_at(r, "resolution");
    s["sample_rate"] = num_at(r, "sample_rate");
    s["offset_drift"] = num_at(r, "offset_drift");
    s["quiescent_current"] = num_at(r, "quiescent_current");
    s["propagation_delay"] = num_at(r, "propagation_delay");
    s["on_resistance"] = num_at(r, "on_resistance");
    for (const char* k : {"rail_to_rail_input", "rail_to_rail_output", "output_stage",
                          "architecture", "configuration"})
        s[k] = str_or_null(r, k);
    s["forward_channels"] = raw(r, "forward_channels");
    s["reverse_channels"] = raw(r, "reverse_channels");
    s["gain_min"] = num_at(r, "minimum_gain");
    s["gain_max"] = num_at(r, "maximum_gain");
    s["isolation_voltage_V"] = num_at(r, "isolation_voltage_rms");
    s["isolation_duration_s"] = num_at(r, "isolation_duration_s");
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["fixed_gain"] = num_at(r, "fixed_gain");
    s["snr_db"] = num_at(r, "snr");
    s["snr_frequency"] = raw(r, "snr_frequency");
    s["qualification"] = r.value("qualification", "");
    s["data_rate"] = num_at(r, "data_rate");
    s["bandwidth"] = num_at(r, "bandwidth");
    s["charge_injection"] = raw(r, "charge_injection");
    s["default_output_state"] = str_or_null(r, "default_output_state");
    s["shutdown_pins"] = raw(r, "shutdown_pins");
    s["sfdr_db"] = num_at(r, "sfdr");
    s["pinout_pins"] = raw(r, "pinout_pins");
    s["output_enable"] = str_or_null(r, "output_enable");
    s["isolated_power_current"] = num_at(r, "isolated_power_current");
    s["isolated_power_vout_min"] = num_at(r, "isolated_power_vout_min");
    s["isolated_power_vout_max"] = num_at(r, "isolated_power_vout_max");
    s["cmti"] = num_at(r, "cmti");
    s["output_current"] = num_at(r, "output_current");  // ABT #3731
    return s;
}

template <class Shard>
json rows_by_mpn(const Shard& sh) {
    json m = json::object();
    const json page = kelvin::browse::browse_rows(sh, json{{"limit", 100}, {"curves", true}});
    for (const auto& r : page.at("rows")) m[r.at("mpn").template get<std::string>()] = r;
    return m;
}

std::string verdict_of(const json& c, const std::string& name) {
    for (const auto& p : c.at("params"))
        if (p.value("name", "") == name) return p.value("verdict", "");
    return "";
}
bool has_note(const json& c, const std::string& needle) {
    if (!c.contains("notes") || !c["notes"].is_array()) return false;
    for (const auto& n : c["notes"])
        if (n.get<std::string>().find(needle) != std::string::npos) return true;
    return false;
}
// The original ranked against each substitute on its own, as the web passes it.
json rank_in(const char* category, const json& orig, const json& sub) {
    kelvin::crossref::Options opt;
    opt.original_verified = true;
    opt.max_results = 12;
    const json r = kelvin::crossref::cross_reference(category, orig, json::array({sub}), opt);
    REQUIRE(r.at("candidates").size() == 1);
    return r.at("candidates").at(0);
}
}  // namespace

// ABT #3731: SAS electrical.outputCurrent was read by nothing, so TI THS4631 (95 mA) and THS3061
// (145 mA) came back 'upgrade' for the power current-feedback LT1210X with no output-current row.
// Rule R1: a lower stated value WARNs with a note naming both; one side unstated is UNVERIFIED
// with a note. LT1210X's record states no output current (a TAS gap), so that pair is the
// one-sided case.
TEST_CASE("ABT #3731: an op-amp's rated output current is extracted and compared",
          "[qarlos-3731][crossref][analog]") {
    const json rows = rows_by_mpn(kelvin::deserialize_analog_shard(kelvin::serialize_shard(
        kelvin::build_analog_shard(fixture("qarlos_3731_analog_output_current.ndjson")))));
    REQUIRE(rows.size() == 3);
    REQUIRE(rows.at("THS4631").value("output_current", 0.0) == 0.095);
    REQUIRE(rows.at("THS3061").value("output_current", 0.0) == 0.145);
    REQUIRE(rows.at("LT1210X").at("output_current").is_null());

    {  // Both stated, the substitute lower: WARN, a regression, with both figures named.
        const json c =
            rank_in("analog", analog_spec(rows.at("THS3061")), analog_spec(rows.at("THS4631")));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "output_current") == "warn");
        CHECK(has_note(c, "95 mA"));
        CHECK(has_note(c, "145 mA"));
        CHECK(c.at("direction") != "upgrade");
        CHECK(c.at("grade") != "drop_in");
    }
    {  // Both stated, the substitute higher: PASS.
        const json c =
            rank_in("analog", analog_spec(rows.at("THS4631")), analog_spec(rows.at("THS3061")));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "output_current") == "pass");
    }
    {  // The original states none: UNVERIFIED, noted.
        const json c =
            rank_in("analog", analog_spec(rows.at("LT1210X")), analog_spec(rows.at("THS4631")));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "output_current") == "unverified");
        CHECK(has_note(c, "95 mA"));
    }
}

// ABT #3732: ROHM 2SC4081U3T106R ("SOT-323", SMD) against Nexperia 2PC4081Q ("SC-70", no stated
// mount) read "mount type not established (substitute: not stated)": no SC-xx outline classified
// as SMD, though SC-70 is the JEITA name of the SOT-323. So the SC-70 part could not reject a
// through-hole TO-92 either.
TEST_CASE("ABT #3732: the JEITA SC-xx SMD outlines classify as surface-mount",
          "[qarlos-3732][crossref][bjt][mount]") {
    using kelvin::crossref::is_leaded;
    using kelvin::crossref::is_smd;
    // The outlines as the catalogue writes them (TAS main 3734165).
    for (const char* p :
         {"SC-70", "SC70", "SC-73", "SC-59", "SC59", "PG-SC59-3", "SC-74", "SC-74R-6", "SC-75-3",
          "SC75A", "SC-79", "SC-82FL / MCPH-4", "SC-88A / SC-70-5", "SC-89", "SC-90",
          "PowerPAK SC-70", "6-Lead SC70", "SC-59-3 2.90x1.50x1.15, 1.90P"})
        CHECK(is_smd(p));
    // Through-hole registrations and lookalikes stay out.
    CHECK_FALSE(is_smd("TO-3P-3, SC-65-3"));
    CHECK(is_leaded("TO-3P-3, SC-65-3"));
    CHECK_FALSE(is_smd("SC-43"));
    CHECK_FALSE(is_smd("SC-700"));
    CHECK_FALSE(is_smd("DESC-70"));

    const json rows = rows_by_mpn(kelvin::deserialize_bjt_shard(kelvin::serialize_shard(
        kelvin::build_bjt_shard(fixture("qarlos_3732_bjt_sc70.ndjson")))));
    REQUIRE(rows.size() == 3);
    REQUIRE(rows.at("2PC4081Q").value("caseCode", "") == "SC-70");
    REQUIRE(rows.at("2PC4081Q").value("mount", "") == "");
    {
        const json c = rank_in("bjt", bjt_spec(rows.at("2SC4081U3T106R")),
                               bjt_spec(rows.at("2PC4081Q")));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "mounting") != "unverified");
        CHECK(verdict_of(c, "mounting") != "fail");
    }
    {  // An SC-70 original with no stated mount now rejects a through-hole TO-92.
        const json c =
            rank_in("bjt", bjt_spec(rows.at("2PC4081Q")), bjt_spec(rows.at("BC550CTA")));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "mounting") == "fail");
        CHECK(c.at("grade") == "no_substitute");
    }
}

// ABT #3733: TE 345-024-521-678 (3 A per contact) took Molex 2089886478 (0.5 A) with a bare
// rated_current_A 'fail' and no note on current: the PARAM_SPECS loop demoted a non-hard FAIL
// without a word. Every such FAIL row now names both values.
TEST_CASE("ABT #3733: a non-hard FAIL in the parameter table names both values",
          "[qarlos-3733][crossref][connector]") {
    const auto built =
        kelvin::build_connector_shard(fixture("qarlos_3733_connector_current.ndjson"));
    auto sh = kelvin::deserialize_connector_shard(kelvin::serialize_shard(built));
    kelvin::attach_curve_shard(sh, kelvin::serialize_curve_shard(built));
    const json rows = rows_by_mpn(sh);
    REQUIRE(rows.size() == 2);
    const json orig = connector_spec(rows.at("345-024-521-678"));
    const json sub = connector_spec(rows.at("2089886478"));
    REQUIRE(orig.at("rated_current_A") == 3.0);
    REQUIRE(sub.at("rated_current_A") == 0.5);

    const json c = rank_in("connector", orig, sub);
    INFO(c.dump(1));
    CHECK(verdict_of(c, "rated_current_A") == "fail");
    CHECK(has_note(c, "rated current 0.5 A against the original's 3 A"));
}

// ABT #3734: Abracon ECX-P35CM-50.000 (LVPECL) against TXC 8NJ-50.000MBE-T, whose record states
// no output type: output_type was UNVERIFIED with no note, though the hard-identity rule says a
// one-sided identity is noted.
TEST_CASE("ABT #3734: an oscillator output type stated by one record only is noted",
          "[qarlos-3734][crossref][timing]") {
    const json rows = rows_by_mpn(kelvin::deserialize_timing_shard(kelvin::serialize_shard(
        kelvin::build_timing_shard(fixture("qarlos_3734_timing_output_type.ndjson")))));
    REQUIRE(rows.size() == 2);
    const json orig = timing_spec(rows.at("ECX-P35CM-50.000"));
    const json sub = timing_spec(rows.at("8NJ-50.000MBE-T"));
    REQUIRE(orig.at("output_type") == "lvpecl");
    REQUIRE(sub.at("output_type").is_null());

    const json c = rank_in("timeBase", orig, sub);
    INFO(c.dump(1));
    CHECK(verdict_of(c, "output_type") == "unverified");
    CHECK(has_note(c, "lvpecl"));
    CHECK(c.at("grade") != "drop_in");
    // The mirror: the substitute states it, the original does not.
    const json m = rank_in("timeBase", sub, orig);
    INFO(m.dump(1));
    CHECK(verdict_of(m, "output_type") == "unverified");
    CHECK(has_note(m, "lvpecl"));
}
