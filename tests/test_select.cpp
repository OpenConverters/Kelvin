// [select] Targeted selector behaviours the golden can't easily pin: the Coss total-loss
// steer (abt #64), the MOSFET evidence tier, MLCC ESR=0-is-best, the diode no-evidence-tier
// asymmetry, and rejection-histogram order.
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "Index.hpp"
#include "Select.hpp"
#include "TempDir.hpp"

using namespace kelvin;

namespace {
// Full-precision double formatter (std::to_string would flatten 875e-12 to "0.000000").
std::string num(double v) {
    std::ostringstream os;
    os.precision(17);
    os << v;
    return os.str();
}

// Rich mosfet line with coss + optional qg/datasheet.
std::string mosfet(const std::string& mpn, double vds, double id, double rds, double qg, double coss,
                   const std::string& url = "https://acme.com/x.pdf") {
    std::string qg_field = qg >= 0 ? (",\"totalGateCharge\":" + num(qg)) : "";
    return "{\"semiconductor\":{\"mosfet\":{\"manufacturerInfo\":{\"name\":\"ACME\",\"reference\":\"" +
           mpn + "\",\"status\":\"production\",\"datasheetUrl\":\"" + url +
           "\",\"datasheetInfo\":{\"part\":{\"technology\":\"Si\"},\"electrical\":{"
           "\"drainSourceVoltage\":" +
           num(vds) + ",\"continuousDrainCurrent\":" + num(id) + ",\"onResistance\":" + num(rds) +
           ",\"outputCapacitance\":" + num(coss) + qg_field + "}}}}}}";
}

Shard<MosfetRow> shard_from(const std::vector<std::string>& lines) {
    // Build a shard from in-memory lines by writing a temp file (reuses the real parser).
    const kelvin_test::TempDir tmp;
    const std::string path = tmp.file("select_tmp.ndjson");
    {
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        for (auto& l : lines) f << l << "\n";
    }
    auto s = build_mosfet_shard(path);
    std::remove(path.c_str());
    return s;
}
}  // namespace

TEST_CASE("select: Coss total-loss steers away from the high-Coss part (abt #64)", "[select][mosfet]") {
    // At 400 V / low current, the low-Rds part has huge Coss; total-loss must prefer the low-Coss
    // part even though LOWEST_RDS_ON would take the other.
    auto shard = shard_from({
        mosfet("LOW_RDS_HIGH_COSS", 650, 20, 0.00625, 50e-9, 875e-12),
        mosfet("HIGH_RDS_LOW_COSS", 650, 10, 0.070, 30e-9, 90e-12),
    });
    MosfetConstraints c;
    c.vds_min = 400;
    c.id_min = 1;
    c.rds_on_max = 1.0;
    c.qg_max = INFINITY;
    // LOWEST_RDS_ON -> the 6.25 mΩ part.
    auto by_rds = select_mosfet(shard, c, MosfetTiebreaker::LowestRdsOn);
    REQUIRE(by_rds.at("candidates")[0].at("mpn") == "LOW_RDS_HIGH_COSS");
    // LOWEST_TOTAL_LOSS at 400 V / 1 A -> the low-Coss part.
    c.op_i_rms = 1;
    c.op_vds = 400;
    c.op_duty = 0.5;
    c.op_fsw = 100000;
    auto by_loss = select_mosfet(shard, c, MosfetTiebreaker::LowestTotalLoss);
    REQUIRE(by_loss.at("candidates")[0].at("mpn") == "HIGH_RDS_LOW_COSS");
    // The winner's sortKey exposes the loss breakdown.
    REQUIRE(by_loss.at("candidates")[0].at("sortKey").at("pCoss").get<double>() > 0);
}

TEST_CASE("select: evidence tier deprioritises a no-Qg part", "[select][mosfet]") {
    // The lower-Rds part has no Qg (evidence-incomplete) -> the documented part wins LOWEST_RDS_ON.
    auto shard = shard_from({
        mosfet("NO_QG_LOW_RDS", 100, 10, 0.005, -1 /*absent*/, 100e-12),
        mosfet("HAS_QG_HIGH_RDS", 100, 10, 0.010, 5e-9, 100e-12),
    });
    MosfetConstraints c;
    c.vds_min = 60;
    c.id_min = 5;
    c.rds_on_max = 1.0;
    c.qg_max = INFINITY;
    auto r = select_mosfet(shard, c, MosfetTiebreaker::LowestRdsOn);
    REQUIRE(r.at("candidates")[0].at("mpn") == "HAS_QG_HIGH_RDS");
}

