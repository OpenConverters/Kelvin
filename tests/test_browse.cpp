// [browse] The catalogue-browsing surface (Browse.hpp): filter/sort/facet/paginate over shard
// rows. Covers the faceted-search "count over all other filters" rule, NaN-last sorting,
// pagination, the unknown-field guard, and the Engine-level unloaded-shard guard.
#include <algorithm>
#include <cctype>
#include <limits>
#include <set>
#include <string>
#include <vector>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "Browse.hpp"
#include "Index.hpp"
#include "KelvinApi.hpp"

using namespace kelvin;
using nlohmann::json;

namespace {
std::string fixtures_dir() { return std::string(KELVIN_TEST_DIR) + "/fixtures"; }
}  // namespace

TEST_CASE("browse: unfiltered page over the mosfet fixture", "[browse]") {
    auto shard = build_mosfet_shard(fixtures_dir() + "/mosfets.ndjson");
    json r = browse::browse_rows(shard, json{{"limit", 10}});
    REQUIRE(r.at("family") == "mosfet");
    REQUIRE(r.at("total").get<uint64_t>() == shard.meta.row_count);
    REQUIRE(r.at("rows").size() == 10);
    // Default order is lineno ascending (file order).
    REQUIRE(r.at("rows")[0].at("lineno").get<uint32_t>() <
            r.at("rows")[9].at("lineno").get<uint32_t>());
    // Every row carries identity + locator + the family fields.
    const json& row = r.at("rows")[0];
    REQUIRE(row.contains("mpn"));
    REQUIRE(row.contains("manufacturer"));
    REQUIRE(row.contains("srcOffset"));
    REQUIRE(row.contains("srcLength"));
    REQUIRE(row.contains("vds_rated"));
    REQUIRE(row.contains("technology"));
}

TEST_CASE("browse: numeric range filter excludes absent values", "[browse]") {
    auto shard = build_mosfet_shard(fixtures_dir() + "/mosfets.ndjson");
    json all = browse::browse_rows(shard, json::object());
    json hv = browse::browse_rows(
        shard, json{{"filters", {{"vds_rated", {{"min", 100.0}}}}}, {"limit", 1000}});
    REQUIRE(hv.at("total").get<uint64_t>() < all.at("total").get<uint64_t>());
    for (const auto& row : hv.at("rows")) REQUIRE(row.at("vds_rated").get<double>() >= 100.0);
}

// A record with no `outputCapacitance` was extracted as coss = 0 — zero output
// capacitance, physically impossible, and the one field in the row that reported an
// absent value as a number while every other absent field reported null (ABT #484).
TEST_CASE("browse: absent output capacitance reports null, never 0 F", "[browse]") {
    auto shard = build_mosfet_shard(fixtures_dir() + "/mosfets.ndjson");
    json r = browse::browse_rows(shard, json{{"limit", 1000}});
    bool saw_absent = false, saw_present = false;
    for (const auto& row : r.at("rows")) {
        const json& coss = row.at("coss");
        if (coss.is_null()) {
            saw_absent = true;
            continue;
        }
        REQUIRE(coss.get<double>() > 0.0);
        saw_present = true;
    }
    REQUIRE(saw_absent);   // the fixture holds records stating no output capacitance...
    REQUIRE(saw_present);  // ...and records stating one, which must still read through
}

// A record with no reverseRecoveryCharge/reverseRecoveryTime was extracted as qrr = 0,
// trr = 0 — the ideal diode, and the only fields in the row reporting an absent value as
// a number while every other absent field reported null (ABT #489). A record that STATES
// zero is the opposite case and must survive: on a Schottky/SiC there is no minority
// charge to recover, and the physics validator flags a NON-zero Qrr on one as suspicious.
TEST_CASE("browse: absent reverse recovery reports null, a stated 0 stays 0", "[browse]") {
    auto shard = build_diode_shard(fixtures_dir() + "/diodes.ndjson");
    json r = browse::browse_rows(shard, json{{"limit", 1000}});
    bool saw_absent = false, saw_stated_zero = false, saw_positive = false;
    for (const auto& row : r.at("rows")) {
        const json& qrr = row.at("qrr");
        REQUIRE(row.contains("trr"));
        if (qrr.is_null()) {
            saw_absent = true;
            continue;
        }
        const double v = qrr.get<double>();
        REQUIRE(v >= 0.0);
        if (v == 0.0) {
            saw_stated_zero = true;
            // Only a majority-carrier device says zero; nothing else may reach 0 C.
            const std::string tech = row.at("technology").get<std::string>();
            REQUIRE((tech == "schottky" || tech == "sicSchottky"));
        } else {
            saw_positive = true;
        }
    }
    REQUIRE(saw_absent);       // records stating no recovery data...
    REQUIRE(saw_stated_zero);  // ...records stating zero, which is a measurement...
    REQUIRE(saw_positive);     // ...and records stating a real charge
}

