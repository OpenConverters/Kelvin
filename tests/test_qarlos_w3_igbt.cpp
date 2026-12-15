// Qarlos rounds 40-47, the third fix wave, IGBT batch (2026-12-15). Real catalogue records, copied
// verbatim from the live data (TAS 53b1116 as Kelvin reads it, public-data/igbts.ndjson) into
// tests/fixtures/qarlos_<id>_*.ndjson. Each is extracted into a shard by the real shard builder,
// read back through browse_rows (the row the web receives), turned into the ranker spec the way
// web/src/crossref.js builds it, and ranked. Where a test needs a value no record states yet, the
// record is copied in the test with ONLY that field added or rewritten (named at each use).
#include <cstdio>
#include <filesystem>
#include <fstream>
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
    s["short_circuit_time"] = num_at(r, "short_circuit_time");
    s["anti_parallel_diode"] = r.value("anti_parallel_diode_stated", false)
                                   ? json(r.at("anti_parallel_diode").get<bool>())
                                   : json(nullptr);
    s["ic_points_tc"] = raw(r, "ic_points_tc");
    s["ic_points_a"] = raw(r, "ic_points_a");
    s["tj_max"] = raw(r, "tj_max");
    return s;
}

// The fixture's records through the real shard builder and browse_rows. `patch` maps an MPN to a
// JSON merge patch applied to that record's datasheetInfo first (the in-test copies); an empty
// object leaves every record verbatim.
json rows(const char* file, size_t n, const json& patch = json::object()) {
    std::ifstream in(fixture(file));
    const std::string tmp = (std::filesystem::temp_directory_path() /
                             ("kelvin_qarlos_w3_igbt_" + std::string(file)))
                                .string();
    std::ofstream out(tmp);
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        json rec = json::parse(line);
        json& mi = rec["semiconductor"]["igbt"]["manufacturerInfo"];
        const std::string mpn = mi.at("reference");
        if (patch.contains(mpn)) mi["datasheetInfo"].merge_patch(patch[mpn]);
        out << rec.dump() << "\n";
    }
    out.close();
    json m = json::object();
    const json page =
        kelvin::browse::browse_rows(kelvin::build_igbt_shard(tmp), json{{"limit", 100}});
    for (const auto& r : page.at("rows")) m[r.at("mpn").get<std::string>()] = r;
    std::remove(tmp.c_str());
    REQUIRE(m.size() == n);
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
json diode(bool d) { return json{{"part", {{"antiParallelDiode", d}}}}; }
}  // namespace

// Rule R7 (Alf 2026-12-15; ABT #2850, #3074, #3089, #3168, #3208, #3261, #3413): SAS igbt.json
// part.antiParallelDiode (SAS 89b88be). No TAS record states it yet (0 of 2,200 on 53b1116), so
// the verbatim records must rank exactly as before; the in-test copies add ONLY
// part.antiParallelDiode to the verbatim records. Pairs: IKW50N65RH5XKSA1 -> RGS00TS65HRC11
// (#3089), STGP12NB60KD -> IXYP10N65C3 (#3168), IXBN75N170 (a BiMOSFET, body diode) ->
// IXGN200N170 (#3413).
TEST_CASE("Rule R7: an IGBT's built-in anti-parallel diode is compared as the records state it",
          "[qarlos-3089][qarlos-2850][qarlos-3074][qarlos-3168][qarlos-3208][qarlos-3261]"
          "[qarlos-3413][crossref][igbt][anti-parallel-diode]") {
    const char* file = "qarlos_3089_igbt_antiparallel_diode.ndjson";
    {  // Verbatim: stated by neither -> no row, no note, no status change.
        const json rs = rows(file, 6);
        for (const auto& it : rs.items()) {
            INFO(it.key());
            REQUIRE(it.value().at("anti_parallel_diode_stated") == false);
        }
        const json c = rank(rs, "IKW50N65RH5XKSA1", "RGS00TS65HRC11");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "anti_parallel_diode").empty());
        CHECK_FALSE(has_note(c, "anti-parallel diode"));
    }
    {  // The original has one, the substitute states none: FAIL, not a drop-in.
        const json rs = rows(file, 6,
                             {{"IKW50N65RH5XKSA1", diode(true)},
                              {"RGS00TS65HRC11", diode(false)},
                              {"IXBN75N170", diode(true)},
                              {"IXGN200N170", diode(false)}});
        REQUIRE(rs.at("IKW50N65RH5XKSA1").at("anti_parallel_diode_stated") == true);
        REQUIRE(rs.at("IKW50N65RH5XKSA1").at("anti_parallel_diode") == true);
        REQUIRE(rs.at("RGS00TS65HRC11").at("anti_parallel_diode") == false);
        for (const auto& [o, s] : {std::pair{"IKW50N65RH5XKSA1", "RGS00TS65HRC11"},
                                   std::pair{"IXBN75N170", "IXGN200N170"}}) {
            const json c = rank(rs, o, s);
            INFO(c.dump(1));
            CHECK(verdict_of(c, "anti_parallel_diode") == "fail");
            CHECK(has_note(c, "has no built-in anti-parallel diode"));
            CHECK(c.at("status") != "recommended");
            CHECK(c.at("grade") != "drop_in");
            CHECK(c.at("grade") != "minor_review");
        }
    }
    {  // Stated by one record only: UNVERIFIED with a note, status demoted, either side.
        const json rs = rows(file, 6, {{"IKW50N65RH5XKSA1", diode(true)}, {"IXGN200N170", diode(false)}});
        for (const auto& [o, s] : {std::pair{"IKW50N65RH5XKSA1", "RGS00TS65HRC11"},
                                   std::pair{"IXBN75N170", "IXGN200N170"}}) {
            const json c = rank(rs, o, s);
            INFO(c.dump(1));
            CHECK(verdict_of(c, "anti_parallel_diode") == "unverified");
            CHECK(has_note(c, "record does not say whether it has one"));
            CHECK(c.at("status") != "recommended");
        }
    }
    {  // The original has none, the substitute has one: PASS with a note; both have one: silent.
        const json rs = rows(file, 6,
                             {{"STGP12NB60KD", diode(false)},
                              {"IXYP10N65C3", diode(true)},
                              {"IKW50N65RH5XKSA1", diode(true)},
                              {"RGS00TS65HRC11", diode(true)}});
        const json c = rank(rs, "STGP12NB60KD", "IXYP10N65C3");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "anti_parallel_diode") == "pass");
        CHECK(has_note(c, "the substitute has a built-in anti-parallel diode"));
        const json same = rank(rs, "IKW50N65RH5XKSA1", "RGS00TS65HRC11");
        INFO(same.dump(1));
        CHECK(verdict_of(same, "anti_parallel_diode") == "pass");
        CHECK_FALSE(has_note(same, "anti-parallel diode"));
    }
}
