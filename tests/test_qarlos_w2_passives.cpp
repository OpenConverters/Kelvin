// Passives (capacitor, resistor) cross-reference fixes from the Qarlos audit, rounds 42-44. Every
// case runs on REAL catalogue records, copied verbatim from the 2026-12-03 refresh public data into
// tests/fixtures/qarlos_<ticket>_*.ndjson: extracted into a shard, written and read back (the shard
// format), browsed with curves (the row the web receives), turned into the ranker spec the way
// web/src/crossref.js builds it, and ranked. Any in-test variant of a record says so.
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

// mpn -> browse row (with curves), from a shard written to disk and read back.
template <class Row, class Read>
std::map<std::string, json> rows_of(const kelvin::Shard<Row>& built, const std::string& fixture,
                                    Read read) {
    const std::string out = tmp_path("kelvin_test_w2_" + fixture + ".kidx");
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
std::map<std::string, json> resistor_rows(const std::string& fixture) {
    return rows_of(kelvin::build_resistor_shard(fixture_path(fixture)), fixture,
                   [](const std::string& p) { return kelvin::read_resistor_shard(p); });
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

// ABT #3424: RMWA0508FT3R24 (0508, terminations along the long sides) against SG73S2AATTD3R24F
// (0805): the same 2.0 x 1.25 mm box, the pads on the other two sides.
TEST_CASE("ABT #3424: a wide-terminal chip against a standard one is a different land pattern",
          "[qarlos][crossref][resistor][w2][qarlos-3424]") {
    const auto rows = resistor_rows("qarlos_3424_resistor_wide_terminal.ndjson");
    const json o = resistor_spec(row(rows, "SG73S2AATTD3R24F"));
    const json s = resistor_spec(row(rows, "RMWA0508FT3R24"));
    for (const auto& [a, b] : {std::pair<json, json>{o, s}, {s, o}}) {
        const json c = rank_one("resistor", a, b);
        INFO(notes_of(c));
        CHECK(c.value("footprint", "") == "different_land_pattern");
        CHECK(verdict_of(c, "footprint") == "fail");
        CHECK(c.value("grade", "") == "major_review");
    }
    // The same wide-terminal code on both sides keeps its land.
    CHECK(rank_one("resistor", s, s).value("footprint", "") == "fits");
}

TEST_CASE("ABT #3424: only a stated standard chip code contradicts a wide-terminal one",
          "[qarlos][crossref][w2][qarlos-3424]") {
    using kelvin::crossref::chip_terminal_sides_differ;
    CHECK(chip_terminal_sides_differ("0805", "0508"));
    CHECK(chip_terminal_sides_differ("0306 (0816 Metric)", "0603 (1608 Metric)"));
    CHECK_FALSE(chip_terminal_sides_differ("0508", "0612"));
    CHECK_FALSE(chip_terminal_sides_differ("0805", "1206"));
    CHECK_FALSE(chip_terminal_sides_differ("", "0508"));
    CHECK_FALSE(chip_terminal_sides_differ("0204", "0402"));  // a MELF code for a resistor
}

// ABT #3354: U2J against SL, two codes the decoders and the rank map give no order.
TEST_CASE("ABT #3354: two dielectric codes of unknown order are noted and claim no direction",
          "[qarlos][crossref][capacitor][w2][qarlos-3354]") {
    const auto rows = capacitor_rows("qarlos_3354_capacitor_dielectric.ndjson");
    const json o = capacitor_spec(row(rows, "C0805C273J8JAC7800"));
    const json s = capacitor_spec(row(rows, "GRM2191X1H273JA01D"));
    const json c = rank_one("capacitor", o, s);
    INFO(notes_of(c));
    REQUIRE(o.at("dielectric_code") == "U2J");
    REQUIRE(s.at("dielectric_code") == "SL");
    CHECK(verdict_of(c, "dielectric_code") == "warn");
    CHECK(has_note(c, "dielectric codes differ"));
    CHECK(c.value("direction", "") == "unknown");
    CHECK(c.value("grade", "") == "minor_review");
    // The note is the differing pair's alone: the original against itself carries none.
    CHECK_FALSE(has_note(rank_one("capacitor", o, o), "dielectric codes differ"));
}

// ABT #3340: the original states no height, the substitute is 35 mm tall.
TEST_CASE("ABT #3340: a substitute's height the original's record cannot confirm is unverified",
          "[qarlos][crossref][capacitor][w2][qarlos-3340]") {
    const auto rows = capacitor_rows("qarlos_3340_capacitor_height.ndjson");
    const json o = capacitor_spec(row(rows, "RARE3471M1HJ25300T"));
    const json s = capacitor_spec(row(rows, "MAL213659471E3"));
    REQUIRE(o.at("height_m").is_null());
    REQUIRE(s.at("height_m").is_number());
    const json c = rank_one("capacitor", o, s);
    INFO(notes_of(c));
    CHECK(verdict_of(c, "height") == "unverified");
    CHECK(c.value("height_fit", "") == "unknown");
    CHECK(has_note(c, "states no height"));
    // A secondary axis: the land keeps its own verdict, and the silence costs no penalty or grade.
    CHECK(c.value("footprint", "") == "fits");
    json s_silent = s;  // in-test variant: the same substitute with its height withheld
    s_silent["height_m"] = nullptr;
    s_silent["height_max"] = nullptr;
    s_silent["case_code"] = "";
    const json silent = rank_one("capacitor", o, s_silent);
    CHECK(verdict_of(silent, "height") == "");
    CHECK(c.at("grade") == silent.at("grade"));
    CHECK(c.at("status") == silent.at("status"));
}

// ABT #3339 / #3406: snap-in cans against a 0.8 mm wire-leaded radial can.
TEST_CASE("ABT #3339 / #3406: a different stated terminal form is a noted WARN",
          "[qarlos][crossref][capacitor][w2][qarlos-3339][qarlos-3406]") {
    const auto rows = capacitor_rows("qarlos_3339_capacitor_terminal_form.ndjson");
    for (const auto& [o, s] : {std::pair<const char*, const char*>{"RARE3471M1HJ25300T", "MAL205659471E3"},
                               {"RARE3331M2RK35300T", "MAL205722331E3"}}) {
        const json os = capacitor_spec(row(rows, o)), ss = capacitor_spec(row(rows, s));
        REQUIRE(os.at("terminal_form") == "leaded");
        REQUIRE(ss.at("terminal_form") == "snap-in");
        const json c = rank_one("capacitor", os, ss);
        INFO(o << " -> " << s << " " << notes_of(c));
        CHECK(verdict_of(c, "terminal_form") == "warn");
        CHECK(has_note(c, "terminal form differs"));
        // No better than minor_review. Since wave 3 (ABT #3648) the first pair's ripple is also a
        // proven shortfall (0.77 A at <= +85 degC vs 1 A), which takes it to major_review; the
        // assertion was changed from == minor_review with Alf's approval (2026-12-19).
        const std::string grade = c.value("grade", "");
        CHECK((grade == "minor_review" || grade == "major_review"));
        // Not stated on one side: unverified and noted.
        json silent = ss;  // in-test variant: the substitute's terminal form withheld
        silent["terminal_form"] = nullptr;
        const json u = rank_one("capacitor", os, silent);
        CHECK(verdict_of(u, "terminal_form") == "unverified");
        CHECK(has_note(u, "does not state its terminal form"));
    }
    // Two wire-leaded radial cans.
    const json same = rank_one("capacitor", capacitor_spec(row(rows, "RARE3471M1HJ25300T")),
                               capacitor_spec(row(rows, "MAL213659471E3")));
    CHECK(verdict_of(same, "terminal_form") == "pass");
    CHECK_FALSE(has_note(same, "terminal form"));
}

// The derivation. The records are the fixture's, each with mechanical.shape rewritten to a pair of
// values the catalogue holds; in-test variants, not catalogue records.
TEST_CASE("ABT #3339 / #3406: the terminal form is read from assembly and shapeType together",
          "[qarlos][extract][capacitor][w2][qarlos-3339][qarlos-3406]") {
    std::ifstream in(fixture_path("qarlos_3339_capacitor_terminal_form.ndjson"));
    std::string line;
    REQUIRE(std::getline(in, line));
    using kelvin::TerminalForm;
    const struct {
        const char *assembly, *shape;
        TerminalForm want;
    } kCases[] = {{"THT", "Radial Cylindrical", TerminalForm::Leaded},
                  {"THT", "Axial", TerminalForm::Leaded},
                  {"THT", "Snap-in Type", TerminalForm::SnapIn},
                  {"Snap-In", "Radial Cylindrical", TerminalForm::SnapIn},
                  {"Screw Type", "Cylindrical", TerminalForm::Screw},
                  {"THT", "Box", TerminalForm::NotStated},
                  {"Chassis Mount", "Cylindrical", TerminalForm::NotStated},
                  {"SMT", "SMD Chip", TerminalForm::NotStated}};
    for (const auto& k : kCases) {
        json rec = json::parse(line);
        json& shape =
            rec["capacitor"]["manufacturerInfo"]["datasheetInfo"]["mechanical"]["shape"];
        shape["assembly"] = k.assembly;
        shape["shapeType"] = k.shape;
        const auto r = kelvin::extract_capacitor(rec);
        INFO(k.assembly << " / " << k.shape);
        REQUIRE(r.has_value());
        CHECK(r->terminal_form == k.want);
    }
    CHECK_THROWS(kelvin::parse_terminal_form("bolt"));
}

// ABT #3392: Samsung CL31E155KOH6PNE (application "Automotive, AEC-Q200") -> KEMET
// C1206C155K3NAC7800, whose record states no application.
TEST_CASE("ABT #3392: a capacitor's stated automotive qualification is held",
          "[qarlos][crossref][capacitor][w2][qarlos-3392]") {
    const auto rows = capacitor_rows("qarlos_3392_capacitor_qualification.ndjson");
    const json o = capacitor_spec(row(rows, "CL31E155KOH6PNE"));
    const json s = capacitor_spec(row(rows, "C1206C155K3NAC7800"));
    REQUIRE(o.at("qualification") == "AEC-Q200");
    REQUIRE(s.at("qualification") == "");
    // Silent: unverified, demoted, noted; the grade is not capped (ABT #2966, #3199).
    const json c = rank_one("capacitor", o, s);
    INFO(notes_of(c));
    CHECK(verdict_of(c, "automotive_grade") == "unverified");
    CHECK(has_note(c, "UNVERIFIED"));
    CHECK(c.value("status", "") == "partial");
    CHECK(c.value("grade", "") == "drop_in");
    // In-test variants: the same substitute stating a grade.
    json general = s, aec = s;
    general["qualification"] = "Non-automotive";
    aec["qualification"] = "AEC-Q200";
    const json f = rank_one("capacitor", o, general);
    CHECK(verdict_of(f, "automotive_grade") == "fail");
    CHECK(f.value("grade", "") == "major_review");
    CHECK(verdict_of(rank_one("capacitor", o, aec), "automotive_grade") == "");
    // An original that states nothing holds nothing.
    CHECK(verdict_of(rank_one("capacitor", s, general), "automotive_grade") == "");
}

// The mapping. The record is the fixture's first, its application / approvals rewritten to values
// the catalogue holds; in-test variants, not catalogue records.
TEST_CASE("ABT #3392: the qualification is mapped from the stated application and approvals",
          "[qarlos][extract][capacitor][w2][qarlos-3392]") {
    std::ifstream in(fixture_path("qarlos_3392_capacitor_qualification.ndjson"));
    std::string line;
    REQUIRE(std::getline(in, line));
    auto qualification = [&](const json& application, const json& approvals) {
        json rec = json::parse(line);
        json& di = rec["capacitor"]["manufacturerInfo"]["datasheetInfo"];
        di.erase("application");
        if (!application.is_null()) di["application"] = application;
        if (!approvals.is_null()) di["part"]["safetyClass"] = {{"approvals", approvals}};
        const auto r = kelvin::extract_capacitor(rec);
        REQUIRE(r.has_value());
        return r->qualification;
    };
    const json none = nullptr;
    CHECK(qualification("AEC-Q200", none) == "AEC-Q200");
    CHECK(qualification("Infotainment, AEC-Q200", none) == "AEC-Q200");
    CHECK(qualification("Auto. (Powertrain/Safety),Auto. (Body/Info) & High Reliability", none) ==
          "Automotive");
    CHECK(qualification("General, Standard", none) == "Non-automotive");
    CHECK(qualification("Mobile Devices", none) == "Non-automotive");
    CHECK(qualification("Normal, Normal", none) == "Non-automotive");
    CHECK(qualification(none, none) == "");
    CHECK(qualification(none, json::array({"AEC-Q200", "ENEC", "UL", "cUL"})) == "AEC-Q200");
    // The truncated approval 127 KEMET records hold names no qualification.
    CHECK(qualification(none, json::array({"ENEC", "UL", "cUL", "CQC", "AEC-"})) == "");
}
