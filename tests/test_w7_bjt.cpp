// Fix wave of Qarlos rounds 50-51, bipolar transistors. Real records, copied verbatim from TAS
// 179d9a8 into tests/fixtures/w7_*.ndjson, extracted into a shard, browsed (the row the web
// receives), turned into the ranker spec the way web/src/crossref.js builds it, and ranked.
#include <algorithm>
#include <fstream>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <utility>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "Index.hpp"
#include "Views.hpp"

using nlohmann::json;

namespace {
std::string fixture(const char* f) { return std::string(KELVIN_TEST_DIR) + "/fixtures/" + f; }

json nz(const json& v) { return v.is_number() && v.get<double>() > 0 ? v : json(nullptr); }
json raw(const json& r, const char* k) {
    return r.contains(k) && !r[k].is_null() ? r[k] : json(nullptr);
}
json str_or_null(const json& r, const char* k) {
    const std::string v = r.contains(k) && r[k].is_string() ? r[k].get<std::string>() : "";
    return v.empty() ? json(nullptr) : json(v);
}
json num_at(const json& r, const char* k) { return r.contains(k) ? nz(r[k]) : json(nullptr); }

// web/src/crossref.js base().
json base(const json& r) {
    json s;
    s["mpn"] = r.at("mpn");
    s["length_m"] = num_at(r, "lengthM");
    s["width_m"] = num_at(r, "widthM");
    s["height_m"] = num_at(r, "heightM");
    s["case_code"] = r.value("caseCode", "");
    s["mount"] = r.value("mount", "");
    s["lead_pitch_m"] = num_at(r, "leadPitchM");
    s["is_production"] = raw(r, "is_production");
    s["lifecycle_status"] = raw(r, "lifecycleStatus");
    s["provenance_retracted"] = r.value("provenanceRetracted", false);
    s["provenance_inferred_only"] = r.value("provenanceInferredOnly", false);
    s["retracted_fields"] = r.contains("provenanceRetractedFields") &&
                                    r["provenanceRetractedFields"].is_array()
                                ? r["provenanceRetractedFields"]
                                : json::array();
    s["retraction_reason"] = r.value("provenanceRetractionReason", "");
    s["box_axes_ambiguous"] = r.value("boxAxesAmbiguous", false);
    return s;
}

// web/src/crossref.js XREF bjt spec().
json bjt_spec(const json& r) {
    json s = base(r);
    s["vceo"] = num_at(r, "vceo_rated");
    s["ic"] = num_at(r, "ic_continuous");
    s["hfe_min"] = num_at(r, "hfe_min");
    s["hfe_ic"] = num_at(r, "hfe_ic");
    s["transition_frequency"] = num_at(r, "transition_frequency");
    s["power_dissipation"] = num_at(r, "power_dissipation");
    s["polarity"] = str_or_null(r, "polarity");
    s["vce_sat"] = num_at(r, "vce_sat");
    s["vce_sat_ic"] = num_at(r, "vce_sat_ic");
    s["tj_max"] = raw(r, "tj_max");
    s["technology"] = r.value("technology", "");
    s["qualification"] = r.value("qualification", "");
    s["prebiased"] = r.contains("prebiased") && r["prebiased"].is_boolean() ? r["prebiased"]
                                                                            : json(nullptr);
    s["bias_r1"] = num_at(r, "bias_r1");
    s["bias_r2"] = num_at(r, "bias_r2");
    s["bias_r2_open"] = r.value("bias_r2_open", false);
    s["darlington"] = r.value("darlington_stated", false) ? r.at("darlington") : json(nullptr);
    s["vcbo"] = num_at(r, "vcbo_rated");
    s["hfe_max"] = num_at(r, "hfe_max");
    s["input_voltage_max"] = num_at(r, "input_voltage_max");                  // v34 (ABT #4026)
    s["input_reverse_voltage_max"] = num_at(r, "input_reverse_voltage_max");  // v34 (ABT #4026)
    s["package_power_dissipation"] = num_at(r, "package_power_dissipation");  // v34 (ABT #3652)
    s["power_dissipation_basis"] = raw(r, "power_dissipation_basis");         // v34 (ABT #3739)
    s["die_configuration"] = str_or_null(r, "die_configuration");
    s["internal_connection"] = str_or_null(r, "internal_connection");
    return s;
}

json bjt_rows(const char* file, std::size_t n) {
    json m = json::object();
    const json page = kelvin::browse::browse_rows(kelvin::build_bjt_shard(fixture(file)),
                                                  json{{"limit", 100}});
    for (const auto& r : page.at("rows")) m[r.at("mpn").get<std::string>()] = r;
    REQUIRE(m.size() == n);
    return m;
}
json rank(const json& rows, const char* o, std::initializer_list<const char*> subs) {
    json pool = json::array();
    for (const char* s : subs) pool.push_back(bjt_spec(rows.at(s)));
    const json r = kelvin::crossref::cross_reference("bjt", bjt_spec(rows.at(o)), pool);
    REQUIRE(r.at("candidates").size() == subs.size());
    return r.at("candidates");
}
json rank_one(const json& rows, const char* o, const char* s) { return rank(rows, o, {s}).at(0); }

std::string verdict_of(const json& c, const std::string& name) {
    for (const auto& p : c.at("params"))
        if (p.value("name", "") == name) return p.value("verdict", "");
    return "";
}
bool has_note(const json& c, const std::string& needle) {
    if (!c.contains("notes") || !c["notes"].is_array()) return false;
    for (const auto& n : c["notes"])
        if (n.get<std::string>().find(needle) != std::string::npos) return true;
    return false;
}
}  // namespace

