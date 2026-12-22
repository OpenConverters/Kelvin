// Tests the code review of 2026-12-22 found missing (ABT #3947). Expected values are the rules
// as the code comments and the owner decisions state them (the primary / secondary table above
// primary_unverified in CrossRef.hpp), not values read off the engine.
//
// The grade caps are a table, fixtures/review_grade_caps.json. "bases" are synthetic specs, one
// per kind of part, each a clean drop_in against its own copy; a case patches one or both sides
// (null = the record does not state it) and names the grade and the rows that decide it.
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "CrossRefDimensions.hpp"
#include "Select.hpp"

using namespace kelvin;
using json = nlohmann::json;

namespace {
constexpr double kUnstated = std::numeric_limits<double>::quiet_NaN();

// ---- grade caps ---------------------------------------------------------------------------------
json cap_table() {
    const std::string path = std::string(KELVIN_TEST_DIR) + "/fixtures/review_grade_caps.json";
    std::ifstream in(path);
    if (!in) throw std::runtime_error("cannot open " + path);
    return json::parse(in);
}
json spec_of(const json& base, const json& patch, const char* mpn) {
    json s = base.at("spec");
    for (const auto& [k, v] : patch.items()) s[k] = v;
    s["mpn"] = mpn;
    if (!s.contains("lifecycle_status")) s["lifecycle_status"] = "production";
    return s;
}
json graded(const json& base, const json& original, const json& substitute) {
    const json r = crossref::cross_reference(
        base.at("category").get<std::string>(), spec_of(base, original, "ORIGINAL"),
        json::array({spec_of(base, substitute, "SUBSTITUTE")}));
    REQUIRE(r.at("candidates").size() == 1);
    return r.at("candidates")[0];
}

// ---- selectors ----------------------------------------------------------------------------------
template <class Row>
Row named(Row r, const char* mpn) {
    r.mpn = mpn;
    r.manufacturer = "ACME";
    r.status = "production";
    return r;
}
template <class Row>
Shard<Row> shard_of(std::vector<Row> rows) {
    Shard<Row> s;
    for (size_t i = 0; i < rows.size(); ++i) rows[i].lineno = i + 1;
    s.meta.source_line_count = rows.size();
    s.rows = std::move(rows);
    return s;
}
// `pass` sits on the limit or just inside it, `fail` just outside in one value: `fail` is counted
// in `bucket` and nowhere else, and alone gives NoCandidates.
template <class Row, class Select>
void check_bucket(Row pass, Row fail, const std::string& bucket, Select select) {
    INFO(bucket);
    pass = named(pass, "PASS");
    fail = named(fail, "FAIL");
    const json r = select(shard_of<Row>({fail, pass}));
    REQUIRE(r.at("candidates").size() == 1);
    CHECK(r.at("candidates")[0].at("mpn") == "PASS");
    CHECK(r.at("rejections") == json{{bucket, 1}});
    bool threw = false;
    try {
        select(shard_of<Row>({fail}));
    } catch (const NoCandidates& e) {
        threw = true;
        CHECK(e.rejections == json{{bucket, 1}});
    }
    CHECK(threw);
}
// `row` with one member set to `value`.
template <class Row, class T, class V>
Row with(Row row, T Row::*member, V value) {
    row.*member = value;
    return row;
}
}  // namespace