TEST_CASE("browse: sort by numeric field, NaN last, desc", "[browse]") {
    auto shard = build_magnetic_shard(fixtures_dir() + "/magnetics.ndjson");
    json r = browse::browse_rows(
        shard, json{{"sort", {{"field", "inductance"}, {"dir", "desc"}}}, {"limit", 1000}});
    double prev = std::numeric_limits<double>::infinity();
    bool seen_null = false;
    size_t numbers = 0;
    for (const auto& row : r.at("rows")) {
        if (row.at("inductance").is_null()) {
            seen_null = true;
            continue;
        }
        REQUIRE_FALSE(seen_null);  // once nulls start, no numbers may follow
        double v = row.at("inductance").get<double>();
        REQUIRE(v <= prev);
        prev = v;
        ++numbers;
    }
    // Neither half of "sorted, NaN last" may go unexercised (ABT #3947).
    REQUIRE(r.at("rows").size() == shard.meta.row_count);
    REQUIRE(numbers >= 2);
    REQUIRE(seen_null);
}

TEST_CASE("browse: facets are counted over all other filters, not their own", "[browse]") {
    auto shard = build_mosfet_shard(fixtures_dir() + "/mosfets.ndjson");
    json unfiltered = browse::browse_rows(shard, json{{"withFacets", true}, {"limit", 0}});
    const json& mfr_facet = unfiltered.at("facets").at("manufacturer").at("values");
    REQUIRE(mfr_facet.size() >= 2);
    std::string top_mfr = mfr_facet[0][0].get<std::string>();

    // Filtering to one manufacturer must NOT collapse the manufacturer facet itself...
    json filtered = browse::browse_rows(
        shard, json{{"filters", {{"manufacturer", {top_mfr}}}}, {"withFacets", true}, {"limit", 0}});
    REQUIRE(filtered.at("facets").at("manufacturer").at("values").size() == mfr_facet.size());
    // ...while the result set is restricted to it.
    REQUIRE(filtered.at("total").get<uint64_t>() == mfr_facet[0][1].get<uint64_t>());
    // The technology facet IS restricted by the manufacturer filter.
    uint64_t tech_total = 0;
    for (const auto& v : filtered.at("facets").at("technology").at("values"))
        tech_total += v[1].get<uint64_t>();
    REQUIRE(tech_total == filtered.at("total").get<uint64_t>());
}

TEST_CASE("browse: mpn substring filter is case-insensitive", "[browse]") {
    auto shard = build_mosfet_shard(fixtures_dir() + "/mosfets.ndjson");
    json all = browse::browse_rows(shard, json{{"limit", 1}});
    std::string mpn = all.at("rows")[0].at("mpn").get<std::string>();
    std::string probe = mpn.substr(0, std::min<size_t>(4, mpn.size()));
    for (auto& c : probe) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    json r = browse::browse_rows(shard, json{{"filters", {{"mpn", probe}}}, {"limit", 1000}});
    // Exactly the rows whose MPN or order code holds the substring: an ignored filter fails.
    const auto holds = [&probe](std::string s) {
        for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s.find(probe) != std::string::npos;
    };
    const json every = browse::browse_rows(shard, json{{"limit", 1000}});
    REQUIRE(every.at("rows").size() == shard.meta.row_count);
    uint64_t expected = 0;
    for (const auto& row : every.at("rows")) {
        bool match = holds(row.at("mpn").get<std::string>());
        if (row.contains("orderCodes"))
            for (const auto& code : row.at("orderCodes")) match = match || holds(code.get<std::string>());
        expected += match ? 1 : 0;
    }
    REQUIRE(expected >= 1);
    REQUIRE(expected < shard.meta.row_count);
    REQUIRE(r.at("total").get<uint64_t>() == expected);
    REQUIRE(r.at("rows").size() == expected);
}

