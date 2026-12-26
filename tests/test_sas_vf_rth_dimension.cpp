// [sas-vf-rth] Alf ruling 231 (2026-12-26): diode electrical.forwardVoltage and
// electrical.reverseLeakageCurrent, and the semiconductor thermal resistances (PEAS
// datasheetInfoThermalSemiconductor: junction-case, junction-ambient, ...) are a PEAS
// dimensionWithTolerance. The catalogue's bare numbers are migrated to {"nominal": x} (ruling 193:
// an unqualified stored value is a nominal). Kelvin read them with get_num, which returns nullopt
// for an object, so after the migration every rectifier (rectifier_like requires V_F) would have
// been DROPPED from the diode shard, and every rth_ja / rth_jc / reverse_leakage column emptied.
//
// Ruling 233 Q-B: the columns keep their NOMINAL meaning and the shard format stays 33, so the
// row is resolved with PEAS::resolve_dimensional_values preferring the nominal. A migrated
// {"nominal": x} record must give exactly the row the bare x gave.
#include <cmath>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Requirements.hpp"
#include "Select.hpp"
#include "Views.hpp"

using namespace kelvin;
using nlohmann::json;

namespace {

// A plain rectifier (subType ultrafast is rectifier_like: the row needs I_F and V_F).
json diode_record(const std::string& mpn, const json& vf, const json& ir, const json& rja,
                  const json& rjc) {
    json elec = {{"reverseVoltage", 600.0}, {"forwardCurrent", 3.0}};
    if (!vf.is_null()) elec["forwardVoltage"] = vf;
    if (!ir.is_null()) elec["reverseLeakageCurrent"] = ir;
    json thermal = json::object();
    if (!rja.is_null()) thermal["thermalResistanceJunctionAmbient"] = rja;
    if (!rjc.is_null()) thermal["thermalResistanceJunctionCase"] = rjc;
    json di = {{"part", {{"partNumber", mpn}, {"subType", "ultrafast"}}}, {"electrical", elec}};
    if (!thermal.empty()) di["thermal"] = thermal;
    return json{{"semiconductor",
                 {{"diode",
                   {{"manufacturerInfo",
                     {{"name", "ACME"},
                      {"reference", mpn},
                      {"status", "production"},
                      {"datasheetInfo", di}}}}}}}};
}

json mosfet_record(const std::string& mpn, const json& rja, const json& rjc) {
    json elec = {{"drainSourceVoltage", 600.0},
                 {"continuousDrainCurrent", 20.0},
                 {"onResistance", 0.1}};
    json thermal = {{"thermalResistanceJunctionAmbient", rja},
                    {"thermalResistanceJunctionCase", rjc},
                    {"junctionTemperatureMax", 150.0}};
    return json{{"semiconductor",
                 {{"mosfet",
                   {{"manufacturerInfo",
                     {{"name", "ACME"},
                      {"reference", mpn},
                      {"datasheetInfo",
                       {{"part", {{"partNumber", mpn}, {"subType", "nChannel"}}},
                        {"electrical", elec},
                        {"thermal", thermal}}}}}}}}}};
}

json igbt_record(const std::string& mpn, const json& rjc) {
    return json{{"semiconductor",
                 {{"igbt",
                   {{"manufacturerInfo",
                     {{"name", "ACME"},
                      {"reference", mpn},
                      {"status", "production"},
                      {"datasheetInfo",
                       {{"part", {{"partNumber", mpn}, {"subType", "nChannel"}}},
                        {"electrical",
                         {{"collectorEmitterVoltage", 1200.0},
                          {"continuousCollectorCurrent", 100.0}}},
                        {"thermal",
                         {{"thermalResistanceJunctionCase", rjc},
                          {"junctionTemperatureMax", 150.0}}}}}}}}}}}};
}

json nom(double x) { return json{{"nominal", x}}; }

}  // namespace

TEST_CASE("sas-vf-rth: a rectifier whose V_F is stored {nominal} is kept, as the bare V_F was",
          "[sas-vf-rth][extract]") {
    auto bare = extract_diode(diode_record("D-BARE", 1.25, 5e-6, 62.0, 4.5));
    auto mig = extract_diode(diode_record("D-MIG", nom(1.25), nom(5e-6), nom(62.0), nom(4.5)));
    REQUIRE(bare.has_value());
    REQUIRE(mig.has_value());  // get_num: nullopt V_F -> rectifier row dropped
    CHECK(mig->vf_typ == bare->vf_typ);
    CHECK(mig->vf_typ == 1.25);
    CHECK(mig->reverse_leakage == bare->reverse_leakage);
    CHECK(mig->reverse_leakage == 5e-6);
    CHECK(mig->rth_ja == bare->rth_ja);
    CHECK(mig->rth_ja == 62.0);
    CHECK(mig->rth_jc == bare->rth_jc);
    CHECK(mig->rth_jc == 4.5);
}