// ---- grade_for ----------------------------------------------------------------------------------
TEST_CASE("grade_for: every input against the published ladder", "[crossref][grade][abt3947]") {
    using crossref::FootprintTier;
    using crossref::HeightFit;
    const FootprintTier tiers[] = {FootprintTier::Fits, FootprintTier::Smaller,
                                   FootprintTier::OneSizeLarger, FootprintTier::Overflows,
                                   FootprintTier::Unknown};
    const HeightFit heights[] = {HeightFit::Fits, HeightFit::Taller, HeightFit::MuchTaller,
                                 HeightFit::Unknown};
    struct Row {
        FootprintTier tier;
        bool warn, fail, footprint_unverified, missing;
        HeightFit height;
        const char* grade;
    };
    const auto F = FootprintTier::Fits;
    const auto H = HeightFit::Fits;
    // One cause at a time, then the pairs that settle which cause wins.
    const Row table[] = {
        {F, false, false, false, false, H, "drop_in"},
        {F, true, false, false, false, H, "minor_review"},
        {F, false, false, true, false, H, "minor_review"},
        {FootprintTier::OneSizeLarger, false, false, false, false, H, "minor_review"},
        {FootprintTier::Smaller, false, false, false, false, H, "minor_review"},
        {F, false, true, false, false, H, "major_review"},
        {F, false, false, false, true, H, "major_review"},
        {FootprintTier::Overflows, false, false, false, false, H, "redesign"},
        {F, false, false, false, false, HeightFit::MuchTaller, "redesign"},
        {F, true, true, true, false, H, "major_review"},
        {FootprintTier::Smaller, true, false, true, true, H, "major_review"},
        {FootprintTier::Overflows, true, true, true, true, H, "redesign"},
        {F, true, true, true, true, HeightFit::MuchTaller, "redesign"},
        // An unknown land is a cap only through footprint_unverified: neither record stating
        // one caps nothing (owner 2026-11-13, N1b).
        {FootprintTier::Unknown, false, false, false, false, H, "drop_in"},
        {FootprintTier::Unknown, false, false, true, false, H, "minor_review"},
        // Height-only clearance unknown is a secondary axis: a note, no cap.
        {F, false, false, false, false, HeightFit::Unknown, "drop_in"},
    };
    for (const char* status : {"recommended", "partial"})
        for (const Row& r : table) {
            CAPTURE(status, static_cast<int>(r.tier), r.warn, r.fail, r.footprint_unverified,
                    r.missing, static_cast<int>(r.height));
            CHECK(std::string(crossref::grade_for(status, r.tier, r.warn, r.fail,
                                                  r.footprint_unverified, r.missing, r.height)) ==
                  r.grade);
        }
    // A failed hard gate is no_substitute whatever else holds.
    for (const auto tier : tiers)
        for (const auto height : heights)
            for (int bits = 0; bits < 16; ++bits) {
                CAPTURE(static_cast<int>(tier), static_cast<int>(height), bits);
                CHECK(std::string(crossref::grade_for("no_substitute", tier, bits & 1, bits & 2,
                                                      bits & 4, bits & 8, height)) ==
                      "no_substitute");
            }
}

TEST_CASE("grade caps: every base part is a drop_in for its own copy",
          "[crossref][grade][abt3947]") {
    // Without this a case below could be capped by its base and not by its own patch.
    const json table = cap_table();
    REQUIRE(table.at("bases").size() > 20);
    for (const auto& [name, base] : table.at("bases").items()) {
        INFO(name);
        CHECK(graded(base, json::object(), json::object()).at("grade") == "drop_in");
    }
}

TEST_CASE("grade caps: each cap flag and rejection, both ways round",
          "[crossref][grade][abt3947]") {
    const json table = cap_table();
    REQUIRE(table.at("cases").size() > 100);
    for (const json& c : table.at("cases")) {
        INFO(c.dump());
        const json got =
            graded(table.at("bases").at(c.at("base").get<std::string>()), c.at("original"),
                   c.at("substitute"));
        INFO(got.dump());
        CHECK(got.at("grade") == c.at("grade"));
        const json& rows = c.at("rows");
        for (const auto& [name, verdict] : rows.items()) {
            bool seen = false;
            for (const json& p : got.at("params"))
                if (p.at("name") == name) {
                    seen = true;
                    CHECK(p.at("verdict") == verdict);
                }
            INFO("row " << name);
            CHECK(seen);
        }
        // Nothing else warned or failed: the grade comes from the cause the case names.
        for (const json& p : got.at("params")) {
            const std::string v = p.at("verdict");
            if (v != "fail" && v != "warn") continue;
            INFO("unexpected " << p.dump());
            CHECK(rows.contains(p.at("name").get<std::string>()));
        }
    }
}

