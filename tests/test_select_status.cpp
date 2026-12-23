// Lifecycle status, ONE rule for every family (owner 2026-11-15): under excludeDiscontinued a
// STATED non-production manufacturerInfo.status drops the part; a record stating none is kept,
// "status" joins its unverified list with a 'status not stated' note, and it ranks after the
// parts that state one. Fixtures are verbatim catalogue records (kelvin-public-data, TAS 06fed09):
//  select_status_all/mosfets.ndjson: 1 AOGL68910 (no status, 100 V, 1.05 mOhm)
//   2 XK1R9F10QB (nrnd) 3 BSC012N10NS5 (production, 100 V, 1.2 mOhm) 4 IPI030N10N3 G (obsolete)
//  select_status_all/bjts.ndjson: 1 BD675 (no status, 45 V, hFE >= 750) 2 BC847BHZGT116 (nrnd)
//   3 BCW66KH (obsolete) 4 PMBT6429 (production, 45 V, hFE >= 500)
//  select_status_all/resistors.ndjson (prod catalogue 2026-11-29, ABT #2507): 1 CRT1206-PW-1000ELF
//   (no status, 100 Ohm 0.01 %) 2 1624322-2 (obsolete, 100 Ohm 0.1 %) 3 RS73F1JTTP1000B (production,
//   100 Ohm 0.1 %) 4 MCR100JZHF97R6 (nrnd, 97.6 Ohm 1 %)
//  select_status_all/controllers.ndjson (prod catalogue 2026-11-29, ABT #2507): 1 MAX17501 (no
//   status, buck, states Vref) 2 MAX17401 (obsolete) 3 LM5148-Q1 (production, buck, states Vref)
//   4 ADP2127 (nrnd)
#include <algorithm>
#include <fstream>
#include <cmath>

#include <catch2/catch_test_macros.hpp>

#include "CrossRef.hpp"
#include "KelvinApi.hpp"
#include "Select.hpp"
#include "Views.hpp"

using namespace kelvin;
using json = nlohmann::json;

namespace {
std::string dir(const char* sub) { return std::string(KELVIN_TEST_DIR) + "/fixtures/" + sub; }
std::vector<std::string> mpns(const json& r) {
    std::vector<std::string> out;
    for (const auto& c : r.at("candidates")) out.push_back(c.at("mpn").get<std::string>());
    return out;
}
const json& cand(const json& r, const std::string& mpn) {
    for (const auto& c : r.at("candidates"))
        if (c.at("mpn") == mpn) return c;
    FAIL("candidate " << mpn << " not returned");
    static const json none;
    return none;
}
bool contains(const json& arr, const std::string& s) {
    return arr.is_array() && std::find(arr.begin(), arr.end(), json(s)) != arr.end();
}
bool note_has(const json& c, const std::string& s) {
    if (!c.contains("notes")) return false;
    for (const auto& n : c.at("notes"))
        if (n.get<std::string>().find(s) != std::string::npos) return true;
    return false;
}
uint64_t rej_of(const json& r, const char* k) { return r.at("rejections").value(k, uint64_t{0}); }
}  // namespace

TEST_CASE("select mosfet: no stated status is kept UNVERIFIED and ranks after a stated one",
          "[select][status][mosfet]") {
    api::Engine eng(dir("select_status_all"), "", true);
    const json req = {{"ratedDrainSourceVoltage", 100.0},
                      {"ratedContinuousDrainCurrent", 20.0},
                      {"maximumOnResistance", 0.005}};
    // excludeDiscontinued off: status is no requirement; AOGL68910 (lowest Rds(on), first in
    // the file) leads — the premise that makes the ranking below meaningful.
    json all = eng.select("mosfet", req,
                          {{"includeEnvelope", false}, {"excludeDiscontinued", false},
                           {"tiebreaker", "lowest_rds_on"}});
    REQUIRE(mpns(all).size() == 4);
    CHECK(mpns(all)[0] == "AOGL68910");
    CHECK_FALSE(cand(all, "AOGL68910").contains("unverified"));

    json r = eng.select("mosfet", req, {{"includeEnvelope", false}, {"tiebreaker", "lowest_rds_on"}});
    CHECK(mpns(r) == std::vector<std::string>{"BSC012N10NS5", "AOGL68910"});
    CHECK(rej_of(r, "discontinued") == 2);  // nrnd XK1R9F10QB, obsolete IPI030N10N3 G
    const json& ns = cand(r, "AOGL68910");
    CHECK(contains(ns.at("unverified"), "status"));
    CHECK(note_has(ns, "status not stated"));
    CHECK(ns.at("sortKey").at("statusUnverified") == true);
    CHECK_FALSE(cand(r, "BSC012N10NS5").contains("unverified"));
}

