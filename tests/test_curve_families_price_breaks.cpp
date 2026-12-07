// [curve_family] [price_breaks] Two PEAS shapes Kelvin reads (owner 2026-12-07, format v29):
//
//   curve families: a SAS curve slot holds ONE curve or a list of >= 2 curves each stating its
//     conditions (PEAS curveOrFamily). The extractor reads the list into the row's *_family
//     (it used to throw "is not an object", which stopped the whole index build); the shard
//     carries it; the loss terms pick the member at the operating conditions or refuse with a
//     typed CurvePick; the cross-reference compares members stated under the same conditions.
//   price breaks: distributorInfo.priceBreaks[] {quantity, unitPrice, currency}. The price at a
//     quantity is the tier with the largest quantity <= the one asked; below the first tier is
//     the typed BelowMinimumTier, never the first price.
//
// Fixtures:
//   curve_family_diodes.ndjson         Vishay VS-3C12ET07S2L-M3 with its datasheet Figure 1
//                                      Vf(If) at Tj -55 / 25 / 125 / 150 / 175 degC as a family
//                                      (SAS example 18 of the 2026-12-07 proposal)
//   curve_family_diodes_single.ndjson  the same part as the live catalogue row (TAS, 2026-12-07):
//                                      its 25 degC Vf(If) curve alone, as one object
//   price_breaks_mosfets.ndjson        TI CSD17578Q3A, the live catalogue row (TAS, 2026-12-07)
//                                      with its TI unit cost (0.145 USD, TI's 1ku list price)
//                                      stated as a one-tier priceBreaks instead. (SAS example 16
//                                      of the proposal, CSD13302W, states its Id only in
//                                      ambientRatings, so Kelvin does not index it.)
// The tier list of the pure tier_at tests is TI's INA510M05QDBVRQ1 product-page tiers
// (1 -> 0.598, 100 -> 0.46, 250 -> 0.339, 1000 -> 0.242 USD; PEAS architecture.md of the proposal).
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRefCurveChecks.hpp"
#include "CurveFamily.hpp"
#include "DiodeLoss.hpp"
#include "Index.hpp"
#include "MosfetLoss.hpp"
#include "PriceBreaks.hpp"

using namespace kelvin;
using nlohmann::json;
using Catch::Approx;
namespace fs = std::filesystem;

namespace {

std::string fixture(const std::string& f) { return std::string(KELVIN_TEST_DIR) + "/fixtures/" + f; }

const DiodeRow& family_diode() {
    static const Shard<DiodeRow> s = build_diode_shard(fixture("curve_family_diodes.ndjson"));
    REQUIRE(s.rows.size() == 1);
    return s.rows.front();
}
const DiodeRow& single_diode() {
    static const Shard<DiodeRow> s = build_diode_shard(fixture("curve_family_diodes_single.ndjson"));
    REQUIRE(s.rows.size() == 1);
    return s.rows.front();
}

// A buck freewheel point inside the family's measured current range (0.2 to 24 A).
DiodeLossOperatingPoint diode_point(std::optional<double> tj) {
    DiodeLossOperatingPoint op;
    op.vin = 400;
    op.iout = 5;
    op.fsw = 100e3;
    op.vout = 100;
    op.tj = tj;
    return op;
}

DiodeCurves curves_of(const DiodeRow& d) {
    return {&d.curves->vf_curve,  &d.curves->cj_curve,  &d.curves->ir_curve,
            &d.curves->vf_family, &d.curves->cj_family, &d.curves->ir_family};
}

bool has(const std::string& s, const std::string& sub) { return s.find(sub) != std::string::npos; }

std::string write_tmp(const std::string& name, const std::string& line) {
    const fs::path dir = fs::path(KELVIN_TEST_DIR) / "_curve_family_tmp";
    fs::create_directories(dir);
    const fs::path p = dir / name;
    std::ofstream(p) << line << "\n";
    return p.string();
}

// A synthetic test curve (not catalogue data): two points, the conditions given.
CurvePts pts(std::vector<float> x, std::vector<float> y) {
    CurvePts c;
    c.x = std::make_shared<const std::vector<float>>(std::move(x));
    c.y = std::make_shared<const std::vector<float>>(std::move(y));
    return c;
}
CurvePts with_cond(CurvePts c, const std::string& k, double v) {
    c.cond_keys.push_back(k);
    c.cond_vals.push_back(v);
    return c;
}

}  // namespace

// ---- curve families ---------------------------------------------------------------------