// ---- selector rejection buckets -----------------------------------------------------------------
TEST_CASE("select bjt: each floor and the polarity reject into their own bucket",
          "[select][bjt][abt3947]") {
    BjtRow ok;
    ok.polarity = "npn";
    ok.vceo_rated = 40;
    ok.ic_continuous = 0.5;
    ok.hfe_min = 100;
    const auto select = [](const Shard<BjtRow>& s) {
        BjtConstraints c;
        c.vceo_min = 40;
        c.ic_min = 0.5;
        c.hfe_min = 100;
        c.polarity = "npn";
        return select_bjt(s, c, BjtTiebreaker::HighestHfe);
    };
    check_bucket(ok, with(ok, &BjtRow::polarity, "pnp"), "polarity_mismatch", select);
    check_bucket(ok, with(ok, &BjtRow::vceo_rated, 39.9), "vceo_low", select);
    check_bucket(ok, with(ok, &BjtRow::ic_continuous, 0.499), "ic_low", select);
    check_bucket(ok, with(ok, &BjtRow::hfe_min, 99), "hfe_low", select);
}

TEST_CASE("select igbt: an Ic below the floor is ic_low", "[select][igbt][abt3947]") {
    IgbtRow ok;
    ok.vces_rated = 600;
    ok.ic_continuous = 10;
    check_bucket(ok, with(ok, &IgbtRow::ic_continuous, 9.99), "ic_low",
                 [](const Shard<IgbtRow>& s) {
                     IgbtConstraints c;
                     c.vces_min = 600;
                     c.ic_min = 10;
                     return select_igbt(s, c, IgbtTiebreaker::LowestVceSat);
                 });
}

TEST_CASE("select varistor: a stated clamping voltage above the ceiling, a surge below the floor",
          "[select][varistor][abt3947]") {
    VaristorRow ok;
    ok.max_continuous_dc_voltage = 385;
    ok.clamping_voltage = 775;
    ok.peak_surge_current = 1200;
    const auto select = [](const Shard<VaristorRow>& s) {
        VaristorConstraints c;
        c.rated_continuous_voltage = 385;
        c.max_clamping_voltage = 775;
        c.min_peak_surge_current = 1200;
        return select_varistor(s, c, VaristorTiebreaker::LowestClampingVoltage);
    };
    check_bucket(ok, with(ok, &VaristorRow::clamping_voltage, 776), "clamping_high", select);
    check_bucket(ok, with(ok, &VaristorRow::peak_surge_current, 1199), "surge_low", select);
}

TEST_CASE("select connector: identities, ratings and undocumented ratings each have a bucket",
          "[select][connector][abt3947]") {
    ConnectorRow ok;
    ok.family = "boardToBoard";
    ok.polarity = "female";
    ok.positions = 20;
    ok.rated_current = 1;
    ok.rated_voltage = 100;
    const auto select = [](const Shard<ConnectorRow>& s) {
        ConnectorConstraints c;
        c.family = "boardToBoard";
        c.polarity = "female";
        c.positions = 20;
        c.current_min = 1;
        c.voltage_min = 100;
        return select_connector(s, c, ConnectorTiebreaker::HighestCurrentMargin);
    };
    check_bucket(ok, with(ok, &ConnectorRow::family, "terminalBlock"), "family_mismatch", select);
    check_bucket(ok, with(ok, &ConnectorRow::polarity, "male"), "polarity_mismatch", select);
    // The contact count is exact: more contacts are no better than fewer.
    check_bucket(ok, with(ok, &ConnectorRow::positions, 19), "positions_mismatch", select);
    check_bucket(ok, with(ok, &ConnectorRow::positions, 21), "positions_mismatch", select);
    check_bucket(ok, with(ok, &ConnectorRow::positions, kUnstated), "positions_undocumented",
                 select);
    check_bucket(ok, with(ok, &ConnectorRow::rated_current, 0.99), "current_low", select);
    check_bucket(ok, with(ok, &ConnectorRow::rated_current, kUnstated), "current_undocumented",
                 select);
    check_bucket(ok, with(ok, &ConnectorRow::rated_voltage, 99), "voltage_low", select);
    check_bucket(ok, with(ok, &ConnectorRow::rated_voltage, kUnstated), "voltage_undocumented",
                 select);
}

