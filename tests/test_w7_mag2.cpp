// Magnetic cross-reference rules decided by Alf on 2026-12-25.
//
// #4135: the original states a rated current and the substitute states neither a rated nor a
// saturation current: at most major_review.
//
// Every record in fixtures/w7_mag2_magnetic.ndjson is copied verbatim from TAS (origin/main
// 179d9a8) data/magnetics.ndjson, extracted into a shard, browsed with its curves (the row the
// web receives), turned into the ranker spec the way web/src/crossref.js builds it, and ranked.
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "Index.hpp"
#include "Views.hpp"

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

// web/src/crossref.js magneticCurves().
void magnetic_curves(const json& r, json& s) {
    for (const char* k : {"impedance_curve", "resistance_curve", "reactance_curve",
                          "dm_impedance_curve", "cm_insertion_loss_curve",
                          "dm_insertion_loss_curve"})
        s[k] = raw(r, k);
    s["impedance_spot"] = num_at(r, "impedance_spot");
    s["impedance_spot_freq"] = num_at(r, "impedance_spot_freq");
}

// web/src/crossref.js XREF magnetic spec().
json magnetic_spec(const json& r) {
    json s = base(r);
    s["value_si"] = num_at(r, "inductance");
    s["saturation_current"] = num_at(r, "saturation_current");
    s["device_type"] = r.value("device_type", "");
    s["saturation_points"] = r.contains("saturation_points") && r["saturation_points"].is_array() &&
                                     !r["saturation_points"].empty()
                                 ? r["saturation_points"]
                                 : json(nullptr);
    s["rated_current"] = num_at(r, "rated_current");
    s["dcr"] = num_at(r, "dcr");
    s["dcr_maximum"] = num_at(r, "dcr_maximum");  // v34 (ABT #2779)
    s["dcr_typical"] = num_at(r, "dcr_typical");
    s["srf"] = num_at(r, "srf");
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["tolerance_minus_pct"] = raw(r, "inductance_tol_minus_pct");
    s["tolerance_plus_pct"] = raw(r, "inductance_tol_plus_pct");
    s["bias_curve"] = r.contains("bias_curve") && r["bias_curve"].is_object() &&
                              r["bias_curve"].contains("current")
                          ? r["bias_curve"]
                          : json(nullptr);
    s["saturation_from_curve"] = r.value("saturation_from_curve", false) == true;
    s["inductance_curves"] = raw(r, "inductance_curves");
    s["rated_current_points"] = raw(r, "rated_current_points");
    s["shielded"] = str_or_null(r, "shielded");
    s["automotive"] = str_or_null(r, "automotive");
    s["application"] = raw(r, "application");
    s["turns_ratios"] = raw(r, "turns_ratios");
    s["turns_ratio_configs"] = raw(r, "turns_ratio_configs");
    magnetic_curves(r, s);
    return s;
}

template <class Shard>
json rows_by_mpn(const Shard& sh) {
    json m = json::object();
    const json page = kelvin::browse::browse_rows(sh, json{{"limit", 100}, {"curves", true}});
    for (const auto& r : page.at("rows"))
        m[r.at("mpn").template get<std::string>()] = r;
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

json rank_specs(const json& o, const json& s) {
    const json r = kelvin::crossref::cross_reference("magnetic", o, json::array({s}));
    const json* c = cand(r, s.at("mpn").get<std::string>());
    REQUIRE(c != nullptr);
    return *c;
}
json rank_pair(const json& rows, const char* orig, const char* sub) {
    return rank_specs(magnetic_spec(rows.at(orig)), magnetic_spec(rows.at(sub)));
}

json load_rows() {
    return rows_by_mpn(kelvin::build_magnetic_shard(fixture("w7_mag2_magnetic.ndjson")));
}
}  // namespace

// ── ABT #4135 ────────────────────────────────────────────────────────────────