TEST_CASE("browse: pagination is stable and non-overlapping", "[browse]") {
    auto shard = build_capacitor_shard(fixtures_dir() + "/capacitors.ndjson");
    json sort = {{"field", "capacitance"}, {"dir", "asc"}};
    json p1 = browse::browse_rows(shard, json{{"sort", sort}, {"offset", 0}, {"limit", 5}});
    json p2 = browse::browse_rows(shard, json{{"sort", sort}, {"offset", 5}, {"limit", 5}});
    REQUIRE(p1.at("rows").size() == 5);
    REQUIRE(p2.at("rows").size() == 5);
    for (const auto& a : p1.at("rows"))
        for (const auto& b : p2.at("rows")) REQUIRE(a.at("lineno") != b.at("lineno"));
    // The two pages are the first ten of one ascending order.
    const json both = browse::browse_rows(shard, json{{"sort", sort}, {"offset", 0}, {"limit", 10}});
    REQUIRE(both.at("rows").size() == 10);
    double prev = 0;
    for (size_t i = 0; i < 10; ++i) {
        const json& row = i < 5 ? p1.at("rows")[i] : p2.at("rows")[i - 5];
        REQUIRE(row.at("lineno") == both.at("rows")[i].at("lineno"));
        const double v = row.at("capacitance").get<double>();
        REQUIRE(v >= prev);
        prev = v;
    }
}

TEST_CASE("browse: numeric ranges report min/max/present", "[browse]") {
    auto shard = build_magnetic_shard(fixtures_dir() + "/magnetics.ndjson");
    json r = browse::browse_rows(shard, json{{"withFacets", true}, {"limit", 0}});
    const json& ind = r.at("ranges").at("inductance");
    REQUIRE(ind.at("present").get<uint64_t>() > 0);
    REQUIRE(ind.at("min").get<double>() <= ind.at("max").get<double>());
    // The range is that of the rows themselves.
    const json every = browse::browse_rows(shard, json{{"limit", 1000}});
    REQUIRE(every.at("rows").size() == shard.meta.row_count);
    uint64_t present = 0;
    double lo = std::numeric_limits<double>::infinity(), hi = -lo;
    for (const auto& row : every.at("rows")) {
        if (row.at("inductance").is_null()) continue;
        const double v = row.at("inductance").get<double>();
        lo = std::min(lo, v);
        hi = std::max(hi, v);
        ++present;
    }
    REQUIRE(ind.at("present").get<uint64_t>() == present);
    REQUIRE(ind.at("min").get<double>() == Catch::Approx(lo));
    REQUIRE(ind.at("max").get<double>() == Catch::Approx(hi));
}

TEST_CASE("browse: unknown filter or sort field throws InvalidOptions", "[browse]") {
    auto shard = build_mosfet_shard(fixtures_dir() + "/mosfets.ndjson");
    REQUIRE_THROWS_AS(
        browse::browse_rows(shard, json{{"filters", {{"nonsense", {{"min", 1.0}}}}}}),
        InvalidOptions);
    REQUIRE_THROWS_AS(browse::browse_rows(shard, json{{"sort", {{"field", "nonsense"}}}}),
                      InvalidOptions);
}

namespace {
std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
// Every adjacent pair is in case-folded order (asc or desc), ties broken by lineno asc; and the
// fixture actually exercises case — at least one adjacent pair is OUT of byte order, so a
// byte-order sort could not produce this sequence.
void check_ci_order(const json& rows, const char* key, bool desc) {
    REQUIRE(rows.size() > 1);
    bool byte_order_broken = false;
    for (size_t i = 0; i + 1 < rows.size(); ++i) {
        const std::string a = rows[i].at(key).get<std::string>();
        const std::string b = rows[i + 1].at(key).get<std::string>();
        const std::string la = lower(a), lb = lower(b);
        INFO(key << " rows " << i << ": '" << a << "' then '" << b << "'");
        if (la == lb) {
            REQUIRE(rows[i].at("lineno").get<uint32_t>() < rows[i + 1].at("lineno").get<uint32_t>());
        } else {
            REQUIRE((desc ? la > lb : la < lb));
        }
        if (desc ? a < b : a > b) byte_order_broken = true;
    }
    REQUIRE(byte_order_broken);  // premise: the fixture mixes case across the sort key
}
std::vector<uint32_t> linenos(const json& rows) {
    std::vector<uint32_t> v;
    for (const auto& r : rows) v.push_back(r.at("lineno").get<uint32_t>());
    return v;
}
}  // namespace

