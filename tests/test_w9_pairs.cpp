// Packages holding an N- and a P-channel MOSFET, or an NPN and a PNP transistor (ABT #2453).
// Real records, copied verbatim from the catalogue into tests/fixtures/w9_pair_*.ndjson; the single
// and the same-polarity dual are in the fixtures of earlier cases.
#include <string>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "Index.hpp"
#include "Select.hpp"

using nlohmann::json;

namespace {
std::string fixture(const char* f) { return std::string(KELVIN_TEST_DIR) + "/fixtures/" + f; }

const kelvin::Shard<kelvin::MosfetRow>& pairs() {
    static const auto s = kelvin::build_mosfet_shard(fixture("w9_pair_mosfets.ndjson"));
    return s;
}

template <class Row>
json page(const kelvin::Shard<Row>& s, const json& filters, bool curves = false) {
    return kelvin::browse::browse_rows(
        s, json{{"filters", filters}, {"limit", 100}, {"curves", curves}});
}
template <class Row>
json row_of(const kelvin::Shard<Row>& s, const std::string& mpn) {
    const json all = page(s, json::object());
    for (const json& r : all.at("rows"))
        if (r.at("mpn") == mpn) return r;
    FAIL("no row " << mpn);
    return {};
}

json nz(const json& r, const char* k) {
    return r.contains(k) && r[k].is_number() && r[k].get<double>() > 0 ? r[k] : json(nullptr);
}
// The fields of web/src/crossref.js specOf() these cases turn on.
json spec(const json& r) {
    json s{{"mpn", r.at("mpn")},
           {"case_code", r.value("caseCode", "")},
           {"mount", r.value("mount", "")},
           {"is_production", r.at("is_production")},
           {"lifecycle_status", r.at("lifecycleStatus")},
           {"technology", r.at("technology")},
           {"channel", r.at("channel")},
           {"vds", nz(r, "vds_rated")},
           {"id", nz(r, "id_continuous")},
           {"rds_on", nz(r, "rds_on")},
           {"rds_on_vgs", nz(r, "rds_on_vgs")},
           {"qg", nz(r, "qg_total")},
           {"qg_vgs", nz(r, "qg_vgs")},
           {"vgs_max", nz(r, "vgs_max")}};
    const std::string dies = r.value("die_configuration", "");
    s["die_configuration"] = dies.empty() ? json(nullptr) : json(dies);
    if (r.contains("other_die")) {
        json other = r;
        other.update(r.at("other_die"));
        other.erase("other_die");
        s["other_die"] = spec(other);
    }
    return s;
}
json rank(const json& original, const json& cand) {
    return kelvin::crossref::cross_reference("mosfet", original, json::array({cand}))
        .at("candidates").at(0);
}
json single_side(json s, bool second) {
    json side = second ? s.at("other_die") : s;
    side.erase("other_die");
    return side;
}
std::string verdict(const json& c, const char* name, const char* die) {
    for (const json& p : c.at("params"))
        if (p.at("name") == name && p.value("die", "") == die) return p.at("verdict");
    return "";
}
}  // namespace

TEST_CASE("a MOSFET pair is read with both transistors", "[pairs][mosfet]") {
    CHECK(pairs().meta.unreadable_row_count == 0);
    const json r = row_of(pairs(), "SP8M3HZGTB");
    CHECK(r.at("complementary_pair") == true);
    CHECK(r.at("channel") == "nChannel");
    CHECK(r.at("vds_rated") == 30.0);
    CHECK(r.at("id_continuous") == 5.0);
    CHECK(r.at("rds_on") == 0.036);
    const json& p = r.at("other_die");
    CHECK(p.at("channel") == "pChannel");
    CHECK(p.at("vds_rated") == 30.0);  // stated as -30
    CHECK(p.at("id_continuous") == 4.5);
    CHECK(p.at("rds_on") == 0.04);

    // Four dies, two alike of each polarity: one value per side.
    const json four = row_of(pairs(), "XP10C072DT1");
    CHECK(four.at("rds_on") == 0.072);
    CHECK(four.at("other_die").at("rds_on") == 0.145);

    // No case-referred Id on either die: the ambient one of each.
    const json nx = row_of(pairs(), "NX1029X");
    CHECK(nx.at("id_continuous").is_null());
    CHECK_FALSE(nx.at("id_ambient_a").empty());
    CHECK(nx.at("id_ambient_a") != nx.at("other_die").at("id_ambient_a"));
}

TEST_CASE("a curve of the package that names no die is on neither transistor", "[pairs][mosfet]") {
    size_t seen = 0;
    for (const auto& r : pairs().rows) {
        if (r.mpn != "ISA220280C03LMDS") continue;
        ++seen;
        REQUIRE(r.other_die);
        CHECK(r.curves->rds_on_id_curve.empty());
        CHECK(r.other_die->curves->rds_on_id_curve.empty());
    }
    CHECK(seen == 1);
}

