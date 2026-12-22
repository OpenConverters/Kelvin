// Kelvin code review 2026-12-22, helper headers.
// ABT #3936: package names of one JEDEC outline in the diode table, the class-1 dielectric's
// temperature range, the height a metric tantalum code states, whole-word manufacturer names.
// The diode records in fixtures/review_helpers_diode_case.ndjson are verbatim TAS records.
#include <cmath>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "Index.hpp"
#include "MfrPolicy.hpp"

using nlohmann::json;

namespace {
std::string fixture(const char* f) { return std::string(KELVIN_TEST_DIR) + "/fixtures/" + f; }

template <class Shard>
json rows_by_mpn(const Shard& sh) {
    json m = json::object();
    const json page = kelvin::browse::browse_rows(sh, json{{"limit", 100}, {"curves", true}});
    for (const auto& r : page.at("rows")) m[r.at("mpn").template get<std::string>()] = r;
    return m;
}

// Two diodes alike in everything but the case string.
json diode_pair(const std::string& original_case, const std::string& substitute_case) {
    json o = {{"mpn", "ORIGINAL"},  {"technology", "schottky"}, {"vrrm", 40.0},
              {"if_avg", 5.0},      {"case_code", original_case}, {"mount", "smt"},
              {"lifecycle_status", "production"}};
    json s = o;
    s["mpn"] = "SUBSTITUTE";
    s["case_code"] = substitute_case;
    const json r = kelvin::crossref::cross_reference("diode", o, json::array({s}));
    REQUIRE(r.at("candidates").size() == 1);
    return r.at("candidates").at(0);
}
}  // namespace

TEST_CASE("ABT #3936: a diode's DPAK, SC-70, TO-220 and TO-247 names fold per JEDEC outline",
          "[review-helpers][crossref][diode]") {
    using kelvin::crossref::canonical_diode_case;
    auto same = [](const char* a, const char* b) {
        return canonical_diode_case(a) == canonical_diode_case(b);
    };
    for (const char* s : {"TO-252", "DPAK (TO-252AA)", "TO-252 (DPAK)", "TO252 (DPAK)", "DPAK-3",
                          "DPAK-3 / TO-252-3", "TO-252 (D-PAK)", "TO-252-3"}) {
        INFO(s);
        CHECK(same("DPAK", s));
    }
    for (const char* s : {"SOT-323", "SOT323", "SOT-323 (SC-70)", "SC-70-3 / SOT-323-3", "SC70-3"}) {
        INFO(s);
        CHECK(same("SC-70", s));
    }
    CHECK(same("TO-220AB", "TO-220-3"));
    CHECK(same("TO-220AB", "TO-220AB 3L"));
    CHECK(same("TO-220AC", "TO-220AC 2L"));
    CHECK(same("TO-220AC", "TO-220-2"));
    CHECK(same("TO-247AD 2L", "TO-247-2"));
    CHECK(same("TO-247AD 3L", "TO-247-3"));

    // Another lead count, tab form or isolation is another land.
    CHECK_FALSE(same("TO-220AC", "TO-220AB"));
    CHECK_FALSE(same("TO-220-2", "TO-220-3"));
    CHECK_FALSE(same("TO-247AD 2L", "TO-247AD 3L"));
    CHECK_FALSE(same("TO-220AB", "ITO-220AB"));
    CHECK_FALSE(same("TO-220AC", "TO-220 FullPAK 2L"));
    CHECK_FALSE(same("TO-252-3", "TO-252-5"));
    CHECK_FALSE(same("DPAK", "SlimDPAK (TO-252AE)"));
    CHECK_FALSE(same("DPAK", "D2PAK"));
    CHECK_FALSE(same("SC-70", "SC-88A / SC-70-5"));
    CHECK_FALSE(same("SC-70", "SC-88-6 / SC-70-6 / SOT-363-6"));
    // A bare name does not state the lead count, and diode records use it for both.
    CHECK_FALSE(same("TO-220", "TO-220AB"));
    CHECK_FALSE(same("TO-220", "TO-220AC"));
    CHECK_FALSE(same("TO-247", "TO-247-2"));
    CHECK_FALSE(same("TO-247", "TO-247-3"));
    // A '+' outline is not the plain one, as for a MOSFET.
    CHECK_FALSE(same("D2PAK+", "D2PAK"));
}