// ── ABT #4026: the input voltage limits of a pre-biased transistor ───────────────────────────
// BCR553 (20 V forward, 10 V reverse) took PDTB123ET (12 V, 10 V) with no row and no word: neither
// field was read. Every case below fails on the old code, whose row and params have no such name.
namespace {
const char* const k4026 = "w7_4026_bjt_input_voltage.ndjson";
}

TEST_CASE("ABT #4026: the BJT row carries the stated input voltage limits, through the shard",
          "[w7-4026][bjt][index]") {
    const json r = bjt_rows(k4026, 4);
    CHECK(r.at("BCR553").at("input_voltage_max") == 20.0);
    CHECK(r.at("BCR553").at("input_reverse_voltage_max") == 10.0);
    CHECK(r.at("PDTB123ET").at("input_voltage_max") == 12.0);
    CHECK(r.at("PDTB123ET").at("input_reverse_voltage_max") == 10.0);
    CHECK(r.at("RN2422").at("input_voltage_max").is_null());
    CHECK(r.at("RN2422").at("input_reverse_voltage_max").is_null());

    const auto built = kelvin::build_bjt_shard(fixture(k4026));
    const auto back = kelvin::deserialize_bjt_shard(kelvin::serialize_shard(built));
    REQUIRE(back.rows.size() == 4);
    CHECK(back.rows[0].mpn == "BCR553");
    CHECK(back.rows[0].input_voltage_max == 20.0);
    CHECK(back.rows[1].input_voltage_max == 12.0);
    CHECK(back.rows[1].input_reverse_voltage_max == 10.0);
    CHECK_FALSE(kelvin::present(back.rows[2].input_voltage_max));
}

TEST_CASE("ABT #4026: a lower maximum input voltage warns and names both limits",
          "[w7-4026][crossref][bjt]") {
    const json r = bjt_rows(k4026, 4);
    const json c = rank_one(r, "BCR553", "PDTB123ET");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "input_voltage_max") == "warn");
    CHECK(verdict_of(c, "input_reverse_voltage_max") == "pass");
    CHECK(has_note(c, "lower maximum input voltage: 12 V against the original's 20 V"));
    CHECK_FALSE(has_note(c, "maximum reverse input voltage"));
    CHECK(c.at("direction") != "upgrade");
    CHECK(c.at("direction") != "equivalent");

    // The reverse pair: a higher limit passes, nothing said.
    const json u = rank_one(r, "PDTB123ET", "BCR553");
    INFO(u.dump(1));
    CHECK(verdict_of(u, "input_voltage_max") == "pass");
    CHECK_FALSE(has_note(u, "maximum input voltage"));
}

TEST_CASE("ABT #4026: an input voltage limit stated by one record only is unverified with a note",
          "[w7-4026][crossref][bjt]") {
    const json r = bjt_rows(k4026, 4);
    const json o = rank_one(r, "BCR553", "RN2422");
    INFO(o.dump(1));
    CHECK(verdict_of(o, "input_voltage_max") == "unverified");
    CHECK(verdict_of(o, "input_reverse_voltage_max") == "unverified");
    CHECK(has_note(o, "the original's maximum input voltage is 20 V; the substitute's record "
                      "states none"));
    CHECK(has_note(o, "the original's maximum reverse input voltage is 10 V; the substitute's "
                      "record states none"));
    json spec = bjt_spec(r.at("RN2422"));
    const json s = kelvin::crossref::cross_reference(
                       "bjt", spec, json::array({bjt_spec(r.at("PDTB123ET"))}))
                       .at("candidates").at(0);
    INFO(s.dump(1));
    CHECK(verdict_of(s, "input_voltage_max") == "unverified");
    CHECK(has_note(s, "maximum input voltage stated by the substitute only (12 V)"));
}