// Before: the four chips were minor_review, above SPM12565VT-3R3M-D.
TEST_CASE("ABT #4135: a substitute stating no current at all is at most major_review",
          "[w7-mag2][abt4135][crossref][magnetic]") {
    const json rows = load_rows();
    const json orig = magnetic_spec(rows.at("IHDM1008BCEV3R3M30"));
    REQUIRE(orig.at("rated_current") == 70.0);
    REQUIRE(orig.at("saturation_current").is_null());
    for (const char* mpn : {"NLFV32T-3R3M-EFT", "LQH32DZ3R3M23L", "LQH44NN3R3M03L",
                            "LQH66SN3R3M03L"}) {
        const json sub = magnetic_spec(rows.at(mpn));
        REQUIRE(sub.at("rated_current").is_null());
        REQUIRE(sub.at("saturation_current").is_null());
        REQUIRE(sub.at("saturation_points").is_null());
        const json c = rank_specs(orig, sub);
        INFO(c.dump(1));
        CHECK(c.at("grade") == "major_review");
        CHECK(c.at("status") == "partial");
        CHECK(verdict_of(c, "rated_current") == "unverified");  // absent, not a regression
        CHECK(has_note(c, "neither a rated nor a saturation current"));
    }
    // The part that states its (too low) Isat is no longer a grade behind them.
    const json spm = rank_pair(rows, "IHDM1008BCEV3R3M30", "SPM12565VT-3R3M-D");
    INFO(spm.dump(1));
    CHECK(spm.at("grade") == "major_review");
    CHECK_FALSE(has_note(spm, "neither a rated nor a saturation current"));
}

TEST_CASE("ABT #4135: either current on the substitute, or none on the original, lifts the cap",
          "[w7-mag2][abt4135][crossref][magnetic]") {
    const json rows = load_rows();
    const json orig = magnetic_spec(rows.at("IHDM1008BCEV3R3M30"));
    const json sub = magnetic_spec(rows.at("NLFV32T-3R3M-EFT"));
    json rated = sub, isat = sub, unrated = orig;
    rated["rated_current"] = 70.0;
    isat["saturation_current"] = 80.0;
    unrated["rated_current"] = nullptr;
    for (const json& c : {rank_specs(orig, rated), rank_specs(orig, isat),
                          rank_specs(unrated, sub)}) {
        INFO(c.dump(1));
        CHECK(c.at("grade") == "minor_review");
        CHECK_FALSE(has_note(c, "neither a rated nor a saturation current"));
    }
}

// Alf 2026-12-25: the capped part "then can't outrank a part with a known shortfall just because
// its data is missing". Before: all five are major_review in one tier (unverified: the original
// states no Isat, so the failed one does not count) and the chips' lower penalty listed them first.
TEST_CASE("ABT #4135: inside major_review a part with no current data ranks after one stating it",
          "[w7-mag2][abt4135][crossref][magnetic]") {
    const json rows = load_rows();
    const json orig = magnetic_spec(rows.at("IHDM1008BCEV3R3M30"));
    const std::vector<std::string> chips = {"NLFV32T-3R3M-EFT", "LQH32DZ3R3M23L",
                                            "LQH44NN3R3M03L", "LQH66SN3R3M03L"};
    json pool = json::array();
    for (const auto& mpn : chips) pool.push_back(magnetic_spec(rows.at(mpn)));
    pool.push_back(magnetic_spec(rows.at("SPM12565VT-3R3M-D")));
    const json ranked = kelvin::crossref::cross_reference("magnetic", orig, pool).at("candidates");
    INFO(ranked.dump(1));
    REQUIRE(ranked.size() == 5);
    for (const auto& c : ranked) REQUIRE(c.at("grade") == "major_review");
    CHECK(ranked[0].at("mpn") == "SPM12565VT-3R3M-D");
    // The order is not the penalty's: that is what put the chips first.
    CHECK(ranked[1].at("penalty").get<double>() < ranked[0].at("penalty").get<double>());
    // Among the parts with no current data the penalty still orders.
    for (size_t i = 2; i < ranked.size(); ++i)
        CHECK(ranked[i - 1].at("penalty").get<double>() <= ranked[i].at("penalty").get<double>());
}
