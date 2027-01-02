// One unit, several spellings (ABT #4409): real records, copied verbatim into tests/fixtures/, whose
// ripple tables state the temperature in [°C] and the current in [A rms].
#include <filesystem>
#include <fstream>
#include <map>
#include <string>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Views.hpp"

using nlohmann::json;

namespace {
std::map<std::string, json> records() {
    const auto path = std::filesystem::path(__FILE__).parent_path() / "fixtures" / "w10_ripple_unit_labels.ndjson";
    std::ifstream in(path);
    REQUIRE(in);
    std::map<std::string, json> out;
    for (std::string line; std::getline(in, line);) {
        json e = json::parse(line);
        out[e.at("capacitor").at("manufacturerInfo").at("datasheetInfo").at("part").at("partNumber")] = e;
    }
    return out;
}
}  // namespace

TEST_CASE("a ripple table labelled in °C is read", "[w10-units][extract][capacitor]") {
    const auto recs = records();
    REQUIRE(recs.size() == 4);
    const auto al = kelvin::extract_capacitor(recs.at("NRLCW221M160V22X25SF"));
    REQUIRE(al.has_value());
    const kelvin::CurvePts& t = al->curves->ripple_t_curve;
    REQUIRE_FALSE(t.empty());
    REQUIRE(t.x->size() == 5);
    CHECK(t.x->front() == 40.0f);
    CHECK(t.y->front() == 2.47f);
    CHECK(t.x->back() == 105.0f);
    CHECK(t.y->back() == 1.0f);

    const auto ta = kelvin::extract_capacitor(recs.at("NTC-T104K35TRAF"));
    REQUIRE(ta.has_value());
    REQUIRE_FALSE(ta->curves->ripple_t_curve.empty());
    CHECK(ta->curves->ripple_t_curve.y->back() == 0.15f);
}

TEST_CASE("a ripple current table labelled in A rms is read", "[w10-units][extract][capacitor]") {
    const auto r = kelvin::extract_capacitor(records().at("NRB-XL4R7M450V10X16F"));
    REQUIRE(r.has_value());
    const kelvin::CurvePts& f = r->curves->ripple_f_curve;
    REQUIRE_FALSE(f.empty());
    CHECK(f.x->back() == 100000.0f);
    CHECK(f.y->front() == 0.054f);
    CHECK(f.y->back() == 0.18f);
}

TEST_CASE("every spelling of a unit reads as the same curve, another unit does not",
          "[w10-units][extract][capacitor]") {
    json env = records().at("NRLCW221M160V22X25SF");
    json& elec = env.at("capacitor").at("manufacturerInfo").at("datasheetInfo").at("electrical");
    const json esr = {{"xData", {100.0, 1000.0}}, {"yData", {0.5, 0.25}}, {"xLabel", "Frequency [Hz]"}};
    elec["esrPoints"] = esr;
    auto kept = [&](const char* unit) {
        elec["esrPoints"]["yLabel"] = std::string("ESR [") + unit + "]";
        const auto r = kelvin::extract_capacitor(env);
        REQUIRE(r.has_value());
        return !r->curves->esr_curve.empty();
    };
    CHECK(kept("ohm"));
    CHECK(kept("Ohm"));
    CHECK(kept("\u03a9"));
    CHECK(kept("\u2126"));
    CHECK_FALSE(kept("mohm"));
    CHECK_FALSE(kept("m\u03a9"));
    CHECK_FALSE(kept("kOhm"));
}
