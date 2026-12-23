// Qarlos round 38 (Kelvin v27 e20d913), ranking and grading batch. Real catalogue records, copied
// verbatim from the live data (tools/qarlos/bench/refresh-1203/public-data) into
// tests/fixtures/qarlos_r38_*.ndjson / qarlos_29*.ndjson. Each is extracted into a shard, browsed
// (the row the web receives), turned into the ranker spec the way web/src/crossref.js builds
// it, and ranked.
#include <map>
#include <vector>
#include <string>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "Index.hpp"

using nlohmann::json;

namespace {
std::string fixture(const char* f) { return std::string(KELVIN_TEST_DIR) + "/fixtures/" + f; }

json nz(const json& v) { return v.is_number() && v.get<double>() > 0 ? v : json(nullptr); }
json raw(const json& r, const char* k) {
    return r.contains(k) && !r[k].is_null() ? r[k] : json(nullptr);
}
json str_or_null(const json& r, const char* k) {
    const std::string v = r.contains(k) && r[k].is_string() ? r[k].get<std::string>() : "";
    return v.empty() ? json(nullptr) : json(v);
}
json num_at(const json& r, const char* k) { return r.contains(k) ? nz(r[k]) : json(nullptr); }

// web/src/crossref.js base().
json base(const json& r) {
    json s;
    s["mpn"] = r.at("mpn");
    s["manufacturer"] = str_or_null(r, "manufacturer");  // as the web sends it (ABT #3932)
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
    s["qualification"] = r.value("qualification", "");  // v27 (ABT #2990)
    s["prebiased"] = r.contains("prebiased") && r["prebiased"].is_boolean() ? r["prebiased"]
                                                                           : json(nullptr);
    s["bias_r1"] = num_at(r, "bias_r1");
    s["bias_r2"] = num_at(r, "bias_r2");
    s["bias_r2_open"] = r.value("bias_r2_open", false) == true;
    return s;
}

// web/src/crossref.js XREF resistor spec().
json resistor_spec(const json& r) {
    json s = base(r);
    s["value_si"] = num_at(r, "resistance");
    s["power_rating"] = num_at(r, "power_rating");
    s["tolerance_pct"] = r.contains("tolerance") && r["tolerance"].is_number() &&
                                 r["tolerance"].get<double>() > 0
                             ? json(r["tolerance"].get<double>() * 100)
                             : json(nullptr);
    s["family"] = r.value("family", "");
    s["power_rating_temperature"] = raw(r, "power_rating_temperature");
    s["derating_temperature"] = raw(r, "derating_temperature");
    s["derating_amplitude"] = raw(r, "derating_amplitude");
    s["technology"] = r.value("technology", "");
    s["tcr"] = raw(r, "tcr");
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["current_sense"] = r.value("current_sense", false) == true;
    s["pulse_withstanding"] = r.value("pulse_withstanding", false) == true;
    s["max_voltage_V"] = num_at(r, "max_voltage");
    s["number_of_elements"] = num_at(r, "number_of_elements");
    s["internal_connection"] = str_or_null(r, "internal_connection");
    return s;
}

// web/src/crossref.js XREF capacitor spec().
json capacitor_spec(const json& r) {
    json s = base(r);
    s["value_si"] = num_at(r, "capacitance");
    s["voltage"] = num_at(r, "v_rated");
    s["esr"] = num_at(r, "esr");
    s["ripple_current"] = num_at(r, "ripple_current_rms");
    s["technology"] = r.value("technology", "");
    s["dielectric_code"] = r.value("dielectric_code", "");
    s["family"] = r.value("family", "");
    s["voltage_ac"] = num_at(r, "v_rated_ac");
    s["esr_frequency"] = num_at(r, "esr_frequency");
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["ripple_current_frequency"] = num_at(r, "ripple_current_frequency");
    s["ripple_current_temperature"] = raw(r, "ripple_current_temperature");
    s["safety_class"] = str_or_null(r, "safety_class");
    for (const char* k : {"esr_curve", "impedance_curve", "capacitance_frequency_curve",
                          "esl_curve", "capacitance_bias_curve", "ripple_f_curve",
                          "ripple_t_curve"})
        s[k] = raw(r, k);
    s["esr_from_curve"] = r.value("esr_from_curve", false);
    s["capacitance_min"] = num_at(r, "capacitance_min");
    s["capacitance_max"] = num_at(r, "capacitance_max");
    s["lead_form"] = str_or_null(r, "lead_form");
    s["qualified_spec"] = str_or_null(r, "qualified_spec");
    s["qualified_grade"] = str_or_null(r, "qualified_grade");
    s["qualified_failure_rate"] = raw(r, "qualified_failure_rate");
    s["height_max"] = num_at(r, "height_max");
    s["endurance_h"] = num_at(r, "lifetime_endurance");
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
    return s;
}

// web/src/crossref.js XREF varistor spec().
json varistor_spec(const json& r) {
    json s = base(r);
    s["value_si"] = num_at(r, "varistor_voltage");
    s["clamping_voltage"] = num_at(r, "clamping_voltage");
    s["peak_surge_current"] = num_at(r, "peak_surge_current");
    s["max_continuous_dc_voltage"] = num_at(r, "max_continuous_dc_voltage");
    s["capacitance"] = num_at(r, "capacitance");
    s["max_continuous_ac_voltage"] = num_at(r, "max_continuous_ac_voltage");
    s["energy_absorption"] = num_at(r, "energy_absorption");
    s["surge_waveform"] = r.value("surge_waveform", "");
    s["clamping_current"] = num_at(r, "clamping_current");
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["technology"] = r.value("technology", "");
    return s;
}

template <class Shard>
json rows_by_mpn(const Shard& sh) {
    json m = json::object();
    const json b = kelvin::browse::browse_rows(sh, json{{"limit", 100}});
    for (const auto& r : b.at("rows")) m[r.at("mpn").get<std::string>()] = r;
    return m;
}

const json* cand(const json& result, const std::string& mpn) {
    for (const auto& c : result.at("candidates"))
        if (c.value("mpn", "") == mpn) return &c;
    return nullptr;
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
}  // namespace

// ABT #2990. ROHM SSTA06HZGT116 states part.qualification "Automotive (AEC-Q101)". BjtRow never
// carried it, so the original read as a commercial part and onsemi MMBTA06LT1G (no
// qualification on record) came back a clean recommended drop-in. With it carried, the
// automotive-grade gate engages: the substitute's grade is UNVERIFIED (its record states none,
// which is unknown, never commercial), demoted, with the "confirm AEC-Q" note.
TEST_CASE("ABT #2990: a BJT's qualification is carried, an AEC-Q101 original engages the "
          "automotive-grade gate",
          "[qarlos-2990][crossref][bjt]") {
    const json rows =
        rows_by_mpn(kelvin::build_bjt_shard(fixture("qarlos_2990_bjt_qualification.ndjson")));
    REQUIRE(rows.size() == 2);
    REQUIRE(rows.at("SSTA06HZGT116").value("qualification", "") == "Automotive (AEC-Q101)");
    REQUIRE(rows.at("MMBTA06LT1G").value("qualification", "") == "");

    const json r = kelvin::crossref::cross_reference(
        "bjt", bjt_spec(rows.at("SSTA06HZGT116")),
        json::array({bjt_spec(rows.at("MMBTA06LT1G"))}));
    const json* c = cand(r, "MMBTA06LT1G");
    REQUIRE(c != nullptr);
    INFO(c->dump(1));
    CHECK(verdict_of(*c, "automotive_grade") == "unverified");
    CHECK(has_note(*c, "original is an automotive (AEC-Q) grade part; the substitute's record "
                       "states no qualification"));
    CHECK(c->value("grade", "") != "drop_in");
    CHECK(c->value("status", "") != "recommended");
}

// ABT #2966. YAGEO AC1206FR-07140RL is decoded automotive from its MPN (the AC series). No
// resistor record can state a qualification (RAS part has no such field), and the decode knows
// no Vishay or Panasonic series, yet Vishay CRCW1206140RFKEA and Panasonic ERA8VEB1400V were
// FAILED "substitute is commercial". A grade nothing states is UNVERIFIED, demoted, with the
// "confirm AEC-Q" note, never a FAIL.
TEST_CASE("ABT #2966: a resistor whose grade no record states is unverified on automotive "
          "grade, never commercial",
          "[qarlos-2966][crossref][resistor]") {
    const json rows =
        rows_by_mpn(kelvin::build_resistor_shard(fixture("qarlos_2966_resistor_grade.ndjson")));
    REQUIRE(rows.size() == 3);
    const json orig = resistor_spec(rows.at("AC1206FR-07140RL"));
    const json r = kelvin::crossref::cross_reference(
        "resistor", orig,
        json::array({resistor_spec(rows.at("CRCW1206140RFKEA")),
                     resistor_spec(rows.at("ERA8VEB1400V"))}));
    for (const char* mpn : {"CRCW1206140RFKEA", "ERA8VEB1400V"}) {
        const json* c = cand(r, mpn);
        REQUIRE(c != nullptr);
        INFO(c->dump(1));
        CHECK(verdict_of(*c, "automotive_grade") == "unverified");
        CHECK_FALSE(has_note(*c, "substitute is commercial"));
        CHECK(has_note(*c, "original is an automotive (AEC-Q) grade part; the substitute's "
                           "record states no qualification"));
        CHECK(c->value("status", "") != "recommended");
    }
}

// ABT #2943. Vishay VJ0402D2R1CLBAP states C0G; KEMET CBR04C209A2GAC's record states no
// dielectric code. The dielectric_code row was UNVERIFIED, but the candidate came back
// recommended / drop_in with no word on it. The dielectric is a secondary axis (owner
// 2026-11-09): noted, no demotion, no cap, so the grade is unchanged and the note is new.
TEST_CASE("ABT #2943: a C0G original and a substitute stating no dielectric code: the "
          "unverified dielectric is noted",
          "[qarlos-2943][crossref][capacitor]") {
    const json rows =
        rows_by_mpn(kelvin::build_capacitor_shard(fixture("qarlos_2943_c0g_dielectric.ndjson")));
    REQUIRE(rows.size() == 2);
    REQUIRE(rows.at("VJ0402D2R1CLBAP").value("dielectric_code", "") == "C0G");
    REQUIRE(rows.at("CBR04C209A2GAC").value("dielectric_code", "") == "");
    const json r = kelvin::crossref::cross_reference(
        "capacitor", capacitor_spec(rows.at("VJ0402D2R1CLBAP")),
        json::array({capacitor_spec(rows.at("CBR04C209A2GAC"))}));
    const json* c = cand(r, "CBR04C209A2GAC");
    REQUIRE(c != nullptr);
    INFO(c->dump(1));
    CHECK(verdict_of(*c, "dielectric_code") == "unverified");
    CHECK(has_note(*c, "the original's dielectric is C0G; the substitute's record states no "
                       "dielectric code"));
}

// ABT #2976. TI SN74CBT3257C states its supply range and on-resistance; Analog Devices ADG1234
// states neither, so every electrical row is UNVERIFIED and nothing was weighed. The direction
// still read 'equivalent' (a claim that the substitute is not behind). Drawn on nothing, it is
// 'unknown'; the grade stays capped below drop_in.
TEST_CASE("ABT #2976: an analog substitute whose every stated electrical is unverified has an "
          "unknown direction",
          "[qarlos-2976][crossref][analog]") {
    const json rows = rows_by_mpn(
        kelvin::build_analog_shard(fixture("qarlos_2976_analog_unweighed.ndjson")));
    REQUIRE(rows.size() == 2);
    const json r = kelvin::crossref::cross_reference(
        "analog", analog_spec(rows.at("SN74CBT3257C")),
        json::array({analog_spec(rows.at("ADG1234"))}));
    const json* c = cand(r, "ADG1234");
    REQUIRE(c != nullptr);
    INFO(c->dump(1));
    CHECK(verdict_of(*c, "on_resistance") == "unverified");
    CHECK(has_note(*c, "no electrical parameter could be compared: each one the records state "
                       "is unverified"));
    CHECK(c->value("direction", "") == "unknown");
    CHECK(c->value("grade", "") != "drop_in");
}

// ABT #2965. Vishay BFC237138184 (180 nF) has 3,304 parts in its value window over five target
// makers, and the web read the first 800 in FILE order: all 150 nF WIMA (-16.7 %), while TDK's
// in-tolerance 180 nF B32521C3184 parts never reached the ranker. A browse sorted "near" the
// original's value cuts the window at the parts closest to it (|ln(v / v0)|, ties by lineno).
// The fixture lists the far parts FIRST, as the catalogue file does.
TEST_CASE("ABT #2965: a browse sorted near a value keeps the nearest parts, ties in file order",
          "[qarlos-2965][browse][capacitor]") {
    const auto sh = kelvin::build_capacitor_shard(fixture("qarlos_2965_pool_nearest.ndjson"));
    const json filters = {{"capacitance", {{"min", 1.8e-7 * 0.8}, {"max", 1.8e-7 * 4.0}}}};
    auto mpns = [](const json& b) {
        std::vector<std::string> v;
        for (const auto& r : b.at("rows")) v.push_back(r.at("mpn").get<std::string>());
        return v;
    };
    // The premise: in file order the first three are the 150 nF parts.
    const json by_line = kelvin::browse::browse_rows(
        sh, json{{"filters", filters}, {"sort", {{"field", "lineno"}, {"dir", "asc"}}},
                 {"limit", 3}});
    REQUIRE(by_line.at("total") == 7);
    REQUIRE(mpns(by_line) == std::vector<std::string>{"MKS2C031501A00JA00", "MKS2C031501A00JC00",
                                                      "B32529C0154J000"});

    const json near = kelvin::browse::browse_rows(
        sh, json{{"filters", filters},
                 {"sort", {{"field", "capacitance"}, {"near", 1.8e-7}}},
                 {"limit", 7}});
    CHECK(near.at("total") == 7);
    // 180 nF (distance 0) in file order, then the three 150 nF (ln 1.2 = 0.182) in file order,
    // then 220 nF (ln 1.222 = 0.201), then 470 nF.
    CHECK(mpns(near) == std::vector<std::string>{"B32521C3184K000", "B32521C3184J000",
                                                 "MKS2C031501A00JA00", "MKS2C031501A00JC00",
                                                 "B32529C0154J000", "B32521C3224J000",
                                                 "B32521C3474J000"});
    const json near2 = kelvin::browse::browse_rows(
        sh, json{{"filters", filters},
                 {"sort", {{"field", "capacitance"}, {"near", 1.8e-7}}},
                 {"limit", 2}});
    CHECK(mpns(near2) == std::vector<std::string>{"B32521C3184K000", "B32521C3184J000"});

    // A "near" that is not a positive number, on a non-numeric field, or with a direction is
    // refused, never silently read as another order.
    for (const json& bad :
         {json{{"field", "capacitance"}, {"near", 0}}, json{{"field", "capacitance"}, {"near", -1}},
          json{{"field", "capacitance"}, {"near", "1e-7"}},
          json{{"field", "mpn"}, {"near", 1e-7}},
          json{{"field", "capacitance"}, {"near", 1e-7}, {"dir", "asc"}}})
        CHECK_THROWS_AS(kelvin::browse::browse_rows(sh, json{{"sort", bad}}),
                        kelvin::InvalidOptions);
}

// ABT #2939 (owner 2026-12-05). hFE(min) is a BJT primary rating beside Vceo. Taiwan
// Semiconductor BC846A states hFE >= 110 at 2 mA; onsemi BSS64LT1G states >= 20 at 10 mA (not
// comparable: unverified), BC846BLT1G >= 200 at 2 mA (pass). BSS64LT1G was a recommended
// drop-in ranked above BC846BLT1G. Now it is not 'recommended' and, within the grade, ranks
// after the candidate whose hFE passes.
TEST_CASE("ABT #2939: an unverified hFE is a primary rating: not recommended, ranked below a "
          "passing hFE",
          "[qarlos-2939][crossref][bjt]") {
    const json rows =
        rows_by_mpn(kelvin::build_bjt_shard(fixture("qarlos_2939_bjt_hfe_primary.ndjson")));
    REQUIRE(rows.size() == 3);
    const json r = kelvin::crossref::cross_reference(
        "bjt", bjt_spec(rows.at("BC846A")),
        json::array({bjt_spec(rows.at("BSS64LT1G")), bjt_spec(rows.at("BC846BLT1G"))}));
    const json* bss = cand(r, "BSS64LT1G");
    const json* b = cand(r, "BC846BLT1G");
    REQUIRE(bss != nullptr);
    REQUIRE(b != nullptr);
    INFO(r.dump(1));
    REQUIRE(verdict_of(*bss, "hfe_min") == "unverified");
    REQUIRE(verdict_of(*b, "hfe_min") == "pass");
    CHECK(bss->value("status", "") != "recommended");
    const json& cs = r.at("candidates");
    CHECK(cs[0].value("mpn", "") == "BC846BLT1G");
    CHECK(cs[1].value("mpn", "") == "BSS64LT1G");
}

// ABT #2975 (owner 2026-12-05). YAGEO 821KD10J (10 mm disc) states a 1355 V clamping voltage,
// Littelfuse V07E510P (7 mm) one too, and neither states the test current. The row PASSED, so
// the smaller disc read as clamping like the original. With no current on either side the
// row is UNVERIFIED with a note, and the grade is not capped (note-only).
TEST_CASE("ABT #2975: a varistor clamping voltage with no test current on either side is "
          "unverified, noted, not capped",
          "[qarlos-2975][crossref][varistor]") {
    const json rows = rows_by_mpn(
        kelvin::build_varistor_shard(fixture("qarlos_2975_varistor_clamp_basis.ndjson")));
    REQUIRE(rows.size() == 2);
    const json o = varistor_spec(rows.at("821KD10J"));
    const json s = varistor_spec(rows.at("V07E510P"));
    REQUIRE(o.at("clamping_voltage").is_number());
    REQUIRE(s.at("clamping_voltage").is_number());
    REQUIRE(o.at("clamping_current").is_null());
    REQUIRE(s.at("clamping_current").is_null());
    const json r = kelvin::crossref::cross_reference("varistor", o, json::array({s}));
    const json* c = cand(r, "V07E510P");
    REQUIRE(c != nullptr);
    INFO(c->dump(1));
    CHECK(verdict_of(*c, "clamping_voltage") == "unverified");
    CHECK(verdict_of(*c, "clamping_voltage_basis") == "unverified");
    CHECK(has_note(*c, "clamping voltage stated with no test current on either record"));
}