TEST_CASE("curve family: a Vf(If) family is read member by member, not refused",
          "[curve_family]") {
    const DiodeRow& d = family_diode();
    CHECK(d.curves->vf_curve.is_default());  // one or the other, never both
    REQUIRE(d.curves->vf_family.size() == 5);
    const std::vector<double> tj = {-55, 25, 125, 150, 175};
    for (std::size_t i = 0; i < tj.size(); ++i) {
        CHECK(d.curves->vf_family[i].temperature == tj[i]);
        REQUIRE(d.curves->vf_family[i].x->size() == 12);
    }
    // The 25 degC member is the live catalogue row's single curve, point for point.
    const DiodeRow& s = single_diode();
    REQUIRE(s.curves->vf_family.empty());
    CHECK(*s.curves->vf_curve.x == *d.curves->vf_family[1].x);
    CHECK(*s.curves->vf_curve.y == *d.curves->vf_family[1].y);
}

TEST_CASE("curve family: the shard carries the family through the curve shard",
          "[curve_family]") {
    const fs::path dir = fs::path(KELVIN_TEST_DIR) / "_curve_family_shard";
    fs::create_directories(dir);
    const std::string out = (dir / "diode.kidx").string();
    write_shard(out, build_diode_shard(fixture("curve_family_diodes.ndjson")));
    const Shard<DiodeRow> back = read_diode_shard(out);
    REQUIRE(back.rows.size() == 1);
    const auto& f = back.rows.front().curves->vf_family;
    REQUIRE(f.size() == 5);
    CHECK(f[2].temperature == 125);
    CHECK(*f[4].y == *family_diode().curves->vf_family[4].y);
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST_CASE("curve family: a list that is not a family is a record defect and throws",
          "[curve_family]") {
    std::ifstream in(fixture("curve_family_diodes.ndjson"));
    std::string line;
    std::getline(in, line);
    json rec = json::parse(line);
    json& slot = rec["semiconductor"]["diode"]["manufacturerInfo"]["datasheetInfo"]["curves"]
                    ["forwardVoltageVsCurrent"];
    json one = rec;
    auto& s1 = one["semiconductor"]["diode"]["manufacturerInfo"]["datasheetInfo"]["curves"]
                  ["forwardVoltageVsCurrent"];
    s1 = json::array({slot[1]});  // a list of one curve: stated as an object, never a list
    CHECK_THROWS_AS(build_diode_shard(write_tmp("one.ndjson", one.dump())), std::runtime_error);
    json nocond = rec;
    nocond["semiconductor"]["diode"]["manufacturerInfo"]["datasheetInfo"]["curves"]
          ["forwardVoltageVsCurrent"][3].erase("conditions");
    CHECK_THROWS_AS(build_diode_shard(write_tmp("nocond.ndjson", nocond.dump())), std::runtime_error);
    std::error_code ec;
    fs::remove_all(fs::path(KELVIN_TEST_DIR) / "_curve_family_tmp", ec);
}

TEST_CASE("curve family: select_curve picks the member at the operating Tj, or says why not",
          "[curve_family]") {
    const DiodeRow& d = family_diode();
    const CurvePts none{};
    CurveOperatingConditions oc;
    oc.junction_temperature = 125;
    auto s = select_curve(none, d.curves->vf_family, oc);
    CHECK(s.outcome == CurvePick::MemberMatched);
    REQUIRE(s.curve);
    CHECK(s.curve->temperature == 125);
    // 20 degC is the same room temperature as the 25 degC member (owner 2026-11-14).
    oc.junction_temperature = 20;
    s = select_curve(none, d.curves->vf_family, oc);
    CHECK(s.outcome == CurvePick::MemberMatched);
    CHECK(s.curve->temperature == 25);
    // Between two members: no member, no interpolation.
    oc.junction_temperature = 100;
    s = select_curve(none, d.curves->vf_family, oc);
    CHECK(s.outcome == CurvePick::NoMatchingMember);
    CHECK(s.curve == nullptr);
    // No Tj given: nothing to choose by.
    oc.junction_temperature.reset();
    s = select_curve(none, d.curves->vf_family, oc);
    CHECK(s.outcome == CurvePick::NoOperatingValue);
    // A single curve is used as stated, whatever the Tj (the behaviour before families).
    s = select_curve(single_diode().curves->vf_curve, {}, oc);
    CHECK(s.outcome == CurvePick::SingleCurve);
    CHECK(select_curve(none, {}, oc).outcome == CurvePick::NotStated);
}

TEST_CASE("curve family: members differing in Vgs are matched on the gate drive; another "
          "condition is refused", "[curve_family]") {
    // Synthetic test curves: Rds(on)(Tj) at Vgs 4.5 V and 10 V.
    const std::vector<CurvePts> fam = {
        with_cond(pts({25, 150}, {0.010f, 0.016f}), "gateSourceVoltage", 4.5),
        with_cond(pts({25, 150}, {0.007f, 0.011f}), "gateSourceVoltage", 10)};
    CurveOperatingConditions oc;
    oc.gate_source_voltage = 10;
    auto s = select_curve(CurvePts{}, fam, oc);
    CHECK(s.outcome == CurvePick::MemberMatched);
    CHECK((*s.curve->y)[0] == 0.007f);
    oc.gate_source_voltage = 6;
    CHECK(select_curve(CurvePts{}, fam, oc).outcome == CurvePick::NoMatchingMember);
    oc.gate_source_voltage.reset();
    CHECK(select_curve(CurvePts{}, fam, oc).outcome == CurvePick::NoOperatingValue);
    // A P-channel record states its gate voltage negative: matched as a magnitude.
    const std::vector<CurvePts> pfam = {
        with_cond(pts({25, 150}, {0.02f, 0.03f}), "gateSourceVoltage", -4.5),
        with_cond(pts({25, 150}, {0.015f, 0.02f}), "gateSourceVoltage", -10)};
    oc.gate_source_voltage = 4.5;
    oc.p_channel = true;
    CHECK(select_curve(CurvePts{}, pfam, oc).outcome == CurvePick::MemberMatched);
    oc.p_channel = false;  // the same negative voltages on an N-channel record match nothing
    CHECK(select_curve(CurvePts{}, pfam, oc).outcome == CurvePick::NoMatchingMember);
    // A gate-charge family at Vds 20 and 40 V: Vds is not matched, so it is refused.
    const std::vector<CurvePts> qfam = {
        with_cond(pts({0, 1e-8f}, {0, 10}), "drainSourceVoltage", 20),
        with_cond(pts({0, 1.2e-8f}, {0, 10}), "drainSourceVoltage", 40)};
    CHECK(select_curve(CurvePts{}, qfam, oc).outcome == CurvePick::UnsupportedCondition);
    // Two members at the same conditions: which applies is not stated.
    const std::vector<CurvePts> twin = {fam[0], fam[0]};
    CHECK(select_curve(CurvePts{}, twin, oc).outcome == CurvePick::SeveralMatch);
}

TEST_CASE("curve family: the diode loss reads Vf at the operating Tj off its member",
          "[curve_family]") {
    const DiodeRow& d = family_diode();
    // Tj 125 degC: the 125 degC member, read at 5 A.
    DiodeLossBreakdown b = diode_loss(d, diode_point(125), curves_of(d));
    CHECK(b.vf_pick == CurvePick::MemberMatched);
    REQUIRE(b.conduction.watts);
    CHECK(has(b.conduction.basis, "curve at 125 degC"));
    CHECK_FALSE(has(b.conduction.basis, "not at the operating Tj"));
    const double w125 = *b.conduction.watts;
    // Tj 175 degC: another member, another Vf at 5 A.
    b = diode_loss(d, diode_point(175), curves_of(d));
    CHECK(b.vf_pick == CurvePick::MemberMatched);
    REQUIRE(b.conduction.watts);
    CHECK(*b.conduction.watts != Approx(w125));
    // Tj 100 degC: no member there; the term rests on the stated Vf and says why.
    b = diode_loss(d, diode_point(100), curves_of(d));
    CHECK(b.vf_pick == CurvePick::NoMatchingMember);
    REQUIRE(b.conduction.watts);
    CHECK(has(b.conduction.basis, "stated Vf 1.5 V"));
    CHECK(has(b.conduction.basis, "Vf(If) curves are not read"));
    // No Tj: no member chosen.
    b = diode_loss(d, diode_point(std::nullopt), curves_of(d));
    CHECK(b.vf_pick == CurvePick::NoOperatingValue);
    // The single-curve row is read as before.
    b = diode_loss(single_diode(), diode_point(125), curves_of(single_diode()));
    CHECK(b.vf_pick == CurvePick::SingleCurve);
    CHECK(has(b.conduction.basis, "curve at 25 degC, not at the operating Tj 125 degC"));
}

TEST_CASE("curve family: the MOSFET loss picks the Rds(on)(Tj) member at the gate drive",
          "[curve_family]") {
    MosfetRow m;  // synthetic test row: Rds(on) 10 mohm, curves at Vgs 4.5 and 10 V
    m.rds_on = 0.010;
    m.channel = "nChannel";
    m.curves.mut().rds_on_tj_family = {
        with_cond(pts({25, 150}, {0.010f, 0.016f}), "gateSourceVoltage", 4.5),
        with_cond(pts({25, 150}, {0.007f, 0.011f}), "gateSourceVoltage", 10)};
    LossOperatingPoint op;
    op.vin = 12;
    op.iout = 5;
    op.fsw = 100e3;
    op.duty = 0.5;
    op.tj = 150;
    op.vdrive = 10;
    LossBreakdown b = switch_loss(m, op);
    CHECK(b.rds_on_tj_pick == CurvePick::MemberMatched);
    CHECK(has(b.conduction.basis, "Rds(on) 11 mohm at Tj 150 degC"));
    CHECK(has(b.conduction.basis, "curve at Vgs 10 V"));
    op.vdrive = 6;  // between the two members
    b = switch_loss(m, op);
    CHECK(b.rds_on_tj_pick == CurvePick::NoMatchingMember);
    CHECK(has(b.conduction.basis, "stated Rds(on) 10 mohm"));
    CHECK(has(b.conduction.basis, "Rds(on)(Tj) curves are not read"));
}

TEST_CASE("curve family: the cross-reference compares members under the same conditions",
          "[curve_family]") {
    json fam, single;
    browse::curve_row_json(family_diode(), fam);
    browse::curve_row_json(single_diode(), single);
    REQUIRE(fam.at("vf_curve").is_array());
    REQUIRE(fam.at("vf_curve").size() == 5);
    REQUIRE(single.at("vf_curve").is_object());
    using crossref::curve_checks::run;
    // Family against itself: five pairs, each at its own Tj.
    auto rows = run("diode", fam, fam);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].row == "vf_vs_if");
    CHECK(std::string(rows[0].result.verdict) == crossref::PASS);
    CHECK(has(rows[0].result.note, "5 pairs stated under the same conditions"));
    // Family against the single 25 degC curve: the 25 degC member is the one pair.
    rows = run("diode", fam, single);
    REQUIRE(rows.size() == 1);
    CHECK(std::string(rows[0].result.verdict) == crossref::PASS);
    CHECK(has(rows[0].result.note, "1 pair stated under the same conditions"));
    // A substitute whose curve is at a temperature no member states: not compared.
    json other = single;
    other["vf_curve"]["temperature"] = 100.0;
    rows = run("diode", fam, other);
    REQUIRE(rows.size() == 1);
    CHECK(std::string(rows[0].result.verdict) == crossref::UNVERIFIED);
    CHECK_FALSE(rows[0].result.compared);
    // The Vf basis rule reads the family's room-temperature member.
    const auto room = crossref::curve_checks::view_room_member(fam, "vf_curve");
    REQUIRE(room);
    CHECK(*room->temperature == 25);
    CHECK_FALSE(crossref::curve_checks::view_curve(fam, "vf_curve"));  // never a member by default
}

