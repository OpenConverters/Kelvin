// [requirements-strict] ABT #3693: the requirement readers refuse what they cannot apply, with a
// typed reason, instead of dropping it or filling a default.
//   1. a designRequirements key the selector does not read is refused (UnknownRequirement);
//   2. the resistor's tolerance limit applies only when stated (no 5 % default);
//   3. a magnetic inductance (or turns ratio) that is given but unreadable is refused;
//   4. the resistor's powerRating is read and gates the candidates;
//   5. every refusal carries an InvalidReason (asserted here; messages are for people);
//   6. the Kirchhoff limits Kelvin's rows hold are gated, not refused (decision 2026-12-21):
//      diode maximumForwardVoltage (on its current basis) and maximumReverseRecoveryTime,
//      capacitor maximumEsr, mosfet maximumJunctionTemperature. A record not stating the value
//      is rejected under its own *_unstated reason, never passed.
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Requirements.hpp"
#include "Select.hpp"

using namespace kelvin;
using nlohmann::json;

namespace {
// The reason a call refused with; fails the test if it did not refuse.
template <class F>
InvalidReason reason_of(F&& f) {
    try {
        f();
    } catch (const InvalidOptions& e) {
        return e.reason;
    }
    FAIL("expected InvalidOptions");
    return InvalidReason::Unclassified;
}

ResistorRow res_row(const std::string& mpn, double ohms, double tol, double power, uint32_t line) {
    ResistorRow r;
    r.mpn = mpn;
    r.manufacturer = "M";
    r.status = "production";
    r.resistance = ohms;
    r.tolerance = tol;
    r.power_rating = power;
    r.lineno = line;
    return r;
}
}  // namespace

TEST_CASE("strict requirements: a key the selector does not read is refused, not ignored",
          "[requirements-strict]") {
    const json mosfet = {{"ratedDrainSourceVoltage", 100.0},
                         {"ratedContinuousDrainCurrent", 10.0},
                         {"maximumOnResistance", 0.01}};
    // Accepted as is, and with the labels that impose no limit.
    CHECK_NOTHROW(mosfet_constraints(mosfet, std::nullopt));
    json labelled = mosfet;
    labelled["name"] = "Q1";
    labelled["role"] = "mainSwitch";
    labelled["deviceType"] = "mosfet";
    labelled["channel"] = "nChannel";
    CHECK_NOTHROW(mosfet_constraints(labelled, std::nullopt));
    // A schema limit the selector cannot apply, and a misspelling, are both refused.
    json pd = mosfet;
    pd["maximumPowerDissipation"] = 2.0;  // a SAS limit the mosfet selector does not apply
    CHECK(reason_of([&] { mosfet_constraints(pd, std::nullopt); }) ==
          InvalidReason::UnknownRequirement);
    json typo = mosfet;
    typo["maximumOnResistence"] = 0.005;
    CHECK(reason_of([&] { mosfet_constraints(typo, std::nullopt); }) ==
          InvalidReason::UnknownRequirement);
    // deviceType must name the family it is sent to.
    json wrong = mosfet;
    wrong["deviceType"] = "diode";
    CHECK(reason_of([&] { mosfet_constraints(wrong, std::nullopt); }) ==
          InvalidReason::InvalidValue);
    // null counts as not given.
    json nul = mosfet;
    nul["maximumPowerDissipation"] = nullptr;
    CHECK_NOTHROW(mosfet_constraints(nul, std::nullopt));

    // One per family reader.
    CHECK(reason_of([] {
              diode_constraints({{"ratedReverseVoltage", 100.0}, {"ratedForwardCurrent", 1.0},
                                 {"maximumReverseRecoveryCharge", 5e-8}});
          }) == InvalidReason::UnknownRequirement);
    CHECK(reason_of([] {
              capacitor_constraints({{"capacitance", 1e-6}, {"ratedVoltage", 50.0},
                                     {"maximumEsl", 1e-8}});
          }) == InvalidReason::UnknownRequirement);
    CHECK(reason_of([] {
              resistor_constraints({{"resistance", 1000.0}, {"tolerence", 0.01}});
          }) == InvalidReason::UnknownRequirement);
    CHECK(reason_of([] {
              igbt_constraints({{"ratedCollectorEmitterVoltage", 600.0},
                                {"ratedCollectorCurrent", 10.0}, {"maximumGateCharge", 1e-7}});
          }) == InvalidReason::UnknownRequirement);
    CHECK(reason_of([] {
              bjt_constraints({{"ratedCollectorEmitterVoltage", 45.0},
                               {"ratedCollectorCurrent", 0.1}, {"transitionFrequency", 1e8}});
          }) == InvalidReason::UnknownRequirement);
    CHECK(reason_of([] {
              varistor_constraints({{"ratedContinuousVoltage", 275.0}, {"ratedVoltage", 275.0}});
          }) == InvalidReason::UnknownRequirement);
    CHECK(reason_of([] {
              connector_constraints({{"positions", 4}, {"pitch", 2.54e-3}});
          }) == InvalidReason::UnknownRequirement);
    CHECK(reason_of([] {
              timing_constraints({{"frequency", 16e6}, {"maximumFrequencyDeviation", 0.0},
                                  {"agingPerYear", 3e-6}});
          }) == InvalidReason::UnknownRequirement);
    CHECK(reason_of([] {
              analog_constraints({{"deviceType", "operationalAmplifier"}, {"noiseDensity", 1e-8}});
          }) == InvalidReason::UnknownRequirement);
    CHECK(reason_of([] {
              magnetic_constraints({{"magnetizingInductance", 1e-5}, {"insulation", json::object()}});
          }) == InvalidReason::UnknownRequirement);
    CHECK(reason_of([] {
              controller_constraints({{"category", "pwmController"}, {"maximumFrequency", 1e6}},
                                     "buck", 48.0, 2e5);
          }) == InvalidReason::UnknownRequirement);
}