TEST_CASE("a BJT pair: the polarity tells the dies apart, each with its own resistors",
          "[pairs][bjt]") {
    const auto s = kelvin::build_bjt_shard(fixture("w9_pair_bjts.ndjson"));
    CHECK(s.meta.unreadable_row_count == 0);
    const json same = row_of(s, "NSVEMC2DXV5T1G");  // both electrical blocks are equal
    CHECK(same.at("polarity") == "npn");
    CHECK(same.at("other_die").at("polarity") == "pnp");
    CHECK(same.at("bias_r1") == same.at("other_die").at("bias_r1"));
    const json emc5 = row_of(s, "EMC5DXV5T1G");  // the pnp die is listed first
    CHECK(emc5.at("polarity") == "npn");
    CHECK(emc5.at("bias_r1") == 47000.0);
    CHECK(emc5.at("bias_r2") == 47000.0);
    CHECK(emc5.at("other_die").at("bias_r1") == 4700.0);
    CHECK(emc5.at("other_die").at("bias_r2") == 10000.0);
}

TEST_CASE("two pairs are compared transistor by transistor", "[pairs][crossref]") {
    // SP8M6 has the N-channel transistor of SP8M3 and a weaker P-channel one.
    const json o = spec(row_of(pairs(), "SP8M3HZGTB")), c = spec(row_of(pairs(), "SP8M6HZGTB"));
    const json n = rank(single_side(o, false), single_side(c, false)),
               p = rank(single_side(o, true), single_side(c, true)), both = rank(o, c);
    REQUIRE(n.at("grade") != p.at("grade"));
    CHECK(both.at("grade") == p.at("grade"));
    CHECK(verdict(both, "rds_on", "nChannel") == "pass");
    CHECK(verdict(both, "rds_on", "pChannel") == verdict(p, "rds_on", ""));
    CHECK(verdict(both, "rds_on", "pChannel") != "pass");
    if (both.at("status") != "no_substitute")
        CHECK(both.at("penalty").get<double>() ==
              Catch::Approx(0.5 * (n.at("penalty").get<double>() + p.at("penalty").get<double>())));
    // The package is one: one row for it.
    CHECK(verdict(both, "die_configuration", "") == "pass");
    CHECK(rank(o, o).at("grade") == rank(single_side(o, false), single_side(o, false)).at("grade"));
}

TEST_CASE("a pair replaces only a pair", "[pairs][crossref]") {
    const auto others = kelvin::build_mosfet_shard(fixture("qarlos_1113_n2c_mosfets.ndjson"));
    const json pair = spec(row_of(pairs(), "SP8M3HZGTB"));
    for (const char* mpn : {"IPG16N10S4L-61A", "IPG20N04S4L-18A"}) {  // one die; two N-channel
        const json other = spec(row_of(others, mpn));
        for (const json& r : {rank(pair, other), rank(other, pair)}) {
            CHECK(r.at("status") == "no_substitute");
            REQUIRE(r.contains("reason_code"));
            CHECK(r.at("reason_code") == kelvin::crossref::reject_code_name(
                                             kelvin::crossref::RejectCode::PairAgainstNonPair));
        }
    }
}

TEST_CASE("browse: one transistor of a pair meets every filter", "[pairs][browse]") {
    const json p_channel = json::array({"pChannel"});
    const auto count = [&](const json& f) { return page(pairs(), f).at("total").get<int>(); };
    CHECK(count({{"mpn", "SP8M3"}, {"channel", p_channel}, {"id_continuous", {{"min", 4.2}}}}) == 1);
    // 5 A is the N-channel transistor's: no P-channel one of this part carries 4.8 A.
    CHECK(count({{"mpn", "SP8M3"}, {"channel", p_channel}, {"id_continuous", {{"min", 4.8}}}}) == 0);
    CHECK(count({{"complementary_pair", true}}) == 5);
    const json r = page(pairs(), {{"mpn", "SP8M3"}, {"channel", p_channel}}).at("rows").at(0);
    CHECK(r.at("matchedDies") == p_channel);
    CHECK(r.at("channel") == "nChannel");  // the part's own fields stay the N-channel ones
}

TEST_CASE("selection under allowMultiDie: the requested transistor meets every limit",
          "[pairs][select]") {
    kelvin::MosfetConstraints c;
    c.vds_min = 30;
    c.id_min = 4.2;
    c.rds_on_max = 0.05;
    c.qg_max = 1e-6;
    c.channel = "pChannel";
    const auto tb = kelvin::MosfetTiebreaker::LowestRdsOn;
    CHECK_THROWS_AS(kelvin::select_mosfet(pairs(), c, tb), kelvin::NoCandidates);
    c.allow_multi_die = true;
    const json got = kelvin::select_mosfet(pairs(), c, tb).at("candidates");
    bool sp8m3 = false;
    for (const json& x : got) {
        CHECK(x.at("evidence").at("die") == "pChannel");
        CHECK(x.at("mpn") != "SP8M6HZGTB");  // its N-channel transistor alone would pass
        sp8m3 = sp8m3 || x.at("mpn") == "SP8M3HZGTB";
    }
    CHECK(sp8m3);
}

TEST_CASE("a pair survives the shard, its curves too", "[pairs][index]") {
    const auto& s = pairs();
    auto back = kelvin::deserialize_mosfet_shard(kelvin::serialize_shard(s));
    CHECK(page(back, json::object()) == page(s, json::object()));
    kelvin::attach_curve_shard(back, kelvin::serialize_curve_shard(s));
    CHECK(page(back, json::object(), true) == page(s, json::object(), true));
    const json r = row_of(back, "SP8M3HZGTB");
    CHECK(r.at("other_die").at("rds_on") == 0.04);
    CHECK(kelvin::shard_format_version() == 37);
}
