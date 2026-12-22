// Kelvin code review 2026-12-22: ABT #3927 (exact part-number filter) and ABT #3939 (a seed the
// selector refuses does not lose the rest of the BOM).
#include <set>
#include <string>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "Constraints.hpp"
#include "Index.hpp"
#include "KelvinApi.hpp"

using namespace kelvin;
using nlohmann::json;

namespace {
std::string fixtures_dir() { return std::string(KELVIN_TEST_DIR) + "/fixtures"; }

// Every catalogue record whose MPN contains "BC847", verbatim and in file order (103 records).
const Shard<BjtRow>& bc847_shard() {
    static const Shard<BjtRow> shard =
        build_bjt_shard(fixtures_dir() + "/review_3927_bc847_bjts.ndjson");
    return shard;
}

json browse_bc847(const json& filters) {
    return browse::browse_rows(bc847_shard(), json{{"filters", filters}});
}

template <class Row>
void check_wrong_type(const char* family) {
    INFO(family);
    for (const json& bad : {json(847), json(nullptr), json(true), json::array({"BC847"})}) {
        INFO(bad.dump());
        try {
            browse::detail::parse_query<Row>(json{{"filters", {{"mpnExact", bad}}}});
            FAIL("a non-string mpnExact was accepted");
        } catch (const InvalidOptions& e) {
            CHECK(e.reason == InvalidReason::InvalidValue);
        }
    }
    CHECK_NOTHROW(browse::detail::parse_query<Row>(json{{"filters", {{"mpnExact", "BC847"}}}}));
}

// A MOSFET between a transformer whose seed carries leakageInductance (as Kirchhoff's LLC, SRC,
// DAB, Weinberg and Zeta seeds do) and a resistor.
json bom_tas() {
    return json::parse(R"({
      "topology": {"stages": [{"name": "power", "circuit": {"components": [
        {"name": "T1", "data": {"magnetic": {}, "inputs": {"designRequirements": {
          "magnetizingInductance": {"nominal": 1e-4}, "turnsRatios": [{"nominal": 4.0}],
          "leakageInductance": [{"nominal": 1e-6}]}}}},
        {"name": "Q1", "data": {"semiconductor": {"mosfet": {}},
          "inputs": {"designRequirements": {"ratedDrainSourceVoltage": 60.0,
            "ratedContinuousDrainCurrent": 5.0, "maximumOnResistance": 0.1}}}},
        {"name": "Rb", "data": {"resistor": {},
          "inputs": {"designRequirements": {"resistance": {"nominal": 10000.0}}}}}
      ]}}]}
    })");
}

json component(const json& result, const std::string& ref) {
    for (const auto& c : result.at("components"))
        if (c.at("ref") == ref) return c;
    FAIL("no component " << ref);
    return {};
}
}  // namespace

TEST_CASE("mpnExact finds a part that 50 longer part numbers hide", "[review-exact]") {
    // The premise: the substring filter's first page of 50 does not reach the part BC847.
    const json page = browse_bc847({{"mpn", "BC847"}});
    REQUIRE(page.at("rows").size() == 50);
    REQUIRE(page.at("total").get<size_t>() > 50);
    for (const json& r : page.at("rows")) REQUIRE(r.at("mpn") != "BC847");

    for (const char* asked : {"BC847", "bc847"}) {
        INFO(asked);
        const json hit = browse_bc847({{"mpnExact", asked}});
        REQUIRE(hit.at("total") == 1);
        CHECK(hit.at("rows")[0].at("mpn") == "BC847");
        CHECK(hit.at("rows")[0].at("manufacturer") == "Nexperia");
        CHECK(!hit.at("rows")[0].contains("matchedOrderCodes"));
    }
}

TEST_CASE("mpnExact finds the base part by a whole order code", "[review-exact]") {
    const json hit = browse_bc847({{"mpnExact", "bc847bl3e6327xtma1"}});
    REQUIRE(hit.at("total") == 1);
    CHECK(hit.at("rows")[0].at("mpn") == "BC847BL3");
    CHECK(hit.at("rows")[0].at("matchedOrderCodes") == json::array({"BC847BL3E6327XTMA1"}));
    // Part of an order code is not the order code.
    CHECK(browse_bc847({{"mpnExact", "BC847BL3E6327"}}).at("total") == 0);
}

