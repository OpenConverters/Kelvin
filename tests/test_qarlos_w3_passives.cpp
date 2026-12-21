// Passives (capacitor) cross-reference fixes from the Qarlos audit, rounds 45-47 (fix wave 3).
// Every case runs on REAL catalogue records, copied verbatim from the live public data (TAS
// 53b1116) into tests/fixtures/qarlos_<ticket>_*.ndjson: extracted into a shard, written and read
// back (the shard format), browsed with curves (the row the web receives), turned into the ranker
// spec the way web/src/crossref.js builds it, and ranked. Any in-test variant of a record says so.
#include <filesystem>
#include <map>
#include <string>

#include <unistd.h>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "Index.hpp"
#include "Views.hpp"

using nlohmann::json;

namespace {
std::string fixture_path(const std::string& f) {
    return std::string(KELVIN_TEST_DIR) + "/fixtures/" + f;
}
std::string tmp_path(const std::string& f) {
    return (std::filesystem::temp_directory_path() /
            (std::to_string(static_cast<long>(::getpid())) + "_" + f))
        .string();
}

json nz(const json& v) { return v.is_number() && v.get<double>() > 0 ? v : json(nullptr); }
json raw(const json& r, const char* k) {
    return r.contains(k) && !r[k].is_null() ? r[k] : json(nullptr);
}
json num_at(const json& r, const char* k) { return r.contains(k) ? nz(r[k]) : json(nullptr); }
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
    s["terminal_form"] = str_or_null(r, "terminal_form");
    s["qualification"] = r.value("qualification", "");
    s["qualified_spec"] = str_or_null(r, "qualified_spec");
    s["qualified_grade"] = str_or_null(r, "qualified_grade");
    s["qualified_failure_rate"] = raw(r, "qualified_failure_rate");
    s["height_max"] = num_at(r, "height_max");
    s["endurance_h"] = num_at(r, "lifetime_endurance");
    s["dissipation_factor"] = num_at(r, "dissipation_factor");
    s["dissipation_factor_frequency"] = num_at(r, "dissipation_factor_frequency");
    s["dissipation_factor_is_maximum"] = r.at("dissipation_factor_is_maximum");
    return s;
}

// mpn -> browse row (with curves), from a capacitor shard written to disk and read back.
std::map<std::string, json> capacitor_rows(const std::string& fixture) {
    const std::string out = tmp_path("kelvin_test_w3_" + fixture + ".kidx");
    kelvin::write_shard(out, kelvin::build_capacitor_shard(fixture_path(fixture)));
    const auto sh = kelvin::read_capacitor_shard(out);
    std::map<std::string, json> m;
    const json b = kelvin::browse::browse_rows(sh, json{{"limit", 200}, {"curves", true}});
    for (const auto& r : b.at("rows")) m[r.at("mpn").get<std::string>()] = r;
    std::filesystem::remove(out);
    return m;
}
const json& row(const std::map<std::string, json>& rows, const std::string& mpn) {
    auto it = rows.find(mpn);
    if (it == rows.end()) throw std::runtime_error("fixture row missing: " + mpn);
    return it->second;
}
const json& only_cand(const json& result, const std::string& mpn) {
    for (const auto& c : result.at("candidates"))
        if (c.value("mpn", "") == mpn) return c;
    throw std::runtime_error("candidate missing: " + mpn);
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
std::string notes_of(const json& c) { return c.contains("notes") ? c["notes"].dump(1) : ""; }
json rank_one(const char* cat, const json& o, const json& s) {
    const json r = kelvin::crossref::cross_reference(cat, o, json::array({s}));
    return only_cand(r, s.at("mpn").get<std::string>());
}
}  // namespace

