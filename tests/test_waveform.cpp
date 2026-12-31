// [waveform] What a switch loses in any circuit's waveform, and the parts that lose least in it
// (Alf 2026-12-29, ABT #4247). The loss tests came from Shannon with the formulas.
#include <algorithm>
#include <cmath>
#include <fstream>
#include <functional>
#include <limits>
#include <random>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <nlohmann/json.hpp>

#include "TempDir.hpp"
#include "WaveformSelect.hpp"

using namespace kelvin;
using namespace kelvin::waveform;
using Catch::Matchers::WithinRel;
using nlohmann::json;

namespace {

const Drive DRIVE{10, 2, 50e-9};

Mosfet part() { return {"X", 100, 10e-3, 10, 40e-9, 8, 10e-9, 15e-9, 1, 2, 4, 20, 1, 30e-9, {{0, 100}, {1e-9, 1e-9}}}; }

// 10 us: on for 4 us with 6 to 8 A, then off at 50 V. It turns on hard.
Position transistor() { return {50, false, std::sqrt(0.4 * (36 + 48 + 64) / 3.0), 10e-6, {{4e-6, 0, 6, 8, true}, {6e-6, 50, 0, 0, false}}, {true, false}}; }
// A synchronous rectifier: 5 A backwards, then blocking 40 V as another switch turns on hard.
Position rectifier() { return {40, false, std::sqrt(0.6 * 25), 10e-6, {{4e-6, 40, 0, 0, false}, {6e-6, 0, -5, -5, true}}, {true, false}}; }

CurvePts points(std::vector<float> x, std::vector<float> y) {
    CurvePts c;
    c.x = std::make_shared<const std::vector<float>>(std::move(x));
    c.y = std::make_shared<const std::vector<float>>(std::move(y));
    return c;
}

// A made-up row: resistance as stated, charges and capacitance in proportion to `size`.
MosfetRow mosfet_row(const std::string& mpn, double volts, double ohms, double size, const std::string& status = "production") {
    MosfetRow r;
    r.mpn = mpn;
    r.manufacturer = "ACME";
    r.status = status;
    r.channel = "nChannel";
    r.vds_rated = volts;
    r.rds_on = ohms;
    r.rds_on_vgs = r.qg_vgs = 10;
    r.qg_total = 40e-9 * size;
    r.qgs = 12e-9 * size;
    r.qgd = 6e-9 * size;
    r.gate_resistance = 1;
    r.vgs_threshold = 3;
    r.vgs_plateau = 5;
    r.vgs_max = 20;
    r.vsd = 0.8;
    r.qrr = 30e-9 * size;
    r.qrr_didt = 1e8;
    const float top = static_cast<float>(volts), c = static_cast<float>(size) * 1e-9f;
    r.curves.mut().coss_curve = points({0.1f, top / 4, top}, {2 * c, 0.6f * c, 0.3f * c});
    return r;
}
DiodeRow schottky_row(const std::string& mpn, double volts, double drop, const std::string& status = "production") {
    DiodeRow r;
    r.mpn = mpn;
    r.manufacturer = "ACME";
    r.status = status;
    r.technology = "schottky";
    r.vrrm_rated = volts;
    const float v = static_cast<float>(drop);
    r.curves.mut().vf_curve = points({0, 1, 50}, {v / 2, v, 2 * v});
    r.curves.mut().cj_curve = points({0.1f, static_cast<float>(volts)}, {1e-9f, 0.2e-9f});
    return r;
}
Shard<MosfetRow> of(std::vector<MosfetRow> rows) { Shard<MosfetRow> s; s.rows = std::move(rows); return s; }
Shard<DiodeRow> of(std::vector<DiodeRow> rows) { Shard<DiodeRow> s; s.rows = std::move(rows); return s; }

std::vector<std::string> names(const std::vector<Choice>& c) { std::vector<std::string> n; for (const auto& x : c) n.push_back(x.mpn); return n; }
using Names = std::vector<std::string>;

template <class F> std::pair<LossErrorReason, std::string> refusal(F f) {
    try { f(); } catch (const LossError& e) { return {e.reason(), e.field()}; }
    throw std::logic_error("not refused");
}

}  // namespace

