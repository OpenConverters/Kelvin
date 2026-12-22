// Wave 5 (Qarlos r49) fixes, agent w5a: capacitor part.qualification (ABT #3760), the
// capacitor ripple-current cap when the original states none (ABT #3890) and the crystal
// load-capacitance row (ABT #3764). Every case runs on REAL catalogue records copied verbatim from
// TAS main bb10d5a into tests/fixtures/qarlos_<ticket>_*.ndjson, extracted into a shard, written
// and read back, browsed with curves and turned into the ranker spec the way web/src/crossref.js
// builds it (helpers as in test_qarlos_w2_passives.cpp). Any in-test variant says so.
#include <filesystem>
#include <fstream>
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

// mpn -> browse row (with curves), from a shard written to disk and read back.
template <class Row, class Read>
std::map<std::string, json> rows_of(const kelvin::Shard<Row>& built, const std::string& fixture,
                                    Read read) {
    const std::string out = tmp_path("kelvin_test_w5a_" + fixture + ".kidx");
    kelvin::write_shard(out, built);
    const auto sh = read(out);
    std::map<std::string, json> m;
    const json b = kelvin::browse::browse_rows(sh, json{{"limit", 200}, {"curves", true}});
    for (const auto& r : b.at("rows")) m[r.at("mpn").get<std::string>()] = r;
    std::filesystem::remove(out);
    return m;
}
std::map<std::string, json> capacitor_rows(const std::string& fixture) {
    return rows_of(kelvin::build_capacitor_shard(fixture_path(fixture)), fixture,
                   [](const std::string& p) { return kelvin::read_capacitor_shard(p); });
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
std::map<std::string, json> timing_rows(const std::string& fixture) {
    return rows_of(kelvin::build_timing_shard(fixture_path(fixture)), fixture,
                   [](const std::string& p) { return kelvin::read_timing_shard(p); });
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

// ABT #3760: Knowles Syfer 0603J0500100GAR states part.qualification "Automotive (AEC-Q200)";
// Murata GQM1875C2E100GB12 states no qualification at all. Before the fix the original's row
// carried "" and the pair ranked with no automotive word.
TEST_CASE("ABT #3760: a capacitor's part.qualification names its AEC-Q200 grade",
          "[qarlos][crossref][capacitor][w5][qarlos-3760]") {
    const auto rows = capacitor_rows("qarlos_3760_capacitor_part_qualification.ndjson");
    const json o = capacitor_spec(row(rows, "0603J0500100GAR"));
    const json s = capacitor_spec(row(rows, "GQM1875C2E100GB12"));
    CHECK(o.at("qualification") == "AEC-Q200");
    CHECK(s.at("qualification") == "");
    // Panasonic EEUFC2A101: "Automotive (AEC-Q200 compliant)" also names AEC-Q200.
    CHECK(capacitor_spec(row(rows, "EEUFC2A101")).at("qualification") == "AEC-Q200");
    const json c = rank_one("capacitor", o, s);
    INFO(notes_of(c));
    CHECK(verdict_of(c, "automotive_grade") == "unverified");
    CHECK(has_note(c, "AEC-Q"));
    CHECK(c.value("status", "") != "recommended");
}

// The mapping of part.qualification alone; the record is the fixture's Knowles Syfer one, its
// part.qualification rewritten (in-test variants, not catalogue records).
TEST_CASE("ABT #3760: part.qualification maps to the fixed capacitor qualification values",
          "[qarlos][extract][capacitor][w5][qarlos-3760]") {
    std::ifstream in(fixture_path("qarlos_3760_capacitor_part_qualification.ndjson"));
    std::string line, syfer;
    while (std::getline(in, line))
        if (line.find("\"0603J0500100GAR\"") != std::string::npos) syfer = line;
    REQUIRE(!syfer.empty());
    auto qualification = [&](const json& q) {
        json rec = json::parse(syfer);
        json& part = rec["capacitor"]["manufacturerInfo"]["datasheetInfo"]["part"];
        part.erase("qualification");
        if (!q.is_null()) part["qualification"] = q;
        const auto r = kelvin::extract_capacitor(rec);
        REQUIRE(r.has_value());
        return r->qualification;
    };
    CHECK(qualification("Automotive (AEC-Q200)") == "AEC-Q200");
    CHECK(qualification("Automotive (AEC-Q200 compliant)") == "AEC-Q200");
    CHECK(qualification("Automotive") == "Automotive");
    CHECK(qualification(nullptr) == "");
    // Wording the mapping does not know states no grade (never read as commercial).
    CHECK(qualification("Industrial") == "");
}

// ABT #3890 (Qarlos r49 #68): the film MKP385e53363JPM4T0 states no ripple current. KEMET
// R76PW433050H3J states 12.42 A; R71PN433050H6K states none. Y2 capped only R76PW, so the part
// with more data ranked lower. Decision 2026-12-22: one technology table
// (both_unknown_cap_applies) decides the cap for both kinds of candidate, all or none.
TEST_CASE("ABT #3890: a capacitor original without ripple current caps every candidate or none",
          "[qarlos][crossref][capacitor][w5][qarlos-3890]") {
    const auto rows = capacitor_rows("qarlos_3890_capacitor_ripple_original_unstated.ndjson");
    const json o = capacitor_spec(row(rows, "MKP385e53363JPM4T0"));
    const json stating = capacitor_spec(row(rows, "R76PW433050H3J"));
    const json silent = capacitor_spec(row(rows, "R71PN433050H6K"));
    REQUIRE(o.at("ripple_current").is_null());
    REQUIRE(stating.at("ripple_current").is_number());
    REQUIRE(silent.at("ripple_current").is_null());
    const std::string kCap = "requirement there — capped below drop_in";
    // Film: the same substitute, with and without its ripple current, gets the same grade; the
    // one that states it carries the note, without the cap.
    json muted = stating;
    muted["ripple_current"] = nullptr;
    const json cs = rank_one("capacitor", o, stating);
    const json cm = rank_one("capacitor", o, muted);
    INFO(notes_of(cs) << "\n" << notes_of(cm));
    CHECK(has_note(cs, "the original's record states no RMS ripple current"));
    CHECK_FALSE(has_note(cs, kCap));
    CHECK_FALSE(has_note(rank_one("capacitor", o, silent), "states no RMS ripple current"));
    CHECK(cs.value("grade", "") == cm.value("grade", "?"));
    CHECK(cs.value("status", "") == cm.value("status", "?"));
    // Aluminium electrolytic (in-test variant of the same records): ripple current is a rating
    // of the technology, so both are capped.
    json oe = o, se = stating;
    oe["technology"] = se["technology"] = "aluminum-electrolytic-wet";
    json me = se;
    me["ripple_current"] = nullptr;
    const json ces = rank_one("capacitor", oe, se);
    const json cem = rank_one("capacitor", oe, me);
    INFO(notes_of(ces) << "\n" << notes_of(cem));
    CHECK(has_note(ces, kCap));
    CHECK(has_note(cem, "neither record states"));
    CHECK(ces.value("grade", "") != "drop_in");
    CHECK(cem.value("grade", "") != "drop_in");
}

// ABT #3764 (Qarlos r49 #77): TZ2805D -> Abracon ABM10A-50.000MHz-10-D2Y-T3, two crystals
// specified at different load capacitances. The table's load_capacitance_pF row FAILed and the
// crystal gate pushed a second "load_capacitance" FAIL row: exactly one CL row now.
TEST_CASE("ABT #3764: a crystal load-capacitance mismatch puts exactly one CL row in params",
          "[qarlos][crossref][timing][w5][qarlos-3764]") {
    const auto rows = timing_rows("qarlos_3764_timing_crystal_cl_row.ndjson");
    const json o = timing_spec(row(rows, "TZ2805D"));
    const json s = timing_spec(row(rows, "ABM10A-50.000MHz-10-D2Y-T3"));
    REQUIRE(o.at("load_capacitance").is_number());
    REQUIRE(s.at("load_capacitance").is_number());
    const json r = kelvin::crossref::cross_reference("timeBase", o, json::array({s}));
    const json* c = nullptr;
    for (const auto& x : r.at("candidates"))
        if (x.value("mpn", "") == "ABM10A-50.000MHz-10-D2Y-T3") c = &x;
    if (!c && r.contains("rejected"))
        for (const auto& x : r.at("rejected"))
            if (x.value("mpn", "") == "ABM10A-50.000MHz-10-D2Y-T3") c = &x;
    REQUIRE(c != nullptr);
    INFO(c->dump(1));
    int cl_rows = 0;
    for (const auto& p : c->at("params")) {
        const std::string n = p.value("name", "");
        if (n.find("load_capacitance") != std::string::npos) {
            ++cl_rows;
            CHECK(n == "load_capacitance_pF");
            CHECK(p.value("verdict", "") == "fail");
        }
    }
    CHECK(cl_rows == 1);
    CHECK(c->value("grade", "") == "no_substitute");
    // A spec stating CL only in farads (no table row; an in-test variant) still gets the one row.
    json of = o, sf = s;
    of.erase("load_capacitance_pF");
    sf.erase("load_capacitance_pF");
    const json rf = kelvin::crossref::cross_reference("timeBase", of, json::array({sf}));
    const json* cf = nullptr;
    for (const char* k : {"candidates", "rejected"})
        if (rf.contains(k))
            for (const auto& x : rf.at(k))
                if (x.value("mpn", "") == "ABM10A-50.000MHz-10-D2Y-T3") cf = &x;
    REQUIRE(cf != nullptr);
    CHECK(verdict_of(*cf, "load_capacitance_pF") == "fail");
    CHECK(verdict_of(*cf, "load_capacitance") == "");
}
