// [review-engine] ABT #3938 (code review 2026-12-22): an option, query key or cross-reference
// option nobody reads, or one of the wrong type, is refused with its InvalidReason instead of being
// dropped; an unstated figure does not meet a ceiling; an allowlist that no passing part is on is
// NoCandidates, not an empty success. The records are the real TAS ones under tests/fixtures.
#include <cmath>
#include <limits>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "Browse.hpp"
#include "Constraints.hpp"
#include "CrossRef.hpp"
#include "KelvinApi.hpp"
#include "Requirements.hpp"
#include "Select.hpp"

using namespace kelvin;
using json = nlohmann::json;

namespace {
std::string fixtures(const char* sub = "") {
    return std::string(KELVIN_TEST_DIR) + "/fixtures" + sub;
}
api::Engine& engine() {
    static api::Engine e(fixtures(), "", true);
    return e;
}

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
// The rejections of a call that found nothing.
template <class F>
json rejections_of(F&& f) {
    try {
        f();
    } catch (const NoCandidates& e) {
        return e.rejections;
    }
    FAIL("expected NoCandidates");
    return {};
}

const json kMosfet = {{"ratedDrainSourceVoltage", 100.0},
                      {"ratedContinuousDrainCurrent", 10.0},
                      {"maximumOnResistance", 0.05}};
const json kDiode = {{"ratedReverseVoltage", 100.0}, {"ratedForwardCurrent", 1.0}};
const json kVaristor = {{"ratedContinuousVoltage", 10.0}};

json select(const char* family, const json& req, json options) {
    options["includeEnvelope"] = false;
    return engine().select(family, req, options);
}
InvalidReason select_reason(const char* family, const json& req, const json& options) {
    return reason_of([&] { select(family, req, options); });
}
InvalidReason browse_reason(const json& query) {
    return reason_of([&] { engine().browse("mosfet", query); });
}
}  // namespace

TEST_CASE("select refuses an option nobody reads", "[review-engine][options]") {
    // A misspelt key, another family's key, and a key inside each nested object.
    CHECK(select_reason("mosfet", kMosfet, {{"maxCandidate", 1}}) == InvalidReason::UnknownOption);
    CHECK(select_reason("diode", kDiode, {{"qrrMx", 50e-9}}) == InvalidReason::UnknownOption);
    CHECK(select_reason("mosfet", kMosfet, {{"qrrMax", 50e-9}}) == InvalidReason::UnknownOption);
    CHECK(select_reason("mosfet", kMosfet, {{"operatingPoint", {{"irms", 1.0}}}}) ==
          InvalidReason::UnknownOption);
    CHECK(select_reason("magnetic", {{"magnetizingInductance", 1e-5}},
                        {{"operatingPoint", {{"peak", 1.0}}}}) == InvalidReason::UnknownOption);
    const json loss = {{"position", "buckHighSide"}, {"inputVoltage", 48.0},
                       {"outputVoltage", 12.0},      {"outputCurrent", 5.0},
                       {"switchingFrequency", 2e5},  {"ambientTemperature", 25.0}};
    CHECK(select_reason("mosfet", kMosfet, {{"lossOperatingPoint", loss}}) ==
          InvalidReason::UnknownOption);
    CHECK(select_reason("timing", {{"frequency", 25e6}, {"maximumFrequencyDeviation", 0.0}},
                        {{"tiebreaker", "lowest_esr"}}) == InvalidReason::UnknownOption);
}

TEST_CASE("select refuses an option of the wrong type", "[review-engine][options]") {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    for (const json& o : std::vector<json>{{{"maxCandidates", "5"}},
                                           {{"maxCandidates", -1}},
                                           {{"maxCandidates", 2.5}},
                                           {{"maxManufacturerFraction", 0.0}},
                                           {{"maxManufacturerFraction", "0.5"}},
                                           {{"manufacturerAllowlist", "Nexperia"}},
                                           {{"manufacturerAllowlist", json::array({7})}},
                                           {{"manufacturerAllowlist", json::array({"  "})}},
                                           {{"excludeDiscontinued", "false"}},
                                           {{"allowMultiDie", 1}},
                                           {{"qgMax", "20e-9"}},
                                           {{"qgMax", nan}},
                                           {{"technologyAllowed", "GaN"}},
                                           {{"tiebreaker", 3}},
                                           {{"operatingPoint", 5}},
                                           {{"lossOperatingPoint", 5}},
                                           {{"priceQuantity", 0}},
                                           {{"switchingFrequency", "200k"}}}) {
        INFO(o.dump());
        CHECK(select_reason("mosfet", kMosfet, o) == InvalidReason::InvalidValue);
    }
    CHECK(select_reason("diode", kDiode, {{"qrrMax", "50e-9"}}) == InvalidReason::InvalidValue);
    CHECK(select_reason("controller", json::object(),
                        {{"topology", "buck"}, {"inputVoltage", 12.0},
                         {"switchingFrequency", 5e5}, {"integratedFet", "no"}}) ==
          InvalidReason::InvalidValue);
    CHECK(reason_of([] { engine().select("mosfet", kMosfet, json::array()); }) ==
          InvalidReason::InvalidValue);
}

