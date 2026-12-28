// [sas-cj] Alf 2026-12-27 (SAS cj-dwt, decisions D0/D5): diode electrical.junctionCapacitance is a
// PEAS dimensionWithTolerance. A typical / unqualified figure is stored {"nominal": c}, a limit the
// sheet prints alone {"maximum": c}, both when it prints both. Kelvin read it with get_num, which
// returns nullopt for an object, so after the TAS migration every one of the 8,566 C_j values would
// have vanished from the diode rows: gone from browse, and every Cj compare in the cross-reference
// UNVERIFIED.
//
// The row's C_j is resolved with PEAS::resolve_dimensional_values preferring the printed MAXIMUM
// (decision D5, as t_rr): the cross-reference compares limits.
#include <cmath>
#include <string>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "CrossRef.hpp"
#include "Views.hpp"

using nlohmann::json;

namespace {

json esd_record(const std::string& mpn, const json& cj) {
    json elec = {{"standoffVoltage", 5.0}, {"junctionCapacitanceVr", 0.0}};
    if (!cj.is_null()) elec["junctionCapacitance"] = cj;
    return json{{"semiconductor",
                 {{"diode",
                   {{"manufacturerInfo",
                     {{"name", "ACME"},
                      {"reference", mpn},
                      {"status", "production"},
                      {"datasheetInfo",
                       {{"part", {{"partNumber", mpn}, {"subType", "esd"}}},
                        {"electrical", elec}}}}}}}}}};
}

std::string verdict_of(const json& c, const std::string& name) {
    for (const auto& p : c.at("params"))
        if (p.value("name", "") == name) return p.value("verdict", "");
    return "";
}

}  // namespace

TEST_CASE("sas-cj: a junction capacitance stored as an object reads into the row, maximum first",
          "[sas-cj][extract]") {
    auto nom = kelvin::extract_diode(esd_record("CJ-NOM", json{{"nominal", 7.5e-11}}));
    REQUIRE(nom.has_value());
    REQUIRE(!std::isnan(nom->junction_capacitance));
    CHECK(nom->junction_capacitance == 7.5e-11);
    CHECK(nom->junction_capacitance_vr == 0.0);

    auto max = kelvin::extract_diode(esd_record("CJ-MAX", json{{"maximum", 2.6e-12}}));
    REQUIRE(max.has_value());
    CHECK(max->junction_capacitance == 2.6e-12);

    // Typical beside a printed maximum: the maximum is the row's figure (D5).
    auto both = kelvin::extract_diode(
        esd_record("CJ-BOTH", json{{"nominal", 1.5e-12}, {"maximum", 3e-12}}));
    REQUIRE(both.has_value());
    CHECK(both->junction_capacitance == 3e-12);

    // Unstated stays NaN, never 0.
    auto none = kelvin::extract_diode(esd_record("CJ-NONE", json(nullptr)));
    REQUIRE(none.has_value());
    CHECK(std::isnan(none->junction_capacitance));
}

TEST_CASE("sas-cj: a junction capacitance the resolver cannot read is refused naming the part",
          "[sas-cj][extract]") {
    CHECK_THROWS_AS(kelvin::extract_diode(esd_record("CJ-EMPTY", json::object())),
                    std::runtime_error);
    CHECK_THROWS_AS(kelvin::extract_diode(esd_record("CJ-STR", json("75 pF"))), std::runtime_error);
}

TEST_CASE("sas-cj: the cross-reference compares the substitute's printed maximum C_j",
          "[sas-cj][crossref]") {
    // Original guarantees 2 pF max. The substitute types 1.5 pF but guarantees only 3 pF: against
    // the original's limit it is worse (WARN, up to 2x), not the PASS its typical would give.
    auto o = kelvin::extract_diode(esd_record("CJ-ORIG", json{{"maximum", 2e-12}}));
    auto s = kelvin::extract_diode(
        esd_record("CJ-SUB", json{{"nominal", 1.5e-12}, {"maximum", 3e-12}}));
    REQUIRE(o.has_value());
    REQUIRE(s.has_value());
    auto spec = [](const kelvin::DiodeRow& r) {
        return json{{"mpn", r.mpn},
                    {"technology", "esd"},
                    {"lifecycle_status", "production"},
                    {"junction_capacitance", r.junction_capacitance},
                    {"junction_capacitance_vr", r.junction_capacitance_vr}};
    };
    auto r = kelvin::crossref::cross_reference("diode", spec(*o), json::array({spec(*s)}));
    REQUIRE(r.at("candidates").size() == 1);
    CHECK(verdict_of(r["candidates"][0], "junction_capacitance") == "warn");
}
