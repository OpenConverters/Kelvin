// [sas-rdson] Alf 2026-12-27 (SAS rdson-dwt): MOSFET electrical.onResistance is a PEAS
// dimensionWithTolerance. The printed typical is stored in nominal, the guaranteed maximum in
// maximum; an unqualified or max-only figure is {"maximum": r}. Kelvin read it with get_num, which
// returns nullopt for an object, and extract_mosfet drops a record with no R_DS(on): after the TAS
// migration EVERY MOSFET would have vanished from the index.
//
// Decision D4: the index row (filters, cross-reference, worst-case loss) resolves MAXIMUM first;
// the SPICE datasheet model (a typical simulation) resolves NOMINAL first.
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <nlohmann/json.hpp>

#include "Requirements.hpp"
#include "Select.hpp"
#include "SpiceModel.hpp"
#include "Views.hpp"

using namespace kelvin;
using nlohmann::json;
using Catch::Matchers::WithinRel;

namespace {

json mosfet_elec(const json& rds) {
    json elec = {{"drainSourceVoltage", 100.0},
                 {"continuousDrainCurrent", 30.0},
                 {"gateThresholdVoltage", 3.0},
                 {"onResistanceVgs", 10.0},
                 {"onResistanceId", 15.0},
                 {"inputCapacitance", 2.0e-9},
                 {"outputCapacitance", 3.0e-10},
                 {"reverseTransferCapacitance", 2.0e-11},
                 {"capacitanceMeasurementVds", 50.0}};
    if (!rds.is_null()) elec["onResistance"] = rds;
    return elec;
}

json mosfet_record(const std::string& mpn, const json& rds) {
    return json{{"semiconductor",
                 {{"mosfet",
                   {{"manufacturerInfo",
                     {{"name", "ACME"},
                      {"reference", mpn},
                      {"status", "production"},
                      {"datasheetInfo",
                       {{"part", {{"partNumber", mpn}, {"subType", "nChannel"}, {"technology", "Si"}}},
                        {"electrical", mosfet_elec(rds)}}}}}}}}}};
}

// A dual stored as two identical dies (SAS mosfet.json: dies[] INSTEAD of electrical).
json mosfet_dual_record(const std::string& mpn, const json& rds) {
    json die = {{"subType", "nChannel"}, {"electrical", mosfet_elec(rds)}};
    return json{{"semiconductor",
                 {{"mosfet",
                   {{"manufacturerInfo",
                     {{"name", "ACME"},
                      {"reference", mpn},
                      {"status", "production"},
                      {"datasheetInfo",
                       {{"part", {{"partNumber", mpn}, {"dieConfiguration", "dual"}}},
                        {"dies", json::array({die, die})}}}}}}}}}};
}

std::vector<std::string> mpns_of(const json& r) {
    std::vector<std::string> v;
    for (const auto& c : r.at("candidates")) v.push_back(c.at("mpn").get<std::string>());
    std::sort(v.begin(), v.end());
    return v;
}

}  // namespace

TEST_CASE("sas-rdson: a migrated R_DS(on) object keeps the MOSFET in the index",
          "[sas-rdson][extract]") {
    // The D1 default shape of the migration (14,073 rows): {"maximum": r}.
    auto mx = extract_mosfet(mosfet_record("MOS-RDS-MAX", json{{"maximum", 0.012}}));
    REQUIRE(mx.has_value());
    CHECK(mx->rds_on == 0.012);

    // A typical-only figure (TI LMG / CSD typ rows) reads its nominal.
    auto nom = extract_mosfet(mosfet_record("MOS-RDS-NOM", json{{"nominal", 0.026}}));
    REQUIRE(nom.has_value());
    CHECK(nom->rds_on == 0.026);

    // Typical beside a printed maximum (ROHM held / TI quoted rows): the maximum is the row's
    // figure, because the row feeds limit filters and the lower-is-better cross-reference (D4).
    auto both = extract_mosfet(
        mosfet_record("MOS-RDS-BOTH", json{{"nominal", 2.8}, {"maximum", 3.4}}));
    REQUIRE(both.has_value());
    CHECK(both->rds_on == 3.4);

    // The same from identical dies.
    auto dual = extract_mosfet(
        mosfet_dual_record("MOS-RDS-DUAL", json{{"nominal", 0.0099}, {"maximum", 0.0115}}));
    REQUIRE(dual.has_value());
    CHECK(dual->rds_on == 0.0115);

    // A record with no R_DS(on) stays unread, as before.
    CHECK_FALSE(extract_mosfet(mosfet_record("MOS-RDS-NONE", json(nullptr))).has_value());
}

