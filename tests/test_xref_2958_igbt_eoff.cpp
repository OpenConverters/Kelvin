// ABT #2958 (Qarlos r38, seed 38379226): a low-frequency A5-class IGBT, IXYS IXYA60N65A5, was
// graded a clean drop-in for a C3 high-speed original, Littelfuse IXYA50N65C3: the IGBT row
// carried no switching data. Owner rule 2026-12-05: carry the turn-off energy Eoff
// (electrical.turnOffEnergy) in the IGBT row and compare it. A higher Eoff on the substitute
// WARNs, a lower or equal one passes, one stated by one record only is UNVERIFIED with a note
// naming the stated value. SAS states no test conditions for turnOffEnergy, so none can differ.
// Real records, copied verbatim from the 2026-12-03 public data
// (tools/qarlos/bench/refresh-1203/public-data/igbts.ndjson) into
// tests/fixtures/xref_2958_igbt_eoff.ndjson, indexed by the real shard builder, read back through
// browse_rows (the row the web receives), turned into the ranker spec the way
// web/src/crossref.js builds it, and ranked.
#include <cmath>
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
    s["eoff"] = num_at(r, "eoff");
    s["tj_max"] = raw(r, "tj_max");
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

json rank_pair(const json& rows, const char* o, const char* s) {
    const json r = kelvin::crossref::cross_reference("igbt", igbt_spec(rows.at(o)),
                                                     json::array({igbt_spec(rows.at(s))}));
    REQUIRE(r.at("candidates").size() == 1);
    return r["candidates"][0];
}
json load_rows() {
    const json rows =
        rows_by_mpn(kelvin::build_igbt_shard(fixture("xref_2958_igbt_eoff.ndjson")));
    REQUIRE(rows.size() == 4);
    return rows;
}
}  // namespace

// The ticket pair. IXYA50N65C3 states Eoff 0.07 J; IXYA60N65A5 states none. The row was absent:
// nothing said switching loss was never compared. Now the eoff row is UNVERIFIED and a note
// names the original's figure.
TEST_CASE("ABT #2958: IGBT Eoff stated by the original only is unverified, the note names it",
          "[abt-2958][crossref][igbt][eoff]") {
    const json rows = load_rows();
    // Premise: the extractor carries the record's turnOffEnergy, and only the original's.
    REQUIRE(rows.at("IXYA50N65C3").at("eoff") == 0.07);
    REQUIRE(rows.at("IXYA60N65A5").at("eoff").is_null());

    const json c = rank_pair(rows, "IXYA50N65C3", "IXYA60N65A5");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "eoff") == "unverified");
    CHECK(has_note(c, "turn-off energy Eoff stated by the original only (70 mJ)"));

    // The reverse pair says which side states it.
    const json r = rank_pair(rows, "IXYA60N65A5", "IXYA50N65C3");
    INFO(r.dump(1));
    CHECK(verdict_of(r, "eoff") == "unverified");
    CHECK(has_note(r, "turn-off energy Eoff stated by the substitute only (70 mJ)"));
}

// Both state Eoff (no conditions stated on either: the same basis). IXYH40N65C3 0.53 mJ against
// IXYH40N65B3 1.15 mJ: the B3 for the C3 WARNs with a note; the C3 for the B3 passes, no note.
TEST_CASE("ABT #2958: a higher IGBT Eoff warns, a lower one passes",
          "[abt-2958][crossref][igbt][eoff]") {
    const json rows = load_rows();
    // The record states 0.0005300000000000001 (a unit-scaled decimal); compared to 1e-12 J.
    REQUIRE(std::fabs(rows.at("IXYH40N65C3").at("eoff").get<double>() - 0.00053) < 1e-12);
    REQUIRE(std::fabs(rows.at("IXYH40N65B3").at("eoff").get<double>() - 0.00115) < 1e-12);

    const json w = rank_pair(rows, "IXYH40N65C3", "IXYH40N65B3");
    INFO(w.dump(1));
    CHECK(verdict_of(w, "eoff") == "warn");
    CHECK(has_note(w, "turn-off energy Eoff 1.15 mJ against the original's 0.53 mJ (+117 %)"));
    CHECK(w.at("grade") != "drop_in");

    const json p = rank_pair(rows, "IXYH40N65B3", "IXYH40N65C3");
    INFO(p.dump(1));
    CHECK(verdict_of(p, "eoff") == "pass");
    CHECK_FALSE(has_note(p, "turn-off energy Eoff"));
}