TEST_CASE("strict requirements: missing and malformed inputs carry their reasons",
          "[requirements-strict]") {
    CHECK(reason_of([] {
              mosfet_constraints({{"ratedDrainSourceVoltage", 100.0}}, std::nullopt);
          }) == InvalidReason::MissingRequirement);
    CHECK(reason_of([] {
              mosfet_constraints({{"ratedDrainSourceVoltage", "100 V"},
                                  {"ratedContinuousDrainCurrent", 10.0},
                                  {"maximumOnResistance", 0.01}},
                                 std::nullopt);
          }) == InvalidReason::InvalidValue);
    CHECK(reason_of([] { resistor_constraints(json::object()); }) ==
          InvalidReason::MissingRequirement);
    CHECK(reason_of([] { resistor_constraints({{"resistance", {{"nominal", "1k"}}}}); }) ==
          InvalidReason::InvalidValue);
    // An optional limit given with the wrong type is refused, no longer skipped.
    CHECK(reason_of([] {
              capacitor_constraints({{"capacitance", 1e-6}, {"ratedVoltage", 50.0},
                                     {"minimumRippleCurrent", "2 A"}});
          }) == InvalidReason::InvalidValue);
    CHECK(reason_of([] {
              resistor_constraints({{"resistance", 1000.0}, {"tolerance", "1%"}});
          }) == InvalidReason::InvalidValue);
    CHECK(reason_of([] { analog_constraints({{"minimumSlewRate", 1e6}}); }) ==
          InvalidReason::MissingRequirement);
    CHECK(reason_of([] { mosfet_constraints(json::array(), std::nullopt); }) ==
          InvalidReason::InvalidValue);
}

