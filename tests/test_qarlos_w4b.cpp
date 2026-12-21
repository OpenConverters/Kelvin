// Qarlos r48 decisions (2026-12-21): ABT #3737 (resistor maximum overload voltage) and ABT #3738
// (an unknown TVS polarity ranks below a verified match). Every case runs on REAL catalogue
// records copied verbatim from TAS main into tests/fixtures/qarlos_373x_*.ndjson: extracted into
// a shard, written and read back, browsed with curves (the row the web receives), turned into
// the ranker spec the way web/src/crossref.js builds it, and ranked.
#include <cmath>
#include <filesystem>
#include <map>
#include <string>

#include <unistd.h>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "Index.hpp"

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
    s["max_overload_voltage_V"] = num_at(r, "max_overload_voltage");  // ABT #3737
    s["number_of_elements"] = num_at(r, "number_of_elements");
    s["internal_connection"] = str_or_null(r, "internal_connection");
    return s;
}
// web/src/crossref.js XREF diode spec().
json diode_spec(const json& r) {
    json s = base(r);
    s["vrrm"] = num_at(r, "vrrm_rated");
    s["if_avg"] = num_at(r, "if_avg_rated");
    s["vf"] = num_at(r, "vf_typ");
    s["power_dissipation"] = num_at(r, "power_dissipation");
    s["qrr"] = raw(r, "qrr");
    s["trr"] = raw(r, "trr");
    s["technology"] = r.value("technology", "");
    s["die_configuration"] = str_or_null(r, "die_configuration");
    s["internal_connection"] = str_or_null(r, "internal_connection");
    s["number_of_elements"] = num_at(r, "number_of_elements");
    s["vz_min_V"] = num_at(r, "vz_min");
    s["vz_max_V"] = num_at(r, "vz_max");
    s["vz_tolerance_pct"] = r.contains("vz_tolerance") && r["vz_tolerance"].is_number()
                                ? json(r["vz_tolerance"].get<double>() * 100)
                                : json(nullptr);
    for (const char* k : {"clamping_voltage", "clamping_current", "peak_pulse_power",
                          "peak_pulse_current", "junction_capacitance"})
        s[k] = num_at(r, k);
    s["junction_capacitance_vr"] = raw(r, "junction_capacitance_vr");
    s["vf_test_current"] = num_at(r, "vf_test_current");
    for (const char* k : {"vf_curve", "ir_curve", "cj_curve"}) s[k] = raw(r, k);
    for (const char* k : {"clamping_waveform", "peak_pulse_power_waveform",
                          "peak_pulse_current_waveform"})
        s[k] = r.value(k, "");
    s["tvs_polarity"] = str_or_null(r, "tvs_polarity");
    s["vz_test_current"] = num_at(r, "vz_test_current");
    s["surge_current"] = num_at(r, "surge_current");
    s["tj_max"] = raw(r, "tj_max");
    s["qualification"] = r.value("qualification", "");
    return s;
}