TEST_CASE("select bjt: no stated status is kept UNVERIFIED and ranks after a stated one",
          "[select][status][bjt]") {
    api::Engine eng(dir("select_status_all"), "", true);
    const json req = {{"ratedCollectorEmitterVoltage", 45.0}, {"ratedCollectorCurrent", 0.1}};
    json all = eng.select("bjt", req,
                          {{"includeEnvelope", false}, {"excludeDiscontinued", false},
                           {"tiebreaker", "highest_hfe"}});
    REQUIRE(mpns(all).size() == 4);
    CHECK(mpns(all)[0] == "BD675");  // hFE >= 750 beats 500 when status is no requirement

    json r = eng.select("bjt", req, {{"includeEnvelope", false}, {"tiebreaker", "highest_hfe"}});
    CHECK(mpns(r) == std::vector<std::string>{"PMBT6429", "BD675"});
    CHECK(rej_of(r, "discontinued") == 2);  // nrnd BC847BHZGT116, obsolete BCW66KH
    CHECK(contains(cand(r, "BD675").at("unverified"), "status"));
    CHECK(note_has(cand(r, "BD675"), "status not stated"));
}

// Magnetic best_fit (owner 2026-11-15): the same gate and note, and the lifecycle order
// production < status not stated < stated non-production right after the structural fit.
// select_status_magnetic/magnetics.ndjson (TAS 6bcb7bb, verbatim): 1 SRP1265A-220M (Bourns,
// 22 uH, no status) 2 744043100 (Wuerth, 10 uH, production) 3 NR4018T220M (Taiyo Yuden, 22 uH,
// obsolete). Against 22 uH the two 22 uH parts fit exactly and the production part does not.
TEST_CASE("select magnetic best_fit: production, then status not stated, then a stated "
          "non-production status", "[select][status][magnetic]") {
    api::Engine eng(dir("select_status_magnetic"), "", true);
    const json req = {{"magnetizingInductance", 22e-6}};
    json all = eng.select("magnetic", req,
                          {{"includeEnvelope", false}, {"excludeDiscontinued", false}});
    CHECK(all.at("tiebreaker") == "best_fit");
    CHECK(mpns(all) == std::vector<std::string>{"744043100", "SRP1265A-220M", "NR4018T220M"});
    CHECK(rej_of(all, "discontinued") == 0);
    CHECK_FALSE(cand(all, "SRP1265A-220M").contains("unverified"));  // status is no requirement

    json r = eng.select("magnetic", req, {{"includeEnvelope", false}});
    CHECK(mpns(r) == std::vector<std::string>{"744043100", "SRP1265A-220M"});
    CHECK(rej_of(r, "discontinued") == 1);  // obsolete NR4018T220M
    const json& ns = cand(r, "SRP1265A-220M");
    CHECK(contains(ns.at("unverified"), "status"));
    CHECK(note_has(ns, "status not stated"));
    CHECK(ns.at("sortKey").at("statusUnverified") == true);
    CHECK_FALSE(cand(r, "744043100").contains("unverified"));
}