TEST_CASE("mpnExact returns every maker of the part number and combines with other filters",
          "[review-exact]") {
    const json hit = browse_bc847({{"mpnExact", "BC847B"}});
    std::set<std::string> makers;
    for (const json& r : hit.at("rows")) {
        CHECK(r.at("mpn") == "BC847B");
        makers.insert(r.at("manufacturer").get<std::string>());
    }
    CHECK(hit.at("total") == 3);
    CHECK(makers ==
          std::set<std::string>{"Central Semiconductor", "Nexperia", "Taiwan Semiconductor"});

    const json one = browse_bc847(
        {{"mpnExact", "BC847B"}, {"manufacturer", json::array({"Nexperia"})}});
    REQUIRE(one.at("total") == 1);
    CHECK(one.at("rows")[0].at("manufacturer") == "Nexperia");
    // Both part-number filters apply together.
    CHECK(browse_bc847({{"mpnExact", "BC847B"}, {"mpn", "BC847BW"}}).at("total") == 0);
}

TEST_CASE("mpnExact with no equal part number returns no row", "[review-exact]") {
    CHECK(browse_bc847({{"mpnExact", "BC84"}}).at("total") == 0);
    CHECK(browse_bc847({{"mpnExact", ""}}).at("total") == 0);  // not "no filter"
}

TEST_CASE("mpnExact is read by every family and refuses a value that is not a string",
          "[review-exact]") {
    check_wrong_type<MosfetRow>("mosfet");
    check_wrong_type<DiodeRow>("diode");
    check_wrong_type<CapacitorRow>("capacitor");
    check_wrong_type<ResistorRow>("resistor");
    check_wrong_type<ControllerRow>("controller");
    check_wrong_type<IgbtRow>("igbt");
    check_wrong_type<BjtRow>("bjt");
    check_wrong_type<VaristorRow>("varistor");
    check_wrong_type<MagneticRow>("magnetic");
    check_wrong_type<AnalogRow>("analog");
    check_wrong_type<TimingRow>("timing");
    check_wrong_type<ConnectorRow>("connector");
}

TEST_CASE("select_components records a refused seed and still fills the rest", "[review-exact]") {
    api::Engine eng(fixtures_dir(), "", /*quiet=*/true);
    const json res = api::select_components(eng, bom_tas(), json::object());
    REQUIRE(res.at("components").size() == 3);

    const json t1 = component(res, "T1");
    CHECK(t1.at("filled") == false);
    CHECK(t1.at("category") == "magnetic");
    CHECK(t1.at("error") == "InvalidOptions");
    CHECK(t1.at("reason") == to_string(InvalidReason::UnknownRequirement));
    CHECK(!t1.at("message").get<std::string>().empty());
    CHECK(!t1.contains("selection"));

    CHECK(component(res, "Q1").at("filled") == true);
    CHECK(component(res, "Q1").contains("mpn"));
    CHECK(component(res, "Rb").at("filled") == true);
}

TEST_CASE("select_components forwards maxCandidates and throws on a bad one", "[review-exact]") {
    api::Engine eng(fixtures_dir(), "", /*quiet=*/true);
    const json all = component(api::select_components(eng, bom_tas(), json::object()), "Q1");
    REQUIRE(all.at("selection").at("candidates").size() > 2);
    const json two =
        component(api::select_components(eng, bom_tas(), json{{"maxCandidates", 2}}), "Q1");
    CHECK(two.at("selection").at("candidates").size() == 2);
    CHECK(two.at("mpn") == all.at("mpn"));

    for (const json& bad : {json(0), json(-1), json(2.5), json("2"), json(nullptr)}) {
        INFO(bad.dump());
        try {
            api::select_components(eng, bom_tas(), json{{"maxCandidates", bad}});
            FAIL("a bad maxCandidates was accepted");
        } catch (const InvalidOptions& e) {
            CHECK(e.reason == InvalidReason::InvalidValue);
        }
    }
}