TEST_CASE("sas-vf-rth: the nominal is the row's figure; a {min,max}-only value reads the "
          "resolver's mid-point",
          "[sas-vf-rth][extract]") {
    // Typical beside a printed maximum: the column stays the nominal (ruling 233 Q-B).
    auto both = extract_diode(diode_record("D-BOTH", json{{"nominal", 0.9}, {"maximum", 1.1}},
                                           json{{"nominal", 1e-6}, {"maximum", 1e-5}},
                                           json{{"nominal", 50.0}, {"maximum", 60.0}}, nullptr));
    REQUIRE(both.has_value());
    CHECK(both->vf_typ == 0.9);
    CHECK(both->reverse_leakage == 1e-6);
    CHECK(both->rth_ja == 50.0);
    CHECK(std::isnan(both->rth_jc));  // unstated stays NaN, never 0

    // Maximum only (the coming maxima pass): the resolver's NOMINAL chain reaches it.
    auto mx = extract_diode(diode_record("D-MAX", json{{"maximum", 1.0}}, nullptr, nullptr,
                                         json{{"maximum", 3.0}}));
    REQUIRE(mx.has_value());
    CHECK(mx->vf_typ == 1.0);
    CHECK(mx->rth_jc == 3.0);
    CHECK(std::isnan(mx->reverse_leakage));

    auto mid = extract_diode(
        diode_record("D-MID", json{{"minimum", 0.8}, {"maximum", 1.0}}, nullptr, nullptr, nullptr));
    REQUIRE(mid.has_value());
    CHECK(mid->vf_typ == 0.9);
}

TEST_CASE("sas-vf-rth: MOSFET and IGBT junction thermal resistances stored {nominal} read",
          "[sas-vf-rth][extract]") {
    auto mb = extract_mosfet(mosfet_record("MOS-BARE", 40.0, 0.5));
    auto mm = extract_mosfet(mosfet_record("MOS-MIG", nom(40.0), nom(0.5)));
    REQUIRE(mb.has_value());
    REQUIRE(mm.has_value());
    CHECK(mm->rth_ja == 40.0);
    CHECK(mm->rth_jc == 0.5);
    CHECK(mm->rth_ja == mb->rth_ja);
    CHECK(mm->rth_jc == mb->rth_jc);

    auto ib = extract_igbt(igbt_record("IGBT-BARE", 0.281));
    auto im = extract_igbt(igbt_record("IGBT-MIG", nom(0.281)));
    REQUIRE(ib.has_value());
    REQUIRE(im.has_value());
    CHECK(im->rth_jc == 0.281);
    CHECK(im->rth_jc == ib->rth_jc);
}

TEST_CASE("sas-vf-rth: a value the resolver cannot read is refused naming the part, not dropped",
          "[sas-vf-rth][extract]") {
    // {} (no bound) and a string are outside SAS / PEAS; a silent nullopt is the vanishing value.
    CHECK_THROWS_AS(extract_diode(diode_record("D-VF-EMPTY", json::object(), nullptr, nullptr,
                                               nullptr)),
                    std::runtime_error);
    CHECK_THROWS_AS(extract_diode(diode_record("D-IR-STR", 1.0, json("5 uA"), nullptr, nullptr)),
                    std::runtime_error);
    CHECK_THROWS_AS(extract_mosfet(mosfet_record("MOS-RTH-EMPTY", json::object(), 0.5)),
                    std::runtime_error);
    CHECK_THROWS_AS(extract_igbt(igbt_record("IGBT-RTH-STR", json("0.3 K/W"))),
                    std::runtime_error);
}

TEST_CASE("sas-vf-rth: migrated rectifiers still reach selection and are ranked on their V_F",
          "[sas-vf-rth][select]") {
    auto c = diode_constraints({{"ratedReverseVoltage", 600.0}, {"ratedForwardCurrent", 3.0}});
    Shard<DiodeRow> sh;
    uint32_t line = 1;
    for (const auto& [mpn, vf] : std::vector<std::pair<const char*, double>>{
             {"D-LOW", 0.85}, {"D-HIGH", 1.3}}) {
        auto row = extract_diode(diode_record(mpn, nom(vf), nullptr, nullptr, nullptr));
        REQUIRE(row.has_value());
        row->lineno = line++;
        sh.rows.push_back(*row);
    }
    sh.meta.source_line_count = sh.rows.size();
    json r = select_diode(sh, c, DiodeTiebreaker::LowestVf);
    REQUIRE(r.at("candidates").size() == 2);
    CHECK(r.at("candidates")[0].at("mpn") == "D-LOW");
    CHECK(r.at("candidates")[1].at("mpn") == "D-HIGH");
}