TEST_CASE("select magnetic by loss: only an inductor is a buck inductor",
          "[select][magnetic][abt3947]") {
    MagneticRow ok;
    ok.device_type = "inductor";
    ok.inductance = 22e-6;
    ok.saturation_current = 5;
    ok.rated_current = 5;
    ok.dcr = 0.05;
    const auto select = [](const Shard<MagneticRow>& s) {
        InductorOperatingPoint op;  // 20 V to 5 V, 1 A, 500 kHz: 0.34 A of ripple in 22 uH
        op.vin = 20;
        op.vout = 5;
        op.iout = 1;
        op.fsw = 500e3;
        MagneticConstraints c;
        c.target_inductance = 22e-6;
        c.loss_op = op;
        return select_magnetic_op_loss(s, c);
    };
    for (const char* type : {"transformer", "coupledInductor", "commonModeChoke", "chipBead",
                             "cableCore"})
        check_bucket(ok, with(ok, &MagneticRow::device_type, type),
                     std::string("subtype_") + type, select);
    check_bucket(ok, with(ok, &MagneticRow::device_type, ""), "subtype_unstated", select);
}

TEST_CASE("select timing: another technology is technology_mismatch",
          "[select][timing][abt3947]") {
    TimingRow ok;
    ok.technology = "crystalOscillator";
    ok.frequency = 25e6;
    const auto select = [](const Shard<TimingRow>& s) {
        TimingConstraints c;
        c.frequency = 25e6;
        c.max_frequency_deviation = 0;
        c.technology = "crystalOscillator";
        return select_timing(s, c);
    };
    // Exact, although the cross-reference lets both stand in for a quartz oscillator.
    for (const char* technology : {"mems", "tcxo"})
        check_bucket(ok, with(ok, &TimingRow::technology, technology), "technology_mismatch",
                     select);
}

// ---- browse query validation --------------------------------------------------------------------
TEST_CASE("browse: every malformed query is refused beside its accepted form",
          "[browse][abt3947]") {
    struct Case {
        const char* accepted;
        std::vector<const char*> refused;
    };
    // The controller table has a field of every kind: numbers, strings, booleans, lists.
    const std::vector<Case> cases = {
        // browse-table-begin
        {R"({})", {R"([])", R"("x")", R"(3)"}},
        {R"({"filters": {}})", {R"({"filters": []})", R"({"filters": "vref"})"}},
        {R"({"filters": {"mpn": "UC38"}})", {R"({"filters": {"mpn": 38}})", R"({"filters": {"mpn": ["UC38"]}})"}},
        {R"({"filters": {"manufacturer": ["TI"]}})", {R"({"filters": {"manufacturer": "TI"}})", R"({"filters": {"manufacturer": [1]}})"}},
        {R"({"filters": {"vref": {"min": 1, "max": 2.5}}})", {R"({"filters": {"vref": 1}})", R"({"filters": {"vref": [1, 2]}})", R"({"filters": {"vref": {"min": "1"}}})", R"({"filters": {"vref": {"max": "2"}}})", R"({"filters": {"vref": {"min": null}}})"}},
        {R"({"filters": {"category": ["pwm"]}})", {R"({"filters": {"category": "pwm"}})", R"({"filters": {"category": [true]}})"}},
        {R"({"filters": {"integrated_fet": true}})", {R"({"filters": {"integrated_fet": "true"}})", R"({"filters": {"integrated_fet": 1}})", R"({"filters": {"integrated_fet": [true]}})"}},
        {R"({"filters": {"topologies": ["buck"]}})", {R"({"filters": {"topologies": "buck"}})", R"({"filters": {"topologies": [2]}})", R"({"filters": {"topology": ["buck"]}})"}},
        {R"({"sort": {"field": "vref", "dir": "desc"}})", {R"({"sort": "vref"})", R"({"sort": {}})", R"({"sort": {"field": 1}})", R"({"sort": {"field": "vref", "dir": "down"}})", R"({"sort": {"field": "vref", "dir": 1}})", R"({"sort": {"field": "nope"}})", R"({"sort": {"field": "category"}})"}},
        {R"({"sort": {"field": "random", "seed": 7}})", {R"({"sort": {"field": "random"}})", R"({"sort": {"field": "random", "seed": 1.5}})", R"({"sort": {"field": "random", "seed": "7"}})", R"({"sort": {"field": "random", "seed": 7, "dir": "asc"}})"}},
        {R"({"sort": {"field": "vref", "near": 2.5}})", {R"({"sort": {"field": "vref", "near": 0}})", R"({"sort": {"field": "vref", "near": -1}})", R"({"sort": {"field": "vref", "near": "2.5"}})", R"({"sort": {"field": "vref", "near": 2.5, "dir": "asc"}})", R"({"sort": {"field": "mpn", "near": 2.5}})"}},
        {R"({"offset": 0})", {R"({"offset": -1})", R"({"offset": 1.5})", R"({"offset": "0"})"}},
        {R"({"limit": 0})", {R"({"limit": -1})", R"({"limit": 1.5})", R"({"limit": "10"})"}},
        {R"({"curves": false})", {R"({"curves": 0})", R"({"curves": "false"})"}},
        {R"({"withFacets": true})", {R"({"withFacets": 1})", R"({"withFacets": "yes"})"}},
        {R"({"withFacets": true, "facetTop": 1})", {R"({"facetTop": 0})", R"({"facetTop": 2.5})", R"({"facetTop": "3"})"}},
        {R"({"histogram": {"field": "vref", "buckets": 1}})", {R"({"histogram": "vref"})", R"({"histogram": {}})", R"({"histogram": {"field": 1}})", R"({"histogram": {"field": "nope"}})", R"({"histogram": {"field": "category"}})", R"({"histogram": {"field": "vref", "buckets": 0}})", R"({"histogram": {"field": "vref", "buckets": 1.5}})"}},
        {R"({"histogram": {"field": "vref", "buckets": 512, "log": true}})", {R"({"histogram": {"field": "vref", "buckets": 513}})", R"({"histogram": {"field": "vref", "log": 1}})"}},
        // browse-table-end
    };
    for (const Case& c : cases) {
        INFO("accepted " << c.accepted);
        CHECK_NOTHROW(browse::detail::parse_query<ControllerRow>(json::parse(c.accepted)));
        for (const char* q : c.refused) {
            INFO("refused " << q);
            CHECK_THROWS_AS(browse::detail::parse_query<ControllerRow>(json::parse(q)),
                            InvalidOptions);
        }
    }
}