// ---- price breaks -----------------------------------------------------------------------

TEST_CASE("price breaks: the tier with the largest quantity not above the one asked",
          "[price_breaks]") {
    const std::vector<PriceTier> ina510 = {
        {1, 0.598, "USD"}, {100, 0.46, "USD"}, {250, 0.339, "USD"}, {1000, 0.242, "USD"}};
    auto at = [&](double q) { return tier_at(ina510, q); };
    CHECK(at(1).outcome == PriceAtQuantity::TierFound);
    CHECK(at(1).tier->unit_price == Approx(0.598));
    CHECK(at(99).tier->unit_price == Approx(0.598));
    CHECK(at(100).tier->unit_price == Approx(0.46));
    CHECK(at(999).tier->unit_price == Approx(0.339));
    CHECK(at(1000).tier->unit_price == Approx(0.242));
    CHECK(at(1e6).tier->unit_price == Approx(0.242));
    // Below the first tier: no price on record, never the first tier's.
    const std::vector<PriceTier> ku = {{1000, 0.077, "USD"}};
    CHECK(tier_at(ku, 500).outcome == PriceAtQuantity::BelowMinimumTier);
    CHECK_FALSE(tier_at(ku, 500).tier);
    // Two prices stated for the tier that applies: ambiguous.
    const std::vector<PriceTier> dup = {{100, 0.5, "USD"}, {100, 0.45, "USD"}};
    CHECK(tier_at(dup, 200).outcome == PriceAtQuantity::AmbiguousTier);
    CHECK(tier_at({}, 10).outcome == PriceAtQuantity::NoPriceBreaks);
}

