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

// ── ABT #3937: Isat is compared at a temperature both records state ──────────────────────────
namespace {
using kelvin::crossref::isat::TemperatureBasis;

json point(double current, json drop, json temperature) {
    return {{"current", current}, {"percent_drop", drop}, {"temperature", temperature}};
}
json isat_spec(const char* mpn, json points) {
    return {{"mpn", mpn}, {"lifecycle_status", "production"}, {"value_si", 1e-5},
            {"saturation_current", points.at(0).at("current")}, {"saturation_points", points}};
}
std::string isat_verdict(const json& o, const json& s) {
    for (const auto& spec : kelvin::crossref::params_for("magnetic"))
        if (spec.key == "saturation_current")
            return kelvin::crossref::compare_param(spec, o, s).verdict;
    throw std::logic_error("no saturation_current row");
}
TemperatureBasis basis(const json& o, const json& s) {
    return kelvin::crossref::isat::stated_pair(o, s).basis;
}
}  // namespace

TEST_CASE("ABT #3937: Isat at a shared temperature does not depend on the table's order",
          "[review-helpers][crossref][magnetic]") {
    const json o = isat_spec("O", json::array({point(10, 20, 25)}));
    const json cold_first = isat_spec("S", json::array({point(10, 20, 25), point(7, 20, 125)}));
    const json hot_first = isat_spec("S", json::array({point(7, 20, 125), point(10, 20, 25)}));
    CHECK(basis(o, hot_first) == TemperatureBasis::Shared);
    CHECK(isat_verdict(o, cold_first) == "pass");
    CHECK(isat_verdict(o, hot_first) == "pass");
    // The verdict, the direction and the penalty read one pair.
    const auto p = kelvin::crossref::isat::stated_pair(o, hot_first);
    REQUIRE(p.like);
    CHECK(p.like->first == 10.0);
    CHECK(p.like->second == 10.0);
    // Without a drop criterion the figures at the shared temperature decide.
    CHECK(isat_verdict(isat_spec("O", json::array({point(10, nullptr, 25)})),
                       isat_spec("S", json::array({point(20, nullptr, 125),
                                                   point(5, nullptr, 25)}))) == "fail");
}

TEST_CASE("ABT #3937: no shared temperature is unverified, never a pass or a fail",
          "[review-helpers][crossref][magnetic]") {
    const json hot = isat_spec("O", json::array({point(7, 20, 125)}));
    const json room = isat_spec("S", json::array({point(7, 20, 25)}));
    const json low = isat_spec("S", json::array({point(1, 20, 25)}));
    CHECK(basis(hot, room) == TemperatureBasis::NoneShared);
    CHECK(isat_verdict(hot, room) == "unverified");
    CHECK(isat_verdict(hot, low) == "unverified");
    const json r = kelvin::crossref::cross_reference("magnetic", hot, json::array({room}));
    const json& c = r.at("candidates").at(0);
    INFO(c.dump(1));
    CHECK(c.at("direction") == "unknown");
    const std::string notes = c.at("notes").dump();
    CHECK(notes.find("125 degC on the original and at 25 degC on the substitute") !=
          std::string::npos);
}

TEST_CASE("ABT #3937: 20 and 25 degC are one temperature, 25 and 31 are not",
          "[review-helpers][crossref][magnetic]") {
    const json at20 = isat_spec("O", json::array({point(10, 30, 20)}));
    const json at25 = isat_spec("S", json::array({point(10, 30, 25)}));
    const json at31 = isat_spec("S", json::array({point(10, 30, 31)}));
    CHECK(basis(at20, at25) == TemperatureBasis::Shared);
    CHECK(isat_verdict(at20, at25) == "pass");
    CHECK(basis(at25, at31) == TemperatureBasis::NoneShared);
}

TEST_CASE("ABT #3937: an unstated temperature is not guessed",
          "[review-helpers][crossref][magnetic]") {
    const json none = isat_spec("O", json::array({point(10, 20, nullptr)}));
    const json none2 = isat_spec("S", json::array({point(5, 20, nullptr)}));
    CHECK(basis(none, none2) == TemperatureBasis::BothUnstated);
    CHECK(isat_verdict(none, none2) == "fail");
    const json stated = isat_spec("S", json::array({point(7, 20, 125), point(10, 20, 25)}));
    CHECK(basis(none, stated) == TemperatureBasis::OneStated);
    CHECK(isat_verdict(none, stated) == "pass");
    // CDRR126NP-150MC (4.6 A at 20 degC, 3.59 A at 125 degC, 10 % drop) against 744841414 (4 A,
    // nothing else stated), TAS values: read at 20 degC only (Alf 2026-12-22, second answer; the
    // first version of this rule kept the older 'warn', which the 125 degC figure produced).
    const json bare = isat_spec("S", json::array({point(4.0, nullptr, nullptr)}));
    CHECK(isat_verdict(isat_spec("O", json::array({point(4.6, 10, 20), point(3.59, 10, 125)})),
                       bare) == "fail");
    CHECK(isat_verdict(isat_spec("O", json::array({point(3.59, 10, 125), point(4.6, 10, 20)})),
                       bare) == "fail");
    const json r = kelvin::crossref::cross_reference("magnetic", none, json::array({stated}));
    CHECK(r.at("candidates").at(0).at("notes").dump().find("at no temperature on the original") !=
          std::string::npos);
}

