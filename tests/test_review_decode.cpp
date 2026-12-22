// Kelvin code review 2026-12-22, the MPN decodes (ABT #3932). The automotive grade was read from
// a part-number prefix for every maker and family. It is now read only under the numbering of
// the maker the record states, for the families that maker uses it in, and only when the record
// states no qualification.
//
// Records are copied verbatim from the v32 public data (kelvin-v32-public-data), extracted into a
// shard, browsed, and turned into the ranker spec the way web/src/crossref.js builds it.
#include <string>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "CrossRefDecode.hpp"
#include "Index.hpp"

using namespace kelvin::crossref;
using nlohmann::json;

namespace {
std::string fixture(const char* f) { return std::string(KELVIN_TEST_DIR) + "/fixtures/" + f; }

json nz(const json& r, const char* k) {
    return r.contains(k) && r[k].is_number() && r[k].get<double>() > 0 ? r[k] : json(nullptr);
}

// The part of web/src/crossref.js base() these rows need, `manufacturer` included.
json base(const json& r) {
    return {{"mpn", r.at("mpn")},
            {"manufacturer", r.at("manufacturer")},
            {"length_m", nz(r, "lengthM")},
            {"width_m", nz(r, "widthM")},
            {"height_m", nz(r, "heightM")},
            {"case_code", r.value("caseCode", "")},
            {"mount", r.value("mount", "")},
            {"is_production", r.at("is_production")},
            {"lifecycle_status", r.at("lifecycleStatus")}};
}
json capacitor_spec(const json& r) {
    json s = base(r);
    s["value_si"] = nz(r, "capacitance");
    s["voltage"] = nz(r, "v_rated");
    s["technology"] = r.value("technology", "");
    s["dielectric_code"] = r.value("dielectric_code", "");
    s["qualification"] = r.value("qualification", "");
    return s;
}
json magnetic_spec(const json& r) {
    json s = base(r);
    s["value_si"] = nz(r, "inductance");
    s["saturation_current"] = nz(r, "saturation_current");
    s["device_type"] = r.value("device_type", "");
    return s;
}

template <class Shard>
json rows_by_mpn(const Shard& sh) {
    json m = json::object();
    const json b = kelvin::browse::browse_rows(sh, json{{"limit", 100}});
    for (const auto& r : b.at("rows")) m[r.at("mpn").get<std::string>()] = r;
    return m;
}

json only_candidate(const char* category, const json& original, const json& substitute) {
    const json r = cross_reference(category, original, json::array({substitute}), Options{});
    REQUIRE(r.at("candidates").size() == 1);
    return r["candidates"][0];
}
std::string verdict_of(const json& c, const std::string& name) {
    for (const auto& p : c.at("params"))
        if (p.value("name", "") == name) return p.value("verdict", "");
    return "";
}
}  // namespace

TEST_CASE("ABT #3932: an automotive series is decoded for its own maker and family only",
          "[review-3932][crossref][decode]") {
    // The maker's own series.
    CHECK(is_automotive_grade("GCM188R71H104KA57D", "Murata", "capacitor"));
    CHECK(is_automotive_grade("KCM55WR72A156MH01K", "Murata", "capacitor"));
    CHECK(is_automotive_grade("CGA3E2X7R1H104K080AA", "TDK", "capacitor"));
    CHECK(is_automotive_grade("T491A225K035ATAUTO", "KEMET", "capacitor"));
    CHECK(is_automotive_grade("AC1206FR-07140RL", "YAGEO", "resistor"));
    CHECK(is_automotive_grade("V05P14AUTO", "Littelfuse", "varistor"));
    // Murata KRM is "for General Purpose" in Murata's catalogue K70E; GRM is commercial.
    CHECK_FALSE(is_automotive_grade("KRM55WR72A156MH01K", "Murata", "capacitor"));
    CHECK_FALSE(is_automotive_grade("GRM188R71H104KA93D", "Murata", "capacitor"));
    // A series name, not a qualification: KYOCERA AVX's AEC aluminium electrolytics.
    CHECK_FALSE(is_automotive_grade("AEC0606101M006R", "KYOCERA AVX", "capacitor"));
    // The same letters under another maker or in another family.
    CHECK_FALSE(is_automotive_grade("AC2218SQ-23NG", "Bourns", "magnetic"));
    CHECK_FALSE(is_automotive_grade("AC05000001009JAC00", "Vishay", "resistor"));
    CHECK_FALSE(is_automotive_grade("AC1206FR-07140RL", "YAGEO", "magnetic"));
    CHECK_FALSE(is_automotive_grade("GCM188R71H104KA57D", "TDK", "capacitor"));
    // No maker stated, nothing decoded.
    CHECK_FALSE(is_automotive_grade("GCM188R71H104KA57D", "", "capacitor"));
}