// Owner 2026-11-15: alphabetic columns sort case-insensitively ("SiR680ADP" next to "SIR..",
// "onsemi" among the O's, not after "Wolfspeed").
TEST_CASE("browse: mpn sort is case-insensitive, ties by lineno", "[browse][sort]") {
    auto shard = build_mosfet_shard(fixtures_dir() + "/mosfets.ndjson");
    json asc = browse::browse_rows(shard, json{{"sort", {{"field", "mpn"}, {"dir", "asc"}}},
                                               {"limit", 1000}});
    REQUIRE(asc.at("rows").size() == asc.at("total").get<size_t>());
    check_ci_order(asc.at("rows"), "mpn", false);
    json desc = browse::browse_rows(shard, json{{"sort", {{"field", "mpn"}, {"dir", "desc"}}},
                                                {"limit", 1000}});
    check_ci_order(desc.at("rows"), "mpn", true);
}

TEST_CASE("browse: manufacturer sort is case-insensitive, ties by lineno", "[browse][sort]") {
    auto shard = build_mosfet_shard(fixtures_dir() + "/mosfets.ndjson");
    json asc = browse::browse_rows(
        shard, json{{"sort", {{"field", "manufacturer"}, {"dir", "asc"}}}, {"limit", 1000}});
    REQUIRE(asc.at("rows").size() == asc.at("total").get<size_t>());
    check_ci_order(asc.at("rows"), "manufacturer", false);
}

TEST_CASE("browse: random sort is a seeded, deterministic permutation", "[browse][sort]") {
    auto shard = build_capacitor_shard(fixtures_dir() + "/capacitors.ndjson");
    auto run = [&](const json& sort, size_t offset, size_t limit) {
        json q{{"offset", offset}, {"limit", limit}};
        if (!sort.is_null()) q["sort"] = sort;
        return browse::browse_rows(shard, q);
    };
    const json s42{{"field", "random"}, {"seed", 42}};
    const json s43{{"field", "random"}, {"seed", 43}};
    json base = run(nullptr, 0, 1000);
    json a = run(s42, 0, 1000);
    json b = run(s42, 0, 1000);
    json c = run(s43, 0, 1000);
    REQUIRE(a.at("total") == base.at("total"));
    REQUIRE(a.at("rows").size() == base.at("rows").size());
    // Same seed -> same order; different seed -> different order; neither is file order.
    REQUIRE(linenos(a.at("rows")) == linenos(b.at("rows")));
    REQUIRE(linenos(a.at("rows")) != linenos(c.at("rows")));
    REQUIRE(linenos(a.at("rows")) != linenos(base.at("rows")));
    // Paging under one seed is consistent: pages concatenate to the full order.
    json p1 = run(s42, 0, 7), p2 = run(s42, 7, 7);
    std::vector<uint32_t> paged = linenos(p1.at("rows"));
    for (auto l : linenos(p2.at("rows"))) paged.push_back(l);
    std::vector<uint32_t> full = linenos(a.at("rows"));
    REQUIRE(paged == std::vector<uint32_t>(full.begin(), full.begin() + 14));
}

TEST_CASE("browse: random sort permutes exactly the filtered set", "[browse][sort]") {
    auto shard = build_mosfet_shard(fixtures_dir() + "/mosfets.ndjson");
    const json filt{{"vds_rated", {{"min", 100.0}}}};
    json base = browse::browse_rows(shard, json{{"filters", filt}, {"limit", 1000}});
    json rnd = browse::browse_rows(
        shard, json{{"filters", filt}, {"sort", {{"field", "random"}, {"seed", 7}}},
                    {"limit", 1000}});
    REQUIRE(base.at("total").get<size_t>() > 1);
    REQUIRE(rnd.at("total") == base.at("total"));
    std::vector<uint32_t> x = linenos(rnd.at("rows")), y = linenos(base.at("rows"));
    REQUIRE(x != y);
    std::sort(x.begin(), x.end());
    REQUIRE(x == y);  // base is lineno ascending
    REQUIRE(std::set<uint32_t>(x.begin(), x.end()).size() == x.size());
}