TEST_CASE("price breaks: read from the record and quoted at the asked quantity",
          "[price_breaks]") {
    const Shard<MosfetRow> s = build_mosfet_shard(fixture("price_breaks_mosfets.ndjson"));
    REQUIRE(s.rows.size() == 1);
    const MosfetRow& m = s.rows.front();
    CHECK(m.price_quotes.empty());  // TI states no `cost`, only the 1ku tier
    REQUIRE_FALSE(m.price_breaks.empty());
    CHECK(json::parse(m.price_breaks) ==
          json::parse(R"([{"distributor":"Texas Instruments","tiers":[{"quantity":1000.0,"unitPrice":0.145,"currency":"USD"}]}])"));
    json p = price_json(m.price_quotes, m.price_breaks, 2000);
    CHECK(p.at("atQuantityOutcome") == to_string(PriceAtQuantity::TierFound));
    CHECK(p.at("atQuantity").get<double>() == Approx(0.145));
    CHECK(p.at("currency") == "USD");
    CHECK(p.at("atQuantityDistributor") == "Texas Instruments");
    p = price_json(m.price_quotes, m.price_breaks, 500);
    CHECK(p.at("atQuantityOutcome") == to_string(PriceAtQuantity::BelowMinimumTier));
    CHECK(p.at("atQuantity").is_null());
    CHECK(p.at("breaks")[0].at("atQuantity").at("outcome") ==
          to_string(PriceAtQuantity::BelowMinimumTier));
    p = price_json(m.price_quotes, m.price_breaks, std::nullopt);
    CHECK(p.at("atQuantityOutcome") == to_string(PriceAtQuantity::NoQuantityAsked));
    // A row with a unit cost and no tiers: as before, no price at a quantity.
    p = price_json(R"([{"distributor":"Mouser","unitCost":6.4,"currency":"USD"}])", "", 100);
    CHECK(p.at("atQuantityOutcome") == to_string(PriceAtQuantity::NoPriceBreaks));
    CHECK(p.at("atQuantity").is_null());
}

