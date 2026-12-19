// Magnetic cross-reference fixes from the Qarlos audit, rounds 45-47 (fix wave 3). Every case runs
// on REAL catalogue records copied verbatim from the live public data into tests/fixtures,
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
// ABT #3648, owner decision 2026-12-15 ("grade as proven shortfall"). Both records state Isat at
// a criterion, but no common one. Isat rises with the drop criterion, so a substitute quoted at a
// looser criterion and still below the original is proven to saturate first. Verbatim records
// from the live public data (TAS 53b1116), seeds 41835283 / 43196760 of Qarlos rounds 46-47.
TEST_CASE("ABT #3648: an Isat shortfall proven across drop criteria fails",
          "[qarlos-3648][crossref][magnetic]") {
    const json rows = rows_by_mpn(
        kelvin::build_magnetic_shard(fixture("qarlos_3648_magnetic_isat_criteria.ndjson")));
    REQUIRE(rows.size() == 4);
    struct Pair { const char* orig; const char* sub; };
    // 60 A at 20 % vs 36.5 A at 30 %; 2.3 A at 30 % vs 1.9 A at 35 %.
    for (const Pair p : {Pair{"IHLP5050FDERR68MA1", "SRP1265WA-R68M"},
                         Pair{"F1A2-383815-1R2N", "SRU3014-1R2Y"}}) {
        const json orig = magnetic_spec(rows.at(p.orig));
        const json sub = magnetic_spec(rows.at(p.sub));
        const json r = kelvin::crossref::cross_reference("magnetic", orig, json::array({sub}));
        const json* c = cand(r, p.sub);
        REQUIRE(c != nullptr);
        INFO(p.orig << " -> " << p.sub << "\n" << c->dump(1));
        CHECK(verdict_of(*c, "saturation_current") == "fail");
        CHECK(c->value("direction", "") != "upgrade");
        CHECK(c->value("direction", "") != "equivalent");
    }
    // The converse is not proven: the stricter-criterion figure above the original stays as
    // before (no common criterion, not a pass from this rule).
    const json orig = magnetic_spec(rows.at("SRP1265WA-R68M"));
    const json sub = magnetic_spec(rows.at("IHLP5050FDERR68MA1"));
    const json r = kelvin::crossref::cross_reference("magnetic", orig, json::array({sub}));
    const json* c = cand(r, "IHLP5050FDERR68MA1");
    REQUIRE(c != nullptr);
    CHECK(verdict_of(*c, "saturation_current") != "fail");
}