TEST_CASE("browse: random sort requires an integer seed and takes no dir", "[browse][sort]") {
    auto shard = build_mosfet_shard(fixtures_dir() + "/mosfets.ndjson");
    auto q = [](json sort) { return json{{"sort", sort}}; };
    REQUIRE_THROWS_AS(browse::browse_rows(shard, q({{"field", "random"}})), InvalidOptions);
    REQUIRE_THROWS_AS(browse::browse_rows(shard, q({{"field", "random"}, {"seed", "42"}})),
                      InvalidOptions);
    REQUIRE_THROWS_AS(browse::browse_rows(shard, q({{"field", "random"}, {"seed", 4.2}})),
                      InvalidOptions);
    REQUIRE_THROWS_AS(browse::browse_rows(shard, q({{"field", "random"}, {"seed", nullptr}})),
                      InvalidOptions);
    REQUIRE_THROWS_AS(
        browse::browse_rows(shard, q({{"field", "random"}, {"seed", 1}, {"dir", "asc"}})),
        InvalidOptions);
    REQUIRE_NOTHROW(browse::browse_rows(shard, q({{"field", "random"}, {"seed", -5}})));
    REQUIRE_NOTHROW(
        browse::browse_rows(shard, q({{"field", "random"}, {"seed", 4294967295ULL}})));
}

TEST_CASE("browse: controller topologies list facet + filter", "[browse]") {
    auto shard = build_controller_shard(fixtures_dir() + "/controllers.ndjson");
    json r = browse::browse_rows(shard, json{{"withFacets", true}, {"limit", 0}});
    const json& topo = r.at("facets").at("topologies").at("values");
    REQUIRE(topo.size() >= 1);
    std::string top_topo = topo[0][0].get<std::string>();
    json f = browse::browse_rows(
        shard, json{{"filters", {{"topologies", {top_topo}}}}, {"limit", 1000}});
    REQUIRE(f.at("total").get<uint64_t>() == topo[0][1].get<uint64_t>());
}

// ABT #4307: the site's home page read "status not indexed" for the controllers, because browse
// had no is_production for them, while 1,564 of the 2,133 records here state "production".
TEST_CASE("browse: controllers filter by production status", "[browse]") {
    auto shard = build_controller_shard(fixtures_dir() + "/controllers.ndjson");
    const auto total = [&](bool want) {
        return browse::browse_rows(shard, json{{"filters", {{"is_production", want}}}, {"limit", 0}})
            .at("total").get<uint64_t>();
    };
    uint64_t production = 0;
    for (const auto& r : shard.rows) production += r.status == "production";
    REQUIRE(production > 0);
    REQUIRE(production < shard.rows.size());
    CHECK(total(true) == production);
    CHECK(total(false) == shard.rows.size() - production);  // not stated counts as not production
    const json rows = browse::browse_rows(shard, json{{"limit", 1000}}).at("rows");
    for (const auto& r : rows)
        CHECK(r.at("is_production").get<bool>() == (r.at("lifecycleStatus") == json("production")));
}

TEST_CASE("browse: Engine guards an unloaded family when there is no data dir", "[browse]") {
    api::Engine eng("", "", /*quiet=*/true);
    REQUIRE_THROWS_AS(eng.browse("mosfet", json::object()), InvalidOptions);
}

TEST_CASE("browse: Engine browses from a data dir", "[browse]") {
    api::Engine eng(fixtures_dir(), "", /*quiet=*/true);
    json r = eng.browse("diode", json{{"limit", 3}});
    REQUIRE(r.at("family") == "diode");
    REQUIRE(r.at("rows").size() == 3);
}

TEST_CASE("browse: analog ICs — subtype facet + supply-range filter", "[browse][analog]") {
    auto shard = build_analog_shard(fixtures_dir() + "/analog_ics.ndjson");
    REQUIRE(shard.meta.row_count > 0);
    json r = browse::browse_rows(shard, json{{"withFacets", true}, {"limit", 5}});
    REQUIRE(r.at("family") == "analog");
    REQUIRE(r.at("facets").contains("device_type"));
    REQUIRE(r.at("facets").at("device_type").at("values").size() >= 1);
    const json& row = r.at("rows")[0];
    REQUIRE(row.contains("gain_bandwidth"));
    REQUIRE(row.contains("vsupply_max"));
    // numeric filter excludes rows lacking the datum
    json f = browse::browse_rows(
        shard, json{{"filters", {{"gain_bandwidth", {{"min", 1e6}}}}}, {"limit", 1000}});
    for (const auto& x : f.at("rows")) REQUIRE(x.at("gain_bandwidth").get<double>() >= 1e6);
}

