// Qarlos rounds 40-42 (Kelvin v27 49e5758, TAS 5bcf4c5 shards 2026-12-06), IGBT, ABT #3183. Real
// catalogue records, copied verbatim from the live data
// (tools/qarlos/bench/refresh-1203/public-data/igbts.ndjson) into
// tests/fixtures/qarlos_3183_igbt_ic_case_temperature.ndjson. The points-form variants are in-test
// probes: the same records with continuousCollectorCurrent written in the SAS points form, the
// form TAS is asked to store for AIKW75N60CT (80 A at 25 degC, 75 A at 100 degC, Infineon sheet
// read 2026-12-08); the STGW40V60DF probe states the ticket's 40 A class at 100 degC.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "Index.hpp"
#include "TempDir.hpp"

using nlohmann::json;

namespace {
std::string fixture(const char* f) { return std::string(KELVIN_TEST_DIR) + "/fixtures/" + f; }

json nz(const json& v) { return v.is_number() && v.get<double>() > 0 ? v : json(nullptr); }
json num_at(const json& r, const char* k) { return r.contains(k) ? nz(r[k]) : json(nullptr); }
json raw(const json& r, const char* k) {
    return r.contains(k) && !r[k].is_null() ? r[k] : json(nullptr);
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
    s["ic_points_tc"] = raw(r, "ic_points_tc");
    s["ic_points_a"] = raw(r, "ic_points_a");
    s["tj_max"] = raw(r, "tj_max");
    return s;
}

// The fixture's records, each optionally rewritten with a points-form Ic, through the real shard
// builder and browse_rows.
json rows(const json& points_by_mpn) {
    std::ifstream in(fixture("qarlos_3183_igbt_ic_case_temperature.ndjson"));
    const kelvin_test::TempDir dir;
    const std::string tmp = dir.file("qarlos_3183_probe.ndjson");
    std::ofstream out(tmp);
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        json rec = json::parse(line);
        json& mi = rec["semiconductor"]["igbt"]["manufacturerInfo"];
        const std::string mpn = mi.at("reference");
        if (points_by_mpn.contains(mpn))
            mi["datasheetInfo"]["electrical"]["continuousCollectorCurrent"] = points_by_mpn[mpn];
        out << rec.dump() << "\n";
    }
    out.close();
    json m = json::object();
    const json page =
        kelvin::browse::browse_rows(kelvin::build_igbt_shard(tmp), json{{"limit", 100}});
    for (const auto& r : page.at("rows")) m[r.at("mpn").get<std::string>()] = r;
    std::remove(tmp.c_str());
    return m;
}

json rank(const json& rs, const char* o, const char* s) {
    const json r = kelvin::crossref::cross_reference("igbt", igbt_spec(rs.at(o)),
                                                     json::array({igbt_spec(rs.at(s))}));
    REQUIRE(r.at("candidates").size() == 1);
    return r["candidates"][0];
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
json pts(std::initializer_list<std::pair<double, double>> p) {
    json a = json::array();
    for (const auto& [v, t] : p) a.push_back({{"value", v}, {"temperature", t}});
    return a;
}
}  // namespace

// ABT #3183. STGW40V60DF (80 A at 25 degC, a 40 A-class part) passed as an upgrade for
// AIKW75N60CT (75 A at 100 degC) on the 25 degC figures. Alf 2026-12-08: Ic is compared at the
// highest case temperature BOTH records state; when only one states a hot (> 25 degC) rating, the
// 25 degC comparison stands with a note naming the hot rating.
TEST_CASE("ABT #3183: IGBT Ic is compared at the highest case temperature both records state",
          "[qarlos-3183][crossref][igbt]") {
    const json aikw = pts({{80, 25}, {75, 100}});
    const json stgw = pts({{80, 25}, {40, 100}});
    {  // Both state 100 degC: compared there, 40 A against 75 A.
        const json rs = rows({{"AIKW75N60CT", aikw}, {"STGW40V60DF", stgw}});
        REQUIRE(rs.at("AIKW75N60CT").at("ic_continuous").get<double>() == 80);
        REQUIRE(rs.at("AIKW75N60CT").at("ic_points_tc") == json::array({25.0, 100.0}));
        REQUIRE(rs.at("AIKW75N60CT").at("ic_points_a") == json::array({80.0, 75.0}));
        const json c = rank(rs, "AIKW75N60CT", "STGW40V60DF");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "ic") == "fail");
        CHECK(has_note(c, "compared at Tc = 100 degC, the highest case temperature both records "
                          "state: 40 A against the original's 75 A"));
        CHECK(c.value("direction", "") != "upgrade");
        CHECK(c.value("grade", "") != "drop_in");
    }
    {  // Only the original states a hot rating: 25 degC stands (80 A vs 80 A), with a note.
        const json rs = rows({{"AIKW75N60CT", aikw}});
        REQUIRE(rs.at("STGW40V60DF").at("ic_points_tc").is_null());
        const json c = rank(rs, "AIKW75N60CT", "STGW40V60DF");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "ic") == "pass");
        CHECK(has_note(c, "the original states a continuous collector current (Ic) of 75 A at "
                          "Tc = 100 degC; the substitute's record states no rating at that case "
                          "temperature"));
    }
    {  // The records as they are (bare numbers): unchanged, no Tc note.
        const json rs = rows(json::object());
        const json c = rank(rs, "AIKW75N60CT", "STGW40V60DF");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "ic") == "pass");
        CHECK_FALSE(has_note(c, "Tc = "));
    }
}

// SAS currentRatingPoint.reference (Alf 2026-12-27). A point with reference "heatsink" is rated at
// the heatsink temperature T_H (Infineon XHP "I_C at T_H = 45 C"): it is never the Tc = 25 degC
// rating (ic_continuous) and never a case-temperature point (ic_points_tc); "case" is the same as
// no reference; any other value throws.
TEST_CASE("IGBT Ic points: a heatsink-referred point is never a case rating",
          "[igbt][heatsink]") {
    {  // A heatsink point at 25 degC beside case points: Ic is the case 80 A, the T_H point is out.
        json aikw = pts({{80, 25}, {75, 100}});
        aikw.push_back({{"value", 120}, {"temperature", 25}, {"reference", "heatsink"}});
        aikw[1]["reference"] = "case";
        const json rs = rows({{"AIKW75N60CT", aikw}});
        CHECK(rs.at("AIKW75N60CT").at("ic_continuous").get<double>() == 80);
        CHECK(rs.at("AIKW75N60CT").at("ic_points_tc") == json::array({25.0, 100.0}));
        CHECK(rs.at("AIKW75N60CT").at("ic_points_a") == json::array({80.0, 75.0}));
    }
    {  // Only a heatsink point: the record is kept with Ic unstated and no case points.
        const json hs = json::array({{{"value", 75}, {"temperature", 25}, {"reference", "heatsink"}}});
        const json rs = rows({{"AIKW75N60CT", hs}});
        REQUIRE(rs.contains("AIKW75N60CT"));
        CHECK(num_at(rs.at("AIKW75N60CT"), "ic_continuous").is_null());
        CHECK(rs.at("AIKW75N60CT").at("ic_points_tc").is_null());
    }
    {  // An unknown reference throws.
        const json bad = json::array({{{"value", 75}, {"temperature", 25}, {"reference", "ambient"}}});
        CHECK_THROWS(rows({{"AIKW75N60CT", bad}}));
    }
}