TEST_CASE("waveform: a MOSFET's losses by hand", "[waveform]") {
    const MosfetLoss l = loss(part(), transistor(), DRIVE);
    CHECK_THAT(l.conduction, WithinRel(0.4 * 148 / 3 * 10e-3, 1e-12));
    // 20 nC through 3 ohm from 10 - 4 V: 10 ns; to 0 from 4 V: 15 ns.
    CHECK_THAT(l.overlap, WithinRel((50.0 * 6 / 2 * 10e-9 + 50.0 * 8 / 2 * 15e-9) * 100e3, 1e-12));
    CHECK_THAT(l.capacitance, WithinRel(0.5 * 1e-9 * 2500 * 100e3, 1e-12));
    CHECK_THAT(l.gate, WithinRel(50e-9 * 10 * 100e3, 1e-12));
    CHECK(l.deadTime == 0);
    CHECK(l.recovery == 0);
    const MosfetLoss r = loss(part(), rectifier(), DRIVE);
    CHECK(r.overlap == 0);
    CHECK_THAT(r.deadTime, WithinRel(2 * 5.0 * 1 * 50e-9 * 100e3, 1e-12));
    CHECK_THAT(r.recovery, WithinRel(40 * 30e-9 * 100e3, 1e-12));
    CHECK_THAT(r.capacitance, WithinRel(0.5 * 1e-9 * 1600 * 100e3, 1e-12));  // charged from 40 V: as much as it stores
    CHECK_THAT(r.total(), WithinRel(r.conduction + r.overlap + r.capacitance + r.gate + r.deadTime + r.recovery, 1e-12));
    // Without a hard edge neither.
    Position soft = rectifier();
    soft.hard = {false, false};
    CHECK(loss(part(), soft, DRIVE).recovery == 0);
    CHECK(loss(part(), soft, DRIVE).capacitance == 0);
    // Two in series: twice the resistance and the gates, and no body diode.
    Position both = rectifier();
    both.bothWays = true;
    const MosfetLoss b = loss(part(), both, DRIVE);
    CHECK_THAT(b.conduction, WithinRel(2 * r.conduction, 1e-12));
    CHECK_THAT(b.gate, WithinRel(2 * r.gate, 1e-12));
    CHECK((b.deadTime == 0 && b.recovery == 0));
    // 8 A turned off at 50 V: 50 nC of its own and as much of its like.
    CHECK_THAT(discharge_time(part(), transistor()), WithinRel(2 * 50e-9 / 8, 1e-12));
    CHECK(std::isinf(discharge_time(part(), rectifier())));
}