// ABT #3648 (Qarlos r45-47 seed 42358928): Nichicon LNC2H272MSEHBB states 15.8 A at 120 Hz /
// +85 degC; Vishay MAL250019272E3 states 9.64 A at 100 Hz (one basis with 120 Hz) at no
// temperature, and a maximum operating temperature of +85 degC. Its rating is therefore at or
// below +85 degC, and ripple capability falls as the ambient rises: at most 9.64 A at +85 degC,
// a shortfall the numbers prove. It read "not directly comparable" (unverified).
TEST_CASE("ABT #3648: a ripple shortfall proven by a rating no hotter than the original's fails",
          "[qarlos][crossref][capacitor][w3][qarlos-3648]") {
    const auto rows = capacitor_rows("qarlos_3648_capacitor_ripple_bound.ndjson");
    const json o = capacitor_spec(row(rows, "LNC2H272MSEHBB"));
    const json s = capacitor_spec(row(rows, "MAL250019272E3"));
    // Premise: what the two records state.
    REQUIRE(o.at("ripple_current").get<double>() == 15.8);
    REQUIRE(o.at("ripple_current_temperature").get<double>() == 85.0);
    REQUIRE(s.at("ripple_current").get<double>() == 9.64);
    REQUIRE(s.at("ripple_current_temperature").is_null());
    REQUIRE(s.at("temp_max_C").get<double>() == 85.0);
    const json c = rank_one("capacitor", o, s);
    INFO(notes_of(c));
    CHECK(verdict_of(c, "ripple_current") == "fail");
    CHECK(has_note(c, "carries at most 9.64 A"));
    CHECK_FALSE(has_note(c, "not directly comparable"));
    CHECK(c.value("status", "") != "recommended");
    CHECK(c.value("direction", "") != "upgrade");
    CHECK(c.value("direction", "") != "equivalent");

    // In-test variant (not a catalogue record): the same substitute with a maximum operating
    // temperature of +105 degC. Its rating may then be stated at up to +105 degC, hotter than the
    // original's +85 degC, so nothing is proven: the basis stays unverified, as before.
    json hot = s;
    hot["temp_max_C"] = 105.0;
    const json h = rank_one("capacitor", o, hot);
    INFO(notes_of(h));
    CHECK(verdict_of(h, "ripple_current") == "unverified");
    CHECK(has_note(h, "not directly comparable"));
}

// ABT #3648 (Qarlos r45-47 seed 42987302): Vishay CDR36BX682AMUMAB is MIL BX, 6.8 nF 50 V: BX
// limits the capacitance change under rated DC voltage to +15/-25 %. Murata GCJ188R71H682KA01
// (X7R) states its own DC-bias curve: 6.60 nF at 0 V, 4.71 nF at 50 V (-28.7 %), past that limit.
// It was only noted "confirm the substitute's capacitance at the circuit's DC bias".
TEST_CASE("ABT #3648: a substitute's own DC-bias curve past a BX original's limit warns",
          "[qarlos][crossref][capacitor][w3][qarlos-3648]") {
    const auto rows = capacitor_rows("qarlos_3648_capacitor_bx_bias.ndjson");
    const json o = capacitor_spec(row(rows, "CDR36BX682AMUMAB"));
    const json s = capacitor_spec(row(rows, "GCJ188R71H682KA01"));
    REQUIRE(o.at("dielectric_code") == "BX");
    REQUIRE(o.at("voltage").get<double>() == 50.0);
    REQUIRE(s.at("dielectric_code") == "X7R");
    REQUIRE(s.at("capacitance_bias_curve").is_object());
    const json c = rank_one("capacitor", o, s);
    INFO(notes_of(c));
    CHECK(verdict_of(c, "dc_bias_change") == "warn");
    CHECK(has_note(c, "the substitute's own DC-bias curve changes"));
    CHECK_FALSE(has_note(c, "confirm the substitute's capacitance at the circuit's DC bias"));
    CHECK(c.value("status", "") != "recommended");

    // In-test variant (not a catalogue record): the original rated 10 V. The substitute's curve
    // changes far less than 25 % up to 10 V, which proves nothing for BX's whole temperature
    // range: no row, and the datasheet note as before.
    json low = o;
    low["voltage"] = 10.0;
    const json l = rank_one("capacitor", low, s);
    INFO(notes_of(l));
    CHECK(verdict_of(l, "dc_bias_change") == "");
    CHECK(has_note(l, "confirm the substitute's capacitance at the circuit's DC bias"));
}