TEST_CASE("select: bad datasheet URL makes a part evidence-incomplete", "[select][mosfet]") {
    auto shard = shard_from({
        mosfet("DEAD_SHEET_LOW_RDS", 100, 10, 0.005, 5e-9, 100e-12,
               "https://datasheetpdf.com/foo"),
        mosfet("GOOD_SHEET_HIGH_RDS", 100, 10, 0.010, 5e-9, 100e-12, "https://acme.com/y.pdf"),
    });
    MosfetConstraints c;
    c.vds_min = 60;
    c.id_min = 5;
    c.rds_on_max = 1.0;
    c.qg_max = INFINITY;
    auto r = select_mosfet(shard, c, MosfetTiebreaker::LowestRdsOn);
    REQUIRE(r.at("candidates")[0].at("mpn") == "GOOD_SHEET_HIGH_RDS");
}

TEST_CASE("select: rejection histogram omits zero-count keys and totals correctly", "[select][mosfet]") {
    auto shard = shard_from({
        mosfet("A", 100, 10, 0.005, 5e-9, 100e-12),
        mosfet("B", 30, 10, 0.005, 5e-9, 100e-12),  // vds too low for a 60 V need
    });
    MosfetConstraints c;
    c.vds_min = 60;
    c.id_min = 5;
    c.rds_on_max = 1.0;
    c.qg_max = INFINITY;
    auto r = select_mosfet(shard, c, MosfetTiebreaker::LowestRdsOn);
    REQUIRE(r.at("candidates")[0].at("mpn") == "A");
    REQUIRE(r.at("rejections").at("vds_rated_low") == 1);
    REQUIRE_FALSE(r.at("rejections").contains("discontinued"));  // zero -> omitted
    REQUIRE(r.at("totalRowsConsidered") == 2);
}

// ── controller category gate (ABT #694) ──────────────────────────────────────
namespace {
// A controller line: category + the topologies its datasheet says it can drive.
std::string controller(const std::string& mpn, const std::string& category,
                       const std::vector<std::string>& topos, double vref = 1.2) {
    std::string t;
    for (size_t i = 0; i < topos.size(); ++i) t += (i ? ",\"" : "\"") + topos[i] + "\"";
    return "{\"controller\":{\"manufacturerInfo\":{\"name\":\"ACME\",\"reference\":\"" + mpn +
           "\",\"status\":\"production\",\"datasheetInfo\":{\"function\":{\"category\":\"" +
           category + "\",\"intendedTopologies\":[" + t +
           "]},\"part\":{\"deviceType\":\"controller\",\"partNumber\":\"" + mpn +
           "\"},\"electrical\":{\"referenceVoltage\":{\"nominal\":" + num(vref) + "}}}}}}";
}

Shard<ControllerRow> ctrl_shard_from(const std::vector<std::string>& lines) {
    const kelvin_test::TempDir tmp;
    const std::string path = tmp.file("select_ctrl_tmp.ndjson");
    {
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        for (auto& l : lines) f << l << "\n";
    }
    auto s = build_controller_shard(path);
    std::remove(path.c_str());
    return s;
}

ControllerConstraints ctrl_for(const std::string& topo) {
    ControllerConstraints c;
    c.topology = topo;
    c.vin_nom = 48.0;
    c.fsw_khz = 400.0;
    return c;
}
}  // namespace

TEST_CASE("select: a PFC controller is not a buck controller because it can drive a buck stage",
          "[select][controller]") {
    // The shape of the real defect: NCL30000 is an offline PFC/LED driver whose datasheet
    // legitimately lists buckConverter, so it matched a 48 -> 12 V buck on topology, ranked as
    // a "real controller" (not a gate driver) with a reference voltage, and took the first line
    // of the BOM. Its loop shapes input current against the line; nothing about a 48 V DC rail
    // asks for that. (ABT #694.)
    auto shard = ctrl_shard_from({
        controller("PFC_LED_DRIVER", "pfcController",
                   {"powerFactorCorrection", "buckConverter"}),
        controller("PLAIN_BUCK", "pwmController", {"buckConverter"}),
    });
    auto r = select_controller(shard, ctrl_for("buck"));
    REQUIRE(r.at("candidates")[0].at("mpn") == "PLAIN_BUCK");
    REQUIRE(r.at("rejections").at("category_does_not_regulate_this_rail") == 1);

    // ...but for a PFC front end it is exactly the right part, and still wins there.
    auto pfc = select_controller(shard, ctrl_for("power_factor_correction"));
    REQUIRE(pfc.at("candidates")[0].at("mpn") == "PFC_LED_DRIVER");
    REQUIRE_FALSE(pfc.at("rejections").contains("category_does_not_regulate_this_rail"));
}

