// ABT #1945: within the same grade, a candidate with an unverified primary rating sorts after one
// where it passes. Owner decision 2026-12-03: "Within the same grade, a candidate with an
// unverified primary rating (DCR, rated current, Isat) sorts after one where it passes."
// Real records, copied verbatim from the 2026-12-03 public data into
// tests/fixtures/xref_1945_magnetic_unverified_order.ndjson, indexed by the real shard builder,
// read back through browse_rows (the row the web receives), turned into the ranker spec the way
// web/src/crossref.js builds it, and ranked.
#include <algorithm>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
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
json nonempty_array(const json& r, const char* k) {
    return r.contains(k) && r[k].is_array() && !r[k].empty() ? r[k] : json(nullptr);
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

// web/src/crossref.js XREF magnetic spec().
json magnetic_spec(const json& r) {
    json s = base(r);
    s["value_si"] = num_at(r, "inductance");
    s["saturation_current"] = num_at(r, "saturation_current");
    s["device_type"] = r.value("device_type", "");
    s["saturation_points"] = nonempty_array(r, "saturation_points");
    s["rated_current"] = num_at(r, "rated_current");
    s["dcr"] = num_at(r, "dcr");
    s["srf"] = num_at(r, "srf");
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["tolerance_minus_pct"] = raw(r, "inductance_tol_minus_pct");
    s["tolerance_plus_pct"] = raw(r, "inductance_tol_plus_pct");
    s["bias_curve"] = r.contains("bias_curve") && r["bias_curve"].is_object() &&
                              r["bias_curve"].contains("current") &&
                              r["bias_curve"]["current"].is_array()
                          ? r["bias_curve"]
                          : json(nullptr);
    s["saturation_from_curve"] = r.value("saturation_from_curve", false) == true;
    s["inductance_curves"] = raw(r, "inductance_curves");
    s["rated_current_points"] = raw(r, "rated_current_points");
    s["turns_ratios"] = nonempty_array(r, "turns_ratios");
    s["turns_ratio_configs"] = nonempty_array(r, "turns_ratio_configs");
    s["shielded"] = str_or_null(r, "shielded");
    for (const char* k : {"impedance_curve", "resistance_curve", "reactance_curve",
                          "dm_impedance_curve", "cm_insertion_loss_curve",
                          "dm_insertion_loss_curve"})
        s[k] = raw(r, k);
    return s;
}

// Rows WITH their measured curves: the web builds each candidate's spec off a row without
// curves and the engine then fills every curve key of the spec from the curve shard
// (browse::attach_candidate_curves), which is the spec a row with curves: true gives directly.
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
size_t rank_of(const json& result, const std::string& mpn) {
    const json& cs = result.at("candidates");
    for (size_t i = 0; i < cs.size(); ++i)
        if (cs[i].value("mpn", "") == mpn) return i;
    FAIL("candidate " << mpn << " not ranked");
    return cs.size();
}
const json& cand(const json& result, const std::string& mpn) {
    return result.at("candidates").at(rank_of(result, mpn));
}
}  // namespace

// Coilcraft PCV-1-153-10L (15 uH, DCR 20 mOhm, rated 11.8 A at a 40 K rise, no Isat) against
// four of its live top candidates. All four come out minor_review (no Isat on the original caps
// them), and by penalty alone Bourns 2300HT-150-H-RC (its record states no DCR: dcr UNVERIFIED)
// ranked FIRST, above Bourns 1140-150K-RC whose DCR passes; Wurth 7443631500 (rated current on
// no stated rise: UNVERIFIED) ranked above 1130-150K-RC. Within the grade, both now sort after
// the candidates whose DCR and rated current pass. Isat is UNVERIFIED for every candidate
// because the ORIGINAL states none, and that must not reorder them: 1140 stays above 1130.
TEST_CASE("ABT #1945: within a grade, an unverified primary rating sorts after a passing one",
          "[abt-1945][crossref][magnetic][ranking]") {
    const json rows = rows_by_mpn(
        kelvin::build_magnetic_shard(fixture("xref_1945_magnetic_unverified_order.ndjson")));
    REQUIRE(rows.size() == 5);
    const json orig = magnetic_spec(rows.at("PCV-1-153-10L"));
    // Premise: the original states DCR and rated current, and no saturation current.
    REQUIRE(orig.at("dcr") == 0.02);
    REQUIRE(orig.at("rated_current").is_number());
    REQUIRE(orig.at("saturation_current").is_null());
    REQUIRE(orig.at("saturation_points").is_null());
    json pool = json::array();
    for (const char* m : {"1130-150K-RC", "7443631500", "1140-150K-RC", "2300HT-150-H-RC"})
        pool.push_back(magnetic_spec(rows.at(m)));
    kelvin::crossref::Options opt;
    opt.original_verified = false;  // what the web passes for this original (origVerified)
    opt.max_results = 8;
    const json r = kelvin::crossref::cross_reference("magnetic", orig, pool, opt);
    INFO(r.dump(1));
    REQUIRE(r.at("candidates").size() == 4);

    const json& ht = cand(r, "2300HT-150-H-RC");
    const json& k1140 = cand(r, "1140-150K-RC");
    const json& k1130 = cand(r, "1130-150K-RC");
    const json& we = cand(r, "7443631500");
    // Premise: one grade, the verdicts the case is about, and the penalties that put the two
    // unverified candidates ahead before the rule.
    for (const json* c : {&ht, &k1140, &k1130, &we}) {
        REQUIRE(c->at("grade") == "minor_review");
        REQUIRE(verdict_of(*c, "saturation_current") == "unverified");
    }
    REQUIRE(verdict_of(ht, "dcr") == "unverified");
    REQUIRE(verdict_of(ht, "rated_current") == "pass");
    REQUIRE(verdict_of(we, "rated_current") == "unverified");
    REQUIRE(verdict_of(we, "dcr") == "pass");
    for (const json* c : {&k1140, &k1130}) {
        REQUIRE(verdict_of(*c, "dcr") == "pass");
        REQUIRE(verdict_of(*c, "rated_current") == "pass");
    }
    REQUIRE(ht.at("penalty").get<double>() < k1140.at("penalty").get<double>());
    REQUIRE(we.at("penalty").get<double>() < k1130.at("penalty").get<double>());

    // The rule: both passing candidates rank above both unverified ones.
    CHECK(rank_of(r, "1140-150K-RC") < rank_of(r, "2300HT-150-H-RC"));
    CHECK(rank_of(r, "1140-150K-RC") < rank_of(r, "7443631500"));
    CHECK(rank_of(r, "1130-150K-RC") < rank_of(r, "2300HT-150-H-RC"));
    CHECK(rank_of(r, "1130-150K-RC") < rank_of(r, "7443631500"));
    // Isat, unverified for all because the original states none, reorders nothing: each side
    // keeps its penalty order.
    CHECK(rank_of(r, "1140-150K-RC") < rank_of(r, "1130-150K-RC"));
    CHECK(rank_of(r, "2300HT-150-H-RC") < rank_of(r, "7443631500"));
}
