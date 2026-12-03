// ABT #2611 (dup #2658): Vce(sat) is compared only on a common STATED collector current.
// Owner decision 2026-12-03: "Treat 'neither states Ic' like 'one states Ic': vce_sat_basis and
// vce_sat unverified with the 'confirm at the original's current' note, no penalty. Same for
// BJTs." Real records, copied verbatim from the 2026-12-03 public data into
// tests/fixtures/xref_2611_*.ndjson, indexed by the real shard builder, read back through
// browse_rows (the row the web receives), turned into the ranker spec the way
// web/src/crossref.js builds it, and ranked.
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

// web/src/crossref.js XREF igbt spec().
json igbt_spec(const json& r) {
    json s = base(r);
    s["vces"] = num_at(r, "vces_rated");
    s["ic"] = num_at(r, "ic_continuous");
    s["vce_sat"] = num_at(r, "vce_sat");
    s["vce_sat_ic"] = num_at(r, "vce_sat_ic");
    s["technology"] = r.value("technology", "");
    s["rth_jc"] = num_at(r, "rth_jc");
    s["tj_max"] = raw(r, "tj_max");
    return s;
}

// web/src/crossref.js XREF bjt spec().
json bjt_spec(const json& r) {
    json s = base(r);
    s["vceo"] = num_at(r, "vceo_rated");
    s["ic"] = num_at(r, "ic_continuous");
    s["hfe_min"] = num_at(r, "hfe_min");
    s["hfe_ic"] = num_at(r, "hfe_ic");
    s["transition_frequency"] = num_at(r, "transition_frequency");
    s["power_dissipation"] = num_at(r, "power_dissipation");
    s["polarity"] = str_or_null(r, "polarity");
    s["vce_sat"] = num_at(r, "vce_sat");
    s["vce_sat_ic"] = num_at(r, "vce_sat_ic");
    s["tj_max"] = raw(r, "tj_max");
    s["technology"] = r.value("technology", "");
    s["prebiased"] = r.contains("prebiased") && r["prebiased"].is_boolean() ? r["prebiased"]
                                                                           : json(nullptr);
    s["bias_r1"] = num_at(r, "bias_r1");
    s["bias_r2"] = num_at(r, "bias_r2");
    s["bias_r2_open"] = r.value("bias_r2_open", false) == true;
    return s;
}

template <class Shard>
json rows_by_mpn(const Shard& sh) {
    json m = json::object();
    const json page = kelvin::browse::browse_rows(sh, json{{"limit", 100}});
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

// Infineon IKW50N65H5 (1.45 V) against ST STGW60H65FB (1.4 V): neither record states the
// collector current of its Vce(sat). It was compared (lower: pass); now both rows are
// UNVERIFIED with the note, and the row costs nothing.
TEST_CASE("ABT #2611: IGBT Vce(sat) with no collector current on either side is unverified",
          "[abt-2611][crossref][igbt][vce_sat_basis]") {
    const json rows =
        rows_by_mpn(kelvin::build_igbt_shard(fixture("xref_2611_igbt_vce_sat_basis.ndjson")));
    REQUIRE(rows.size() == 2);
    const json orig = igbt_spec(rows.at("IKW50N65H5"));
    const json sub = igbt_spec(rows.at("STGW60H65FB"));
    // Premise: both state a Vce(sat), neither states its current.
    REQUIRE(orig.at("vce_sat") == 1.45);
    REQUIRE(sub.at("vce_sat") == 1.4);
    REQUIRE(orig.at("vce_sat_ic").is_null());
    REQUIRE(sub.at("vce_sat_ic").is_null());

    const json r = kelvin::crossref::cross_reference("igbt", orig, json::array({sub}));
    REQUIRE(r.at("candidates").size() == 1);
    const json& c = r["candidates"][0];
    INFO(c.dump(1));
    CHECK(verdict_of(c, "vce_sat") == "unverified");
    CHECK(verdict_of(c, "vce_sat_basis") == "unverified");
    CHECK(has_note(c, "collector-emitter saturation voltage not on a common basis"));
    CHECK(has_note(c, "confirm the substitute's Vce(sat) at the original's current"));
}

// Infineon BCW66KH against BCW66KG (both NPN SOT23, 0.45 V, neither states Ic): the same rule.
TEST_CASE("ABT #2611: BJT Vce(sat) with no collector current on either side is unverified",
          "[abt-2611][crossref][bjt][vce_sat_basis]") {
    const json rows =
        rows_by_mpn(kelvin::build_bjt_shard(fixture("xref_2611_bjt_vce_sat_basis.ndjson")));
    REQUIRE(rows.size() == 2);
    const json orig = bjt_spec(rows.at("BCW66KH"));
    const json sub = bjt_spec(rows.at("BCW66KG"));
    REQUIRE(orig.at("vce_sat") == 0.45);
    REQUIRE(sub.at("vce_sat") == 0.45);
    REQUIRE(orig.at("vce_sat_ic").is_null());
    REQUIRE(sub.at("vce_sat_ic").is_null());

    const json r = kelvin::crossref::cross_reference("bjt", orig, json::array({sub}));
    REQUIRE(r.at("candidates").size() == 1);
    const json& c = r["candidates"][0];
    INFO(c.dump(1));
    CHECK(verdict_of(c, "vce_sat") == "unverified");
    CHECK(verdict_of(c, "vce_sat_basis") == "unverified");
    CHECK(has_note(c, "collector-emitter saturation voltage not on a common basis"));
}