TEST_CASE("browse: timing devices — technology facet + frequency sort", "[browse][timing]") {
    auto shard = build_timing_shard(fixtures_dir() + "/timing_devices.ndjson");
    REQUIRE(shard.meta.row_count > 0);
    json r = browse::browse_rows(
        shard, json{{"sort", {{"field", "frequency"}, {"dir", "asc"}}}, {"withFacets", true},
                    {"limit", 1000}});
    REQUIRE(r.at("family") == "timing");
    REQUIRE(r.at("facets").at("technology").at("values").size() >= 1);
    double prev = 0;
    for (const auto& row : r.at("rows")) {
        if (row.at("frequency").is_null()) continue;
        double v = row.at("frequency").get<double>();
        REQUIRE(v >= prev);
        prev = v;
    }
}

TEST_CASE("browse: round-trip serialize/deserialize for the new families", "[browse][index]") {
    auto a = build_analog_shard(fixtures_dir() + "/analog_ics.ndjson");
    auto a2 = deserialize_analog_shard(serialize_shard(a));
    REQUIRE(a2.rows.size() == a.rows.size());
    REQUIRE(a2.rows.front().mpn == a.rows.front().mpn);
    auto t = build_timing_shard(fixtures_dir() + "/timing_devices.ndjson");
    auto t2 = deserialize_timing_shard(serialize_shard(t));
    REQUIRE(t2.rows.size() == t.rows.size());
    REQUIRE(t2.meta.build_id == t.meta.build_id);
}

TEST_CASE("browse: connectors — family/polarity facets + positions filter", "[browse][connector]") {
    auto shard = build_connector_shard(fixtures_dir() + "/connectors.ndjson");
    REQUIRE(shard.meta.row_count > 0);
    json r = browse::browse_rows(shard, json{{"withFacets", true}, {"limit", 5}});
    REQUIRE(r.at("family") == "connector");
    REQUIRE(r.at("facets").at("polarity").at("values").size() >= 1);
    REQUIRE(r.at("facets").contains("series"));
    json f = browse::browse_rows(
        shard, json{{"filters", {{"positions", {{"min", 10.0}}}}}, {"limit", 1000}});
    for (const auto& x : f.at("rows")) REQUIRE(x.at("positions").get<double>() >= 10.0);
    // round-trip
    auto c2 = deserialize_connector_shard(serialize_shard(shard));
    REQUIRE(c2.meta.build_id == shard.meta.build_id);
    REQUIRE(c2.rows.size() == shard.rows.size());
}

TEST_CASE("browse: histogram — log buckets count every present value once", "[browse][histogram]") {
    auto shard = build_magnetic_shard(fixtures_dir() + "/magnetics.ndjson");
    json r = browse::browse_rows(
        shard, json{{"histogram", {{"field", "inductance"}, {"buckets", 12}, {"log", true}}},
                    {"limit", 0}});
    const json& h = r.at("histogram");
    REQUIRE(h.at("field") == "inductance");
    REQUIRE(h.at("log") == true);
    uint64_t total = 0;
    for (const auto& c : h.at("counts")) total += c.get<uint64_t>();
    REQUIRE(total == h.at("present").get<uint64_t>());
    REQUIRE(h.at("present").get<uint64_t>() + h.at("absent").get<uint64_t>() ==
            r.at("total").get<uint64_t>());
    REQUIRE(h.at("edges").size() == h.at("counts").size() + 1);
    // edges strictly increasing, spanning the data
    double prev = 0;
    for (const auto& e : h.at("edges")) {
        REQUIRE(e.get<double>() > prev);
        prev = e.get<double>();
    }
    // histogram respects filters: a narrow window shrinks the present count
    json f = browse::browse_rows(
        shard, json{{"filters", {{"inductance", {{"min", 1e-6}, {"max", 1e-3}}}}},
                    {"histogram", {{"field", "inductance"}, {"buckets", 6}, {"log", true}}},
                    {"limit", 0}});
    REQUIRE(f.at("histogram").at("present").get<uint64_t>() <
            h.at("present").get<uint64_t>());
    REQUIRE_THROWS_AS(
        browse::browse_rows(shard, json{{"histogram", {{"field", "nonsense"}}}}),
        InvalidOptions);
}