TEST_CASE("select: a PFC design reaches PFC parts whatever stage their datasheet names",
          "[select][controller]") {
    // A boost-PFC controller records "boostConverter" because that is the stage it drives,
    // and boost is how PFC is nearly always done. Filtering those on the literal topology
    // string left 9 of the catalogue's 67 pfcControllers reachable by NO design: the
    // topology filter kept them out of power_factor_correction, and the category gate kept
    // them out of buck/boost. For a PFC front end the CATEGORY is the qualification.
    auto shard = ctrl_shard_from({
        controller("BOOST_PFC", "pfcController", {"boostConverter"}),
        controller("EXPLICIT_PFC", "pfcController", {"powerFactorCorrection"}),
        controller("PLAIN_BOOST", "pwmController", {"boostConverter"}),
    });
    auto pfc = select_controller(shard, ctrl_for("power_factor_correction"));
    std::set<std::string> got;
    for (const auto& cand : pfc.at("candidates")) got.insert(cand.at("mpn").get<std::string>());
    REQUIRE(got.count("BOOST_PFC") == 1);      // the part that was unreachable
    REQUIRE(got.count("EXPLICIT_PFC") == 1);
    REQUIRE(got.count("PLAIN_BOOST") == 0);    // still not a PFC controller

    // ...and the widening is confined to PFC designs: a plain boost rail must not get one.
    auto boost = select_controller(shard, ctrl_for("boost"));
    REQUIRE(boost.at("candidates")[0].at("mpn") == "PLAIN_BOOST");
    REQUIRE(boost.at("candidates").size() == 1);
}

TEST_CASE("select: parts that regulate no rail at all never rank as controllers",
          "[select][controller]") {
    // A supervisor WATCHES a rail and a shunt regulator is a two-terminal reference. Both carry
    // a reference voltage — the very field `has_vref` rewards — and neither lists a topology, so
    // the topology filter (which only rejects rows that DO list topologies) let them through and
    // the rank tuple then scored them as credible controllers.
    auto shard = ctrl_shard_from({
        controller("SUPERVISOR", "supervisor", {}),
        controller("TL431ish", "shuntRegulator", {}),
        controller("SR_CONTROLLER", "syncRectifierController", {}),
        controller("REAL_ONE", "pwmController", {"buckConverter"}),
    });
    auto r = select_controller(shard, ctrl_for("buck"));
    REQUIRE(r.at("candidates")[0].at("mpn") == "REAL_ONE");
    REQUIRE(r.at("candidates").size() == 1);
    REQUIRE(r.at("rejections").at("category_does_not_regulate_this_rail") == 3);
}

TEST_CASE("select: naming the category explicitly overrides the inference", "[select][controller]") {
    // The gate governs what is offered on the caller's behalf, not what it asked for by name:
    // someone who wants a sync-rectifier controller is not second-guessed.
    auto shard = ctrl_shard_from({
        controller("SR_CONTROLLER", "syncRectifierController", {}),
        controller("REAL_ONE", "pwmController", {"buckConverter"}),
    });
    auto c = ctrl_for("buck");
    c.category = "syncRectifierController";
    auto r = select_controller(shard, c);
    REQUIRE(r.at("candidates")[0].at("mpn") == "SR_CONTROLLER");
}

// ---- magnetic winding structure -------------------------------------------------------------------
namespace {
Shard<MagneticRow> magnetic_shard_from(const std::vector<std::string>& lines) {
    const kelvin_test::TempDir tmp;
    const std::string path = tmp.file("select_mag_tmp.ndjson");
    {
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        for (auto& l : lines) f << l << "\n";
    }
    auto s = build_magnetic_shard(path);
    std::remove(path.c_str());
    return s;
}
std::string magnetic(const std::string& mpn, const std::string& electrical) {
    return "{\"magnetic\":{\"manufacturerInfo\":{\"name\":\"ACME\",\"reference\":\"" + mpn +
           "\",\"status\":\"production\",\"datasheetInfo\":{\"electrical\":[" + electrical + "]}}}}";
}
}  // namespace