// Cross-reference lifecycle (owner 2026-11-15): a substitute whose record states no status is
// 'status not stated' (UNVERIFIED), not "not marked production"; a stated non-production status
// keeps the WARN. The browse rows of select_status_all/mosfets.ndjson carry lifecycleStatus and
// the spec blocks are built from them as web/src/crossref.js base() does.
TEST_CASE("crossref lifecycle: status not stated is UNVERIFIED, a stated nrnd warns, a stated obsolete fails",
          "[crossref][status]") {
    api::Engine eng(dir("select_status_all"), "", true);
    const json rows = eng.browse("mosfet", json{{"limit", 10}}).at("rows");
    REQUIRE(rows.size() == 4);
    auto spec = [&](const std::string& mpn) {
        for (const auto& r : rows)
            if (r.at("mpn") == mpn)
                return json{{"mpn", mpn},
                            {"is_production", r.at("is_production")},
                            {"lifecycle_status", r.at("lifecycleStatus")}};
        FAIL("browse row " << mpn << " missing");
        return json();
    };
    CHECK(spec("AOGL68910").at("lifecycle_status").is_null());
    CHECK(spec("XK1R9F10QB").at("lifecycle_status") == "nrnd");
    CHECK(spec("BSC012N10NS5").at("lifecycle_status") == "production");

    const json r = crossref::cross_reference(
        "mosfet", spec("BSC012N10NS5"),
        json::array({spec("AOGL68910"), spec("XK1R9F10QB"), spec("IPI030N10N3 G"),
                     spec("BSC012N10NS5")}));
    auto sub = [&](const std::string& mpn) {
        for (const auto& c : r.at("candidates"))
            if (c.at("mpn") == mpn) return c;
        FAIL("candidate " << mpn << " missing");
        return json();
    };
    auto lifecycle = [](const json& c) {
        for (const auto& p : c.at("params"))
            if (p.at("name") == "lifecycle") return p.at("verdict").get<std::string>();
        return std::string();
    };
    const json ns = sub("AOGL68910");
    CHECK(lifecycle(ns) == "unverified");
    CHECK(note_has(ns, "status not stated"));
    CHECK_FALSE(note_has(ns, "not marked production"));
    // Owner 2026-11-29 (ABT #2616): a stated nrnd keeps the WARN and its note names NRND; a
    // stated obsolete is a FAIL and its note names it.
    CHECK(lifecycle(sub("XK1R9F10QB")) == "warn");
    CHECK(note_has(sub("XK1R9F10QB"), "NRND"));
    CHECK(lifecycle(sub("IPI030N10N3 G")) == "fail");
    CHECK(note_has(sub("IPI030N10N3 G"), "obsolete"));
    CHECK(lifecycle(sub("BSC012N10NS5")) == "");
    // Equal on everything else: the production part ranks ahead of the status-less one.
    CHECK(r.at("candidates")[0].at("mpn") == "BSC012N10NS5");
    CHECK(r.at("candidates")[1].at("mpn") == "AOGL68910");
}

// ---- Unstated BJT / varistor values are NaN, never 0 (owner 2026-11-15) ---------------------
// unstated_nan/ (kelvin-public-data, TAS 06fed09): bjts 1 PBSS4130PANP (no dcCurrentGain, no
// powerDissipation) 2 PMBT6429 (hFE >= 500, Pd stated); varistors 1 V130LA10CP (no
// maxContinuousDcVoltage, no capacitance) 2 B72520T0300K062 (no capacitance) 3
// AVR-M0603C120MTAAB (every value stated).

TEST_CASE("browse bjt / varistor: an unstated value is null, not 0", "[browse][nan][bjt][varistor]") {
    api::Engine eng(dir("unstated_nan"), "", true);
    json b = eng.browse("bjt", json{{"limit", 10}});
    REQUIRE(b.at("rows").size() == 2);
    for (const auto& row : b.at("rows")) {
        if (row.at("mpn") == "PBSS4130PANP") {
            CHECK(row.at("hfe_min").is_null());
            CHECK(row.at("power_dissipation").is_null());
        } else {
            CHECK(row.at("hfe_min").get<double>() == 500.0);
            CHECK(row.at("power_dissipation").is_number());
        }
    }
    json v = eng.browse("varistor", json{{"limit", 10}});
    REQUIRE(v.at("rows").size() == 3);
    for (const auto& row : v.at("rows")) {
        if (row.at("mpn") == "V130LA10CP") {
            CHECK(row.at("max_continuous_dc_voltage").is_null());
            CHECK(row.at("capacitance").is_null());
            CHECK(row.at("clamping_voltage").is_number());
        } else if (row.at("mpn") == "B72520T0300K062") {
            CHECK(row.at("capacitance").is_null());
            CHECK(row.at("max_continuous_dc_voltage").get<double>() == 38.0);
        } else {
            CHECK(row.at("capacitance").is_number());
        }
    }
    // A numeric filter never matches an unstated value (it used to match 0 in [0, x]).
    json f = eng.browse("varistor",
                        json{{"filters", {{"capacitance", {{"min", 0.0}, {"max", 1.0}}}}}, {"limit", 10}});
    CHECK(f.at("rows").size() == 1);
}

TEST_CASE("select bjt / varistor: an unstated gated value is its own rejection, never 0",
          "[select][nan][bjt][varistor]") {
    api::Engine eng(dir("unstated_nan"), "", true);
    const json opt = {{"includeEnvelope", false}};
    json b = eng.select("bjt", {{"ratedCollectorEmitterVoltage", 20.0}, {"ratedCollectorCurrent", 0.1}},
                        {{"includeEnvelope", false}, {"tiebreaker", "highest_hfe"}});
    CHECK(mpns(b) == std::vector<std::string>{"PMBT6429", "PBSS4130PANP"});  // unstated hFE last
    CHECK(cand(b, "PBSS4130PANP").at("margins").at("hfe").is_null());
    json bh = eng.select("bjt", {{"ratedCollectorEmitterVoltage", 20.0}, {"ratedCollectorCurrent", 0.1},
                                 {"minimumDcCurrentGain", 100.0}}, opt);
    CHECK(mpns(bh) == std::vector<std::string>{"PMBT6429"});
    CHECK(rej_of(bh, "hfe_unstated") == 1);

    json v = eng.select("varistor", {{"ratedContinuousVoltage", 5.0}},
                        {{"includeEnvelope", false}, {"tiebreaker", "lowest_capacitance"}});
    CHECK(mpns(v) == std::vector<std::string>{"AVR-M0603C120MTAAB", "B72520T0300K062"});
    CHECK(rej_of(v, "vc_unstated") == 1);  // V130LA10CP states no Vdc
    CHECK(rej_of(v, "vc_low") == 0);
}

