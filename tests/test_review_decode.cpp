// Kelvin code review 2026-12-22, the MPN decodes (ABT #3932, #3933). The automotive grade was read from
// a part-number prefix for every maker and family. It is now read only under the numbering of
// the maker the record states, for the families that maker uses it in, and only when the record
// states no qualification. The rated voltage was read with one code table for every maker; each
// maker now has its own, taken from its records that state a ratedVoltage.
//
// Records are copied verbatim from the v32 public data (kelvin-v32-public-data), extracted into a
// shard, browsed, and turned into the ranker spec the way web/src/crossref.js builds it.
#include <cmath>
#include <string>
#include <utility>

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

TEST_CASE("ABT #3932: another maker's 23 nH coil is not a commercial stand-in for an automotive "
          "Bourns AC2218SQ-23NG",
          "[review-3932][crossref][magnetic]") {
    const json rows =
        rows_by_mpn(kelvin::build_magnetic_shard(fixture("review_3932_magnetics.ndjson")));
    const json original = magnetic_spec(rows.at("AC2218SQ-23NG"));
    const json c = only_candidate("magnetic", original, magnetic_spec(rows.at("0908SQ-23NGLC")));
    INFO(c.dump(1));
    REQUIRE(c.at("status") != "no_substitute");  // or the grade is never compared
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

TEST_CASE("ABT #3933: a capacitor's voltage code is read with its own maker's table",
          "[review-3933][crossref][decode]") {
    // Part number, maker and ratedVoltage as the TAS record states them.
    struct Stated { const char* mpn; const char* maker; double volts; };
    for (const Stated& p : {Stated{"GRM188R71H104KA93D", "Murata", 50.0},
                            Stated{"KCM55WR7YA476MH01K", "Murata", 35.0},
                            Stated{"GRM42A7U3F100JW31L", "Murata", 3150.0},
                            Stated{"C3216X7R2A104K160AA", "TDK", 100.0},
                            Stated{"CGA8P1C0G3F331K250KE", "TDK", 3000.0},
                            Stated{"UPW1H102MHD", "Nichicon", 50.0},
                            Stated{"EEUEB1A221H", "Panasonic", 10.0},
                            Stated{"UR1H476M10010", "Samwha", 50.0}}) {
        INFO(p.mpn);
        const auto v = decode_cap_mpn(p.mpn, p.maker).voltage;
        REQUIRE(v.has_value());
        CHECK(std::abs(*v - p.volts) < 1e-9);
    }
    // Records of these parts state another voltage than the shared table read (in brackets).
    for (const auto& [mpn, maker] : {std::pair<const char*, const char*>
             {"08051C104KAT2A", "KYOCERA AVX"},   // 1 = 100 V, C = X7R (read 16 V)
             {"02013A110JAT2A", "KYOCERA AVX"},   // 25 V (read 1000 V)
             {"T212A105K050CS", "KEMET"},         // 50 V (read 100 V)
             {"ECQUA1H104M", "Panasonic"},        // 630 V (read 50 V)
             {"592W477X06R3C2T16H", "Vishay"},    // 6.3 V (read 450 V)
             {"GMC21X7R106K25NT", "Cal-Chip Electronics"},  // 25 V (read 10 MV)
             {"GRM188R71H104KA93D", ""}}) {       // no maker stated
        INFO(mpn);
        CHECK_FALSE(decode_cap_mpn(mpn, maker).voltage.has_value());
    }
    const auto venkel = decode_cap_mpn("C0805X7R500104K", "Venkel").voltage;
    REQUIRE(venkel.has_value());
    CHECK(std::abs(*venkel - 50.0) < 1e-9);
}

// Caller specs that state no voltage (the ticket's cases; every catalogue record of these makers'
// parts states one), so the part number is the only evidence.
TEST_CASE("ABT #3933: a foreign voltage code neither rejects nor clears a substitute",
          "[review-3933][crossref][capacitor]") {
    auto spec = [](const char* mpn, const char* maker) {
        return json{{"mpn", mpn}, {"manufacturer", maker}, {"value_si", 1e-7},
                    {"lifecycle_status", "production"}};
    };
    const json murata50 = spec("GRM219R71H104KA01D", "Murata");
    const json murata16 = spec("GRM219R71C104KA01D", "Murata");
    const json avx100 = spec("08051C104KAT2A", "KYOCERA AVX");
    // 50 V -> AVX's 100 V part: was rejected as 16 V. AVX 100 V -> 16 V: was passed.
    CHECK(verdict_of(only_candidate("capacitor", murata50, avx100), "voltage_from_mpn") == "");
    CHECK(verdict_of(only_candidate("capacitor", avx100, murata16), "voltage_from_mpn") == "");
    // Both part numbers readable: 50 V covers 16 V, 16 V does not cover 50 V.
    CHECK(verdict_of(only_candidate("capacitor", murata16, murata50), "voltage_from_mpn") ==
          "pass");
    const json lower = only_candidate("capacitor", murata50, murata16);
    CHECK(verdict_of(lower, "voltage_from_mpn") == "fail");
    CHECK(lower.value("status", "") == "no_substitute");
}