TEST_CASE("waveform: a capacitance curve and a Schottky diode by hand", "[waveform]") {
    // From 3 nF at 0 V to 1 nF at 10 V, level to 20 V.
    const Curve c{{0, 10, 20}, {3e-9, 1e-9, 1e-9}};
    CHECK_THAT(stored(c, 20).charge, WithinRel(30e-9, 1e-12));
    CHECK_THAT(stored(c, 20).energy, WithinRel(1e-9 * (150 - 200.0 / 3 + 150), 1e-12));  // of (3 - V/5) V, and of V
    CHECK_THAT(stored(c, 5).charge, WithinRel(12.5e-9, 1e-12));
    CHECK(refusal([&] { stored(c, 21); }).first == LossErrorReason::CurveRange);
    CHECK(refusal([&] { stored(Curve{{2, 10}, {1e-9, 1e-9}}, 5); }).first == LossErrorReason::CurveRange);
    const Schottky d{"D", 60, {{0, 10}, {0.3, 0.5}}, {{0, 60}, {1e-9, 1e-9}}};
    const Position p{40, false, std::sqrt(0.6 * 112 / 3), 10e-6, {{4e-6, 40, 0, 0, false}, {6e-6, 0, -8, -4, true}}, {true, false}};
    const SchottkyLoss l = loss(d, p);
    // 0.3 I + 0.02 I^2 over 8 to 4 A: 1.8 + 0.02 (64 + 32 + 16) / 3.
    CHECK_THAT(l.conduction, WithinRel(0.6 * (1.8 + 0.02 * 112 / 3), 1e-12));
    CHECK_THAT(l.capacitance, WithinRel(0.5 * 1e-9 * 1600 * 100e3, 1e-12));
    Position forwards = p;
    forwards.stretches[1].end = 1;
    CHECK(refusal([&] { loss(d, forwards); }).first == LossErrorReason::PositionUnsuitable);
    // Half a sine of 10 A peak: by its two ends alone it would cost nothing. In 20 straight pieces it is right.
    const double pi = std::acos(-1.0);
    Position sine{40, false, 5, 10e-6, {{5e-6, 40, 0, 0, false}, {5e-6, 0, 0, 0, true}}, {false, false}};
    CHECK(refusal([&] { loss(d, sine); }).first == LossErrorReason::InputInvalid);
    sine.stretches.pop_back();
    for (int i = 0; i < 20; ++i) sine.stretches.push_back({0.25e-6, 0, -10 * std::sin(pi * i / 20), -10 * std::sin(pi * (i + 1) / 20), true});
    sine.hard.assign(21, false);
    CHECK_THAT(loss(d, sine).conduction, WithinRel(0.3 * 10 / pi + 0.02 * 25, 5e-3));   // the mean and the rms of half a sine
    sine.rms *= 1.02;
    CHECK(refusal([&] { loss(d, sine); }).first == LossErrorReason::InputInvalid);
}

TEST_CASE("waveform: the record's values reach the kernel through a shard", "[waveform]") {
    const json electrical = {{"drainSourceVoltage", 100}, {"continuousDrainCurrent", 50}, {"onResistance", 0.01}, {"onResistanceVgs", 10}, {"totalGateCharge", 5e-8}, {"totalGateChargeVgs", 10},
                             {"gateSourceCharge", 1e-8}, {"gateDrainCharge", 1.5e-8}, {"internalGateResistance", {{"nominal", 1.5}}}, {"gateThresholdVoltage", {{"minimum", 1}, {"maximum", 3}}},
                             {"gatePlateauVoltage", 4}, {"gateSourceVoltageMax", 20}, {"bodyDiodeForwardVoltage", {{"nominal", 0.9}}}, {"reverseRecoveryCharge", 3e-8},
                             {"reverseRecoveryTestConditions", {{"currentSlope", 1e8}, {"forwardCurrent", 25}}}};
    const auto read = [](const json& e) {
        const json record = {{"semiconductor", {{"mosfet", {{"manufacturerInfo", {{"name", "ACME"}, {"reference", "X"}, {"status", "production"}, {"datasheetInfo", {{"part", {{"technology", "Si"}, {"subType", "nChannel"}}},
                             {"electrical", e}, {"thermal", {{"junctionTemperatureMax", 150}}},
                             {"curves", {{"cossVsVds", {{"xLabel", "Drain-source voltage [V]"}, {"yLabel", "Output capacitance [F]"}, {"xData", {0, 100}}, {"yData", {1e-9, 1e-9}}}}}}}}}}}}}}};
        const kelvin_test::TempDir tmp;
        std::ofstream(tmp.file("mosfets.ndjson")) << record.dump() << "\n";
        write_shard(tmp.file("mosfet.kidx"), build_mosfet_shard(tmp.file("mosfets.ndjson")));
        const Shard<MosfetRow> s = read_mosfet_shard(tmp.file("mosfet.kidx"));
        return s.rows.at(0);
    };
    const Mosfet m = mosfet_of(read(electrical));
    CHECK((m.reference == "X" && m.ratedVoltage == 100 && m.onResistance == 0.01 && m.onResistanceDrive == 10 && m.gateCharge == 5e-8 && m.gateChargeDrive == 10));
    CHECK((m.gateSourceCharge == 1e-8 && m.gateDrainCharge == 1.5e-8 && m.gateResistance == 1.5 && m.plateau == 4 && m.gateLimit == 20 && m.bodyDiodeVoltage == 0.9));
    CHECK(m.threshold == 2);  // the middle of its range
    CHECK((m.recoveryCharge == 3e-8 && m.recoveryTestCurrent == 25));
    CHECK((m.outputCapacitance.x == std::vector<double>{0, 100} && m.outputCapacitance.y.size() == 2));
    for (const auto& [key, field] : std::vector<std::pair<const char*, const char*>>{{"onResistanceVgs", "rds_on_vgs"}, {"totalGateCharge", "qg_total"}, {"totalGateChargeVgs", "qg_vgs"}, {"gateSourceCharge", "qgs"},
             {"gateDrainCharge", "qgd"}, {"internalGateResistance", "gate_resistance"}, {"gateThresholdVoltage", "vgs_threshold"}, {"gatePlateauVoltage", "vgs_plateau"}, {"gateSourceVoltageMax", "vgs_max"},
             {"bodyDiodeForwardVoltage", "vsd"}}) {
        json without = electrical;
        without.erase(key);
        CHECK(refusal([&] { mosfet_of(read(without)); }) == std::pair{LossErrorReason::FieldMissing, std::string(field)});
    }
    // The recovery charge counts only with its test's current slope, and must be known where it is lost.
    json slope = electrical;
    slope.erase("reverseRecoveryTestConditions");
    const Mosfet unknown = mosfet_of(read(slope));
    CHECK_FALSE(unknown.recoveryCharge);
    CHECK(refusal([&] { loss(unknown, rectifier(), DRIVE); }) == std::pair{LossErrorReason::FieldMissing, std::string("qrr")});
    CHECK(refusal([&] { loss(m, rectifier(), {8, 2, 50e-9}); }).second == "rds_on_vgs");
    CHECK(refusal([&] { loss(m, rectifier(), {21, 2, 50e-9}); }).second == "vgs_max");
}

