// Owner-decided ranker rule of 2026-12-03 (Alf): ABT #2816 (MOSFET Vgs(th) is directional).
// Real records, copied verbatim from the 2026-12-03 public
// data into tests/fixtures/xref_<ticket>_*.ndjson, indexed by the real shard builder, read back
// through browse_rows with their curves, turned into the ranker spec the way web/src/crossref.js
// builds it, and ranked with the options the web passes.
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
json str_or_empty(const json& r, const char* k) {
    return r.contains(k) && r[k].is_string() ? r[k] : json("");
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

// web/src/crossref.js XREF mosfet spec().
json mosfet_spec(const json& r) {
    json s = base(r);
    s["vds"] = num_at(r, "vds_rated");
    s["id"] = num_at(r, "id_continuous");
    s["rds_on"] = num_at(r, "rds_on");
    s["qg"] = num_at(r, "qg_total");
    s["coss"] = num_at(r, "coss");
    s["coss_vds"] = num_at(r, "coss_vds");
    s["vgs_threshold_max"] = num_at(r, "vgs_threshold_max");
    s["vgs_threshold_typ"] = num_at(r, "vgs_threshold_typ");
    s["rds_on_vgs"] = num_at(r, "rds_on_vgs");
    s["vgs_max"] = num_at(r, "vgs_max");
    s["technology"] = str_or_empty(r, "technology");
    s["qualification"] = str_or_empty(r, "qualification");
    s["channel"] = str_or_null(r, "channel");
    s["die_configuration"] = str_or_null(r, "die_configuration");
    s["internal_connection"] = str_or_null(r, "internal_connection");
    for (const char* k : {"ciss_curve", "coss_curve", "crss_curve", "rds_on_id_curve",
                          "rds_on_tj_curve", "qg_curve", "id_ambient_curves", "tj_max"})
        s[k] = raw(r, k);
    return s;
}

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
bool has_note(const json& c, const std::string& needle) {
    if (!c.contains("notes") || !c["notes"].is_array()) return false;
    for (const auto& n : c["notes"])
        if (n.get<std::string>().find(needle) != std::string::npos) return true;
    return false;
}
}  // namespace

// ABT #2816 (owner 2026-12-03): the gate threshold is directional. onsemi HUF75329D3ST (55 V,
// Vgs(th) max 4 V, Rds(on) at 10 V) against Infineon IPD220N06L3 G, a logic-level part whose
// maximum is 2.2 V (Rds(on) also at 10 V). A LOWER maximum passes, with a note on the off-state
// noise margin and Miller turn-on; before the rule it passed in silence.
TEST_CASE("ABT #2816: a MOSFET with a lower Vgs(th) max passes, with a noise-margin note",
          "[abt-2816][crossref][mosfet]") {
    const json rows =
        rows_by_mpn(kelvin::build_mosfet_shard(fixture("xref_2816_mosfet_vgs_th_lower.ndjson")));
    REQUIRE(rows.size() == 2);
    const json orig = mosfet_spec(rows.at("HUF75329D3ST"));
    const json sub = mosfet_spec(rows.at("IPD220N06L3 G"));
    // Premise: the two stated maxima, the substitute's the lower, both at a 10 V drive.
    REQUIRE(orig.at("vgs_threshold_max") == 4.0);
    REQUIRE(sub.at("vgs_threshold_max") == 2.2);
    REQUIRE(orig.at("rds_on_vgs") == 10.0);
    REQUIRE(sub.at("rds_on_vgs") == 10.0);
    kelvin::crossref::Options opt;
    opt.original_verified = true;
    opt.max_results = 12;
    const json r = kelvin::crossref::cross_reference("mosfet", orig, json::array({sub}), opt);
    INFO(r.dump(1));
    REQUIRE(r.at("candidates").size() == 1);
    const json& c = r.at("candidates").at(0);
    // The verdict is unchanged: a lower threshold is not a regression.
    CHECK(verdict_of(c, "vgs_threshold_max") == "pass");
    CHECK(verdict_of(c, "gate_drive") == "");
    // The rule: it is not silent.
    CHECK(has_note(c, "lower gate threshold than the original"));
}