TEST_CASE("ABT #4026: a plain transistor has no input limit to compare: no row, no note",
          "[w7-4026][crossref][bjt]") {
    const json r = bjt_rows(k4026, 4);
    REQUIRE(r.at("2PB710ARL").at("prebiased") == false);
    const json c = rank_one(r, "BCR553", "2PB710ARL");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "configuration") == "fail");  // what the difference is
    CHECK(verdict_of(c, "input_voltage_max").empty());
    CHECK_FALSE(has_note(c, "input voltage"));
}

// ── ABT #3652: the total power of a dual BJT's package ───────────────────────────────────────
// PEMB13 (0.3 W for the package) took MUN5133DW1T1G (0.25 W) with no row and no word: the field
// sits beside dies[] and was never read. The first two cases fail on the old code, which has no
// such row; the last one pins that neither record stating it stays silent.
namespace {
const char* const k3652 = "w7_3652_bjt_package_power.ndjson";
}

TEST_CASE("ABT #3652: a dual BJT's lower package power warns and names both ratings",
          "[w7-3652][crossref][bjt]") {
    const json r = bjt_rows(k3652, 4);
    REQUIRE(r.at("PEMB13").at("package_power_dissipation") == 0.3);
    REQUIRE(r.at("MUN5133DW1T1G").at("package_power_dissipation") == 0.25);
    CHECK(r.at("PEMB13").at("power_dissipation") == 0.2);  // still per transistor
    CHECK(r.at("BC857S").at("package_power_dissipation").is_null());

    const json c = rank_one(r, "PEMB13", "MUN5133DW1T1G");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "package_power_dissipation") == "warn");
    CHECK(has_note(c, "lower package power dissipation rating (all transistors conducting): "
                      "0.25 W against the original's 0.3 W"));
    const json u = rank_one(r, "MUN5133DW1T1G", "PEMB13");
    INFO(u.dump(1));
    CHECK(verdict_of(u, "package_power_dissipation") == "pass");
    CHECK_FALSE(has_note(u, "package power dissipation"));

    const auto back = kelvin::deserialize_bjt_shard(
        kelvin::serialize_shard(kelvin::build_bjt_shard(fixture(k3652))));
    REQUIRE(back.rows.size() == 4);
    CHECK(back.rows[0].package_power_dissipation == 0.3);
}

TEST_CASE("ABT #3652: a package power stated by one record only is unverified with a note",
          "[w7-3652][crossref][bjt]") {
    const json r = bjt_rows(k3652, 4);
    // Infineon BC857S (none) -> Toshiba HN1A01FU (0.2 W), both dual PNP in SOT-363.
    const json s = rank_one(r, "BC857S", "HN1A01FU");
    INFO(s.dump(1));
    CHECK(verdict_of(s, "package_power_dissipation") == "unverified");
    CHECK(has_note(s, "stated by the substitute only (0.2 W)"));

    // The same dual with the rating taken off its row: nothing else differs, and 'equivalent'
    // would claim the package carries the same heat.
    json bare = bjt_spec(r.at("PEMB13"));
    bare["package_power_dissipation"] = nullptr;
    const json o = kelvin::crossref::cross_reference("bjt", bjt_spec(r.at("PEMB13")),
                                                     json::array({bare}))
                       .at("candidates").at(0);
    INFO(o.dump(1));
    CHECK(verdict_of(o, "package_power_dissipation") == "unverified");
    CHECK(has_note(o, "the original's package power dissipation rating (all transistors "
                      "conducting) is 0.3 W; the substitute's record states none"));
    CHECK(o.at("direction") == "unknown");

    const json n = rank_one(r, "BC857S", "BC857S");
    CHECK(verdict_of(n, "package_power_dissipation").empty());
}