TEST_CASE("waveform: rows that are not one n-channel MOSFET or one Schottky diode", "[waveform]") {
    const auto mosfet = [](const std::function<void(MosfetRow&)>& change) { MosfetRow r = mosfet_row("X", 100, 0.01, 1); change(r); return refusal([&] { mosfet_of(r); }); };
    CHECK(mosfet([](auto& r) { r.channel = "pChannel"; }).second == "channel");
    CHECK(mosfet([](auto& r) { r.die_configuration = "dual"; }).second == "die_configuration");
    CHECK(mosfet([](auto& r) { r.vgs_threshold = 5; }) == std::pair{LossErrorReason::FieldInvalid, std::string("vgs_plateau")});
    CHECK(mosfet([](auto& r) { r.rds_on = 0; }) == std::pair{LossErrorReason::FieldInvalid, std::string("rds_on")});
    CHECK(mosfet([](auto& r) { r.curves.mut().coss_curve = {}; }) == std::pair{LossErrorReason::FieldMissing, std::string("coss_curve")});
    CHECK(mosfet([](auto& r) { r.curves.mut().coss_curve = points({0, 5, 5}, {1, 1, 1}); }) == std::pair{LossErrorReason::FieldInvalid, std::string("coss_curve")});
    const auto diode = [](const std::function<void(DiodeRow&)>& change) { DiodeRow r = schottky_row("D", 60, 0.4); change(r); return refusal([&] { schottky_of(r); }).second; };
    CHECK(diode([](auto& r) { r.technology = "rectifier"; }) == "technology");
    CHECK(diode([](auto& r) { r.number_of_elements = 2; }) == "number_of_elements");
    CHECK(diode([](auto& r) { r.die_configuration = "dual"; }) == "die_configuration");
    CHECK(diode([](auto& r) { r.curves.mut().cj_curve = {}; }) == "cj_curve");
    Position both = rectifier();
    both.bothWays = true;
    CHECK(refusal([&] { loss(schottky_of(schottky_row("D", 60, 0.4)), both); }).first == LossErrorReason::PositionUnsuitable);
    // Of several curves the one at room temperature.
    DiodeRow family = schottky_row("D", 60, 0.4);
    CurvePts cold = points({0, 50}, {0.5f, 1}), hot = points({0, 50}, {0.25f, 0.5f});
    cold.temperature = 25;
    hot.temperature = 125;
    family.curves.mut().vf_curve = {};
    family.curves.mut().vf_family = {hot, cold};
    CHECK(schottky_of(family).forward.y == std::vector<double>{0.5, 1});
    family.curves.mut().vf_family = {hot, hot};
    CHECK(refusal([&] { schottky_of(family); }) == std::pair{LossErrorReason::FieldMissing, std::string("vf_curve")});
}