TEST_CASE("strict requirements: resistor tolerance limit only when stated (no 5 % default)",
          "[requirements-strict]") {
    auto none = resistor_constraints({{"resistance", 1000.0}});
    CHECK_FALSE(none.max_tolerance.has_value());
    auto given = resistor_constraints({{"resistance", 1000.0}, {"tolerance", 0.01}});
    REQUIRE(given.max_tolerance.has_value());
    CHECK(*given.max_tolerance == 0.01);

    // Through the selector: with no limit, a 10 % part and a part stating no tolerance pass; the
    // tightest stated tolerance ranks first and the unstated one last.
    Shard<ResistorRow> sh;
    sh.rows.push_back(res_row("R-10PCT", 1000.0, 0.10, 0.1, 1));
    sh.rows.push_back(res_row("R-NOTOL", 1000.0, kNaN(), 0.1, 2));
    sh.rows.push_back(res_row("R-1PCT", 1000.0, 0.01, 0.1, 3));
    sh.meta.source_line_count = 3;
    json r = select_resistor(sh, none);
    REQUIRE(r.at("candidates").size() == 3);
    CHECK(r["candidates"][0]["mpn"] == "R-1PCT");
    CHECK(r["candidates"][1]["mpn"] == "R-10PCT");
    CHECK(r["candidates"][2]["mpn"] == "R-NOTOL");
    // A stated limit still rejects the loose and the unstated ones, each under its reason.
    json g = select_resistor(sh, given);
    REQUIRE(g.at("candidates").size() == 1);
    CHECK(g["candidates"][0]["mpn"] == "R-1PCT");
    CHECK(g["rejections"].value("tolerance_loose", 0) == 1);
    CHECK(g["rejections"].value("tolerance_unknown", 0) == 1);
}

TEST_CASE("strict requirements: resistor powerRating is read and gates the candidates",
          "[requirements-strict]") {
    auto c = resistor_constraints({{"resistance", 1000.0}, {"powerRating", 0.25}});
    REQUIRE(c.power_min.has_value());
    CHECK(*c.power_min == 0.25);
    CHECK(reason_of([] { resistor_constraints({{"resistance", 1000.0}, {"powerRating", 0.0}}); }) ==
          InvalidReason::InvalidValue);

    Shard<ResistorRow> sh;
    sh.rows.push_back(res_row("R-0W1", 1000.0, 0.01, 0.1, 1));      // below: fails
    sh.rows.push_back(res_row("R-NOPWR", 1000.0, 0.01, kNaN(), 2)); // unstated: cannot be shown
    sh.rows.push_back(res_row("R-0W5", 1000.0, 0.01, 0.5, 3));      // meets it
    sh.rows.push_back(res_row("R-0W25", 1000.0, 0.01, 0.25, 4));    // exactly meets it
    sh.meta.source_line_count = 4;
    json r = select_resistor(sh, c);
    REQUIRE(r.at("candidates").size() == 2);
    CHECK(r["candidates"][0]["mpn"] == "R-0W5");
    CHECK(r["candidates"][1]["mpn"] == "R-0W25");
    CHECK(r["rejections"].value("power_low", 0) == 1);
    CHECK(r["rejections"].value("power_unstated", 0) == 1);
}

TEST_CASE("strict requirements: magnetic refuses an inductance or turns ratio it cannot read",
          "[requirements-strict]") {
    // Readable: the target is set.
    auto ok = magnetic_constraints({{"magnetizingInductance", {{"nominal", 1e-5}}}});
    REQUIRE(ok.target_inductance.has_value());
    // A spec-less seed is still accepted (nothing given, nothing refused).
    CHECK_NOTHROW(magnetic_constraints(json::object()));
    // Given but unreadable: refused, no longer ranked as if no inductance had been asked for.
    CHECK(reason_of([] { magnetic_constraints({{"magnetizingInductance", "10uH"}}); }) ==
          InvalidReason::InvalidValue);
    CHECK(reason_of([] {
              magnetic_constraints({{"magnetizingInductance", {{"nominal", "x"}}}});
          }) == InvalidReason::InvalidValue);
    CHECK(reason_of([] { magnetic_constraints({{"inductance", json::object()}}); }) ==
          InvalidReason::InvalidValue);
    CHECK(reason_of([] { magnetic_constraints({{"magnetizingInductance", -1e-5}}); }) ==
          InvalidReason::InvalidValue);
    CHECK(reason_of([] {
              magnetic_constraints({{"magnetizingInductance", 1e-5},
                                    {"turnsRatios", json::array({"1:2"})}});
          }) == InvalidReason::InvalidValue);
    CHECK(reason_of([] {
              magnetic_constraints({{"magnetizingInductance", 1e-5}, {"turnsRatios", 2.0}});
          }) == InvalidReason::InvalidValue);
    CHECK(reason_of([] { magnetic_constraints({{"peakCurrent", "3 A"}}); }) ==
          InvalidReason::InvalidValue);
}

