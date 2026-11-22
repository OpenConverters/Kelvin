// [abt2491] An unstated (NaN) rating never meets a selection gate: `NaN < min` and `NaN > max`
// are both false, so a gate written as the plain compare passes the part. One case per gate: the
// unrated part is absent next to a rated one that passes, is counted in the gate's own bucket,
// and alone gives NoCandidates.
#include <limits>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "Select.hpp"
#include "Views.hpp"

using namespace kelvin;
using json = nlohmann::json;

namespace {
constexpr double kUnstated = std::numeric_limits<double>::quiet_NaN();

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
MosfetRow fet(const char* mpn) {
    MosfetRow r;
    r.technology = "Si";
    r.vds_rated = 150000;
    r.id_continuous = 20;
    r.rds_on = 0.01;
    r.qg_total = 20e-9;
    return named(r, mpn);
}
MosfetConstraints fet_need() {
    MosfetConstraints c;
    c.vds_min = 100000;
    c.id_min = 1;
    c.rds_on_max = 1;
    c.qg_max = std::numeric_limits<double>::infinity();
    return c;
}
IgbtRow igbt(const char* mpn) {
    IgbtRow r;
    r.vces_rated = 1200;
    r.ic_continuous = 50;
    return named(r, mpn);
}
IgbtConstraints igbt_need() {
    IgbtConstraints c;
    c.vces_min = 600;
    c.ic_min = 10;
    return c;
}
BjtRow bjt(const char* mpn) {
    BjtRow r;
    r.vceo_rated = 80;
    r.ic_continuous = 2;
    r.polarity = "npn";
    return named(r, mpn);
}
BjtConstraints bjt_need() {
    BjtConstraints c;
    c.vceo_min = 40;
    c.ic_min = 0.5;
    return c;
}

// `rated` passes; `unrated` differs from it in the one unstated value.
template <class Row, class Select>
void check_gate(const Row& rated, const Row& unrated, const std::string& bucket, Select select) {
    const json r = select(shard_of<Row>({unrated, rated}));
    REQUIRE(r.at("candidates").size() == 1);
    CHECK(r.at("candidates")[0].at("mpn") == rated.mpn);
    CHECK(r.at("alternativesConsidered") == 1);
    CHECK(r.at("rejections") == json{{bucket, 1}});
    try {
        select(shard_of<Row>({unrated}));
        FAIL("the unrated part alone was selected");
    } catch (const NoCandidates& e) {
        CHECK(e.rejections == json{{bucket, 1}});
    }
}

json sel_fet(const Shard<MosfetRow>& s) {
    return select_mosfet(s, fet_need(), MosfetTiebreaker::LowestRdsOn);
}
json sel_igbt(const Shard<IgbtRow>& s) {
    return select_igbt(s, igbt_need(), IgbtTiebreaker::LowestVceSat);
}
json sel_bjt(const Shard<BjtRow>& s) {
    return select_bjt(s, bjt_need(), BjtTiebreaker::HighestHfe);
}
}  // namespace

TEST_CASE("select mosfet: a retracted Vds does not meet a Vds floor", "[select][mosfet][abt2491]") {
    MosfetRow u = fet("UNRATED");
    u.retracted_fields = {"electrical.drainSourceVoltage"};
    REQUIRE(unstate_retracted_ratings(u) == 1);  // how Si7448DP lost its rating
    check_gate(fet("RATED"), u, "vds_rated_unstated", sel_fet);
}

TEST_CASE("select mosfet: an unstated Rds(on) does not meet the ceiling", "[select][mosfet][abt2491]") {
    MosfetRow u = fet("UNRATED");
    u.rds_on = kUnstated;
    check_gate(fet("RATED"), u, "rds_on_unstated", sel_fet);
}

TEST_CASE("select igbt: an unstated Vces does not meet a Vces floor", "[select][igbt][abt2491]") {
    IgbtRow u = igbt("UNRATED");
    u.vces_rated = kUnstated;
    check_gate(igbt("RATED"), u, "vces_unstated", sel_igbt);
}

TEST_CASE("select igbt: an unstated Ic does not meet an Ic floor", "[select][igbt][abt2491]") {
    IgbtRow u = igbt("UNRATED");
    u.ic_continuous = kUnstated;
    check_gate(igbt("RATED"), u, "ic_unstated", sel_igbt);
}

TEST_CASE("select bjt: an unstated Vceo does not meet a Vceo floor", "[select][bjt][abt2491]") {
    BjtRow u = bjt("UNRATED");
    u.vceo_rated = kUnstated;
    check_gate(bjt("RATED"), u, "vceo_unstated", sel_bjt);
}

TEST_CASE("select bjt: an unstated Ic does not meet an Ic floor", "[select][bjt][abt2491]") {
    BjtRow u = bjt("UNRATED");
    u.ic_continuous = kUnstated;
    check_gate(bjt("RATED"), u, "ic_unstated", sel_bjt);
}