TEST_CASE("sas-rdson: an R_DS(on) the resolver cannot read is refused naming the part",
          "[sas-rdson][extract]") {
    // {} (no bound) and a string are outside SAS; a silent nullopt would drop the part.
    CHECK_THROWS_AS(extract_mosfet(mosfet_record("MOS-RDS-EMPTY", json::object())),
                    std::runtime_error);
    CHECK_THROWS_AS(extract_mosfet(mosfet_record("MOS-RDS-STR", json("12 mOhm"))),
                    std::runtime_error);
}

TEST_CASE("sas-rdson: maximumOnResistance gates migrated records on their guaranteed figure",
          "[sas-rdson][select]") {
    auto c = mosfet_constraints({{"ratedDrainSourceVoltage", 100.0},
                                 {"ratedContinuousDrainCurrent", 20.0},
                                 {"maximumOnResistance", 0.010}},
                                std::nullopt);
    const std::vector<std::pair<const char*, json>> recs = {
        {"M-MAX-PASS", json{{"maximum", 0.009}}},                        // max 9 mOhm: passes
        {"M-NOM-PASS", json{{"nominal", 0.0095}}},                       // typ only: passes
        {"M-TYP-OK-MAX-HIGH", json{{"nominal", 0.008}, {"maximum", 0.011}}},  // max 11: high
        {"M-MAX-HIGH", json{{"maximum", 0.015}}},                        // rds_on_high
    };
    Shard<MosfetRow> sh;
    uint32_t line = 1;
    for (const auto& [mpn, rds] : recs) {
        auto row = extract_mosfet(mosfet_record(mpn, rds));
        REQUIRE(row.has_value());
        row->lineno = line++;
        sh.rows.push_back(*row);
    }
    sh.meta.source_line_count = sh.rows.size();
    json r = select_mosfet(sh, c, MosfetTiebreaker::LowestRdsOn);
    CHECK(mpns_of(r) == std::vector<std::string>{"M-MAX-PASS", "M-NOM-PASS"});
    CHECK(r.at("rejections").value("rds_on_high", 0) == 2);
}

TEST_CASE("sas-rdson: the SPICE datasheet model fits the typical R_DS(on), not the limit",
          "[sas-rdson][spice]") {
    // D4: a typical simulation reads NOMINAL first; a max-only record falls back to its maximum
    // through the resolver's NOMINAL chain (nominal -> (min+max)/2 -> maximum -> minimum).
    const json both = mosfet_record("MOS-SPICE-BOTH", json{{"nominal", 0.008}, {"maximum", 0.011}})
                          ["semiconductor"]["mosfet"];
    const auto rb = Kelvin::spice::mosfet_model(both, "Q1");
    REQUIRE(rb.tier == Kelvin::spice::Tier::Datasheet);
    CHECK_THAT(rb.used["onResistance"].get<double>(), WithinRel(0.008, 1e-12));

    const json mx = mosfet_record("MOS-SPICE-MAX", json{{"maximum", 0.011}})["semiconductor"]["mosfet"];
    const auto rm = Kelvin::spice::mosfet_model(mx, "Q2");
    REQUIRE(rm.tier == Kelvin::spice::Tier::Datasheet);
    CHECK_THAT(rm.used["onResistance"].get<double>(), WithinRel(0.011, 1e-12));

    // No bound at all is a malformed field, refused by name, never a default.
    const json empty = mosfet_record("MOS-SPICE-EMPTY", json::object())["semiconductor"]["mosfet"];
    const auto re = Kelvin::spice::mosfet_model(empty, "Q3");
    CHECK(re.tier == Kelvin::spice::Tier::None);
    CHECK(re.refusal == Kelvin::spice::Refusal::MalformedField);
}