TEST_CASE("price breaks: the lowest applying tier across distributors, one currency only",
          "[price_breaks]") {
    const std::string two =
        R"([{"distributor":"A","tiers":[{"quantity":1,"unitPrice":1.0,"currency":"USD"},{"quantity":100,"unitPrice":0.8,"currency":"USD"}]},)"
        R"({"distributor":"B","tiers":[{"quantity":10,"unitPrice":0.9,"currency":"USD"},{"quantity":100,"unitPrice":0.7,"currency":"USD"}]}])";
    PartPrice pp = part_price_at(two, 150);
    CHECK(pp.outcome == PriceAtQuantity::TierFound);
    CHECK(pp.distributor == "B");
    CHECK(pp.tier->unit_price == Approx(0.7));
    pp = part_price_at(two, 5);  // only A has a tier at 5
    CHECK(pp.outcome == PriceAtQuantity::TierFound);
    CHECK(pp.distributor == "A");
    const std::string mixed =
        R"([{"distributor":"A","tiers":[{"quantity":1,"unitPrice":1.0,"currency":"USD"}]},)"
        R"({"distributor":"B","tiers":[{"quantity":1,"unitPrice":0.9,"currency":"EUR"}]}])";
    pp = part_price_at(mixed, 10);
    CHECK(pp.outcome == PriceAtQuantity::MixedCurrencies);
    CHECK_FALSE(pp.tier);
}

TEST_CASE("price breaks: a tier the schema does not admit is a record defect and throws",
          "[price_breaks]") {
    std::ifstream in(fixture("price_breaks_mosfets.ndjson"));
    std::string line;
    std::getline(in, line);
    json rec = json::parse(line);
    json bad = rec;
    bad["semiconductor"]["mosfet"]["distributorsInfo"][0]["priceBreaks"][0]["quantity"] = 0;
    CHECK_THROWS_AS(build_mosfet_shard(write_tmp("q0.ndjson", bad.dump())), std::runtime_error);
    bad = rec;
    bad["semiconductor"]["mosfet"]["distributorsInfo"][0]["priceBreaks"][0]["currency"] = "usd";
    CHECK_THROWS_AS(build_mosfet_shard(write_tmp("cur.ndjson", bad.dump())), std::runtime_error);
    std::error_code ec;
    fs::remove_all(fs::path(KELVIN_TEST_DIR) / "_curve_family_tmp", ec);
}