// ---- decision 1 (2026-12-21): the gates for the Kirchhoff limits Kelvin's rows hold ----------
namespace {
template <class Row>
Row part(Row r, const char* mpn, const char* manufacturer, uint32_t line) {
    r.mpn = mpn;
    r.manufacturer = manufacturer;
    r.status = "production";
    r.lineno = line;
    return r;
}
DiodeRow diode_row(const char* mpn, const char* mfr, uint32_t line, double vrrm, double if_avg,
                   double vf, double vf_at, double trr) {
    DiodeRow d;
    d.vrrm_rated = vrrm;
    d.if_avg_rated = if_avg;
    d.vf_typ = vf;
    d.vf_test_current = vf_at;
    d.trr = trr;
    d.technology = "ultrafast";
    return part(d, mpn, mfr, line);
}
std::vector<std::string> mpns_of(const json& r) {
    std::vector<std::string> v;
    for (const auto& c : r.at("candidates")) v.push_back(c.at("mpn").get<std::string>());
    std::sort(v.begin(), v.end());
    return v;
}
}  // namespace

TEST_CASE("strict requirements: the Kirchhoff limits are read, typed and validated",
          "[requirements-strict]") {
    auto d = diode_constraints({{"ratedReverseVoltage", 600.0}, {"ratedForwardCurrent", 3.0},
                                {"maximumForwardVoltage", 1.3},
                                {"maximumReverseRecoveryTime", 6e-8}});
    REQUIRE(d.vf_max.has_value());
    CHECK(*d.vf_max == 1.3);
    REQUIRE(d.trr_max.has_value());
    CHECK(*d.trr_max == 6e-8);
    auto bare = diode_constraints({{"ratedReverseVoltage", 600.0}, {"ratedForwardCurrent", 3.0}});
    CHECK_FALSE(bare.vf_max.has_value());
    CHECK_FALSE(bare.trr_max.has_value());
    auto cap = capacitor_constraints({{"capacitance", {{"nominal", 1e-3}}}, {"ratedVoltage", 35.0},
                                      {"maximumEsr", 0.03}});
    REQUIRE(cap.esr_max.has_value());
    CHECK(*cap.esr_max == 0.03);
    auto fet = mosfet_constraints({{"ratedDrainSourceVoltage", 400.0},
                                   {"ratedContinuousDrainCurrent", 10.0},
                                   {"maximumOnResistance", 0.08},
                                   {"maximumJunctionTemperature", 125.0}},
                                  std::nullopt);
    REQUIRE(fet.tj_required.has_value());
    CHECK(*fet.tj_required == 125.0);
    // Given with the wrong type or out of range: refused, never skipped.
    CHECK(reason_of([] {
              diode_constraints({{"ratedReverseVoltage", 600.0}, {"ratedForwardCurrent", 3.0},
                                 {"maximumForwardVoltage", "1.3 V"}});
          }) == InvalidReason::InvalidValue);
    CHECK(reason_of([] {
              diode_constraints({{"ratedReverseVoltage", 600.0}, {"ratedForwardCurrent", 3.0},
                                 {"maximumForwardVoltage", 0.0}});
          }) == InvalidReason::InvalidValue);
    CHECK(reason_of([] {
              diode_constraints({{"ratedReverseVoltage", 600.0}, {"ratedForwardCurrent", 3.0},
                                 {"maximumReverseRecoveryTime", -1e-9}});
          }) == InvalidReason::InvalidValue);
    CHECK(reason_of([] {
              capacitor_constraints({{"capacitance", 1e-3}, {"ratedVoltage", 35.0},
                                     {"maximumEsr", 0.0}});
          }) == InvalidReason::InvalidValue);
    CHECK(reason_of([] {
              mosfet_constraints({{"ratedDrainSourceVoltage", 400.0},
                                  {"ratedContinuousDrainCurrent", 10.0},
                                  {"maximumOnResistance", 0.08},
                                  {"maximumJunctionTemperature", "125 C"}},
                                 std::nullopt);
          }) == InvalidReason::InvalidValue);
}

