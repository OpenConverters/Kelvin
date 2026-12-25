// Wave 7, second pass of the capacitor / resistor tickets (Qarlos rounds 52 and 53). Every pair is
// two REAL records copied verbatim from TAS 179d9a8 into tests/fixtures/w7_pass2_*.ndjson, taken
// through a shard written and read back, browsed, projected by the spec table and ranked, as the
// web does. An in-test variant of a record says so. "Before" values were read off the v33 engine
// (8d97fd2) on these same records.
#include <cmath>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "Index.hpp"
#include "TempDir.hpp"
#include "Views.hpp"

using namespace kelvin::crossref;
using nlohmann::json;

namespace {
std::string fixture(const std::string& f) {
    return std::string(KELVIN_TEST_DIR) + "/fixtures/" + f;
}

// Browse row -> ranker spec, by tests/fixtures/crossref_spec_table.json (what crossref.js sends).
json spec_of(const std::string& model, const json& row) {
    static const json table = [] {
        std::ifstream in(fixture("crossref_spec_table.json"));
        return json::parse(in);
    }();
    json s = json::object();
    for (const auto& f : table.at("models").at(model).at("fields")) {
        const std::string key = f.at("key"), kind = f.at("kind");
        const auto it = row.find(f.at("row").get<std::string>());
        const json v = it == row.end() ? json(nullptr) : *it;
        const bool positive = v.is_number() && v.get<double>() > 0;
        if (kind == "positive") s[key] = positive ? v : json(nullptr);
        else if (kind == "scaledPositive")
            s[key] = positive ? json(v.get<double>() * f.at("scale").get<double>()) : json(nullptr);
        else if (kind == "orNull") s[key] = v;
        else if (kind == "verbatim") { if (it != row.end()) s[key] = v; }
        else if (kind == "orEmpty") s[key] = v.is_null() ? json("") : v;
        else if (kind == "truthyOrNull") s[key] = v == json("") ? json(nullptr) : v;
        else if (kind == "isTrue") s[key] = v == json(true);
        else if (kind == "arrayOrEmpty") s[key] = v.is_array() ? v : json::array();
        else throw std::runtime_error("spec_of: kind " + kind + " of " + key + " is not handled");
    }
    return s;
}

// mpn -> ranker spec, for one fixture through a shard written to disk and read back.
std::map<std::string, json> specs(const std::string& model) {
    const kelvin_test::TempDir dir;
    const std::string out = dir.file("w7_pass2.kidx");
    const std::string in = fixture("w7_pass2_" + model + "s.ndjson");
    json rows;
    if (model == "capacitor") {
        kelvin::write_shard(out, kelvin::build_capacitor_shard(in));
        rows = kelvin::browse::browse_rows(kelvin::read_capacitor_shard(out),
                                           json{{"limit", 100}, {"curves", true}});
    } else if (model == "resistor") {
        kelvin::write_shard(out, kelvin::build_resistor_shard(in));
        rows = kelvin::browse::browse_rows(kelvin::read_resistor_shard(out), json{{"limit", 100}});
    } else {
        throw std::runtime_error("specs: no fixture for " + model);
    }
    std::map<std::string, json> m;
    for (const auto& r : rows.at("rows")) m[r.at("mpn")] = spec_of(model, r);
    return m;
}

json rank_one(const std::string& cat, const json& o, const json& s) {
    const json r = cross_reference(cat, o, json::array({s}));
    REQUIRE(r.at("candidates").size() == 1);
    return r.at("candidates").at(0);
}
std::string verdict_of(const json& c, const std::string& name) {
    for (const auto& p : c.at("params"))
        if (p.at("name") == name) return p.at("verdict");
    return "";  // no such row
}
bool has_note(const json& c, const std::string& needle) {
    if (!c.contains("notes")) return false;
    for (const auto& n : c.at("notes"))
        if (n.get<std::string>().find(needle) != std::string::npos) return true;
    return false;
}
}  // namespace

// Before: RE, RMCF and RC were recommended / drop_in with no sulfur_resistance row, and CR-A-AS
// itself failed the row as a substitute for YAGEO's anti-sulfurated AF.
TEST_CASE("Bourns CR-A-AS is an anti-sulfur series", "[w7-pass2][abt4169]") {
    const auto r = specs("resistor");
    const json &cras = r.at("CR0402AFX-6800GAS"), &af = r.at("AF0402FR-07680RL");
    REQUIRE(cras.at("family") == "CR-A-AS");
    const json declared = rank_one("resistor", cras, af);
    CHECK(verdict_of(declared, "sulfur_resistance") == "pass");
    CHECK(declared.at("grade") == "drop_in");
    for (const char* plain : {"RE0402FRE07680RL", "RMCF0402FT6800", "RC0402FR-13680RL"}) {
        CAPTURE(plain);
        const json c = rank_one("resistor", cras, r.at(plain));
        CHECK(verdict_of(c, "sulfur_resistance") == "fail");
        CHECK(c.at("grade") == "major_review");
        CHECK(c.at("penalty").get<double>() > declared.at("penalty").get<double>());
    }
    CHECK(verdict_of(rank_one("resistor", af, cras), "sulfur_resistance") == "pass");
    // The other Bourns "CR" chips are not named for it.
    CHECK_FALSE(kelvin::crossref::sulfur_resistant_by_design("CR-A", "CR0402AFX-6800GLF"));
}

