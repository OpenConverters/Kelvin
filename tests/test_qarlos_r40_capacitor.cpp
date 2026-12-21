// Capacitor cross-reference fixes from the Qarlos audit, rounds 40-42 (Kelvin v27 49e5758, TAS
// 5bcf4c5 shards 2026-12-06). Every case runs on REAL catalogue records, copied verbatim from
// the 2026-12-03 refresh public data into tests/fixtures/qarlos_r40_*.ndjson: extracted into a
// shard, written and read back (the shard format), browsed with curves (the row the web
// receives), turned into the ranker spec the way web/src/crossref.js builds it, and ranked.
#include <filesystem>
#include <fstream>
#include <stdexcept>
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
    s["dissipation_factor"] = num_at(r, "dissipation_factor");
    s["dissipation_factor_frequency"] = num_at(r, "dissipation_factor_frequency");
    s["dissipation_factor_is_maximum"] = r.at("dissipation_factor_is_maximum");
    return s;
}

// mpn -> browse row (with curves), from a shard written to disk and read back.
std::map<std::string, json> capacitor_rows(const std::string& fixture) {
    const std::string out = tmp_path("kelvin_test_r40_" + fixture + ".kidx");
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
json rank_pair(const std::map<std::string, json>& rows, const std::string& o,
               const std::string& s) {
    return kelvin::crossref::cross_reference("capacitor", capacitor_spec(row(rows, o)),
                                             json::array({capacitor_spec(row(rows, s))}));
}
}  // namespace

// ABT #3080 / #3097 / #3131: the gross over-voltage note told "a bigger body and higher cost are
// likely" for substitutes whose recorded body is the same size as the original's or smaller.
// The note claims a bigger body only when the records establish one.
TEST_CASE("ABT #3080: the over-voltage note claims no bigger body the records contradict",
          "[qarlos][crossref][capacitor][r40][abt3080]") {
    const auto rows = capacitor_rows("qarlos_r40_capacitor_over_voltage_body.ndjson");
    // 0805Y0160123JCR (0805, 2.0 x 1.25 mm, 16 V) -> GRM2195C1H123JA01D (0805, 2.0 x 1.25 mm,
    // 50 V): ABT #3080. FKP1G021504C00JJ00 (18 x 6 x 12.5 mm, 400 V) -> B32642B1153J000
    // (18 x 6 x 11 mm, 1600 V): ABT #3097. FKP2D001501D00KSC9 -> PFR5151J400J11L4BULK (both
    // 7.2 x 4.5 x 6 mm; 100 V -> 400 V): ABT #3131.
    for (const auto& [o, s] :
         {std::pair<const char*, const char*>{"0805Y0160123JCR", "GRM2195C1H123JA01D"},
          {"FKP1G021504C00JJ00", "B32642B1153J000"},
          {"FKP2D001501D00KSC9", "PFR5151J400J11L4BULK"}}) {
        const json r = rank_pair(rows, o, s);
        const json& c = only_cand(r, s);
        INFO(o << " -> " << s << " " << notes_of(c));
        // Premise: the gross over-rating note fires, and the land is no larger.
        REQUIRE(has_note(c, "far above what the original is rated for"));
        REQUIRE(c.value("footprint", "") == "fits");
        CHECK(verdict_of(c, "height") != "warn");
        CHECK(verdict_of(c, "height") != "fail");
        CHECK_FALSE(has_note(c, "bigger body"));
        CHECK(has_note(c, "higher cost is likely"));
    }
}

// The other side of the same rule: a body the records show to be TALLER keeps the claim. Real
// records from the ABT #2782 fixture: C1210X123F5JAC7800 (1210, 0.78 mm thick, 50 V) ->
// C3225C0G3A123J250AC (1210, 2.5 mm tall, 1000 V).
TEST_CASE("ABT #3080: the over-voltage note keeps the body claim for a body on record as bigger",
          "[qarlos][crossref][capacitor][r40][abt3080]") {
    const auto rows = capacitor_rows("qarlos_2782_capacitor_over_voltage.ndjson");
    const json r = rank_pair(rows, "C1210X123F5JAC7800", "C3225C0G3A123J250AC");
    const json& c = only_cand(r, "C3225C0G3A123J250AC");
    INFO(notes_of(c));
    REQUIRE(has_note(c, "far above what the original is rated for"));
    REQUIRE(c.value("height_fit", "") != "fits");
    CHECK(has_note(c, "the recorded body is bigger than the original's"));
}