TEST_CASE("strict requirements: diode maximumForwardVoltage gates on the rated-current basis",
          "[requirements-strict]") {
    // 600 V / 3 A rectifier, Vf <= 1.3 V at 3 A (SAS: "V_F at the rated current").
    auto c = diode_constraints({{"ratedReverseVoltage", 600.0}, {"ratedForwardCurrent", 3.0},
                                {"maximumForwardVoltage", 1.3}});
    Shard<DiodeRow> sh;
    // TAS values: MURS360 1.25 V at 3 A, ES3J 1.7 V at 3 A.
    sh.rows.push_back(diode_row("MURS360", "onsemi", 1, 600, 3, 1.25, 3, 5e-8));      // pass
    sh.rows.push_back(diode_row("ES3J", "onsemi", 2, 600, 3, 1.7, 3, 3.5e-8));        // vf_high
    // 1.25 V stated at 4 A: Vf rises with If, so at 3 A it is lower still -> proven pass.
    sh.rows.push_back(diode_row("D-1V25-AT-4A", "ACME", 3, 650, 4, 1.25, 4, 2e-8));
    // 1.0 V stated at 1 A: says nothing about Vf at 3 A.
    sh.rows.push_back(diode_row("D-1V0-AT-1A", "ACME", 4, 600, 3, 1.0, 1, 3e-8));
    // 1.4 V stated at 6 A: over the limit, but at a higher current: not decided on record.
    sh.rows.push_back(diode_row("D-1V4-AT-6A", "ACME", 5, 600, 6, 1.4, 6, 3e-8));
    // 1.6 V stated at 2 A: over the limit at a LOWER current -> proven fail.
    sh.rows.push_back(diode_row("D-1V6-AT-2A", "ACME", 6, 600, 3, 1.6, 2, 3e-8));
    // Vf stated with no test current, and no Vf at all.
    sh.rows.push_back(diode_row("D-1V1-NO-AT", "ACME", 7, 600, 3, 1.1, kNaN(), 3e-8));
    sh.rows.push_back(diode_row("D-NO-VF", "ACME", 8, 600, 3, kNaN(), kNaN(), 3e-8));
    sh.meta.source_line_count = sh.rows.size();
    json r = select_diode(sh, c, DiodeTiebreaker::LowestVf);
    CHECK(mpns_of(r) == std::vector<std::string>{"D-1V25-AT-4A", "MURS360"});
    const json& rej = r.at("rejections");
    CHECK(rej.value("vf_high", 0) == 2);
    CHECK(rej.value("vf_basis_mismatch", 0) == 2);
    CHECK(rej.value("vf_basis_unstated", 0) == 1);
    CHECK(rej.value("vf_unstated", 0) == 1);
    // Without the limit every one of them is a candidate.
    auto bare = diode_constraints({{"ratedReverseVoltage", 600.0}, {"ratedForwardCurrent", 3.0}});
    CHECK(select_diode(sh, bare, DiodeTiebreaker::LowestVf).at("candidates").size() == 8);
    // The unstated ones alone: no candidate, never passed.
    Shard<DiodeRow> only;
    only.rows = {sh.rows[6], sh.rows[7]};
    only.meta.source_line_count = 2;
    CHECK_THROWS_AS(select_diode(only, c, DiodeTiebreaker::LowestVf), NoCandidates);
}

TEST_CASE("strict requirements: diode maximumReverseRecoveryTime gates as stated",
          "[requirements-strict]") {
    auto c = diode_constraints({{"ratedReverseVoltage", 600.0}, {"ratedForwardCurrent", 3.0},
                                {"maximumReverseRecoveryTime", 5e-8}});
    Shard<DiodeRow> sh;
    sh.rows.push_back(diode_row("MURS360", "onsemi", 1, 600, 3, 1.25, 3, 5e-8));   // = limit
    sh.rows.push_back(diode_row("ES3J", "onsemi", 2, 600, 3, 1.7, 3, 3.5e-8));     // below
    sh.rows.push_back(diode_row("UF5408", "Vishay", 3, 1000, 3, 1.7, 3, 7.5e-8));  // trr_high
    sh.rows.push_back(diode_row("D-SIC-0TRR", "ACME", 4, 650, 4, 1.5, 4, 0.0));    // stated 0
    sh.rows.push_back(diode_row("D-NO-TRR", "ACME", 5, 600, 3, 1.1, 3, kNaN()));   // unstated
    sh.meta.source_line_count = sh.rows.size();
    json r = select_diode(sh, c, DiodeTiebreaker::LowestVf);
    CHECK(mpns_of(r) == std::vector<std::string>{"D-SIC-0TRR", "ES3J", "MURS360"});
    CHECK(r.at("rejections").value("trr_high", 0) == 1);
    CHECK(r.at("rejections").value("trr_unstated", 0) == 1);
}

