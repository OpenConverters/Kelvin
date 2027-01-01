// [waveform][resistor] The smallest resistors that burn a power in any circuit.
#include <limits>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "WaveformLoss.hpp"
#include "WaveformResistor.hpp"

using namespace kelvin;
using namespace kelvin::waveform;
using Catch::Matchers::WithinRel;

namespace {

// A cube of `side` millimetres; its power at 70 degC falls to nothing at 170; 200 V.
ResistorRow row(const std::string& mpn, double ohms, double watts, double side) {
    ResistorRow r;
    r.mpn = mpn;
    r.manufacturer = "ACME";
    r.status = "production";
    r.technology = "thickFilm";
    r.resistance = ohms;
    r.power_rating = watts;
    r.power_rating_temperature = 70;
    r.derating_temperature = {-55, 70, 170};
    r.derating_amplitude = {1, 1, 0};
    r.max_voltage = 200;
    r.length_m = r.width_m = r.height_m = side * 1e-3;
    return r;
}
ResistorSelector selector(std::vector<ResistorRow> rows) {
    Shard<ResistorRow> s;
    s.rows = std::move(rows);
    return {s, true};
}
// 1 W and 100 V at 25 degC in 10 kohm.
const ResistorDuty DUTY{1, 100, 25};
const ResistanceWindow TEN{9.5e3, 10.5e3};

}  // namespace

TEST_CASE("waveform resistor: as many in parallel as resistance and power ask for", "[waveform][resistor]") {
    const auto one = [](const ResistorRow& r, const std::vector<ResistorDuty>& d, double use) { const auto c = selector({r}).best(d, TEN, use, 1, 20, 1); return c.empty() ? ResistorChoice{} : c[0]; };
    CHECK(one(row("a", 10e3, 2, 3), {DUTY}, 0.5).devices == 1);
    CHECK(one(row("a", 10e3, 1.9, 3), {DUTY}, 0.5).devices == 0);   // two would have 5 kohm
    const ResistorChoice two = one(row("a", 20e3, 1, 3), {DUTY}, 0.5);
    CHECK((two.devices == 2 && two.ohms == 10e3 && two.powerUse == 0.5 && two.statusStated));
    CHECK_THAT(two.volume, WithinRel(54e-9, 1e-12));
    CHECK(one(row("a", 20e3, 10, 3), {DUTY}, 0.5).devices == 2);    // one would have 20 kohm
    CHECK(one(row("a", 21e3, 1, 3), {DUTY}, 0.5).ohms == 10.5e3);
    CHECK(one(row("a", 21.1e3, 1, 3), {DUTY}, 0.5).devices == 0);
    CHECK(selector({row("a", 200e3, 1, 3)}).best({DUTY}, TEN, 0.5, 1, 19, 1).empty());
    CHECK(selector({row("a", 200e3, 1, 3)}).best({DUTY}, TEN, 0.5, 1, 20, 1).size() == 1);
    // The worst operating point counts: 1.5 W.
    CHECK(one(row("a", 30e3, 1, 3), {DUTY, {1.5, 100, 25}}, 0.5).powerUse == 0.5);
    CHECK(one(row("a", 30e3, 1, 3), {{1.5, 100, 25}, DUTY}, 0.5).powerUse == 0.5);
    CHECK(one(row("a", 20e3, 1, 3), {DUTY, {1.5, 100, 25}}, 0.5).devices == 0);
}

TEST_CASE("waveform resistor: power above the temperature of the rating", "[waveform][resistor]") {
    const auto use = [](ResistorRow r, double ambient) { const auto c = selector({r}).best({{1, 100, ambient}}, TEN, 1, 1, 20, 1); return c.empty() ? -1 : c[0].powerUse; };
    const ResistorRow r = row("a", 10e3, 2, 3);
    CHECK_THAT(use(r, 70), WithinRel(0.5, 1e-12));
    CHECK_THAT(use(r, 95), WithinRel(1 / 1.5, 1e-12));
    CHECK(use(r, 121) == -1);
    CHECK(use(r, 171) == -1);
    ResistorRow none = r;    // no curve: nothing is known above 70 degC
    none.derating_temperature.clear();
    none.derating_amplitude.clear();
    CHECK_THAT(use(none, 70), WithinRel(0.5, 1e-12));
    CHECK(use(none, 71) == -1);
}