// Before: 4.7 mm against 4.5 mm on two "1808" records was a footprint WARN, "about one case size
// larger", one_size_larger and minor_review.
TEST_CASE("one chip code drawn a few percent larger is one land on ceramic capacitors",
          "[w7-pass2][abt4164]") {
    const auto r = specs("capacitor");
    const json c = rank_one("capacitor", r.at("1808Y3K00151MXT"), r.at("C1808C151KHRAC7800"));
    CHECK(verdict_of(c, "footprint") == "pass");
    CHECK(c.at("footprint") == "fits");
    CHECK_FALSE(has_note(c, "one case size larger"));
    CHECK(has_note(c, "both records state the chip size 1808"));
    CHECK(c.at("penalty").get<double>() < 1.0);  // the 3.0 rung is gone

    // Over 10 % on an axis (KEMET's 4.57 x 2.3 mm drawing of 1808) still warns.
    const json wide = rank_one("capacitor", r.at("1808J1000102FCR"), r.at("C1808P102J1GMC"));
    CHECK(verdict_of(wide, "footprint") == "warn");
    CHECK(has_note(wide, "one case size larger"));
    CHECK_FALSE(has_note(wide, "both records state the chip size"));

    // Ceramic chips only: the same bodies on another technology keep the warning (in-test variant).
    json o = r.at("1808Y3K00151MXT"), s = r.at("C1808C151KHRAC7800");
    o["technology"] = s["technology"] = "film-polyester";
    CHECK(verdict_of(rank_one("capacitor", o, s), "footprint") == "warn");
}

// Before: "taller than the original: 0.2 -> 0.22 mm (+10 %)", height WARN, penalty 3.0 and
// minor_review, although both maxima are 0.22 mm.
TEST_CASE("a height stated only as a maximum is compared with the original's maximum",
          "[w7-pass2][abt4165]") {
    const auto r = specs("capacitor");
    const json &o = r.at("MLAST042SCG2R2AWNA01"), &s = r.at("GRM0225C1E2R2WA03");
    REQUIRE(o.at("height_m").get<double>() < o.at("height_max").get<double>());
    REQUIRE(s.at("height_m") == s.at("height_max"));
    const json c = rank_one("capacitor", o, s);
    CHECK(verdict_of(c, "height") == "pass");
    CHECK_FALSE(has_note(c, "taller than the original"));
    CHECK(c.at("grade") == "drop_in");
    CHECK(c.at("penalty").get<double>() < 0.01);
    CHECK(verdict_of(rank_one("capacitor", s, o), "height") == "pass");

    // A higher maximum still warns, and says what was compared (in-test variant).
    json taller = s;
    taller["height_m"] = taller["height_max"] = 0.00025;
    const json t = rank_one("capacitor", o, taller);
    CHECK(verdict_of(t, "height") == "warn");
    CHECK(has_note(t, "the original's stated maximum is 0.22 mm (nominal 0.2 mm)"));
}

// Before: "the substitute is 0.85 mm tall".
TEST_CASE("the unknown-clearance note quotes the substitute's maximum height",
          "[w7-pass2][abt4165]") {
    const auto r = specs("capacitor");
    const json c = rank_one("capacitor", r.at("VJ0805D3R6CXCAJ"), r.at("GQM2195G2E3R6BB12D"));
    CHECK(verdict_of(c, "height") == "unverified");
    CHECK(has_note(c, "the substitute is up to 1 mm tall, 0.85 mm nominal"));
    CHECK(c.at("grade") == "drop_in");
}

// Before: max_voltage_V was unverified with no note.
TEST_CASE("a working voltage only the substitute states is noted", "[w7-pass2][abt4166]") {
    const auto r = specs("resistor");
    const json &wf = r.at("WF06N335 JTL"), &rc = r.at("RC0603JR-073M3L");
    REQUIRE(wf.at("max_voltage_V").is_null());
    const json c = rank_one("resistor", wf, rc);
    CHECK(verdict_of(c, "max_voltage_V") == "unverified");
    CHECK(has_note(c, "the substitute's maximum working voltage is 75 V; the original's record "
                      "states none"));
    CHECK(c.at("grade") == "drop_in");  // a note only: no demotion, no cap
    CHECK(c.at("status") == "recommended");
    CHECK(c.at("penalty") == 0.0);
    // The other direction keeps its own note, and neither stated says nothing.
    CHECK(has_note(rank_one("resistor", rc, wf), "the original's maximum working voltage is 75 V"));
    CHECK_FALSE(has_note(rank_one("resistor", wf, wf), "maximum working voltage"));
}