// ---- Unstated IGBT Vce(sat) / resistor power rating are NaN, never 0 (owner 2026-11-15) -----
// unstated_nan_v24/: NO catalogue record lacks these fields (TAS 6bcb7bb: all 2317 IGBTs state
// collectorEmitterSaturation, all 1324715 resistors powerRating), so line 1 of each file is a
// real record (tests/fixtures/igbts.ndjson FP50R12KT4, resistors.ndjson RC1206FR-102RL) with
// that ONE field deleted; line 2 is a real record unchanged (IRGP35B60PD Vce(sat) 2.0 V,
// RC2512FK-079R1L 1 W).
TEST_CASE("unstated IGBT Vce(sat) and resistor power rating are NaN, never 0",
          "[select][nan][igbt][resistor]") {
    std::ifstream fi(dir("unstated_nan_v24") + "/igbts.ndjson");
    std::string l1, l2;
    REQUIRE(std::getline(fi, l1));
    REQUIRE(std::getline(fi, l2));
    const auto g1 = extract_igbt(json::parse(l1));
    const auto g2 = extract_igbt(json::parse(l2));
    REQUIRE((g1 && g2));
    CHECK(std::isnan(g1->vce_sat));
    CHECK(g2->vce_sat == 2.0);

    api::Engine eng(dir("unstated_nan_v24"), "", true);
    const json req = {{"ratedCollectorEmitterVoltage", 600.0}, {"ratedCollectorCurrent", 30.0}};
    const json r = eng.select("igbt", req,
                              {{"includeEnvelope", false}, {"tiebreaker", "lowest_vce_sat"}});
    // The unstated Vce(sat) sorts LAST, not first as the 0 it used to hold.
    CHECK(mpns(r) == std::vector<std::string>{"IRGP35B60PD", "FP50R12KT4"});
    // A Vce(sat) ceiling rejects it: what is not stated cannot pass a limit (ABT #3938, owner
    // 2026-12-23; it used to pass). The other part states 2.0 V, so nothing is left at 1.9 V.
    try {
        eng.select("igbt", {{"ratedCollectorEmitterVoltage", 600.0},
                            {"ratedCollectorCurrent", 30.0},
                            {"maximumSaturationVoltage", 1.9}},
                   {{"includeEnvelope", false}});
        FAIL("expected NoCandidates");
    } catch (const NoCandidates& e) {
        CHECK(e.rejections.at("vce_sat_high") == 1);
        CHECK(e.rejections.at("vce_sat_unstated") == 1);
    }
    const json bi = eng.browse("igbt", json{{"limit", 10}});
    for (const auto& row : bi.at("rows"))
        if (row.at("mpn") == "FP50R12KT4") CHECK(row.at("vce_sat").is_null());
    CHECK(eng.browse("igbt", json{{"filters", {{"vce_sat", {{"min", 0.0}}}}}})
              .at("total") == 1);

    std::ifstream fr(dir("unstated_nan_v24") + "/resistors.ndjson");
    REQUIRE(std::getline(fr, l1));
    REQUIRE(std::getline(fr, l2));
    const auto r1 = extract_resistor(json::parse(l1));
    const auto r2 = extract_resistor(json::parse(l2));
    REQUIRE((r1 && r2));
    CHECK(std::isnan(r1->power_rating));
    CHECK(r2->power_rating == 1.0);
    const json br = eng.browse("resistor", json{{"limit", 10}});
    for (const auto& row : br.at("rows"))
        if (row.at("mpn") == "RC1206FR-102RL") CHECK(row.at("power_rating").is_null());
    CHECK(eng.browse("resistor", json{{"filters", {{"power_rating", {{"min", 0.0}}}}}})
              .at("total") == 1);
}