TEST_CASE("select refuses an incomplete operating point", "[review-engine][options]") {
    CHECK(select_reason("mosfet", kMosfet, {{"operatingPoint", {{"iRms", 1.0}}}}) ==
          InvalidReason::MissingRequirement);
    CHECK(select_reason("mosfet", kMosfet, {{"operatingPoint", {{"iRms", 1.0}, {"fsw", 1e5}}}}) ==
          InvalidReason::MissingRequirement);
    CHECK(select_reason("mosfet", kMosfet, {{"lossOperatingPoint", json::object()}}) ==
          InvalidReason::MissingRequirement);
    CHECK(select_reason("controller", json::object(), {{"topology", "buck"}}) ==
          InvalidReason::MissingRequirement);
}

TEST_CASE("select keeps reading the options it knows; null is not given",
          "[review-engine][options]") {
    // The converter's own keys are accepted by every family.
    const json r = select("mosfet", kMosfet,
                          {{"maxCandidates", 3}, {"topology", "buck"}, {"inputVoltage", 48.0},
                           {"switchingFrequency", 2e5}});
    CHECK(r.at("candidates").size() == 3);
    CHECK(select("mosfet", kMosfet, {{"maxCandidates", 0}}).at("candidates").empty());
    CHECK(select("mosfet", kMosfet, {{"operatingPoint", {{"fsw", 2e5}}}}) ==
          select("mosfet", kMosfet, {{"opFsw", 2e5}}));
    CHECK_NOTHROW(select("mosfet", kMosfet,
                         {{"operatingPoint",
                           {{"iRms", 5.0}, {"vds", 48.0}, {"duty", 0.25}, {"fsw", 2e5}}}}));
    CHECK(select("mosfet", kMosfet,
                 {{"maxCandidates", nullptr}, {"operatingPoint", nullptr}, {"tiebreaker", nullptr},
                  {"lossOperatingPoint", nullptr}, {"manufacturerAllowlist", nullptr}}) ==
          select("mosfet", kMosfet, json::object()));
}

TEST_CASE("an unstated figure does not meet a stated ceiling", "[review-engine][ceiling]") {
    // 538 fixture diodes pass the ratings; 225 of them state no Qrr and 75 state more than 50 nC.
    const json d = select("diode", kDiode, {{"qrrMax", 50e-9}});
    CHECK(d.at("rejections").at("qrr_unstated") == 225);
    CHECK(d.at("rejections").at("qrr_high") == 75);
    CHECK(d.at("alternativesConsidered") == 238);
    CHECK_FALSE(select("diode", kDiode, json::object()).at("rejections").contains("qrr_unstated"));

    // 464 fixture varistors pass Vdc; 2 state no capacitance and 157 state more than 1 nF.
    json v = kVaristor;
    v["maximumCapacitance"] = 1e-9;
    const json c = select("varistor", v, json::object());
    CHECK(c.at("rejections").at("capacitance_unstated") == 2);
    CHECK(c.at("rejections").at("capacitance_high") == 157);
    CHECK(c.at("alternativesConsidered") == 305);

    // IRGP35B60PD states 2.0 V and FP50R12KT4 states none: neither meets 1.9 V.
    api::Engine igbts(fixtures("/unstated_nan_v24"), "", true);
    const json rej = rejections_of([&] {
        igbts.select("igbt",
                     {{"ratedCollectorEmitterVoltage", 600.0}, {"ratedCollectorCurrent", 30.0},
                      {"maximumSaturationVoltage", 1.9}},
                     {{"includeEnvelope", false}});
    });
    CHECK(rej.at("vce_sat_unstated") == 1);
    CHECK(rej.at("vce_sat_high") == 1);
}