TEST_CASE("select: a part that cannot be wired as the circuit's windings fails windingStructure",
          "[select][magnetic]") {
    // 750811248, as the Midcom workbook describes it: 300 uH primary, a secondary and an auxiliary,
    // filed with both wiring configurations. It was once filed as a single-winding 300 uH inductor —
    // the INDUCTOR below, a perfect inductance fit that no flyback can use.
    const std::string xfmr = magnetic("XFMR_WITH_AUX",
        "{\"subtype\":\"transformer\",\"name\":\"all windings\",\"inductance\":{\"nominal\":3e-4},"
        "\"turnsRatios\":[{\"nominal\":4},{\"nominal\":4}]},"
        "{\"subtype\":\"transformer\",\"name\":\"auxiliary windings open\",\"inductance\":{\"nominal\":3e-4},"
        "\"turnsRatios\":[{\"nominal\":4}]}");
    const std::string ind = magnetic("INDUCTOR", "{\"subtype\":\"inductor\",\"inductance\":{\"nominal\":3e-4}}");
    const std::string two_sec = magnetic("TWO_SECONDARIES",
        "{\"subtype\":\"transformer\",\"inductance\":{\"nominal\":3e-4},"
        "\"turnsRatios\":[{\"nominal\":4},{\"nominal\":4}]}");
    const std::string unstated = magnetic("NO_RATIOS", "{\"subtype\":\"transformer\",\"inductance\":{\"nominal\":3e-4}}");
    auto shard = magnetic_shard_from({ind, two_sec, unstated, xfmr});

    auto by_mpn = [](const json& r, const std::string& mpn) {
        for (const auto& c : r.at("candidates"))
            if (c.at("mpn") == mpn) return c;
        FAIL("candidate " << mpn << " missing");
        return json();
    };

    SECTION("single-secondary flyback slot") {
        MagneticConstraints c;
        c.target_inductance = 3.3e-4;
        c.target_turns_ratio = 4.2;
        c.secondary_windings = 1;
        auto r = select_magnetic(shard, c, 10, nullptr, MfrPolicy{});
        REQUIRE(r.at("candidates").size() == 4);
        CHECK(by_mpn(r, "XFMR_WITH_AUX").at("verdictByDimension").at("windingStructure") == "pass");
        CHECK(by_mpn(r, "INDUCTOR").at("verdictByDimension").at("windingStructure") == "fail");
        CHECK(by_mpn(r, "INDUCTOR").at("verdict") == "fail");
        CHECK(by_mpn(r, "TWO_SECONDARIES").at("verdictByDimension").at("windingStructure") == "fail");
        // Unstated structure is unknown, not a mismatch.
        CHECK(by_mpn(r, "NO_RATIOS").at("verdictByDimension").at("windingStructure") == "unknown");
        CHECK(by_mpn(r, "XFMR_WITH_AUX").at("evidence").at("secondaryWindingCounts") == json({1, 2}));
        // Structural fails rank behind every part that can be wired — including the inductor, whose
        // inductance is the closest of all.
        const auto& cands = r.at("candidates");
        CHECK(cands[0].at("mpn") != "INDUCTOR");
        CHECK(cands[1].at("mpn") != "INDUCTOR");
        CHECK(by_mpn(r, "INDUCTOR").at("verdictByDimension").at("windingStructure") == "fail");
        size_t last_pass = 0, first_fail = cands.size();
        for (size_t i = 0; i < cands.size(); ++i) {
            const auto v = cands[i].at("verdictByDimension").at("windingStructure");
            if (v == "fail") first_fail = std::min(first_fail, i);
            else last_pass = i;
        }
        CHECK(last_pass < first_fail);
    }
    SECTION("inductor slot") {
        MagneticConstraints c;
        c.target_inductance = 3e-4;
        c.secondary_windings = 0;
        auto r = select_magnetic(shard, c, 10, nullptr, MfrPolicy{});
        CHECK(r.at("candidates")[0].at("mpn") == "INDUCTOR");
        CHECK(by_mpn(r, "XFMR_WITH_AUX").at("verdictByDimension").at("windingStructure") == "fail");
    }
    SECTION("spec-less seed judges nothing") {
        auto r = select_magnetic(shard, MagneticConstraints{}, 10, nullptr, MfrPolicy{});
        for (const auto& cand : r.at("candidates"))
            CHECK(cand.at("verdictByDimension").at("windingStructure") == "unknown");
    }
}