TEST_CASE("strict requirements: capacitor maximumEsr gates, an unstated ESR is rejected",
          "[requirements-strict]") {
    auto c = capacitor_constraints({{"capacitance", {{"nominal", 1e-3}}}, {"ratedVoltage", 35.0},
                                    {"maximumEsr", 0.03}});
    auto cap = [](const char* mpn, uint32_t line, double v, double esr) {
        CapacitorRow x;
        x.capacitance = 1e-3;
        x.v_rated = v;
        x.esr = esr;
        x.esr_frequency = std::isnan(esr) ? kNaN() : 1e5;
        x.technology = "aluminum-electrolytic-wet";
        return part(x, mpn, "Nichicon", line);
    };
    Shard<CapacitorRow> sh;
    // TAS values (ESR at 100 kHz): UPW1V102MHD 0.030, UHE1V102MHD 0.027, UPW1H102MHD 0.034.
    sh.rows.push_back(cap("UPW1V102MHD", 1, 35, 0.030));   // = limit
    sh.rows.push_back(cap("UHE1V102MHD", 2, 35, 0.027));   // below
    sh.rows.push_back(cap("UPW1H102MHD", 3, 50, 0.034));   // esr_high
    sh.rows.push_back(cap("C-NO-ESR", 4, 50, kNaN()));     // esr_unstated
    sh.meta.source_line_count = sh.rows.size();
    json r = select_capacitor(sh, c, CapacitorTiebreaker::LowestEsr);
    CHECK(mpns_of(r) == std::vector<std::string>{"UHE1V102MHD", "UPW1V102MHD"});
    CHECK(r.at("rejections").value("esr_high", 0) == 1);
    CHECK(r.at("rejections").value("esr_unstated", 0) == 1);
    auto bare = capacitor_constraints({{"capacitance", {{"nominal", 1e-3}}}, {"ratedVoltage", 35.0}});
    CHECK(select_capacitor(sh, bare, CapacitorTiebreaker::LowestEsr).at("candidates").size() == 4);
}

TEST_CASE("strict requirements: mosfet maximumJunctionTemperature gates on the stated Tj max",
          "[requirements-strict]") {
    auto c = mosfet_constraints({{"ratedDrainSourceVoltage", 400.0},
                                 {"ratedContinuousDrainCurrent", 10.0},
                                 {"maximumOnResistance", 0.08},
                                 {"maximumJunctionTemperature", 125.0}},
                                std::nullopt);
    auto fet = [](const char* mpn, uint32_t line, double tj) {
        MosfetRow m;
        m.technology = "GaN";
        m.vds_rated = 600;
        m.id_continuous = 12;
        m.rds_on = 0.07;
        m.tj_max = tj;
        return part(m, mpn, "Texas Instruments", line);
    };
    Shard<MosfetRow> sh;
    sh.rows.push_back(fet("LMG3410R070", 1, 150));   // TAS: Tj max 150 degC
    sh.rows.push_back(fet("FET-TJ-125", 2, 125));    // = requirement
    sh.rows.push_back(fet("FET-TJ-110", 3, 110));    // tj_max_low
    sh.rows.push_back(fet("FET-NO-TJ", 4, kNaN()));  // tj_max_unstated
    sh.meta.source_line_count = sh.rows.size();
    json r = select_mosfet(sh, c, MosfetTiebreaker::LowestRdsOn);
    CHECK(mpns_of(r) == std::vector<std::string>{"FET-TJ-125", "LMG3410R070"});
    CHECK(r.at("rejections").value("tj_max_low", 0) == 1);
    CHECK(r.at("rejections").value("tj_max_unstated", 0) == 1);
    auto bare = mosfet_constraints({{"ratedDrainSourceVoltage", 400.0},
                                    {"ratedContinuousDrainCurrent", 10.0},
                                    {"maximumOnResistance", 0.08}},
                                   std::nullopt);
    CHECK(select_mosfet(sh, bare, MosfetTiebreaker::LowestRdsOn).at("candidates").size() == 4);
}