// "browse-only families: select refuses loudly" was retired 2026-11-15 (owner-approved): analog
// and timing gained selectors and no family is left without one (controller selects too), so the
// premise is gone. The missing-input refusals of the new selectors live in test_select_spec.cpp.

TEST_CASE("select connector: gates + margin ranking + rejection buckets", "[select][connector]") {
    api::Engine eng(fixtures_dir(), "", /*quiet=*/true);
    // an empty requirement is a caller error, not an everything-matches query
    REQUIRE_THROWS_AS(eng.select("connector", json::object(), json::object()), InvalidOptions);

    // discover a real (family, positions) pair from the fixture via browse
    json b = eng.browse("connector", json{{"filters", {{"positions", {{"min", 1.0}}}}},
                                          {"limit", 1}});
    REQUIRE(b.at("rows").size() == 1);
    const json& probe = b.at("rows")[0];
    double positions = probe.at("positions").get<double>();
    std::string family = probe.at("family").get<std::string>();

    json r = eng.select("connector",
                        json{{"positions", positions}, {"family", family}},
                        json{{"maxCandidates", 10}});
    REQUIRE(r.at("category") == "connector");
    REQUIRE(r.at("tiebreaker") == "highest_current_margin");
    REQUIRE(r.at("candidates").size() >= 1);
    for (const auto& cand : r.at("candidates")) {
        REQUIRE(cand.at("evidence").at("positions").get<double>() == positions);
        REQUIRE(cand.at("evidence").at("family") == family);
    }
    // ranked by rated current descending (highest margin first) among documented parts
    double prev = std::numeric_limits<double>::infinity();
    for (const auto& cand : r.at("candidates")) {
        const json& rc = cand.at("evidence").at("ratedCurrentPerContact");
        if (rc.is_null()) break;  // undocumented tier sorts after every documented part
        REQUIRE(rc.get<double>() <= prev);
        prev = rc.get<double>();
    }

    // a current gate produces ratio margins >= 1 on every candidate
    json r2 = eng.select("connector", json{{"minimumCurrentPerContact", 0.5}, {"family", family}},
                         json{{"maxCandidates", 5}});
    for (const auto& cand : r2.at("candidates"))
        REQUIRE(cand.at("margins").at("current_margin").get<double>() >= 1.0);

    // an impossible gate yields NoCandidates JSON with the offending bucket via the string facade
    std::string s = api::select_string(fixtures_dir(), "", "connector",
                                       R"({"minimumCurrentPerContact": 1e9})", "{}");
    json err = json::parse(s);
    REQUIRE(err.at("error") == "NoCandidates");
    REQUIRE(err.at("rejections").contains("current_low"));
}

// ---- the catalogue introspection surface (family_names / family_fields / fetch_record) --------
// The MCP server and any other out-of-process caller learns the browse vocabulary from here
// rather than guessing at field names, so these must stay generated from the field table.

TEST_CASE("family_fields: the browse vocabulary of every family", "[browse]") {
    std::vector<std::string> names = api::family_names();
    REQUIRE(names.size() == 12);
    REQUIRE(names.front() == "mosfet");
    REQUIRE(names.back() == "connector");

    for (const std::string& family : names) {
        json f = api::family_fields(family);
        INFO("family " << family);
        REQUIRE(f.at("numeric").is_array());
        REQUIRE(f.at("string").is_array());
        REQUIRE(f.at("boolean").is_array());
        REQUIRE(f.at("list").is_array());
        // Every family filters on something numeric.
        REQUIRE(f.at("numeric").size() > 0);
    }
    REQUIRE_THROWS_AS(api::family_fields("flux_capacitor"), InvalidOptions);

    // Named fields are the ones browse actually accepts — asserted against the parser, not
    // against a copy of the list.
    api::Engine eng(fixtures_dir(), "", /*quiet=*/true);
    json fields = api::family_fields("mosfet");
    for (const auto& name : fields.at("numeric"))
        REQUIRE_NOTHROW(eng.browse(
            "mosfet", json{{"filters", {{name.get<std::string>(), {{"min", 0.0}}}}}, {"limit", 1}}));
    for (const auto& name : fields.at("string"))
        REQUIRE_NOTHROW(eng.browse("mosfet", json{{"filters", {{name.get<std::string>(),
                                                                json::array({"x"})}}},
                                                  {"limit", 1}}));
}