TEST_CASE("ABT #3932: a denied qualification is not read as the qualification",
          "[review-3932][crossref][decode]") {
    using SQ = StatedQualification;
    CHECK(stated_qualification("Automotive (AEC-Q200)") == SQ::AecQ);
    CHECK(stated_qualification("AEC-Q101") == SQ::AecQ);
    CHECK(stated_qualification("Automotive") == SQ::AutomotiveLabel);
    CHECK(stated_qualification("Automotive, non-AEC") == SQ::AutomotiveLabel);
    CHECK(stated_qualification("Non-Automotive") == SQ::Other);
    CHECK(stated_qualification("non-AEC") == SQ::Other);
    CHECK(stated_qualification("Not AEC-Q200 qualified") == SQ::Other);
    CHECK(stated_qualification("Industrial") == SQ::Other);
    CHECK(stated_qualification("-") == SQ::Unstated);
    CHECK(stated_qualification("") == SQ::Unstated);
}

TEST_CASE("ABT #3932: Bourns AC2218SQ-23NG against an identical part is not a commercial "
          "stand-in for an automotive one",
          "[review-3932][crossref][magnetic]") {
    const json rows =
        rows_by_mpn(kelvin::build_magnetic_shard(fixture("review_3932_magnetics.ndjson")));
    const json original = magnetic_spec(rows.at("AC2218SQ-23NG"));
    const json c = only_candidate("magnetic", original, original);
    INFO(c.dump(1));
    CHECK(verdict_of(c, "automotive_grade") == "");
}

TEST_CASE("ABT #3932: the capacitor decode holds for a stated maker and yields to a stated "
          "qualification",
          "[review-3932][crossref][capacitor]") {
    const json rows =
        rows_by_mpn(kelvin::build_capacitor_shard(fixture("review_3932_capacitors.ndjson")));
    const json gcm = capacitor_spec(rows.at("GCM188R71H104KA57D"));
    const json kcm = capacitor_spec(rows.at("KCM55WR72A156MH01K"));
    const json krm = capacitor_spec(rows.at("KRM55WR72A156MH01K"));
    REQUIRE(kcm.at("qualification") == "");
    REQUIRE(krm.at("qualification") == "");

    // Automotive KCM -> general-purpose KRM of the same ratings: KRM used to pass as automotive.
    const json c = only_candidate("capacitor", kcm, krm);
    INFO(c.dump(1));
    CHECK(verdict_of(c, "automotive_grade") == "unverified");
    CHECK(c.value("status", "") != "recommended");
    CHECK(verdict_of(only_candidate("capacitor", kcm, kcm), "automotive_grade") == "");
    // A general-purpose original asks for no automotive grade.
    CHECK(verdict_of(only_candidate("capacitor", krm, krm), "automotive_grade") == "");

    // In-test variant, not a catalogue record: the record's word beats the part number.
    json denied = gcm;
    denied["qualification"] = "non-AEC";
    CHECK(verdict_of(only_candidate("capacitor", gcm, denied), "automotive_grade") == "fail");
    CHECK(verdict_of(only_candidate("capacitor", denied, gcm), "automotive_grade") == "");
}