// ABT #3216: Taiyo Yuden RAVV5470M4EEH0002U is rated from -40 degC; Vishay MAL214297805E3's
// record states a +105 degC maximum and no minimum. The minimum was compared only when both
// records stated it, so the gap had no row and no note. One side unstated is UNVERIFIED with a
// note naming the original's -40 degC; no demotion, no cap (a secondary axis).
TEST_CASE("ABT #3216: a capacitor minimum operating temperature stated by one record only is "
          "unverified and noted",
          "[qarlos][crossref][capacitor][r40][abt3216]") {
    const auto rows = capacitor_rows("qarlos_r40_capacitor_temp_df.ndjson");
    // Premise: the original states -40 degC, the substitute's record no minimum.
    REQUIRE(row(rows, "RAVV5470M4EEH0002U").value("temp_min_c", json()) == json(-40.0));
    REQUIRE(row(rows, "MAL214297805E3").value("temp_min_c", json()).is_null());
    const json r = rank_pair(rows, "RAVV5470M4EEH0002U", "MAL214297805E3");
    const json& c = only_cand(r, "MAL214297805E3");
    INFO(notes_of(c));
    CHECK(verdict_of(c, "temp_min_C") == "unverified");
    CHECK(has_note(c, "minimum operating temperature of -40 degC; the substitute's record "
                      "states no minimum operating temperature"));
    // Both stated and covered: a pass, no note (KEMET EDH476M063A9MAA, -40 degC).
    const json r2 = rank_pair(rows, "RAVV5470M4EEH0002U", "EDH476M063A9MAA");
    const json& c2 = only_cand(r2, "EDH476M063A9MAA");
    INFO(notes_of(c2));
    CHECK(verdict_of(c2, "temp_min_C") == "pass");
    CHECK_FALSE(has_note(c2, "minimum operating temperature"));
}

// ABT #3217: RAVV5470M4EEH0002U states tan delta 0.10 (no test frequency); KEMET
// EDH476M063A9MAA states 0.18 at 120 Hz. The dissipation factor was not compared at all. An
// original stating no frequency is compared as stated (the ESR basis rule): a higher tan delta
// WARNs with a note naming both values.
TEST_CASE("ABT #3217: a higher capacitor dissipation factor warns and is named",
          "[qarlos][crossref][capacitor][r40][abt3217]") {
    const auto rows = capacitor_rows("qarlos_r40_capacitor_temp_df.ndjson");
    // Premise: the browse row carries both stated figures.
    REQUIRE(row(rows, "RAVV5470M4EEH0002U").value("dissipation_factor", json()) == json(0.1));
    REQUIRE(row(rows, "EDH476M063A9MAA").value("dissipation_factor", json()) == json(0.18));
    REQUIRE(row(rows, "EDH476M063A9MAA").value("dissipation_factor_frequency", json()) ==
            json(120.0));
    const json r = rank_pair(rows, "RAVV5470M4EEH0002U", "EDH476M063A9MAA");
    const json& c = only_cand(r, "EDH476M063A9MAA");
    INFO(notes_of(c));
    CHECK(verdict_of(c, "dissipation_factor") == "warn");
    CHECK(has_note(c, "higher dissipation factor (tan delta): 0.18 at 120 Hz against the "
                      "original's 0.1 at no stated frequency"));
    CHECK(c.value("grade", "") != "drop_in");
    // The substitute's record states no tan delta (MAL214297805E3): UNVERIFIED, noted.
    const json r2 = rank_pair(rows, "RAVV5470M4EEH0002U", "MAL214297805E3");
    const json& c2 = only_cand(r2, "MAL214297805E3");
    INFO(notes_of(c2));
    CHECK(verdict_of(c2, "dissipation_factor") == "unverified");
    CHECK(has_note(c2, "the original states a dissipation factor (tan delta) of 0.1 at no "
                       "stated frequency; the substitute's record states none"));
}