// ABT #2507: the resistor and controller selectors took no part in the lifecycle rule — a part
// stating no status ranked first (CRT1206-PW-1000ELF on 100 Ohm in Heaviside's golden) and a
// stated obsolete / nrnd part was offered. Same rule as every other family now.
TEST_CASE("select resistor: no stated status is kept UNVERIFIED and ranks after a stated one",
          "[select][status][resistor]") {
    api::Engine eng(dir("select_status_all"), "", true);
    const json req = {{"resistance", 100.0}, {"tolerance", 0.01}};
    // Premise: with status no requirement the tightest tolerance leads — the no-status part.
    json all = eng.select("resistor", req,
                          {{"includeEnvelope", false}, {"excludeDiscontinued", false},
                           {"maxValueDeviation", 0.05}});
    REQUIRE(mpns(all) == std::vector<std::string>{"CRT1206-PW-1000ELF", "1624322-2",
                                                  "RS73F1JTTP1000B", "MCR100JZHF97R6"});
    CHECK_FALSE(cand(all, "CRT1206-PW-1000ELF").contains("unverified"));

    json r = eng.select("resistor", req, {{"includeEnvelope", false}, {"maxValueDeviation", 0.05}});
    CHECK(mpns(r) == std::vector<std::string>{"RS73F1JTTP1000B", "CRT1206-PW-1000ELF"});
    CHECK(rej_of(r, "discontinued") == 2);  // obsolete 1624322-2, nrnd MCR100JZHF97R6
    const json& ns = cand(r, "CRT1206-PW-1000ELF");
    CHECK(contains(ns.at("unverified"), "status"));
    CHECK(note_has(ns, "status not stated"));
    CHECK(ns.at("sortKey").at("statusUnverified") == true);
    CHECK_FALSE(cand(r, "RS73F1JTTP1000B").contains("unverified"));
}

TEST_CASE("select controller: no stated status is kept UNVERIFIED and ranks after a stated one",
          "[select][status][controller]") {
    api::Engine eng(dir("select_status_all"), "", true);
    const json opts = {{"includeEnvelope", false}, {"topology", "buck"},
                       {"inputVoltage", 12.0}, {"switchingFrequency", 500e3}};
    // Premise: with status no requirement the two Vref-stating buck controllers lead, in file
    // order — the no-status MAX17501 first.
    json o_all = opts;
    o_all["excludeDiscontinued"] = false;
    json all = eng.select("controller", json::object(), o_all);
    REQUIRE(mpns(all).size() == 4);
    REQUIRE(mpns(all)[0] == "MAX17501");
    REQUIRE(mpns(all)[1] == "LM5148-Q1");
    CHECK_FALSE(cand(all, "MAX17501").contains("unverified"));

    json r = eng.select("controller", json::object(), opts);
    CHECK(mpns(r) == std::vector<std::string>{"LM5148-Q1", "MAX17501"});
    CHECK(rej_of(r, "discontinued") == 2);  // obsolete MAX17401, nrnd ADP2127
    const json& ns = cand(r, "MAX17501");
    CHECK(contains(ns.at("unverified"), "status"));
    CHECK(note_has(ns, "status not stated"));
    CHECK(ns.at("sortKey").at("statusUnverified") == true);
    CHECK_FALSE(cand(r, "LM5148-Q1").contains("unverified"));
}

// ABT #2508 (owner 2026-11-29): a STATED multi-die MOSFET (dual / complementary / array) is
// separate switches in one package and does not fill a one-switch slot unless the request sets
// allowMultiDie (then it is offered, labelled — owner 2026-11-13 V3). select_dies/mosfets.ndjson (prod catalogue 2026-11-29, verbatim):
// 1 AON7810 (dual, independent, 30 V, 14 mOhm per die) 2 AON7410 (single, 30 V, 20 mOhm).
TEST_CASE("select mosfet: a multi-die part is rejected unless the request asks for it",
          "[select][mosfet][dies]") {
    api::Engine eng(dir("select_dies"), "", true);
    const json req = {{"ratedDrainSourceVoltage", 30.0},
                      {"ratedContinuousDrainCurrent", 2.0},
                      {"maximumOnResistance", 0.05}};
    const json base = {{"includeEnvelope", false}, {"tiebreaker", "lowest_rds_on"}};
    // Premise: with multi-die parts allowed, AON7810 passes every other gate and has the lower
    // Rds(on), so without the die rule it leads a one-switch selection.
    json o_allow = base;
    o_allow["allowMultiDie"] = true;
    json d = eng.select("mosfet", req, o_allow);
    REQUIRE(mpns(d) == std::vector<std::string>{"AON7810", "AON7410"});
    CHECK(rej_of(d, "multi_die") == 0);

    json r = eng.select("mosfet", req, base);
    CHECK(mpns(r) == std::vector<std::string>{"AON7410"});
    CHECK(rej_of(r, "multi_die") == 1);
}
