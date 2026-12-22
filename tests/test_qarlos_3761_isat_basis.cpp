// ABT #3761 (Alf's decision 2026-12-22): in the magnetic cross-reference the saturation-current
// over-rating ratio, its Y4 note and penalty, and the over-dimensioning penalty use the SAME
// like-for-like pair the verdict and the direction were decided on: the drop criterion both
// records state, or the decisive L(I) curve reading. With no common criterion nothing changes.
//
// Qarlos r49 #18 (seed 44034592): CODACA CSBA1050-100M (4.2 A at 10 % drop, 8.4 A at 30 %)
// against SPM10065VC-100M-D (23.5 A at 30 %) was graded at 30 % (2.8x) but told "5.6x the
// original's 4.2 A" and given the Y4 penalty; SPM12565VC-100M-D (its curve read at 10 %:
// 9.59 A, 30 %: 23 A) was told "5.38x". Every record is copied verbatim from TAS main
// data/magnetics.ndjson, extracted into a shard, browsed with its curves (the row the web
// receives), turned into the ranker spec the way web/src/crossref.js builds it, and ranked.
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

json rank_pair(const json& rows, const char* orig, const char* sub) {
    const json o = magnetic_spec(rows.at(orig));
    const json s = magnetic_spec(rows.at(sub));
    const json r = kelvin::crossref::cross_reference("magnetic", o, json::array({s}));
    const json* c = cand(r, sub);
    REQUIRE(c != nullptr);
    return *c;
}

// The saturation-current over-rating note (the rated-current one is a separate axis).
bool isat_over_rated(const json& c) {
    if (!c.contains("notes") || !c["notes"].is_array()) return false;
    for (const auto& n : c["notes"]) {
        const std::string t = n.get<std::string>();
        if (t.rfind("saturation current ", 0) == 0 &&
            t.find("far above what the original is rated for") != std::string::npos)
            return true;
    }
    return false;
}

json load_rows() {
    const json rows = rows_by_mpn(
        kelvin::build_magnetic_shard(fixture("qarlos_3761_magnetic_isat_basis.ndjson")));
    REQUIRE(rows.size() == 6);
    return rows;
}
}  // namespace

TEST_CASE("ABT #3761: a 10 %/30 % original against a 30 % substitute is not over-rated at 10 % "
          "(r49 #18)",
          "[qarlos-3761][crossref][magnetic]") {
    const json rows = load_rows();
    // The records state what the finding quotes.
    REQUIRE(rows.at("CSBA1050-100M").at("saturation_points").size() == 2);
    const json c = rank_pair(rows, "CSBA1050-100M", "SPM10065VC-100M-D");
    INFO(c.dump(1));
    // Graded at the common 30 % criterion: 23.5 A against 8.4 A, 2.8x — a pass, and under 3x.
    CHECK(verdict_of(c, "saturation_current") == "pass");
    CHECK_FALSE(isat_over_rated(c));
}

TEST_CASE("ABT #3761: a substitute's L(I) curve read at the original's criteria sets the ratio "
          "(r49 #18)",
          "[qarlos-3761][crossref][magnetic]") {
    const json rows = load_rows();
    const json c = rank_pair(rows, "CSBA1050-100M", "SPM12565VC-100M-D");
    INFO(c.dump(1));
    // Curve at 10 %: 9.59 A vs 4.2 A (2.3x); at 30 %: 23 A vs 8.4 A (2.7x). Not 22.6 / 4.2.
    CHECK(verdict_of(c, "saturation_current") == "pass");
    CHECK(has_note(c, "on the substitute's L(I) curve"));
    CHECK_FALSE(isat_over_rated(c));
}

TEST_CASE("ABT #3761: no common criterion leaves the saturation comparison as it was",
          "[qarlos-3761][crossref][magnetic]") {
    const json rows = load_rows();
    // Bourns SRP2313AA-100M states 20 A at no criterion; the original states 10 % and 30 %.
    const json c = rank_pair(rows, "CSBA1050-100M", "SRP2313AA-100M");
    INFO(c.dump(1));
    // The basis-mismatch WARN it always had; no ratio is formed on mismatched bases.
    CHECK(verdict_of(c, "saturation_current") == "warn");
    CHECK(has_note(c, "not directly comparable"));
    CHECK_FALSE(isat_over_rated(c));
}

TEST_CASE("ABT #3761: both stating only 30 % keeps the over-rating note on that criterion",
          "[qarlos-3761][crossref][magnetic]") {
    const json rows = load_rows();
    // CODACA CSBX1265-130M 13.5 A at 30 % against CSQX3218L-130MC 45 A at 30 %: 3.33x.
    REQUIRE(rows.at("CSBX1265-130M").at("saturation_points").size() == 1);
    REQUIRE(rows.at("CSQX3218L-130MC").at("saturation_points").size() == 1);
    const json c = rank_pair(rows, "CSBX1265-130M", "CSQX3218L-130MC");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "saturation_current") == "pass");
    CHECK(isat_over_rated(c));
}