// Alf ruling 193 (2026-12-21): CAS electrical.dissipationFactor is a dimensionWithTolerance; a
// printed limit is stored as `maximum` alone (row flag dissipation_factor_is_maximum), a
// typical value as `nominal`. A maximum is compared with a maximum and a nominal with a
// nominal (lower is better, a higher substitute WARNs); a limit against a typical value cannot
// be concluded: UNVERIFIED, a dissipation_factor_kind row, and a note naming both values and
// kinds. The three ABT #3217 records, their tan delta re-stated in each shape in memory.
namespace {
std::map<std::string, json> df_rows(const std::map<std::string, json>& df) {
    const std::string in = tmp_path("kelvin_test_df193.ndjson");
    {
        std::ifstream f(fixture_path("qarlos_r40_capacitor_temp_df.ndjson"));
        std::ofstream o(in);
        std::string line;
        while (std::getline(f, line)) {
            if (line.empty()) continue;
            json d = json::parse(line);
            json& e = d["capacitor"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
            const std::string mpn = d["capacitor"]["manufacturerInfo"].value("reference", "");
            auto it = df.find(mpn);
            if (it != df.end()) e["dissipationFactor"] = it->second.at("df");
            if (it != df.end() && it->second.contains("f"))
                e["dissipationFactorFrequency"] = it->second.at("f");
            o << d.dump() << "\n";
        }
    }
    const std::string out = tmp_path("kelvin_test_df193.kidx");
    kelvin::write_shard(out, kelvin::build_capacitor_shard(in));
    const auto sh = kelvin::read_capacitor_shard(out);
    std::map<std::string, json> m;
    const json b = kelvin::browse::browse_rows(sh, json{{"limit", 200}, {"curves", true}});
    for (const auto& r : b.at("rows")) m[r.at("mpn").get<std::string>()] = r;
    std::filesystem::remove(out);
    std::filesystem::remove(in);
    return m;
}
const char* kO = "RAVV5470M4EEH0002U";  // no stated frequency: compared as stated
const char* kS = "EDH476M063A9MAA";     // 120 Hz
json dfx(const char* kind, double v) { return json{{"df", json{{kind, v}}}}; }
}  // namespace

TEST_CASE("ruling 193: a dissipation factor compares maximum with maximum, nominal with nominal",
          "[crossref][capacitor][df193]") {
    SECTION("max vs max: a higher substitute warns") {
        const auto rows = df_rows({{kO, dfx("maximum", 0.1)}, {kS, dfx("maximum", 0.18)}});
        REQUIRE(row(rows, kO).at("dissipation_factor_is_maximum") == json(true));
        REQUIRE(row(rows, kS).at("dissipation_factor_is_maximum") == json(true));
        const json r1 = rank_pair(rows, kO, kS);
        const json& c = only_cand(r1, kS);
        INFO(notes_of(c));
        CHECK(verdict_of(c, "dissipation_factor") == "warn");
        CHECK(verdict_of(c, "dissipation_factor_kind") == "");
        CHECK(has_note(c, "higher dissipation factor (tan delta): 0.18 at 120 Hz"));
        CHECK_FALSE(has_note(c, "not comparable"));
    }
    SECTION("max vs max: a lower substitute passes") {
        const auto rows = df_rows({{kO, dfx("maximum", 0.2)}, {kS, dfx("maximum", 0.18)}});
        const json r2 = rank_pair(rows, kO, kS);
        const json& c = only_cand(r2, kS);
        INFO(notes_of(c));
        CHECK(verdict_of(c, "dissipation_factor") == "pass");
        CHECK(verdict_of(c, "dissipation_factor_kind") == "");
    }
    SECTION("nominal vs nominal: compared as before") {
        const auto rows = df_rows({{kO, dfx("nominal", 0.1)}, {kS, dfx("nominal", 0.18)}});
        REQUIRE(row(rows, kO).at("dissipation_factor_is_maximum") == json(false));
        REQUIRE(row(rows, kS).at("dissipation_factor_is_maximum") == json(false));
        const json r3 = rank_pair(rows, kO, kS);
        const json& c = only_cand(r3, kS);
        INFO(notes_of(c));
        CHECK(verdict_of(c, "dissipation_factor") == "warn");
        CHECK(verdict_of(c, "dissipation_factor_kind") == "");
        CHECK(has_note(c, "higher dissipation factor (tan delta): 0.18 at 120 Hz"));
        const auto rows2 = df_rows({{kO, dfx("nominal", 0.2)}, {kS, dfx("nominal", 0.18)}});
        const json rr2 = rank_pair(rows2, kO, kS);
        CHECK(verdict_of(only_cand(rr2, kS), "dissipation_factor") == "pass");
    }
    SECTION("max vs nominal: unverified, kind row, both values and kinds named") {
        // A substitute LOWER than the original's limit: still not a pass, the kinds differ.
        const auto rows = df_rows({{kO, dfx("maximum", 0.2)}, {kS, dfx("nominal", 0.18)}});
        const json r4 = rank_pair(rows, kO, kS);
        const json& c = only_cand(r4, kS);
        INFO(notes_of(c));
        CHECK(verdict_of(c, "dissipation_factor") == "unverified");
        CHECK(verdict_of(c, "dissipation_factor_kind") == "unverified");
        CHECK(has_note(c, "the original's 0.2 is a printed maximum, the substitute's 0.18 is a "
                          "typical (nominal) value"));
        CHECK_FALSE(has_note(c, "higher dissipation factor"));
        CHECK_FALSE(has_note(c, "the substitute's record states none — confirm its loss"));
    }
    SECTION("nominal vs max: unverified, kind row, both values and kinds named") {
        const auto rows = df_rows({{kO, dfx("nominal", 0.1)}, {kS, dfx("maximum", 0.18)}});
        const json r5 = rank_pair(rows, kO, kS);
        const json& c = only_cand(r5, kS);
        INFO(notes_of(c));
        CHECK(verdict_of(c, "dissipation_factor") == "unverified");
        CHECK(verdict_of(c, "dissipation_factor_kind") == "unverified");
        CHECK(has_note(c, "the original's 0.1 is a typical (nominal) value, the substitute's "
                          "0.18 is a printed maximum"));
        CHECK_FALSE(has_note(c, "higher dissipation factor"));
    }
    SECTION("one side missing: unverified as before, no kind row") {
        const auto rows = df_rows({{kO, dfx("maximum", 0.1)}});
        REQUIRE(row(rows, "MAL214297805E3").value("dissipation_factor", json()).is_null());
        const json r6 = rank_pair(rows, kO, "MAL214297805E3");
        const json& c = only_cand(r6, "MAL214297805E3");
        INFO(notes_of(c));
        CHECK(verdict_of(c, "dissipation_factor") == "unverified");
        CHECK(verdict_of(c, "dissipation_factor_kind") == "");
        CHECK(has_note(c, "the original states a dissipation factor (tan delta) of 0.1 at no "
                          "stated frequency; the substitute's record states none"));
    }
    SECTION("the frequency basis rule still applies to two maxima") {
        json o = dfx("maximum", 0.1);
        o["f"] = 1000.0;
        const auto rows = df_rows({{kO, o}, {kS, dfx("maximum", 0.18)}});
        const json r7 = rank_pair(rows, kO, kS);
        const json& c = only_cand(r7, kS);
        INFO(notes_of(c));
        CHECK(verdict_of(c, "dissipation_factor") == "unverified");
        CHECK(verdict_of(c, "dissipation_factor_kind") == "");
        CHECK(has_note(c, "dissipation factor (tan delta) quoted on different bases"));
    }
    SECTION("a stated dissipation factor without its kind throws") {
        const auto rows = df_rows({{kO, dfx("maximum", 0.1)}, {kS, dfx("maximum", 0.18)}});
        json o = capacitor_spec(row(rows, kO));
        o.erase("dissipation_factor_is_maximum");
        CHECK_THROWS_AS(kelvin::crossref::cross_reference(
                            "capacitor", o, json::array({capacitor_spec(row(rows, kS))})),
                        std::invalid_argument);
    }
}
