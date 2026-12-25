// Fix wave of Qarlos rounds 50-51, bipolar transistors. Real records, copied verbatim from TAS
// 179d9a8 into tests/fixtures/w7_*.ndjson, extracted into a shard, browsed (the row the web
// receives), turned into the ranker spec the way web/src/crossref.js builds it, and ranked.
#include <algorithm>
#include <fstream>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <utility>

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
json raw(const json& r, const char* k) {
    return r.contains(k) && !r[k].is_null() ? r[k] : json(nullptr);
}
json str_or_null(const json& r, const char* k) {
    const std::string v = r.contains(k) && r[k].is_string() ? r[k].get<std::string>() : "";
    return v.empty() ? json(nullptr) : json(v);
}
json num_at(const json& r, const char* k) { return r.contains(k) ? nz(r[k]) : json(nullptr); }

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
    s["qualification"] = r.value("qualification", "");
    s["prebiased"] = r.contains("prebiased") && r["prebiased"].is_boolean() ? r["prebiased"]
                                                                            : json(nullptr);
    s["bias_r1"] = num_at(r, "bias_r1");
    s["bias_r2"] = num_at(r, "bias_r2");
    s["bias_r2_open"] = r.value("bias_r2_open", false);
    s["darlington"] = r.value("darlington_stated", false) ? r.at("darlington") : json(nullptr);
    s["vcbo"] = num_at(r, "vcbo_rated");
    s["hfe_max"] = num_at(r, "hfe_max");
    s["input_voltage_max"] = num_at(r, "input_voltage_max");                  // v34 (ABT #4026)
    s["input_reverse_voltage_max"] = num_at(r, "input_reverse_voltage_max");  // v34 (ABT #4026)
    s["die_configuration"] = str_or_null(r, "die_configuration");
    s["internal_connection"] = str_or_null(r, "internal_connection");
    return s;
}

json bjt_rows(const char* file, std::size_t n) {
    json m = json::object();
    const json page = kelvin::browse::browse_rows(kelvin::build_bjt_shard(fixture(file)),
                                                  json{{"limit", 100}});
    for (const auto& r : page.at("rows")) m[r.at("mpn").get<std::string>()] = r;
    REQUIRE(m.size() == n);
    return m;
}
json rank(const json& rows, const char* o, std::initializer_list<const char*> subs) {
    json pool = json::array();
    for (const char* s : subs) pool.push_back(bjt_spec(rows.at(s)));
    const json r = kelvin::crossref::cross_reference("bjt", bjt_spec(rows.at(o)), pool);
    REQUIRE(r.at("candidates").size() == subs.size());
    return r.at("candidates");
}
json rank_one(const json& rows, const char* o, const char* s) { return rank(rows, o, {s}).at(0); }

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

// ── ABT #4026: the input voltage limits of a pre-biased transistor ───────────────────────────
// BCR553 (20 V forward, 10 V reverse) took PDTB123ET (12 V, 10 V) with no row and no word: neither
// field was read. Every case below fails on the old code, whose row and params have no such name.
namespace {
const char* const k4026 = "w7_4026_bjt_input_voltage.ndjson";
}

TEST_CASE("ABT #4026: the BJT row carries the stated input voltage limits, through the shard",
          "[w7-4026][bjt][index]") {
    const json r = bjt_rows(k4026, 4);
    CHECK(r.at("BCR553").at("input_voltage_max") == 20.0);
    CHECK(r.at("BCR553").at("input_reverse_voltage_max") == 10.0);
    CHECK(r.at("PDTB123ET").at("input_voltage_max") == 12.0);
    CHECK(r.at("PDTB123ET").at("input_reverse_voltage_max") == 10.0);
    CHECK(r.at("RN2422").at("input_voltage_max").is_null());
    CHECK(r.at("RN2422").at("input_reverse_voltage_max").is_null());

    const auto built = kelvin::build_bjt_shard(fixture(k4026));
    const auto back = kelvin::deserialize_bjt_shard(kelvin::serialize_shard(built));
    REQUIRE(back.rows.size() == 4);
    CHECK(back.rows[0].mpn == "BCR553");
    CHECK(back.rows[0].input_voltage_max == 20.0);
    CHECK(back.rows[1].input_voltage_max == 12.0);
    CHECK(back.rows[1].input_reverse_voltage_max == 10.0);
    CHECK_FALSE(kelvin::present(back.rows[2].input_voltage_max));
}

TEST_CASE("ABT #4026: a lower maximum input voltage warns and names both limits",
          "[w7-4026][crossref][bjt]") {
    const json r = bjt_rows(k4026, 4);
    const json c = rank_one(r, "BCR553", "PDTB123ET");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "input_voltage_max") == "warn");
    CHECK(verdict_of(c, "input_reverse_voltage_max") == "pass");
    CHECK(has_note(c, "lower maximum input voltage: 12 V against the original's 20 V"));
    CHECK_FALSE(has_note(c, "maximum reverse input voltage"));
    CHECK(c.at("direction") != "upgrade");
    CHECK(c.at("direction") != "equivalent");

    // The reverse pair: a higher limit passes, nothing said.
    const json u = rank_one(r, "PDTB123ET", "BCR553");
    INFO(u.dump(1));
    CHECK(verdict_of(u, "input_voltage_max") == "pass");
    CHECK_FALSE(has_note(u, "maximum input voltage"));
}

TEST_CASE("ABT #4026: an input voltage limit stated by one record only is unverified with a note",
          "[w7-4026][crossref][bjt]") {
    const json r = bjt_rows(k4026, 4);
    const json o = rank_one(r, "BCR553", "RN2422");
    INFO(o.dump(1));
    CHECK(verdict_of(o, "input_voltage_max") == "unverified");
    CHECK(verdict_of(o, "input_reverse_voltage_max") == "unverified");
    CHECK(has_note(o, "the original's maximum input voltage is 20 V; the substitute's record "
                      "states none"));
    CHECK(has_note(o, "the original's maximum reverse input voltage is 10 V; the substitute's "
                      "record states none"));
    json spec = bjt_spec(r.at("RN2422"));
    const json s = kelvin::crossref::cross_reference(
                       "bjt", spec, json::array({bjt_spec(r.at("PDTB123ET"))}))
                       .at("candidates").at(0);
    INFO(s.dump(1));
    CHECK(verdict_of(s, "input_voltage_max") == "unverified");
    CHECK(has_note(s, "maximum input voltage stated by the substitute only (12 V)"));
}

TEST_CASE("ABT #4026: a plain transistor has no input limit to compare: no row, no note",
          "[w7-4026][crossref][bjt]") {
    const json r = bjt_rows(k4026, 4);
    REQUIRE(r.at("2PB710ARL").at("prebiased") == false);
    const json c = rank_one(r, "BCR553", "2PB710ARL");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "configuration") == "fail");  // what the difference is
    CHECK(verdict_of(c, "input_voltage_max").empty());
    CHECK_FALSE(has_note(c, "input voltage"));
}