// mpn -> browse row (with curves), from a shard written to disk and read back.
template <class Build, class Read>
std::map<std::string, json> rows_of(const std::string& fixture, Build build, Read read) {
    const std::string out = tmp_path("kelvin_test_w4b_" + fixture + ".kidx");
    kelvin::write_shard(out, build(fixture_path(fixture)));
    const auto sh = read(out);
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
std::map<std::string, json> resistor_rows(const std::string& f) {
    return rows_of(f, [](const std::string& p) { return kelvin::build_resistor_shard(p); },
                   [](const std::string& p) { return kelvin::read_resistor_shard(p); });
}
std::map<std::string, json> diode_rows(const std::string& f) {
    return rows_of(f, [](const std::string& p) { return kelvin::build_diode_shard(p); },
                   [](const std::string& p) { return kelvin::read_diode_shard(p); });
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
}  // namespace

// ABT #3737 (Qarlos r48 #63; decision 2026-12-21): the maximum overload voltage
// (RAS electrical.maxOverloadVoltage) is read and compared as stated, beside the working-voltage
// rule of ABT #2807, which stays. SEI Stackpole RMCA1206FT10K0-UP states 500 V / 1000 V overload;
// RMCP1206FT1002 states 200 V / 400 V; RMCP1206FT10K0-UP and RMCP1206FT10K0 state no overload
// voltage; RMCA1206FT10K0 states 200 V / 400 V.
TEST_CASE("ABT #3737: a resistor's maximum overload voltage is read and compared",
          "[qarlos][crossref][resistor][abt3737]") {
    const auto rows = resistor_rows("qarlos_3737_resistor_overload_voltage.ndjson");
    SECTION("the row carries the stated overload voltage; unstated stays null") {
        CHECK(row(rows, "RMCA1206FT10K0-UP").at("max_overload_voltage") == 1000.0);
        CHECK(row(rows, "RMCP1206FT1002").at("max_overload_voltage") == 400.0);
        CHECK(raw(row(rows, "RMCP1206FT10K0-UP"), "max_overload_voltage").is_null());
    }
    SECTION("a lower stated overload voltage FAILs and is named; the working-voltage row stays") {
        const json r = kelvin::crossref::cross_reference(
            "resistor", resistor_spec(row(rows, "RMCA1206FT10K0-UP")),
            json::array({resistor_spec(row(rows, "RMCP1206FT1002"))}));
        const json& c = only_cand(r, "RMCP1206FT1002");
        INFO(notes_of(c));
        CHECK(verdict_of(c, "max_overload_voltage_V") == "fail");
        CHECK_FALSE(verdict_of(c, "max_voltage_V").empty());
        CHECK(has_note(c, "lower maximum overload voltage"));
    }
    SECTION("the original states it, the substitute does not: UNVERIFIED with a note") {
        const json r = kelvin::crossref::cross_reference(
            "resistor", resistor_spec(row(rows, "RMCA1206FT10K0-UP")),
            json::array({resistor_spec(row(rows, "RMCP1206FT10K0-UP"))}));
        const json& c = only_cand(r, "RMCP1206FT10K0-UP");
        INFO(notes_of(c));
        CHECK(verdict_of(c, "max_overload_voltage_V") == "unverified");
        CHECK(has_note(c, "the original's maximum overload voltage is"));
    }
    SECTION("the substitute states it, the original does not: UNVERIFIED with a note") {
        const json r = kelvin::crossref::cross_reference(
            "resistor", resistor_spec(row(rows, "RMCP1206FT10K0")),
            json::array({resistor_spec(row(rows, "RMCP1206FT1002"))}));
        const json& c = only_cand(r, "RMCP1206FT1002");
        INFO(notes_of(c));
        CHECK(verdict_of(c, "max_overload_voltage_V") == "unverified");
        CHECK(has_note(c, "the substitute's maximum overload voltage is"));
    }
    SECTION("equal stated overload voltages pass; neither stated gives no row") {
        const json r = kelvin::crossref::cross_reference(
            "resistor", resistor_spec(row(rows, "RMCA1206FT10K0")),
            json::array({resistor_spec(row(rows, "RMCP1206FT1002"))}));
        CHECK(verdict_of(only_cand(r, "RMCP1206FT1002"), "max_overload_voltage_V") == "pass");
        const json r2 = kelvin::crossref::cross_reference(
            "resistor", resistor_spec(row(rows, "RMCP1206FT10K0")),
            json::array({resistor_spec(row(rows, "RMCP1206FT10K0-UP"))}));
        CHECK(verdict_of(only_cand(r2, "RMCP1206FT10K0-UP"), "max_overload_voltage_V").empty());
    }
}

// ABT #3738 (Qarlos r48 #93; decision 2026-12-21): Bourns P4SMA30CA is bidirectional (stated).
// Vishay P4SMA30CA-M3/5A is a verified bidirectional match with Ipp 9.7 A against 9.9 A (a 2 %
// WARN); Vishay SMA5J26A-M3/5A states no polarity and sits in no decoded series. The unknown
// polarity cost nothing and SMA5J26A-M3/5A ranked first. Now it is unverified on a primary
// identity axis: below the verified match, demoted, never drop_in.
TEST_CASE("ABT #3738: an unknown TVS polarity ranks below a verified bidirectional match",
          "[qarlos][crossref][diode][tvs][abt3738]") {
    const auto rows = diode_rows("qarlos_3738_tvs_polarity_unknown.ndjson");
    const json o = diode_spec(row(rows, "P4SMA30CA"));
    REQUIRE(o.at("tvs_polarity") == "bidirectional");
    REQUIRE(diode_spec(row(rows, "SMA5J26A-M3/5A")).at("tvs_polarity").is_null());
    const json r = kelvin::crossref::cross_reference(
        "diode", o,
        json::array({diode_spec(row(rows, "SMA5J26A-M3/5A")),
                     diode_spec(row(rows, "P4SMA30CA-M3/5A"))}));
    const json& unknown = only_cand(r, "SMA5J26A-M3/5A");
    const json& verified = only_cand(r, "P4SMA30CA-M3/5A");
    INFO(r.dump(1));
    CHECK(verdict_of(verified, "polarity") == "pass");
    CHECK(verdict_of(unknown, "polarity") == "unverified");
    CHECK(has_note(unknown, "the substitute's polarity cannot be read"));
    CHECK(unknown.value("grade", "") != "drop_in");
    CHECK(unknown.value("status", "") != "recommended");
    CHECK(unknown.value("penalty", 0.0) > verified.value("penalty", 0.0));
    REQUIRE(r.at("candidates").size() == 2);
    CHECK(r.at("candidates")[0].value("mpn", "") == "P4SMA30CA-M3/5A");
}