TEST_CASE("a varistor that states no clamping voltage does not meet a clamping ceiling",
          "[review-engine][ceiling]") {
    // Every fixture varistor states one, so the gate is run on a row without it.
    VaristorRow r;
    r.mpn = "V";
    r.manufacturer = "M";
    r.status = "production";
    r.lineno = 1;
    r.max_continuous_dc_voltage = 26.0;
    r.clamping_voltage = std::numeric_limits<double>::quiet_NaN();
    Shard<VaristorRow> shard;
    shard.rows = {r};
    shard.meta.source_line_count = 1;
    VaristorConstraints c;
    c.rated_continuous_voltage = 10.0;
    CHECK_NOTHROW(select_varistor(shard, c, VaristorTiebreaker::LowestClampingVoltage));
    c.max_clamping_voltage = 50.0;
    CHECK(rejections_of([&] {
              select_varistor(shard, c, VaristorTiebreaker::LowestClampingVoltage);
          }).at("clamping_unstated") == 1);
}

TEST_CASE("an allowlist no passing part is on is NoCandidates", "[review-engine][mfr]") {
    // 224 fixture MOSFETs pass the ratings.
    const json rej = rejections_of([] {
        select("mosfet", kMosfet, {{"manufacturerAllowlist", json::array({"No Such Maker"})}});
    });
    CHECK(rej.at("manufacturer_not_allowed") == 224);
    const json nexperia = json::array({"Nexperia"});
    CHECK_NOTHROW(select("mosfet", kMosfet, {{"manufacturerAllowlist", nexperia}}));
    // The allowed set decides, not the page size.
    CHECK_NOTHROW(select("mosfet", kMosfet,
                         {{"manufacturerAllowlist", nexperia}, {"maxCandidates", 0}}));
}

TEST_CASE("browse refuses a key it does not read and a NaN bound", "[review-engine][browse]") {
    CHECK(browse_reason({{"filtres", json::object()}}) == InvalidReason::UnknownOption);
    CHECK(browse_reason({{"filters", {{"vds_rated", {{"mni", 5.0}}}}}}) ==
          InvalidReason::UnknownOption);
    CHECK(browse_reason({{"filters", {{"no_such_field", {{"min", 5.0}}}}}}) ==
          InvalidReason::UnknownOption);
    CHECK(browse_reason({{"sort", {{"field", "mpn"}, {"order", "asc"}}}}) ==
          InvalidReason::UnknownOption);
    CHECK(browse_reason({{"histogram", {{"field", "vds_rated"}, {"bins", 4}}}}) ==
          InvalidReason::UnknownOption);
    const double nan = std::numeric_limits<double>::quiet_NaN();
    CHECK(browse_reason({{"filters", {{"vds_rated", {{"min", nan}}}}}}) ==
          InvalidReason::InvalidValue);
    CHECK(browse_reason({{"filters", {{"vds_rated", {{"max", nan}}}}}}) ==
          InvalidReason::InvalidValue);
    CHECK_NOTHROW(engine().browse(
        "mosfet", {{"filters", {{"vds_rated", {{"min", 60.0}, {"max", 100.0}}}}},
                   {"sort", {{"field", "vds_rated"}, {"dir", "desc"}}},
                   {"offset", 0}, {"limit", 5}, {"withFacets", true}, {"facetTop", 5},
                   {"histogram", {{"field", "vds_rated"}, {"buckets", 4}, {"log", true}}},
                   {"curves", false}}));
}

TEST_CASE("cross_reference refuses an option it does not read or of the wrong type",
          "[review-engine][crossref]") {
    const json original = {{"mpn", "O"}};
    auto run = [&](const json& options) {
        return crossref::cross_reference_json("mosfet", original, json::array(), options);
    };
    CHECK(reason_of([&] { run({{"max_result", 3}}); }) == InvalidReason::UnknownOption);
    for (const json& o : std::vector<json>{{{"max_results", "3"}},
                                           {{"max_results", -1}},
                                           {{"original_verified", "true"}},
                                           {{"operating_voltage", "48"}},
                                           {{"requirements", 5}},
                                           {{"requirements", {{"vds_rated", "100"}}}},
                                           {{"requirements", {{"vds_rated", nullptr}}}}}) {
        INFO(o.dump());
        CHECK(reason_of([&] { run(o); }) == InvalidReason::InvalidValue);
    }
    CHECK_NOTHROW(run(nullptr));
    CHECK_NOTHROW(run({{"max_results", nullptr}, {"requirements", nullptr}}));
    CHECK_NOTHROW(run({{"original_verified", true}, {"max_results", 3}, {"primary_weight", 1.0},
                       {"check_footprint", true}, {"check_lifecycle", true},
                       {"operating_voltage", 48.0}, {"requirements", {{"vds_rated", 100.0}}}}));
}

TEST_CASE("the refusals left without a reason by decision", "[review-engine][reasons]") {
    CHECK(select_reason("mosfet", kMosfet, {{"tiebreaker", "no_such_order"}}) ==
          InvalidReason::Unclassified);
    CHECK(browse_reason({{"sort", {{"field", "random"}}}}) == InvalidReason::Unclassified);
}