// Before: "(its record quotes 12.9227 ohm at 100000 Hz)" for a record that states no ESR; Kelvin
// read the figure off its curve.
TEST_CASE("an ESR read off a curve is not called a quote of the record", "[w7-pass2][abt4167]") {
    const auto r = specs("capacitor");
    const json &o = r.at("GCJ21AR72E102KXJ1"), &s = r.at("C2012X7R2E102K085AE");
    REQUIRE(s.at("esr_from_curve") == true);
    REQUIRE(o.at("esr_from_curve") == false);
    const json c = rank_one("capacitor", o, s);
    CHECK(has_note(c, "ESR compared at the original's 97914.8 Hz: the substitute's curve reads "
                      "13.17 ohm there against the original's 17.9476 ohm"));
    CHECK_FALSE(has_note(c, "its record quotes"));
    // A stated figure is still quoted (in-test variant).
    json stated = s;
    stated["esr_from_curve"] = false;
    const json q = rank_one("capacitor", o, stated);
    CHECK(has_note(q, "(its record quotes 12.9227 ohm at 100000 Hz) against the original's"));
    CHECK(verdict_of(q, "esr") == verdict_of(c, "esr"));
    CHECK(q.at("penalty") == c.at("penalty"));
}

// Before: B did not decode, so the B part's dielectric was 'unverified' and it ranked (23.97) above
// the X5R part (26.97), whose wider temperature range failed the same check.
TEST_CASE("the JIS B dielectric is decoded", "[w7-pass2][abt4168]") {
    const auto b = dielectric_envelope("B");
    REQUIRE(b.has_value());
    CHECK(b->temp_min_c == -25);
    CHECK(b->temp_max_c == 85);
    CHECK(b->delta_up_pct == 10.0);
    CHECK(b->delta_down_pct == 10.0);
    CHECK_FALSE(b->class1);
    CHECK_FALSE(dielectric_envelope("JB").has_value());  // no TDK document on file

    const auto r = specs("capacitor");
    const json &x8r = r.at("C0603C200J8HAC7867"), &jis = r.at("GRM022B11A560KA01L"),
               &x5r = r.at("GRM022R61A560KA01L");
    const json cb = rank_one("capacitor", x8r, jis), c5 = rank_one("capacitor", x8r, x5r);
    CHECK(verdict_of(cb, "dielectric_code") == "fail");
    CHECK(verdict_of(c5, "dielectric_code") == "fail");
    CHECK(has_note(cb, "dielectric regression: upper temperature 85 degC vs 150; lower "
                       "temperature -25 degC vs -55"));
    CHECK(cb.at("penalty").get<double>() > c5.at("penalty").get<double>());

    // Against X5R itself: B stops at -25 degC, and X5R's +/-15 % is wider than B's +/-10 %.
    CHECK(has_note(rank_one("capacitor", x5r, jis), "lower temperature -25 degC vs -55"));
    CHECK(has_note(rank_one("capacitor", jis, x5r), "capacitance change +/-15% vs +/-10%"));
    CHECK(verdict_of(rank_one("capacitor", jis, jis), "dielectric_code") == "pass");
}

// Before: RE (states no TCR and no voltage) 0.00536 was listed first, RMCF 0.00914 second: RMCF's
// 0.4 % working-voltage surplus (6.55 V against 6.52 V, both power-limited) was the difference.
TEST_CASE("a rounding surplus costs nothing and equal penalties go to the better documented part",
          "[w7-pass2][abt4170]") {
    CHECK(rounding_surplus(100.0, 100.5));
    CHECK(rounding_surplus(100.0, 100.0));
    CHECK_FALSE(rounding_surplus(100.0, 100.6));

    const auto r = specs("resistor");
    const json& cras = r.at("CR0402AFX-6800GAS");
    const json &re = r.at("RE0402FRE07680RL"), &rmcf = r.at("RMCF0402FT6800"),
               &rc = r.at("RC0402FR-13680RL");
    // Every input order gives the same list: 1, 3 and 4 unverified rows.
    for (const json& in : {json::array({re, rc, rmcf}), json::array({rmcf, re, rc}),
                           json::array({rc, rmcf, re})}) {
        const json c = cross_reference("resistor", cras, in).at("candidates");
        REQUIRE(c.size() == 3);
        CHECK(c.at(0).at("mpn") == "RMCF0402FT6800");
        CHECK(c.at(1).at("mpn") == "RC0402FR-13680RL");
        CHECK(c.at(2).at("mpn") == "RE0402FRE07680RL");
        CHECK(std::fabs(c.at(0).at("penalty").get<double>() -
                        c.at(2).at("penalty").get<double>()) < 1e-9);
    }
    // A lower penalty still comes first, whatever is unverified (in-test variant: 0.1 W).
    json bigger = rmcf;
    bigger["power_rating"] = 0.1;
    const json c = cross_reference("resistor", cras, json::array({bigger, re})).at("candidates");
    CHECK(c.at(0).at("mpn") == "RE0402FRE07680RL");
    CHECK(c.at(0).at("penalty").get<double>() < c.at(1).at("penalty").get<double>());
}
