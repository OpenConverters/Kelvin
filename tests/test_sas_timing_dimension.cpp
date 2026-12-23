// [sas-timing] Alf ruling 218 (2026-12-23), SAS 1573f57: the SAS switching / recovery times are a
// PEAS dimensionWithTolerance. A typical figure is stored {"nominal": t}, a limit the sheet prints
// alone {"maximum": t}. Kelvin read electrical.reverseRecoveryTime with get_num, which returns
// nullopt for an object, so after the TAS migration every MOSFET body-diode and diode t_rr would
// have read as unstated: gone from the browse row, the maximumReverseRecoveryTime filter
// rejecting every part as trr_unstated, and the cross-reference grading every trr UNVERIFIED.
//
// The row's trr is resolved with PEAS::resolve_dimensional_values preferring the printed MAXIMUM
// (proposal Q4: the filter and the cross-reference compare limits), else the nominal.
#include <algorithm>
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

json mosfet_record(const std::string& mpn, const json& trr) {
    json elec = {{"drainSourceVoltage", 600.0},
                 {"continuousDrainCurrent", 20.0},
                 {"onResistance", 0.1}};
    if (!trr.is_null()) elec["reverseRecoveryTime"] = trr;
    return json{{"semiconductor",
                 {{"mosfet",
                   {{"manufacturerInfo",
                     {{"name", "ACME"},
                      {"reference", mpn},
                      {"datasheetInfo",
                       {{"part", {{"partNumber", mpn}, {"subType", "nChannel"}}},
                        {"electrical", elec}}}}}}}}}};
}

// A dual stored as two identical dies (SAS mosfet.json: dies[] INSTEAD of electrical).
json mosfet_dual_record(const std::string& mpn, const json& trr) {
    json elec = {{"drainSourceVoltage", 60.0},
                 {"continuousDrainCurrent", 5.0},
                 {"onResistance", 0.03},
                 {"reverseRecoveryTime", trr}};
    json die = {{"subType", "nChannel"}, {"electrical", elec}};
    return json{{"semiconductor",
                 {{"mosfet",
                   {{"manufacturerInfo",
                     {{"name", "ACME"},
                      {"reference", mpn},
                      {"datasheetInfo",
                       {{"part", {{"partNumber", mpn}, {"dieConfiguration", "dual"}}},
                        {"dies", json::array({die, die})}}}}}}}}}};
}

json diode_record(const std::string& mpn, const json& trr) {
    json elec = {{"reverseVoltage", 600.0}, {"forwardCurrent", 3.0}, {"forwardVoltage", 1.25}};
    if (!trr.is_null()) elec["reverseRecoveryTime"] = trr;
    return json{{"semiconductor",
                 {{"diode",
                   {{"manufacturerInfo",
                     {{"name", "ACME"},
                      {"reference", mpn},
                      {"status", "production"},
                      {"datasheetInfo",
                       {{"part", {{"partNumber", mpn}, {"subType", "ultrafast"}}},
                        {"electrical", elec}}}}}}}}}};
}

std::vector<std::string> mpns_of(const json& r) {
    std::vector<std::string> v;
    for (const auto& c : r.at("candidates")) v.push_back(c.at("mpn").get<std::string>());
    std::sort(v.begin(), v.end());
    return v;
}

}  // namespace

TEST_CASE("sas-timing: a MOSFET body-diode trr stored {nominal} reads into the row",
          "[sas-timing][extract]") {
    auto r = extract_mosfet(mosfet_record("MOS-TRR-NOM", json{{"nominal", 1.2e-7}}));
    REQUIRE(r.has_value());
    REQUIRE(!std::isnan(r->trr));
    CHECK(r->trr == 1.2e-7);

    // The same from identical dies (2026-12-23 migration: 342 dies[] t_rr values).
    auto d = extract_mosfet(mosfet_dual_record("MOS-DUAL-TRR", json{{"nominal", 3.1e-8}}));
    REQUIRE(d.has_value());
    REQUIRE(!std::isnan(d->trr));
    CHECK(d->trr == 3.1e-8);

    // A typical beside a printed maximum: the maximum is the row's figure (proposal Q4).
    auto both = extract_mosfet(
        mosfet_record("MOS-TRR-BOTH", json{{"nominal", 9e-8}, {"maximum", 1.5e-7}}));
    REQUIRE(both.has_value());
    CHECK(both->trr == 1.5e-7);
}

TEST_CASE("sas-timing: a diode trr stated as a maximum only reads as that maximum",
          "[sas-timing][extract]") {
    auto r = extract_diode(diode_record("D-TRR-MAX", json{{"maximum", 3.5e-8}}));
    REQUIRE(r.has_value());
    REQUIRE(!std::isnan(r->trr));
    CHECK(r->trr == 3.5e-8);

    auto nom = extract_diode(diode_record("D-TRR-NOM", json{{"nominal", 2.5e-8}}));
    REQUIRE(nom.has_value());
    CHECK(nom->trr == 2.5e-8);

    // Unstated stays NaN (ABT #489), never 0.
    auto none = extract_diode(diode_record("D-TRR-NONE", json(nullptr)));
    REQUIRE(none.has_value());
    CHECK(std::isnan(none->trr));
}

TEST_CASE("sas-timing: a trr the resolver cannot read is refused naming the part, not dropped",
          "[sas-timing][extract]") {
    // {} (no bound) and a string are outside SAS; a silent nullopt here is the vanishing trr.
    CHECK_THROWS_AS(extract_diode(diode_record("D-TRR-EMPTY", json::object())),
                    std::runtime_error);
    CHECK_THROWS_AS(extract_mosfet(mosfet_record("MOS-TRR-STR", json("35 ns"))),
                    std::runtime_error);
}

TEST_CASE("sas-timing: maximumReverseRecoveryTime gates migrated records on their printed limit",
          "[sas-timing][select]") {
    auto c = diode_constraints({{"ratedReverseVoltage", 600.0},
                                {"ratedForwardCurrent", 3.0},
                                {"maximumReverseRecoveryTime", 5e-8}});
    const std::vector<std::pair<const char*, json>> recs = {
        {"D-MAX-PASS", json{{"maximum", 4e-8}}},                       // limit 40 ns: passes
        {"D-NOM-PASS", json{{"nominal", 4.5e-8}}},                     // typical 45 ns: passes
        {"D-TYP-OK-MAX-HIGH", json{{"nominal", 3e-8}, {"maximum", 6e-8}}},  // limit 60 ns: high
        {"D-MAX-HIGH", json{{"maximum", 7.5e-8}}},                     // trr_high
        {"D-NO-TRR", json(nullptr)},                                   // trr_unstated
    };
    Shard<DiodeRow> sh;
    uint32_t line = 1;
    for (const auto& [mpn, trr] : recs) {
        auto row = extract_diode(diode_record(mpn, trr));
        REQUIRE(row.has_value());
        row->lineno = line++;
        sh.rows.push_back(*row);
    }
    sh.meta.source_line_count = sh.rows.size();
    json r = select_diode(sh, c, DiodeTiebreaker::LowestVf);
    CHECK(mpns_of(r) == std::vector<std::string>{"D-MAX-PASS", "D-NOM-PASS"});
    CHECK(r.at("rejections").value("trr_high", 0) == 2);
    CHECK(r.at("rejections").value("trr_unstated", 0) == 1);
}
