// [waveform][capacitor] The smallest capacitors for a place in any circuit (Alf 2026-12-30).
#include <cmath>
#include <functional>
#include <limits>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "WaveformCapacitor.hpp"
#include "WaveformLoss.hpp"

using namespace kelvin;
using namespace kelvin::waveform;
using Catch::Matchers::WithinRel;

namespace {

CurvePts points(std::vector<float> x, std::vector<float> y) {
    CurvePts c;
    c.x = std::make_shared<const std::vector<float>>(std::move(x));
    c.y = std::make_shared<const std::vector<float>>(std::move(y));
    return c;
}
// A cube of `side` millimetres. An electrolytic: 5 mohm at 100 kHz, 2 A at 100 kHz and 105 degC.
CapacitorRow row(const std::string& mpn, double farads, double volts, double side) {
    CapacitorRow r;
    r.mpn = mpn;
    r.manufacturer = "ACME";
    r.status = "production";
    r.technology = "aluminum-electrolytic-polymer";
    r.capacitance = farads;
    r.v_rated = volts;
    r.length_m = r.width_m = r.height_m = side * 1e-3;
    r.esr = 5e-3;
    r.esr_frequency = 1e5;
    r.ripple_current_rms = 2;
    r.ripple_current_frequency = 1e5;
    r.ripple_current_temperature = 105;
    return r;
}
// Half of its capacitance is left at 20 V; 10 mohm at 100 kHz, 1 mohm at 1 MHz; no ripple rating, as in the catalogue.
CapacitorRow ceramic(const std::string& mpn, double farads, double volts, double side) {
    CapacitorRow r = row(mpn, farads, volts, side);
    r.technology = "ceramic-class-2";
    r.dielectric_code = "X7R";
    r.esr = r.esr_frequency = r.ripple_current_rms = r.ripple_current_frequency = r.ripple_current_temperature = std::numeric_limits<double>::quiet_NaN();
    const float c = static_cast<float>(farads);
    r.curves.mut().bias_curve = points({0, 20}, {c, c / 2});
    r.curves.mut().esr_curve = points({1e5f, 1e6f}, {1e-2f, 1e-3f});
    return r;
}
CapacitorSelector selector(std::vector<CapacitorRow> rows) {
    Shard<CapacitorRow> s;
    s.rows = std::move(rows);
    return {s, true};
}
// 10 V, 1 A rms at 100 kHz; 1 uC and 2 A within 100 mV.
const CapacitorDuty DUTY{10, 10.05, 1, 1e5, 1e-6, 2, 0.1, 25, false};

}  // namespace

TEST_CASE("waveform capacitor: as many in parallel as charge, resistance and ripple rating ask for", "[waveform][capacitor]") {
    const auto one = [](const CapacitorRow& r, const std::vector<CapacitorDuty>& d) { const auto c = selector({r}).best(d, 0.8, 20, 1); REQUIRE(c.size() == 1); return c[0]; };
    // (1 uC / C + 2 A 5 mohm) / 100 mV: with 100 uF 0.2, with 20 uF 0.6, with 5 uF 2.1.
    CHECK(one(row("a", 100e-6, 25, 5), {DUTY}).devices == 1);
    CHECK(one(row("a", 20e-6, 25, 5), {DUTY}).devices == 1);
    const CapacitorChoice three = one(row("a", 5e-6, 25, 5), {DUTY});
    CHECK(three.devices == 3);
    CHECK_THAT(three.volume, WithinRel(3 * 125e-9, 1e-9));
    CHECK_THAT(three.watts[0], WithinRel(5e-3 / 3, 1e-9));
    CHECK((three.rippleStated && three.statusStated));
    // The rating, 2 A, at any operating point.
    CapacitorDuty much = DUTY;
    much.rms = 5;
    const CapacitorChoice rated = one(row("a", 100e-6, 25, 5), {DUTY, much});
    CHECK(rated.devices == 3);
    CHECK_THAT(rated.watts[0], WithinRel(5e-3 / 3, 1e-9));
    CHECK_THAT(rated.watts[1], WithinRel(25 * 5e-3 / 3, 1e-9));
    // A ceramic: 3/4 of it is left at 10 V and its resistance is read at the frequency. (1 / 7.5 + 0.02) / 0.1 = 1.5
    const CapacitorChoice c = one(ceramic("c", 10e-6, 25, 1), {DUTY});
    CHECK(c.devices == 2);
    CHECK(!c.rippleStated);
    CHECK_THAT(c.watts[0], WithinRel(5e-3, 1e-6));
    CapacitorDuty fast = DUTY;
    fast.frequency = 1e6;
    CHECK_THAT(one(ceramic("c", 10e-6, 25, 1), {fast}).watts[0], WithinRel(5e-4, 1e-3));
    // One that rests at 0 V has all of it, and no polarised part does there.
    CapacitorDuty zero = DUTY;
    zero.voltage = 0;
    CHECK(one(ceramic("c", 12e-6, 25, 1), {zero}).devices == 2);
    zero.bothWays = true;
    CHECK(selector({row("a", 100e-6, 25, 5)}).best({zero}, 0.8, 20, 1).empty());
    CHECK(selector({ceramic("c", 10e-6, 25, 1)}).best({zero}, 0.8, 20, 1).size() == 1);
}