TEST_CASE("waveform resistor: the smallest, and what does not suit", "[waveform][resistor]") {
    const double unstated = std::numeric_limits<double>::quiet_NaN();
    ResistorRow old = row("old", 10e3, 5, 1), sense = row("sense", 10e3, 5, 1), network = row("network", 10e3, 5, 1), power = row("power", 10e3, unstated, 1), at = row("at", 10e3, 5, 1),
                voltage = row("voltage", 10e3, 5, 1), size = row("size", 10e3, 5, unstated), low = row("low voltage", 10e3, 5, 1), unknown = row("unknown", 10e3, 5, 2);
    old.status = "obsolete";
    sense.current_sense = true;
    network.number_of_elements = 4;
    at.power_rating_temperature = unstated;
    voltage.max_voltage = unstated;
    low.max_voltage = 124;
    unknown.status = "";
    const ResistorSelector s = selector({row("large", 10e3, 5, 4), row("cooler", 10e3, 8, 3), row("same", 10e3, 5, 3), old, sense, network, power, at, voltage, size, low, unknown});
    CHECK(s.size() == 5);
    for (const auto& [why, rows] : std::map<std::string, std::uint64_t>{{"discontinued", 1}, {"current sense", 1}, {"network", 1}, {"power rating", 2}, {"voltage rating", 1}, {"body size", 1}}) CHECK(s.refused().at(why) == rows);
    const auto c = s.best({DUTY}, TEN, 0.5, 0.8, 20, 3);
    REQUIRE(c.size() == 3);
    CHECK((c[0].mpn == "unknown" && !c[0].statusStated));
    CHECK((c[1].mpn == "cooler" && c[2].mpn == "same"));   // of one size: the one used less
    CHECK(s.best({DUTY}, TEN, 0.5, 0.8, 20, 10).size() == 4);
    CHECK(s.best({DUTY}, TEN, 0.5, 0.81, 20, 1)[0].mpn == "low voltage");
    // An array that only its case declares.
    ResistorRow array = row("array", 10e3, 5, 1);
    array.case_code = "0402x4";
    CHECK(selector({array, row("one", 10e3, 5, 3)}).best({DUTY}, TEN, 0.5, 0.8, 20, 1)[0].mpn == "one");
}

TEST_CASE("waveform resistor: questions that are none", "[waveform][resistor]") {
    const ResistorSelector s = selector({row("a", 10e3, 2, 3)});
    const auto refused = [&](const std::vector<ResistorDuty>& d, ResistanceWindow w = TEN, double power = 0.5, double volts = 0.8, int most = 20, std::size_t count = 1) {
        try { s.best(d, w, power, volts, most, count); return false; } catch (const LossError& e) { return e.reason() == LossErrorReason::InputInvalid; }
    };
    CHECK(!refused({DUTY}));
    CHECK(refused({}));
    CHECK(refused({{0, 100, 25}}));
    CHECK(refused({{1, -1, 25}}));
    CHECK(refused({{1, 100, std::numeric_limits<double>::quiet_NaN()}}));
    CHECK(refused({DUTY}, {0, 1}));
    CHECK(refused({DUTY}, {2, 1}));
    CHECK(refused({DUTY}, TEN, 1.1));
    CHECK(refused({DUTY}, TEN, 0.5, 0));
    CHECK(refused({DUTY}, TEN, 0.5, 0.8, 0));
    CHECK(refused({DUTY}, TEN, 0.5, 0.8, 20, 0));
}