// ── ABT #4029: the bias network orders the list inside one grade ────────────────────────────
// PDTA123TMB is 2.2 kOhm with R2 open. PDTA123TU has that network in another package
// (penalty 6.0), DTA123JET1G a fitted 47 kOhm R2 (6.0): the wrong network was listed first.
// The last CHECK fails on the old code, which orders the two on the penalty.
TEST_CASE("ABT #4029: inside one grade a different bias network ranks after a matching one",
          "[w7-4029][crossref][bjt][order]") {
    const json r = bjt_rows("w7_4029_bjt_bias_order.ndjson", 4);
    const json c = rank(r, "PDTA123TMB", {"DTA123JET1G", "PDTA123TU"});
    INFO(c.dump(1));
    const auto by_mpn = [&](const char* mpn) -> const json& {
        for (const auto& x : c)
            if (x.at("mpn") == mpn) return x;
        throw std::runtime_error(std::string("not ranked: ") + mpn);
    };
    const json& same = by_mpn("PDTA123TU");
    const json& other = by_mpn("DTA123JET1G");
    // Premise: one grade, the penalty not favouring the matching network.
    REQUIRE(verdict_of(same, "bias_r1") == "pass");
    REQUIRE(verdict_of(same, "bias_r2") == "pass");
    REQUIRE(verdict_of(other, "bias_r2") == "fail");
    REQUIRE(same.at("grade") == other.at("grade"));
    REQUIRE(same.at("penalty").get<double>() >= other.at("penalty").get<double>());
    CHECK(c.at(0).at("mpn") == "PDTA123TU");
}

// ── ABT #4028: a verdict the stated points already prove ────────────────────────────────────
namespace {
const char* const k4028 = "w7_4028_bjt_proven.ndjson";
}

// BC556ABU is hFE 110-220, ZXTP722MA hFE >= 300 with no maximum on record, neither at a stated
// current. The old code left hfe_max unverified and asked for the gain group.
TEST_CASE("ABT #4028: a minimum hFE above the original's maximum is another gain group",
          "[w7-4028][crossref][bjt][hfe]") {
    const json r = bjt_rows(k4028, 4);
    REQUIRE(r.at("BC556ABU").at("hfe_max") == 220.0);
    REQUIRE(r.at("ZXTP722MA").at("hfe_min") == 300.0);
    REQUIRE(r.at("ZXTP722MA").at("hfe_max").is_null());
    const json o = bjt_spec(r.at("BC556ABU"));
    const auto against = [&](const json& s) {
        return kelvin::crossref::cross_reference("bjt", o, json::array({s}))
            .at("candidates").at(0);
    };
    // The real pair first, then the original's own copy with only the substitute's gain.
    const json real = against(bjt_spec(r.at("ZXTP722MA")));
    INFO(real.dump(1));
    CHECK(verdict_of(real, "hfe_max") == "warn");
    json s = o;
    s["mpn"] = "ZXTP722MA gain";
    s["hfe_min"] = r.at("ZXTP722MA").at("hfe_min");
    s["hfe_max"] = nullptr;
    const json c = against(s);
    INFO(c.dump(1));
    CHECK(verdict_of(c, "hfe_max") == "warn");
    CHECK(verdict_of(c, "hfe_min") == "pass");
    CHECK(has_note(c, "higher DC current gain group: hFE >= 300 against the original's 110-220"));
    CHECK(c.at("direction") != "upgrade");
    CHECK(c.at("direction") != "equivalent");

    // Not proven: a minimum inside the original's range, or no common test current.
    json inside = s;
    inside["hfe_min"] = 220.0;
    CHECK(verdict_of(against(inside), "hfe_max") == "unverified");
    json other_ic = s;
    other_ic["hfe_ic"] = 0.002;
    CHECK(verdict_of(against(other_ic), "hfe_max") == "unverified");
}

// Vce(sat) rises with the collector current: 1.5 V already at 0.1 A against 0.28 V at 1 A. A note
// only; the old code said no more than "not on a common basis".
TEST_CASE("ABT #4028: two Vce(sat) points that already order the parts are noted, not graded",
          "[w7-4028][crossref][bjt][vce_sat]") {
    const json r = bjt_rows(k4028, 4);
    const json a = bjt_spec(r.at("DSS4160T"));
    json worse = a, better = a;
    worse["mpn"] = "MMBTA28 point";
    worse["vce_sat"] = r.at("MMBTA28").at("vce_sat");
    worse["vce_sat_ic"] = r.at("MMBTA28").at("vce_sat_ic");
    better["mpn"] = "better point";
    better["vce_sat_ic"] = 2.0;
    json open = worse;
    open["mpn"] = "undecided point";
    open["vce_sat"] = 0.1;
    const auto against = [&](const json& s) {
        return kelvin::crossref::cross_reference("bjt", a, json::array({s}))
            .at("candidates").at(0);
    };
    const json w = against(worse), b = against(better), u = against(open);
    INFO(w.dump(1) << b.dump(1) << u.dump(1));
    for (const json* c : {&w, &b, &u}) CHECK(verdict_of(*c, "vce_sat") == "unverified");
    CHECK(has_note(w, "already no lower at a lower collector current (1.5 V at 0.1 A against "
                      "0.28 V at 1 A)"));
    CHECK(has_note(b, "already no higher at a higher collector current"));
    CHECK_FALSE(has_note(u, "Vce(sat) is already"));
}