TEST_CASE("waveform: only parts that no position could want are dropped", "[waveform]") {
    const MosfetRow plain = mosfet_row("plain", 100, 10e-3, 1);
    const auto kept = [&](std::vector<MosfetRow> rows, std::size_t most = 1) { return Selector(of(std::move(rows)), of(std::vector<DiodeRow>{}), DRIVE, most, true); };
    const auto left = [&](const std::function<void(MosfetRow&)>& change) {
        MosfetRow m = plain;
        m.mpn = "other";
        change(m);
        const Selector s = kept({plain, m});
        std::string out;
        for (const char* name : {"plain", "other"}) try { s.mosfet(name, "ACME"); out += name[0]; } catch (const std::out_of_range&) {}
        return out;
    };
    CHECK(left([](auto&) {}) == "p");  // of equals the first
    CHECK(left([](auto& m) { m.rds_on *= 0.9; }) == "o");
    CHECK(left([](auto& m) { m.rds_on *= 1.1; }) == "p");
    // One property better keeps it, whatever the others.
    for (const auto& better : std::vector<std::function<void(MosfetRow&)>>{[](auto& m) { m.qg_total *= 0.9; }, [](auto& m) { m.qgd *= 0.9; }, [](auto& m) { m.vsd *= 0.9; }, [](auto& m) { m.qrr *= 0.9; },
             [](auto& m) { m.vds_rated = 150; }, [](auto& m) { m.curves.mut().coss_curve = points({0.1f, 25, 100}, {2e-9f, 0.6e-9f, 0.1e-9f}); },
             // More energy up to every voltage, but less capacitance about 60 V: a step from 50 V to 70 V costs less.
             [](auto& m) { m.curves.mut().coss_curve = points({0.1f, 25, 50, 60, 70, 100}, {9e-9f, 9e-9f, 9e-9f, 0.1e-9f, 9e-9f, 9e-9f}); }})
        CHECK(left([&](auto& m) { m.rds_on *= 2; better(m); }) == "po");
    CHECK(left([](auto& m) { m.rds_on /= 2; m.vds_rated = 80; }) == "po");
    CHECK(left([](auto& m) { m.rds_on /= 2; m.qrr_didt = kNaN(); }) == "po");  // nothing is known about its recovery
    CHECK(left([](auto& m) { m.rds_on /= 2; m.curves.mut().coss_curve = points({0.1f, 25, 60}, {2e-9f, 0.6e-9f, 0.3e-9f}); }) == "po");
    // A curve that begins above 1 V cannot be used where capacitance counts: it beats no other.
    CHECK(left([](auto& m) { m.rds_on /= 2; m.curves.mut().coss_curve = points({5, 100}, {1e-12f, 1e-12f}); }) == "po");
    CHECK(left([](auto& m) { m.rds_on *= 2; m.curves.mut().coss_curve = points({5, 100}, {1e-12f, 1e-12f}); }) == "p");
    // More capacitance about 60 V alone, between the points of the other's curve.
    CHECK(left([](auto& m) { m.rds_on /= 2; m.curves.mut().coss_curve = points({0.1f, 25, 59, 60, 61, 100}, {1e-9f, 0.3e-9f, 0.2e-9f, 9e-9f, 0.2e-9f, 0.1e-9f}); }) == "po");
    // The drive cannot use these.
    CHECK(left([](auto& m) { m.rds_on /= 2; m.rds_on_vgs = 12; }) == "p");
    CHECK(left([](auto& m) { m.rds_on /= 2; m.vgs_max = 8; }) == "p");
    CHECK(left([](auto& m) { m.rds_on /= 2; m.vgs_plateau = 10; }) == "p");
    // Who may be asked for two keeps those that one other beats.
    std::vector<MosfetRow> three;
    for (int i = 1; i <= 3; ++i) three.push_back(mosfet_row("M" + std::to_string(i), 100, i * 5e-3, i));
    CHECK(kept(three, 1).mosfets() == 1);
    CHECK(kept(three, 2).mosfets() == 2);
    CHECK(kept(three, 3).mosfets() == 3);
    CHECK(kept(three, 1).refused().at("beaten") == 2);
}