TEST_CASE("browse: a parsed query carries the values it was given", "[browse][abt3947]") {
    using Q = browse::detail::Query<ControllerRow>;
    const auto parse = [](const char* q) {
        return browse::detail::parse_query<ControllerRow>(json::parse(q));
    };
    const Q q = parse(R"({"filters": {"mpn": "UC38", "vref": {"min": 1, "max": 2.5},
                                      "integrated_fet": false, "topologies": ["buck"]},
                          "sort": {"field": "vref", "dir": "desc"}, "offset": 3, "limit": 7,
                          "histogram": {"field": "vref", "buckets": 5, "log": true}})");
    CHECK(q.mpn_substr == "uc38");  // the match is case-insensitive
    REQUIRE(q.num_filters.size() == 1);
    CHECK(q.num_filters.begin()->second.min == 1);
    CHECK(q.num_filters.begin()->second.max == 2.5);
    REQUIRE(q.bool_filters.size() == 1);
    CHECK_FALSE(q.bool_filters.begin()->second);
    REQUIRE(q.list_filters.size() == 1);
    CHECK(q.list_filters.begin()->second == std::vector<std::string>{"buck"});
    CHECK(q.sort_key == Q::SortKey::Num);
    CHECK(q.sort_desc);
    CHECK(q.offset == 3);
    CHECK(q.limit == 7);
    CHECK(q.histogram_buckets == 5);
    CHECK(q.histogram_log);
    // One end of a range leaves the other open; a page holds at most 1000 rows.
    const Q open = parse(R"({"filters": {"vref": {"min": 1}}, "limit": 5000})");
    REQUIRE(open.num_filters.size() == 1);
    CHECK(open.num_filters.begin()->second.max == std::numeric_limits<double>::infinity());
    CHECK(open.limit == 1000);
}
