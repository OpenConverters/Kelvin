// Qarlos rounds 40-42 (Kelvin v27 49e5758), magnetic family, on the rules Alf set on 2026-12-08
// (ABT #3127, #3077, #3199, #3263). Real catalogue records, copied verbatim from the live data
// (tools/qarlos/bench/refresh-1203/public-data) into tests/fixtures/qarlos_3*_*.ndjson. Each is
// extracted into a shard, browsed with its curves (the row the web receives), turned into the
// ranker spec the way web/src/crossref.js builds it, and ranked.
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

// web/src/crossref.js BEAD_VARIANT spec().
json bead_spec(const json& r) {
    json s = base(r);
    for (const char* k : {"impedance_100mhz", "impedance_peak", "impedance_peak_freq", "srf",
                          "dcr", "rated_current"})
        s[k] = num_at(r, k);
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["device_type"] = r.value("device_type", "");
    s["rated_current_points"] = raw(r, "rated_current_points");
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
}  // namespace

// ── ABT #3127: the datasheet Isat at the shared criterion decides ────────────────────────
// Taiyo Yuden LLXED4040WFL150M states Isat 0.9 A at 30 % drop and no curve. TDK
// VLCF5028T-150MR85-2 states 0.85 A at 30 % drop AND a typical L(I) curve that falls 30 % at
// 0.971 A. The curve was read at the original's criterion and decided the saturation verdict
// as 0.971 A vs 0.9 A, hiding the lower datasheet figure. Owner 2026-12-08: the datasheet value
// at the same criterion decides; the curve is a note only.
TEST_CASE("ABT #3127: a stated Isat at the original's criterion decides over the typical curve",
          "[qarlos-3127][crossref][magnetic]") {
    const json rows = rows_by_mpn(
        kelvin::build_magnetic_shard(fixture("qarlos_3127_magnetic_isat_stated.ndjson")));
    REQUIRE(rows.size() == 2);
    const json orig = magnetic_spec(rows.at("LLXED4040WFL150M"));
    const json sub = magnetic_spec(rows.at("VLCF5028T-150MR85-2"));
    // Premise: both state Isat at 30 % drop, from their tables; only the substitute has a curve.
    REQUIRE(orig.at("bias_curve").is_null());
    REQUIRE(sub.at("bias_curve").is_object());
    REQUIRE(kelvin::crossref::isat::stated_isat_at(orig, 30.0) == 0.9);
    REQUIRE(kelvin::crossref::isat::stated_isat_at(sub, 30.0) == 0.85);
    // The one-curve reading is not applied; it leaves a reference note.
    const auto one = kelvin::crossref::isat::compare_one_curve(orig, sub, 0.9);
    CHECK_FALSE(one.applies);
    CHECK_FALSE(one.not_applied_note.empty());

    const json r = kelvin::crossref::cross_reference("magnetic", orig, json::array({sub}));
    const json* c = cand(r, "VLCF5028T-150MR85-2");
    REQUIRE(c != nullptr);
    INFO(c->dump(1));
    // Stated 0.85 A vs 0.9 A: inside the like-for-like 0.9x margin, a PASS on the datasheets.
    CHECK(verdict_of(*c, "saturation_current") == "pass");
    CHECK(has_note(*c, "typical L(I) curve read for reference only"));
    CHECK_FALSE(has_note(*c, "stated criterion on the substitute's L(I) curve"));
}