// A gain that states only a maximum has no guaranteed minimum; the resolver's fallback handed the
// maximum back as one. No catalogue record is stored so, hence the edited copy.
TEST_CASE("ABT #4028: a gain without a stated minimum gives no minimum hFE",
          "[w7-4028][bjt]") {
    std::ifstream in(fixture(k4028));
    std::string line;
    REQUIRE(std::getline(in, line));  // BC556ABU, hFE 110-220
    json env = json::parse(line);
    REQUIRE(kelvin::extract_bjt(env)->hfe_min == 110.0);
    env["semiconductor"]["bjt"]["manufacturerInfo"]["datasheetInfo"]["electrical"]
       ["dcCurrentGain"].erase("minimum");
    const auto row = kelvin::extract_bjt(env);
    REQUIRE(row);
    CHECK_FALSE(kelvin::present(row->hfe_min));
    CHECK(row->hfe_max == 220.0);
}

// ── ABT #3739: the basis of a power rating, carried ────────────────────────────────────
// Extraction and storage; the verdict cases are further down. The old row has no such field.
TEST_CASE("ABT #3739: the BJT row carries the stated power rating basis, through the shard",
          "[w7-3739][bjt][index]") {
    const char* const file = "w7_3739_bjt_power_basis.ndjson";
    const json r = bjt_rows(file, 5);
    CHECK(r.at("MJE722").at("power_dissipation_basis") == "ambient");
    CHECK(r.at("KSD1692YS").at("power_dissipation_basis") == "case");
    CHECK(r.at("BC847BL3").at("power_dissipation_basis").is_null());
    CHECK(r.at("PDTA123TMB").at("power_dissipation_basis") == "board");
    CHECK(r.at("PEMB13").at("power_dissipation_basis") == "board");  // from its identical dies

    const auto built = kelvin::build_bjt_shard(fixture(file));
    const auto back = kelvin::deserialize_bjt_shard(kelvin::serialize_shard(built));
    REQUIRE(back.rows.size() == 5);
    for (std::size_t i = 0; i < back.rows.size(); ++i)
        CHECK(back.rows[i].power_dissipation_basis == built.rows[i].power_dissipation_basis);
    CHECK(back.rows[0].power_dissipation_basis == kelvin::PowerBasis::Ambient);
}

TEST_CASE("ABT #3739: a basis outside the schema's enum is a data error, never a guess",
          "[w7-3739][bjt]") {
    std::ifstream in(fixture("w7_3739_bjt_power_basis.ndjson"));
    std::string line;
    REQUIRE(std::getline(in, line));  // MJE722, ambient
    json env = json::parse(line);
    json& basis = env["semiconductor"]["bjt"]["manufacturerInfo"]["datasheetInfo"]["electrical"]
                     ["powerDissipationBasis"];
    basis = nullptr;
    CHECK(kelvin::extract_bjt(env)->power_dissipation_basis == kelvin::PowerBasis::Unstated);
    basis = "Case";
    CHECK_THROWS_AS(kelvin::extract_bjt(env), std::invalid_argument);
    basis = 1;
    CHECK_THROWS_AS(kelvin::extract_bjt(env), std::invalid_argument);
}