TEST_CASE("ABT #3936: DPAK against DPAK (TO-252AA) is not a different land pattern for a diode",
          "[review-helpers][crossref][diode]") {
    const json rows =
        rows_by_mpn(kelvin::build_diode_shard(fixture("review_helpers_diode_case.ndjson")));
    REQUIRE(rows.size() == 7);
    auto code = [&](const char* mpn) { return rows.at(mpn).at("caseCode").get<std::string>(); };
    REQUIRE(code("STPS5L40") == "DPAK");
    REQUIRE(code("VS-8EWF06S-M3") == "DPAK (TO-252AA)");
    auto footprint = [&](const char* a, const char* b) {
        const json c = diode_pair(code(a), code(b));
        return c.at("footprint").is_string() ? c.at("footprint").get<std::string>() : "null";
    };
    CHECK(footprint("STPS5L40", "VS-8EWF06S-M3") != "different_case");
    CHECK(footprint("VCAN26A2-03G", "BAT54W") != "different_case");         // SOT-323, SC-70
    CHECK(footprint("STPS40L60CT", "FFSP2065BDN-F085") != "different_case");  // three leads
    CHECK(footprint("STPS10L60", "STPS40L60CT") == "different_case");  // TO-220AC, TO-220AB
}

TEST_CASE("ABT #3936: a class-1 substitute still has to reach the original's upper temperature",
          "[review-helpers][crossref][capacitor]") {
    using kelvin::crossref::dielectric_regression;
    const std::string x8r = dielectric_regression("X8R", "C0G");
    CHECK(x8r.find("upper temperature 125 degC vs 150") != std::string::npos);
    CHECK(x8r.find("capacitance change") == std::string::npos);
    CHECK(dielectric_regression("X7R", "C0G").empty());
    CHECK(dielectric_regression("X5R", "C0G").empty());
    CHECK(dielectric_regression("X7R", "U2J").empty());
    CHECK_FALSE(dielectric_regression("C0G", "X7R").empty());
}

TEST_CASE("ABT #3936: a metric tantalum code keeps the height it states",
          "[review-helpers][crossref][capacitor]") {
    using kelvin::crossref::resolve_dimensions;
    const auto a = resolve_dimensions("3216-18", "capacitor");
    REQUIRE(a);
    REQUIRE(a->height);
    CHECK(std::fabs(*a->height - 1.8e-3) < 1e-9);
    CHECK(std::fabs(*a->length - 3.2e-3) < 1e-9);
    const auto low = resolve_dimensions("3216-10", "capacitor");
    REQUIRE((low && low->height));
    CHECK(std::fabs(*low->height - 1.0e-3) < 1e-9);
    const auto d = resolve_dimensions("7343-31", "capacitor");
    REQUIRE((d && d->height));
    CHECK(std::fabs(*d->height - 3.1e-3) < 1e-9);
    // No suffix, no height.
    const auto bare = resolve_dimensions("7343", "capacitor");
    REQUIRE(bare);
    CHECK_FALSE(bare->height);
}

TEST_CASE("ABT #3936: a manufacturer allowlist matches whole names or whole words",
          "[review-helpers][select][mfr]") {
    using namespace kelvin;
    auto allowed = [](const char* name, const char* entry) {
        MfrPolicy p;
        p.allowlist = {norm_mfr(entry)};
        return mfr_allowed(name, p);
    };
    CHECK_FALSE(allowed("Vishay Intertechnology", "TE"));
    CHECK_FALSE(allowed("Infineon", "ON"));
    CHECK_FALSE(allowed("onsemi", "ON"));
    CHECK(allowed("TE Connectivity", "TE"));
    CHECK(allowed("ON Semiconductor", "on"));
    CHECK(allowed("Vishay Intertechnology", "vishay"));
    CHECK(allowed("Würth Elektronik", "wurth"));
    CHECK(allowed("Würth Elektronik", "Würth Elektronik"));
    CHECK(allowed("Diodes Inc.", "Diodes Inc."));
    CHECK(allowed("Skyworks (Silicon Labs)", "Silicon Labs"));
    CHECK_FALSE(allowed("Würth Elektronik", "Elektronik Würth"));
    MfrPolicy none;
    CHECK(mfr_allowed("Infineon", none));
}