TEST_CASE("waveform capacitor: the smallest, and what does not suit", "[waveform][capacitor]") {
    CapacitorRow old = row("old", 100e-6, 25, 1), unknown = row("unknown", 100e-6, 25, 3), better = row("better", 100e-6, 25, 4), low = row("low voltage", 100e-6, 12, 1);
    old.status = "nrnd";
    unknown.status = "";
    better.esr = 4e-3;
    const CapacitorSelector s = selector({row("large", 100e-6, 25, 5), row("same", 100e-6, 25, 4), better, unknown, old, low, row("many", 1e-6, 25, 2)});
    CHECK(s.size() == 6);
    CHECK(s.refused().at("discontinued") == 1);
    const auto c = s.best({DUTY}, 0.8, 20, 3);   // "many": 11 of 8 mm3 in parallel
    REQUIRE(c.size() == 3);
    CHECK((c[0].mpn == "unknown" && !c[0].statusStated));
    CHECK((c[1].mpn == "better" && c[2].mpn == "same"));   // of one size: the one with less loss
    CHECK(s.best({DUTY}, 0.8, 20, 10).size() == 5);
    CHECK(s.best({DUTY}, 0.8, 10, 10).size() == 4);        // not eleven
    CHECK(s.best({DUTY}, 1.0, 20, 1)[0].mpn == "low voltage");

    // What a record does not state.
    const auto kept = [](const std::function<void(CapacitorRow&)>& change, bool of_ceramic) {
        CapacitorRow r = of_ceramic ? ceramic("x", 100e-6, 25, 1) : row("x", 100e-6, 25, 1);
        change(r);
        return selector({r}).best({DUTY}, 0.8, 20, 1).size() == 1;
    };
    const double nothing = std::numeric_limits<double>::quiet_NaN();
    CHECK((kept([](CapacitorRow&) {}, false) && kept([](CapacitorRow&) {}, true)));
    CHECK(!kept([&](CapacitorRow& r) { r.height_m = nothing; }, false));
    CHECK(!kept([&](CapacitorRow& r) { r.esr = nothing; }, false));
    CHECK(!kept([&](CapacitorRow& r) { r.ripple_current_rms = nothing; }, false));
    CHECK(!kept([&](CapacitorRow& r) { r.v_rated = nothing; }, false));
    CHECK(!kept([&](CapacitorRow& r) { r.curves.mut().bias_curve = {}; }, true));
    CHECK(!kept([&](CapacitorRow& r) { r.curves.mut().bias_curve = points({0, 5}, {1e-4f, 9e-5f}); }, true));   // not up to 10 V
    CHECK(kept([&](CapacitorRow& r) { r.esr_frequency = 5e4; }, false));     // less at 100 kHz than there
    CHECK(!kept([&](CapacitorRow& r) { r.esr_frequency = 2e5; }, false));    // perhaps more
    // A ceramic that states a rating is held to it.
    CHECK(!kept([&](CapacitorRow& r) { r.ripple_current_rms = 0.01; r.ripple_current_frequency = 1e5; r.ripple_current_temperature = 25; }, true));

    for (const auto& change : std::vector<std::function<void(CapacitorDuty&)>>{[](auto& d) { d.rms = 0; }, [](auto& d) { d.charge = 0; }, [](auto& d) { d.ripple = 0; }, [](auto& d) { d.frequency = -1; },
                                                                               [](auto& d) { d.peak = 9; }, [&](auto& d) { d.ambient = nothing; }}) {
        CapacitorDuty d = DUTY;
        change(d);
        CHECK_THROWS_AS(s.best({d}, 0.8, 20, 1), LossError);
    }
    CHECK_THROWS_AS(s.best({}, 0.8, 20, 1), LossError);
    CHECK_THROWS_AS(s.best({DUTY}, 1.1, 20, 1), LossError);
    CHECK_THROWS_AS(s.best({DUTY}, 0.8, 0, 1), LossError);
}

TEST_CASE("waveform capacitor: a stated capacitance", "[waveform][capacitor]") {
    const auto film = [](const std::string& mpn, double farads, double side) { CapacitorRow r = row(mpn, farads, 25, side); r.technology = "film-polypropylene"; return r; };
    CapacitorRow one = ceramic("class 1", 11e-9, 25, 1);
    one.technology = "ceramic-class-1";
    one.dielectric_code = "C0G";
    one.curves.mut().bias_curve = {};
    const CapacitorSelector s = selector({film("33n", 33e-9, 3), film("47n", 47e-9, 2), one, ceramic("class 2", 33e-9, 25, 0.5)});
    CapacitorDuty tank = DUTY;
    tank.bothWays = true;
    tank.ripple = 1e-6;   // not looked at
    const auto names = [&](const CapacitanceWindow& w) { std::vector<std::string> out; for (const auto& c : s.best({tank}, w, 0.8, 5, 9)) out.push_back(std::to_string(c.devices) + " " + c.mpn); return out; };
    CHECK(names({95e-9, 105e-9}) == std::vector<std::string>{"3 33n"});       // 99; 47 gives 94 or 141, five of 11 only 55
    CHECK(names({32e-9, 34e-9}) == std::vector<std::string>{"3 class 1", "1 33n"});
    CHECK(names({93e-9, 100e-9}) == std::vector<std::string>{"2 47n", "3 33n"});
    CHECK(names({1e-9, 2e-9}).empty());
    // More of them for the current would be another capacitance.
    tank.rms = 5;
    CHECK(names({95e-9, 105e-9}) == std::vector<std::string>{"3 33n"});       // 2 A each
    tank.rms = 7;
    CHECK(names({95e-9, 105e-9}).empty());
    CHECK_THROWS_AS(s.best({tank}, {2, 1}, 0.8, 5, 1), LossError);
}