TEST_CASE("waveform: a recovery charge measured at a smaller current is marked", "[waveform][recovery]") {
    // The rectifier's body diode has 5 A when it is commutated hard.
    const auto of_test = [](std::optional<double> current) { Mosfet m = part(); m.recoveryTestCurrent = current; return m; };
    CHECK(recovery(of_test(5), {rectifier()}) == Recovery::WithinTest);
    CHECK(recovery(of_test(4.9), {rectifier()}) == Recovery::AboveTest);
    CHECK(recovery(of_test({}), {rectifier()}) == Recovery::TestCurrentNotStated);
    // The largest current of all operating points counts.
    Position more = rectifier();
    more.stretches[1].start = more.stretches[1].end = -8;
    CHECK(recovery(of_test(6), {rectifier(), more}) == Recovery::AboveTest);
    CHECK(recovery(of_test(6), {more, rectifier()}) == Recovery::AboveTest);
    // Nothing recovers without a hard edge, in a switch whose current goes forward, or with a stated charge of 0.
    Position soft = rectifier();
    soft.hard = {false, false};
    CHECK(recovery(of_test(1), {soft}) == Recovery::None);
    CHECK(recovery(of_test(1), {transistor()}) == Recovery::None);
    Mosfet none = of_test(1);
    none.recoveryCharge = 0;
    CHECK(recovery(none, {rectifier()}) == Recovery::None);

    // The selector marks its choice, and the mark changes neither the choice nor its loss.
    MosfetRow low = mosfet_row("low", 100, 5e-3, 1), high = mosfet_row("high", 100, 8e-3, 1);
    low.qrr_current = 2;
    high.qrr_current = 50;
    const Shard<DiodeRow> diodes = of(std::vector<DiodeRow>{});
    const Selector marked(of({low, high}), diodes, DRIVE, 2, true);
    low.qrr_current = high.qrr_current = kNaN();
    const Selector unstated(of({low, high}), diodes, DRIVE, 2, true);
    const auto a = marked.best({rectifier()}, 0.8, 2), b = unstated.best({rectifier()}, 0.8, 2);
    REQUIRE((names(a) == Names{"low", "high"} && names(b) == names(a)));
    CHECK((a[0].recovery == Recovery::AboveTest && a[1].recovery == Recovery::WithinTest));
    CHECK((b[0].recovery == Recovery::TestCurrentNotStated && b[1].recovery == Recovery::TestCurrentNotStated));
    CHECK((a[0].watts == b[0].watts && a[1].watts == b[1].watts));
}

