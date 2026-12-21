// ABT #3736 (Alf's decision 2026-12-21): in the magnetic and chip-bead cross-reference, a
// substitute whose rated current is more than kRatedCurrentFarAboveRatio (100x) the original's
// gets a rated_current_far_above WARN row and a note, and its grade is capped at major_review.
// Both rated currents must be stated; otherwise the rule does nothing.
//
// Qarlos r48 #36 (seed 43615676): TDK B86305L0035R000, a 35 A EMC power reactor, came back
// minor_review for Vanguard XT27059, a 16 mA SMT chip inductor. Every record here is copied
// verbatim from the live public data (kelvin-v32-public-data magnetics.ndjson, the shards the
// qarlos-r48 tree ran on), extracted into a shard, browsed with its curves (the row the web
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

json load_rows() {
    const json rows = rows_by_mpn(
        kelvin::build_magnetic_shard(fixture("qarlos_3736_magnetic_rated_far.ndjson")));
    REQUIRE(rows.size() == 5);
    return rows;
}
}  // namespace

TEST_CASE("ABT #3736: a 35 A EMC reactor for a 16 mA chip inductor WARNs (r48 #36)",
          "[qarlos-3736][crossref][magnetic]") {
    const json rows = load_rows();
    // The records state what the finding quotes: 16 mA against 35 A.
    REQUIRE(rows.at("XT27059").at("rated_current").get<double>() == 0.016);
    REQUIRE(rows.at("B86305L0035R000").at("rated_current").get<double>() == 35.0);
    const json c = rank_pair(rows, "XT27059", "B86305L0035R000");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "rated_current_far_above") == "warn");
    CHECK(has_note(c, "different job"));
    CHECK(c.value("grade", "") == "major_review");
    CHECK(c.value("status", "") != "recommended");
}

TEST_CASE("ABT #3736: just over 100x WARNs, just under does not",
          "[qarlos-3736][crossref][magnetic]") {
    const json rows = load_rows();
    {
        // Bourns 2200HT-821-H-RC, 2.0 A: 125x the original's 16 mA.
        const json c = rank_pair(rows, "XT27059", "2200HT-821-H-RC");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "rated_current_far_above") == "warn");
        CHECK(has_note(c, "different job"));
        CHECK(c.value("grade", "") != "drop_in");
        CHECK(c.value("grade", "") != "minor_review");
    }
    {
        // Bourns 2123-H-RC, 1.4 A: 87.5x, under the threshold. No row, no note.
        const json c = rank_pair(rows, "XT27059", "2123-H-RC");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "rated_current_far_above") == "");
        CHECK_FALSE(has_note(c, "different job"));
    }
}

TEST_CASE("ABT #3736: a rated current unstated on either side leaves the rule silent",
          "[qarlos-3736][crossref][magnetic]") {
    const json rows = load_rows();
    // Bourns RLB9012-821KL (820 uH) states no rated current (Isat 0.56 A only).
    const json& norc = rows.at("RLB9012-821KL");
    REQUIRE((!norc.contains("rated_current") || norc.at("rated_current").is_null()));
    for (const auto& [o, s] : {std::pair<const char*, const char*>{"XT27059", "RLB9012-821KL"},
                               std::pair<const char*, const char*>{"RLB9012-821KL", "B86305L0035R000"}}) {
        const json c = rank_pair(rows, o, s);
        INFO(o << " -> " << s << "\n" << c.dump(1));
        CHECK(verdict_of(c, "rated_current_far_above") == "");
        CHECK_FALSE(has_note(c, "different job"));
    }
}