// A requirement that names the channel keeps a P-channel part out of an N-channel socket
// (and vice versa); without it either channel is acceptable (ABT #1749).
TEST_CASE("select: a MOSFET requirement's channel refuses the other channel", "[select][mosfet]") {
    auto line = [](const std::string& mpn, const std::string& sub, double sign) {
        return "{\"semiconductor\":{\"mosfet\":{\"manufacturerInfo\":{\"name\":\"ACME\",\"reference\":\"" +
               mpn + "\",\"status\":\"production\",\"datasheetUrl\":\"https://acme.com/x.pdf\","
               "\"datasheetInfo\":{\"part\":{\"technology\":\"Si\",\"subType\":\"" + sub +
               "\"},\"electrical\":{\"drainSourceVoltage\":" + num(sign * 60) +
               ",\"continuousDrainCurrent\":" + num(sign * 10) +
               ",\"onResistance\":0.02,\"totalGateCharge\":1e-8}}}}}}";
    };
    auto shard = shard_from({line("NCH", "nChannel", 1), line("PCH", "pChannel", -1)});
    REQUIRE(shard.rows.size() == 2);
    MosfetConstraints c;
    c.vds_min = 40;
    c.id_min = 5;
    c.rds_on_max = 0.1;
    c.qg_max = 1;
    auto any = select_mosfet(shard, c, MosfetTiebreaker::LowestRdsOn, 10);
    CHECK(any["candidates"].size() == 2);
    c.channel = "nChannel";
    auto n = select_mosfet(shard, c, MosfetTiebreaker::LowestRdsOn, 10);
    REQUIRE(n["candidates"].size() == 1);
    CHECK(n["candidates"][0]["mpn"] == "NCH");
    CHECK(n["rejections"]["channel_mismatch"] == 1);
    c.channel = "pChannel";
    auto p = select_mosfet(shard, c, MosfetTiebreaker::LowestRdsOn, 10);
    REQUIRE(p["candidates"].size() == 1);
    CHECK(p["candidates"][0]["mpn"] == "PCH");
    c.channel = "powerBlock";
    CHECK_THROWS_AS(select_mosfet(shard, c, MosfetTiebreaker::LowestRdsOn, 10), InvalidOptions);
}

// An AC-only capacitor has no DC rating; NaN compares false, so without its own gate it
// would pass every DC voltage requirement.
TEST_CASE("select: an AC-only capacitor never meets a DC voltage requirement", "[select][capacitor]") {
    const kelvin_test::TempDir tmp;
    const std::string path = tmp.file("select_cap_tmp.ndjson");
    {
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        f << "{\"capacitor\":{\"manufacturerInfo\":{\"name\":\"ACME\",\"reference\":\"ACONLY\",\"status\":"
             "\"production\",\"datasheetInfo\":{\"part\":{\"technology\":\"film-polypropylene\"},"
             "\"electrical\":{\"capacitance\":1e-7,\"voltageRatedAcMax\":275}}}}}\n";
        f << "{\"capacitor\":{\"manufacturerInfo\":{\"name\":\"ACME\",\"reference\":\"DC\",\"status\":"
             "\"production\",\"datasheetInfo\":{\"part\":{\"technology\":\"film-polypropylene\"},"
             "\"electrical\":{\"capacitance\":1e-7,\"ratedVoltage\":400}}}}}\n";
    }
    auto shard = build_capacitor_shard(path);
    std::remove(path.c_str());
    REQUIRE(shard.rows.size() == 2);
    CHECK(shard.meta.unreadable_row_count == 0);
    CapacitorConstraints c;
    c.capacitance_min = 9e-8;
    c.capacitance_max = 2e-7;
    c.v_rated_min = 100;
    auto r = select_capacitor(shard, c, CapacitorTiebreaker::LowestEsr, 10);
    REQUIRE(r["candidates"].size() == 1);
    CHECK(r["candidates"][0]["mpn"] == "DC");
    CHECK(r["rejections"]["no_dc_rating"] == 1);
}
