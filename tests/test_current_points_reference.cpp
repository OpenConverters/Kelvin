// [current-points] Alf 2026-12-27 (SAS heatsink-ref): continuousDrainCurrent / continuousCollectorCurrent
// may be a list of {value, temperature, reference?} points, reference case (also when absent), heatsink
// (T_H) or junction (T_J). The rows' continuous rating is the CASE rating at 25 C: a heatsink or junction
// point is never it. A MOSFET whose list states no case point at 25 C is kept with Id unstated (NaN), so it
// stays searchable; it used to be dropped. TI LMG3410R070 prints only "40 A at T_J = 25 C, 30 A at T_J =
// 100 C".
#include <cmath>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Views.hpp"

using namespace kelvin;
using nlohmann::json;

namespace {
json lmg(const json& id) {
    json elec = {{"drainSourceVoltage", 600.0}, {"pulsedDrainCurrent", 100.0}, {"onResistance", 0.07}};
    if (!id.is_null()) elec["continuousDrainCurrent"] = id;
    return json{{"semiconductor",
                 {{"mosfet",
                   {{"manufacturerInfo",
                     {{"name", "Texas Instruments"},
                      {"reference", "LMG3410R070"},
                      {"status", "production"},
                      {"datasheetInfo",
                       {{"part", {{"partNumber", "LMG3410R070"}, {"subType", "nChannel"}, {"technology", "GaN"}}},
                        {"electrical", elec}}}}}}}}}};
}

json igbt(const json& ic) {
    return json{{"semiconductor",
                 {{"igbt",
                   {{"manufacturerInfo",
                     {{"name", "Infineon"},
                      {"reference", "X"},
                      {"datasheetInfo",
                       {{"part", {{"partNumber", "X"}}},
                        {"electrical", {{"collectorEmitterVoltage", 1200.0}, {"continuousCollectorCurrent", ic}}}}}}}}}}}};
}
}  // namespace

TEST_CASE("MOSFET Id points: junction-only list keeps the row with Id unstated", "[current-points][junction]") {
    const auto r = extract_mosfet(lmg(json::parse(R"([{"value":40,"temperature":25,"reference":"junction"},
                                                      {"value":30,"temperature":100,"reference":"junction"}])")));
    REQUIRE(r.has_value());
    CHECK(r->mpn == "LMG3410R070");
    CHECK(std::isnan(r->id_continuous));
}

TEST_CASE("MOSFET Id points: the case point at 25 C is the rating; heatsink/junction never are",
          "[current-points][junction][heatsink]") {
    {
        const auto r = extract_mosfet(lmg(json::parse(R"([{"value":40,"temperature":25,"reference":"junction"},
                                                          {"value":35,"temperature":25},
                                                          {"value":50,"temperature":25,"reference":"heatsink"}])")));
        REQUIRE(r.has_value());
        CHECK(r->id_continuous == 35.0);
    }
    {  // A case point at 100 C only: Id unstated, never derated.
        const auto r = extract_mosfet(lmg(json::parse(R"([{"value":30,"temperature":100,"reference":"case"}])")));
        REQUIRE(r.has_value());
        CHECK(std::isnan(r->id_continuous));
    }
    {  // The bare number is unchanged.
        const auto r = extract_mosfet(lmg(json(40.0)));
        REQUIRE(r.has_value());
        CHECK(r->id_continuous == 40.0);
    }
    // An unknown reference or two different case ratings at 25 C throw with the part.
    CHECK_THROWS(extract_mosfet(lmg(json::parse(R"([{"value":40,"temperature":25,"reference":"tj"}])"))));
    CHECK_THROWS(extract_mosfet(lmg(json::parse(R"([{"value":40,"temperature":25},{"value":41,"temperature":25}])"))));
}

TEST_CASE("IGBT Ic points: a junction-referred point is never a case rating", "[current-points][junction][igbt]") {
    const auto r = extract_igbt(igbt(json::parse(R"([{"value":80,"temperature":25},
                                                     {"value":120,"temperature":25,"reference":"junction"},
                                                     {"value":60,"temperature":100,"reference":"junction"}])")));
    REQUIRE(r.has_value());
    CHECK(r->ic_continuous == 80.0);
    REQUIRE(r->ic_points_tc.size() == 1);
    CHECK(r->ic_points_tc[0] == 25.0);
    const auto j = extract_igbt(igbt(json::parse(R"([{"value":75,"temperature":25,"reference":"junction"}])")));
    REQUIRE(j.has_value());
    CHECK(std::isnan(j->ic_continuous));
    CHECK(j->ic_points_tc.empty());
}

// Points keep the printed sign (Alf 2026-12-27): a P-channel part's I_D points are negative, as its bare
// number is, and the row's Id is the magnitude of the case point at 25 C, exactly as for the bare form.
TEST_CASE("MOSFET Id points: a P-channel list is signed; Id is the case-25 magnitude", "[current-points][p-channel]") {
    auto pch = [](const json& id) {
        json e = lmg(id);
        auto& ds = e["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"];
        ds["part"]["subType"] = "pChannel";
        ds["part"]["technology"] = "Si";
        ds["electrical"]["drainSourceVoltage"] = -60.0;
        ds["electrical"]["pulsedDrainCurrent"] = -100.0;
        return e;
    };
    const auto bare = extract_mosfet(pch(json(-35.0)));
    REQUIRE(bare.has_value());
    CHECK(bare->id_continuous == 35.0);
    const auto listed = extract_mosfet(pch(json::parse(R"([{"value":-35,"temperature":25},
                                                           {"value":-25,"temperature":100}])")));
    REQUIRE(listed.has_value());
    CHECK(listed->id_continuous == 35.0);
}

// The case points the cross-reference compares (id_points_tc / id_points_a, ABT #4196) and the
// 100 C field hold CASE temperatures only: a heatsink or junction point at a temperature the list
// also states for the case is neither merged into it nor a contradiction of it.
TEST_CASE("MOSFET Id points: the compared points leave out heatsink and junction ratings",
          "[current-points][junction][heatsink]") {
    const auto r = extract_mosfet(lmg(json::parse(R"([{"value":35,"temperature":25},
                                                      {"value":22,"temperature":100,"reference":"case"},
                                                      {"value":30,"temperature":100,"reference":"junction"},
                                                      {"value":28,"temperature":45,"reference":"heatsink"}])")));
    REQUIRE(r.has_value());
    CHECK(r->id_continuous == 35.0);
    CHECK(r->id_points_tc == std::vector<double>{25.0, 100.0});
    CHECK(r->id_points_a == std::vector<double>{35.0, 22.0});
}