TEST_CASE("waveform: the best parts are those of a brute-force choice", "[waveform]") {
    std::mt19937 random(7);
    const auto factor = [&] { return 0.5 + 1.5 * static_cast<double>(random()) / 4294967296.0; };
    std::vector<MosfetRow> mosfets;
    std::vector<DiodeRow> diodes;
    for (int i = 0; i < 120; ++i) {
        const double volts = std::vector<double>{60, 100, 150, 200}[static_cast<std::size_t>(i % 4)], size = factor();
        MosfetRow m = mosfet_row("M" + std::to_string(i), volts, volts * volts * 1e-6 / size * factor(), size);
        m.qgd *= factor();
        m.vsd *= factor();
        if (i % 7 == 0) m.qrr_didt = kNaN();
        if (i % 5 == 0) {  // the best of all, but its capacitance is known up to a third of its rating only
            m.curves.mut().coss_curve = points({0.1f, static_cast<float>(volts / 3)}, {1e-10f, 1e-10f});
            m.rds_on *= 0.2;
        }
        mosfets.push_back(m);
        if (i % 6 == 0) {
            DiodeRow d = schottky_row("D" + std::to_string(i), volts, 0.05 * factor());
            if (i % 12 == 6) {  // the same
                d.curves.mut().cj_curve = points({0.1f, static_cast<float>(volts / 3)}, {1e-9f, 1e-9f});
                d.curves.mut().vf_curve = points({0, 50}, {0.001f, 0.002f + 1e-5f * static_cast<float>(i)});
            }
            diodes.push_back(d);
        }
    }
    for (int i = 0; i < 40; ++i) {  // the best diodes of all, but their forward voltage is known up to a current that some positions exceed
        DiodeRow d = schottky_row("D" + std::to_string(i) + " short", 200, 0.1);
        d.curves.mut().vf_curve = points({0, 5 + static_cast<float>(i) / 2}, {1e-4f, 2e-4f + 1e-6f * static_cast<float>(i)});
        diodes.push_back(d);
    }
    const Selector selector(of(mosfets), of(diodes), DRIVE, 3, true);
    CHECK(selector.mosfets() < 115);
    std::size_t asked = 0, withDiode = 0, two = 0, laterWorst = 0, beyond = 0, within = 0;
    for (int trial = 0; trial < 60; ++trial) {
        std::vector<Position> at;
        const bool both = trial % 5 == 0, backwards = trial % 2 == 1;
        for (int point = 0; point < 3; ++point) {
            Position p = backwards ? rectifier() : transistor();
            const double v = factor() * 0.8, i = factor() * 2;
            p.blocked *= v;
            p.bothWays = both;
            if (trial % 3 == 0) p.hard = {false, false};   // no capacitance costs anything
            double squares = 0;
            for (auto& s : p.stretches) {
                s.voltage *= v;
                s.start *= i;
                s.end *= i * (trial % 4 == 3 ? 1.3 : 1);
                squares += (s.start * s.start + s.start * s.end + s.end * s.end) / 3 * s.duration;
            }
            p.rms = std::sqrt(squares / p.period);
            at.push_back(p);
        }
        double blocked = 0;
        for (const auto& p : at) blocked = std::max(blocked, p.blocked);
        std::vector<std::pair<double, std::string>> all;
        const auto attempt = [&](const std::string& name, double volts, const std::vector<double>& known, const auto& watts) {
            if (volts * 0.8 < blocked || known.back() < blocked) return;
            double worst = 0;
            try { for (const auto& p : at) worst = std::max(worst, watts(p)); } catch (const LossError&) { return; }
            all.push_back({worst, name});
        };
        for (const auto& row : mosfets) { const Mosfet m = mosfet_of(row); attempt(m.reference, m.ratedVoltage, m.outputCapacitance.x, [&](const Position& p) { return loss(m, p, DRIVE).total(); }); }
        for (const auto& row : diodes) { const Schottky d = schottky_of(row); attempt(d.reference, d.ratedVoltage, d.capacitance.x, [&](const Position& p) { return loss(d, p).total(); }); }
        std::sort(all.begin(), all.end());
        REQUIRE(all.size() >= 3);
        const std::vector<Choice> found = selector.best(at, 0.8, 3);
        CHECK(names(found) == Names{all[0].second, all[1].second, all[2].second});
        CHECK(names(selector.best(at, 0.8, 1)) == Names{all[0].second});
        for (std::size_t i = 0; i < found.size(); ++i) {
            CHECK_THAT(found[i].worst, WithinRel(all[i].first, 1e-12));
            CHECK(found[i].worst == *std::max_element(found[i].watts.begin(), found[i].watts.end()));
            CHECK(found[i].devices == (both ? 2 : 1));
            CHECK((found[i].family == Choice::Family::Schottky) == (found[i].mpn[0] == 'D'));
            withDiode += found[i].family == Choice::Family::Schottky;
            within += (found[i].mpn.find(" short") != std::string::npos);
            laterWorst += found[i].watts[0] < found[i].worst;
        }
        double peak = 0;
        for (const auto& p : at) for (const auto& s : p.stretches) peak = std::max({peak, -s.start, -s.end});
        beyond += !both && backwards && peak > 5;
        two += both;
        ++asked;
    }
    CHECK((asked == 60 && withDiode > 0 && two > 0 && laterWorst > 0 && within > 0 && beyond > 0));
}