TEST_CASE("fetch_record: the full TAS record behind a browse row", "[browse]") {
    api::Engine eng(fixtures_dir(), "", /*quiet=*/true);
    json page = eng.browse("mosfet", json{{"limit", 3}});
    REQUIRE(page.at("rows").size() == 3);
    for (const auto& row : page.at("rows")) {
        json rec = eng.fetch_record("mosfet", row.at("srcOffset").get<uint64_t>(),
                                    row.at("srcLength").get<uint32_t>());
        // The span locates THAT part: the record's own MPN must be the row's.
        std::string mpn = rec.at("semiconductor").at("mosfet").at("manufacturerInfo")
                              .at("reference").get<std::string>();
        REQUIRE(mpn == row.at("mpn").get<std::string>());
    }
    // The preloaded-shard engine has no file to read from, and says so rather than
    // returning an empty record.
    api::Engine web("", "", /*quiet=*/true);
    REQUIRE_THROWS_AS(web.fetch_record("mosfet", 0, 10), DataError);
}

// Size filters (user request 2026-11-27): every family filters, sorts and ranges on the body
// size the row already carries (RowBase length_m/width_m/height_m). A part whose record states
// no size is excluded by a size filter, never read as 0.
namespace {
template <class Row>
void require_size_fields() {
    const json names = browse::field_names<Row>().at("numeric");
    for (const char* f : {"body_length", "body_width", "body_height"})
        REQUIRE(std::find(names.begin(), names.end(), json(f)) != names.end());
}
}  // namespace

TEST_CASE("browse: every family exposes body_length / body_width / body_height", "[browse][size]") {
    require_size_fields<MosfetRow>();
    require_size_fields<DiodeRow>();
    require_size_fields<CapacitorRow>();
    require_size_fields<ResistorRow>();
    require_size_fields<ControllerRow>();
    require_size_fields<IgbtRow>();
    require_size_fields<BjtRow>();
    require_size_fields<VaristorRow>();
    require_size_fields<MagneticRow>();
    require_size_fields<AnalogRow>();
    require_size_fields<TimingRow>();
    require_size_fields<ConnectorRow>();
}

TEST_CASE("browse: a body_length window keeps only parts whose stated length lies in it", "[browse][size]") {
    auto shard = build_magnetic_shard(fixtures_dir() + "/magnetics.ndjson");
    json all = browse::browse_rows(shard, json{{"withFacets", true}, {"limit", 0}});
    const json& rl = all.at("ranges").at("body_length");
    const uint64_t present = rl.at("present").get<uint64_t>();
    REQUIRE(present > 0);
    // The fixture must hold parts with no stated length, or the exclusion below is untested.
    REQUIRE(present < all.at("total").get<uint64_t>());

    // A window over the smallest tenth of the stated lengths: holds the shortest part, not the longest.
    const double lo = rl.at("min").get<double>();
    const double hi = lo + 0.1 * (rl.at("max").get<double>() - lo);
    json r = browse::browse_rows(
        shard, json{{"filters", {{"body_length", {{"min", lo}, {"max", hi}}}}}, {"limit", 10000}});
    REQUIRE(r.at("total").get<uint64_t>() > 0);
    REQUIRE(r.at("total").get<uint64_t>() < present);
    for (const json& row : r.at("rows")) {
        REQUIRE(row.at("lengthM").is_number());
        const double v = row.at("lengthM").get<double>();
        REQUIRE(v >= lo);
        REQUIRE(v <= hi);
    }
    // Counter-check: a full-range filter returns exactly the parts that state a length.
    json any = browse::browse_rows(
        shard, json{{"filters", {{"body_length", {{"min", 0.0}, {"max", 1.0}}}}}, {"limit", 0}});
    REQUIRE(any.at("total").get<uint64_t>() == present);
}