// The records in fixtures/review_helpers_isat.ndjson are verbatim TAS records.
TEST_CASE("ABT #3937: against a record stating no temperature only the point nearest 25 degC counts",
          "[review-helpers][crossref][magnetic]") {
    using kelvin::crossref::isat::stated_pair;
    const json rows = rows_by_mpn(kelvin::build_magnetic_shard(fixture("review_helpers_isat.ndjson")));
    // Original 4.6 A at 20 degC, 3.59 A at 125 degC (10 % drop); substitute 4 A, nothing stated.
    const json& cdrr = rows.at("CDRR126NP-150MC");
    const json& we = rows.at("744841414");
    CHECK(basis(cdrr, we) == TemperatureBasis::OneStated);
    CHECK(isat_verdict(cdrr, we) == "fail");
    // Original 1.6 A at 10 %, no temperature; substitute 1.46 A at 20 degC, 1.1 A at 105 degC
    // (30 %). Only the hot figure "proved" a shortfall at the looser criterion.
    const json& sc = rows.at("SC3316F-470");
    const json& cdrh = rows.at("CDRH60D43RNP-470MC");
    CHECK(isat_verdict(sc, cdrh) == "warn");
    const auto p = stated_pair(sc, cdrh);
    CHECK(p.basis == TemperatureBasis::OneStated);
    REQUIRE(p.sub.size() == 1);
    CHECK(p.sub.front().current == 1.46);
    json o = sc, s = cdrh;
    for (json* x : {&o, &s}) (*x)["lifecycle_status"] = x->at("lifecycleStatus");
    const json r = kelvin::crossref::cross_reference("magnetic", o, json::array({s}));
    REQUIRE(r.at("candidates").size() == 1);
    const std::string notes = r.at("candidates").at(0).at("notes").dump();
    INFO(notes);
    CHECK(notes.find("at no temperature on the original") != std::string::npos);
    CHECK(notes.find("the substitute is read at 20 degC") != std::string::npos);
    CHECK(notes.find("1.1 A") == std::string::npos);

    // No criterion on either side: the raw figures. The record's headline scalar may be its hot
    // point; the pair is read off the table at 25 degC on the verdict and on the direction.
    json hot_headline = isat_spec("S", json::array({point(3, nullptr, 125), point(10, nullptr, 25)}));
    const json bare = isat_spec("O", json::array({point(10, nullptr, nullptr)}));
    REQUIRE(hot_headline.at("saturation_current") == 3.0);
    CHECK(isat_verdict(bare, hot_headline) == "pass");
    const auto q = stated_pair(bare, hot_headline);
    REQUIRE(q.like);
    CHECK(q.like->first == 10.0);
    CHECK(q.like->second == 10.0);
}

// Constructed tables: in the v32 data every record states the same drop criteria at each of its
// temperatures, so no real pair reaches this rule.
TEST_CASE("ABT #3937: a hotter shared temperature with a common drop beats room without one",
          "[review-helpers][crossref][magnetic]") {
    using kelvin::crossref::isat::stated_pair;
    // Room at 20 % against 30 %; 100 and 125 degC both at 30 %. The nearer to 25 degC is read.
    const json o = isat_spec("O", json::array({point(10, 20, 25), point(6, 30, 125),
                                               point(8, 30, 100)}));
    const json s = isat_spec("S", json::array({point(11, 30, 25), point(5, 30, 125),
                                               point(8, 30, 100)}));
    const auto p = stated_pair(o, s);
    CHECK(p.basis == TemperatureBasis::SharedForCriterion);
    REQUIRE(p.like);
    CHECK(p.like->first == 8.0);
    CHECK(p.like->second == 8.0);
    CHECK(p.drop_pct == 30.0);
    CHECK(p.orig_at == 100.0);
    CHECK(isat_verdict(o, s) == "pass");
    const json r = kelvin::crossref::cross_reference("magnetic", o, json::array({s}));
    REQUIRE(r.at("candidates").size() == 1);
    const std::string notes = r.at("candidates").at(0).at("notes").dump();
    INFO(notes);
    CHECK(notes.find("compared at 100 degC on the original and 100 degC on the substitute, at 30 %") !=
          std::string::npos);
    CHECK(notes.find("quoted at different criteria") == std::string::npos);

    // The common criterion may be bracketed (ABT #3761): 20 % between 10 and 30 % at 125 degC.
    const json bracket = isat_spec("S", json::array({point(11, 30, 25), point(4, 10, 125),
                                                     point(6, 30, 125)}));
    const json hot20 = isat_spec("O", json::array({point(10, 20, 25), point(5, 20, 125)}));
    const auto b = stated_pair(hot20, bracket);
    CHECK(b.basis == TemperatureBasis::SharedForCriterion);
    REQUIRE(b.like);
    CHECK(b.like->first == 5.0);
    CHECK(std::abs(b.like->second - 5.0) < 1e-9);

    // A common criterion at room keeps room, whatever the hot points say.
    const json room = isat_spec("S", json::array({point(10, 20, 25), point(1, 30, 100)}));
    CHECK(basis(o, room) == TemperatureBasis::Shared);
    CHECK(isat_verdict(o, room) == "pass");

    // No shared temperature has a common criterion: read at room, as before.
    const json none = isat_spec("S", json::array({point(11, 30, 25), point(1, 20, 100)}));
    const auto n = stated_pair(o, none);
    CHECK(n.basis == TemperatureBasis::Shared);
    CHECK_FALSE(n.like);
    CHECK(n.orig_at == 25.0);
    CHECK(isat_verdict(o, none) == "warn");

    // A colder shared temperature is not taken instead: Isat is higher there.
    const json cold_o = isat_spec("O", json::array({point(10, 20, 25), point(12, 30, -40)}));
    const json cold_s = isat_spec("S", json::array({point(11, 30, 25), point(12, 30, -40)}));
    CHECK(basis(cold_o, cold_s) == TemperatureBasis::Shared);
    CHECK(isat_verdict(cold_o, cold_s) == "warn");
}