TEST_CASE("waveform: discontinued parts are refused, an unstated status is marked", "[waveform]") {
    // The better the part, the worse its status.
    std::vector<MosfetRow> rows = {mosfet_row("produced", 100, 8e-3, 1), mosfet_row("unknown", 100, 6e-3, 1, ""), mosfet_row("nrnd", 100, 4e-3, 1, "nrnd"), mosfet_row("obsolete", 100, 2e-3, 1, "obsolete")};
    std::vector<DiodeRow> diodes = {schottky_row("D", 100, 0.001, "obsolete")};
    const Selector s(of(rows), of(diodes), DRIVE, 4, true);
    const auto found = s.best({rectifier()}, 0.8, 4);
    CHECK(names(found) == Names{"unknown", "produced"});
    CHECK((!found.at(0).statusStated && found.at(1).statusStated));
    CHECK(found.at(0).manufacturer == "ACME");
    CHECK(s.refused().at("discontinued") == 3);
    const Selector any(of(rows), of(diodes), DRIVE, 5, false);
    CHECK(names(any.best({rectifier()}, 0.8, 5)) == Names{"D", "obsolete", "nrnd", "unknown", "produced"});
}

TEST_CASE("waveform: the voltage a part may use, and questions that are none", "[waveform]") {
    const Selector s(of({mosfet_row("M50", 50, 1e-3, 1), mosfet_row("M100", 100, 10e-3, 1)}), of(std::vector<DiodeRow>{schottky_row("D45", 45, 0.001)}), DRIVE, 2, true);
    CHECK(names(s.best({rectifier()}, 0.8, 2)) == Names{"M50", "M100"});  // 40 V
    CHECK(names(s.best({rectifier()}, 0.9, 2)) == Names{"D45", "M50"});
    CHECK(names(s.best({rectifier()}, 0.5, 2)) == Names{"M100"});
    CHECK(s.best({rectifier()}, 0.3, 2).empty());
    // A transistor's place takes no diode.
    Position low = transistor();
    low.blocked = low.stretches[1].voltage = 20;
    CHECK(names(s.best({low}, 0.8, 2)) == Names{"M50", "M100"});
    const auto asked = [&](const std::function<void(Position&)>& change) { Position p = rectifier(); change(p); return refusal([&] { s.best({p}, 0.8, 1); }).first; };
    CHECK(asked([](auto& p) { p.period = 0; }) == LossErrorReason::InputInvalid);
    CHECK(asked([](auto& p) { p.period *= 2; }) == LossErrorReason::InputInvalid);
    CHECK(asked([](auto& p) { p.hard.pop_back(); }) == LossErrorReason::InputInvalid);
    CHECK(asked([](auto& p) { p.stretches[0].voltage = 60; }) == LossErrorReason::InputInvalid);
    CHECK(asked([](auto& p) { p.stretches[1].start = std::nan(""); }) == LossErrorReason::InputInvalid);
    CHECK(refusal([&] { s.best({}, 0.8, 1); }).first == LossErrorReason::InputInvalid);
    CHECK(refusal([&] { s.best({rectifier()}, 1.1, 1); }).first == LossErrorReason::InputInvalid);
    CHECK(refusal([&] { s.best({rectifier()}, 0.8, 3); }).first == LossErrorReason::InputInvalid);
    CHECK(refusal([&] { s.best({rectifier()}, 0.8, 0); }).first == LossErrorReason::InputInvalid);
    Position both = rectifier();
    both.bothWays = true;
    CHECK(refusal([&] { s.best({rectifier(), both}, 0.8, 1); }).first == LossErrorReason::InputInvalid);
}