// ── ABT #4027: darlington:false does not say how many transistors the package holds ─────────
// BC857BDW1T1G is a dual whose record states darlington:false and nothing about its dies. The old
// note called it "a single transistor (not a Darlington)": the last CHECK fails on the old code.
TEST_CASE("ABT #4027: the Darlington note does not call a dual package a single transistor",
          "[w7-4027][crossref][bjt][darlington]") {
    const json r = bjt_rows("w7_4027_bjt_darlington_dual.ndjson", 2);
    REQUIRE(r.at("BC857BDW1T1G").at("darlington_stated") == true);
    REQUIRE(r.at("BC857BDW1T1G").at("darlington") == false);
    REQUIRE(str_or_null(r.at("BC857BDW1T1G"), "die_configuration").is_null());
    REQUIRE(r.at("MJD117G").at("darlington") == true);
    const json c = rank_one(r, "BC857BDW1T1G", "MJD117G");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "darlington") == "fail");
    CHECK(has_note(c, "the original is not a Darlington; the substitute is a Darlington transistor"));
    CHECK_FALSE(has_note(c, "single transistor"));
}

// ── ABT #3739: two power ratings are compared only on the same stated basis ─────────────────
// MJE722 (1.25 W, ambient) took KSD1692YS (15 W, case) as a pass with no note. The first two
// cases fail on the old code, which compared the figures whatever their bases; the third pins the
// comparison that stays. The copies differ from their original in the named fields only.
namespace {
const char* const k3739 = "w7_3739_bjt_power_basis.ndjson";
json against_copy(const json& o, const json& power, const json& basis) {
    json s = o;
    s["mpn"] = "COPY";
    s["power_dissipation"] = power;
    s["power_dissipation_basis"] = basis;
    return kelvin::crossref::cross_reference("bjt", o, json::array({s})).at("candidates").at(0);
}
}  // namespace

TEST_CASE("ABT #3739: power ratings on different bases are unverified and both named",
          "[w7-3739][crossref][bjt][power]") {
    const json r = bjt_rows(k3739, 5);
    const json c = rank_one(r, "MJE722", "KSD1692YS");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "power_dissipation") == "unverified");
    CHECK(has_note(c, "the substitute's 15 W (basis: case) against the original's 1.25 W "
                      "(basis: ambient)"));
    CHECK(c.at("direction") != "upgrade");
    CHECK(c.at("direction") != "equivalent");

    // 'board' and 'ambient' are different bases too; one basis not stated is no common basis.
    const json o = bjt_spec(r.at("MJE722"));
    for (const json& basis : {json("board"), json(nullptr)}) {
        for (const double watts : {0.6, 1.25, 15.0}) {
            const json d = against_copy(o, watts, basis);
            INFO(d.dump(1));
            CHECK(verdict_of(d, "power_dissipation") == "unverified");
            CHECK(has_note(d, "not on a common stated basis"));
            CHECK(d.at("direction") == "unknown");
            // A lower figure is no drop-in; an equal or higher one is not capped for it.
            CHECK(d.at("grade") == (watts < 1.25 ? "minor_review" : "drop_in"));
        }
    }
}

TEST_CASE("ABT #3739: power ratings at no stated basis are unverified",
          "[w7-3739][crossref][bjt][power]") {
    const json o = bjt_spec(bjt_rows(k3739, 5).at("BC847BL3"));  // 0.25 W, no basis
    for (const double watts : {0.1, 0.5}) {
        const json d = against_copy(o, watts, nullptr);
        INFO(d.dump(1));
        CHECK(verdict_of(d, "power_dissipation") == "unverified");
        CHECK(has_note(d, "against the original's 0.25 W (basis not stated)"));
        CHECK(d.at("direction") == "unknown");
    }
    // The same figure, neither basis stated: unverified as well, but the direction is left alone
    // (the self-copy invariant of the fuzz pass).
    const json same = against_copy(o, 0.25, nullptr);
    INFO(same.dump(1));
    CHECK(verdict_of(same, "power_dissipation") == "unverified");
    CHECK(same.at("direction") == "equivalent");
}

TEST_CASE("ABT #3739: power ratings on the same stated basis are compared as before",
          "[w7-3739][crossref][bjt][power]") {
    const json o = bjt_spec(bjt_rows(k3739, 5).at("MJE722"));  // 1.25 W, ambient
    const json low = against_copy(o, 0.6, "ambient");
    INFO(low.dump(1));
    CHECK(verdict_of(low, "power_dissipation") == "fail");
    CHECK(has_note(low, "lower power dissipation rating: 0.6 W against the original's 1.25 W"));
    const json same = against_copy(o, 1.25, "ambient");
    INFO(same.dump(1));
    CHECK(verdict_of(same, "power_dissipation") == "pass");
    CHECK_FALSE(has_note(same, "common stated basis"));
    CHECK(same.at("direction") == "equivalent");
    CHECK_THROWS_AS(against_copy(o, 1.25, "Case"), std::invalid_argument);
}
