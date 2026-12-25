// Wave 7, group "pass" (capacitor / resistor / shared case tables). Rule checks on the pure
// functions, on case strings and part numbers copied from the catalogue, then each ticket on REAL
// records copied verbatim from TAS 179d9a8 into tests/fixtures/w7_pass_*.ndjson: extracted into a
// shard, written and read back, browsed (the row the web receives), projected into the ranker spec
// by the table generated from web/src/crossref.js, and ranked. An in-test variant of a record says
// so. "Before" values were read off the v33 engine (8d97fd2) on these same records.
#include <algorithm>
#include <fstream>
#include <initializer_list>
#include <map>
#include <stdexcept>
#include <string>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "CrossRefDecode.hpp"
#include "CrossRefDimensions.hpp"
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
    const std::string out = dir.file("w7_pass.kidx");
    const std::string in = fixture("w7_pass_" + model + "s.ndjson");
    json rows;
    if (model == "capacitor") {
        kelvin::write_shard(out, kelvin::build_capacitor_shard(in));
        rows = kelvin::browse::browse_rows(kelvin::read_capacitor_shard(out),
                                           json{{"limit", 100}, {"curves", true}});
    } else if (model == "resistor") {
        kelvin::write_shard(out, kelvin::build_resistor_shard(in));
        rows = kelvin::browse::browse_rows(kelvin::read_resistor_shard(out), json{{"limit", 100}});
    } else if (model == "analog") {
        kelvin::write_shard(out, kelvin::build_analog_shard(in));
        rows = kelvin::browse::browse_rows(kelvin::read_analog_shard(out), json{{"limit", 100}});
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

// Fails on the old code: AUTO$ did not match a part number that goes on with a code after AUTO.
TEST_CASE("KEMET AUTO7210 / AUTO7411 capacitors are automotive", "[w7][abt4061]") {
    CHECK(is_automotive_grade("C0805C225K3RACAUTO7210", "KEMET", "capacitor"));
    CHECK(is_automotive_grade("C0805C225K3RACAUTO7411", "KEMET", "capacitor"));
    CHECK(is_automotive_grade("C0805C225K3RACAUTO", "KEMET", "capacitor"));
    // The packaging code alone names no grade, another maker's AUTO is not read, and a code not
    // looked up in KEMET's ordering table is not accepted.
    CHECK_FALSE(is_automotive_grade("C0805C225K3RAC7210", "KEMET", "capacitor"));
    CHECK_FALSE(is_automotive_grade("C0805C225K3RACAUTO7210", "TDK", "capacitor"));
    CHECK_FALSE(is_automotive_grade("C0805C225K3RACAUTO9999", "KEMET", "capacitor"));
}

// Fails on the old code: the vendor table held 6432 alone, so each string stayed as written, and
// wide_terminal_chip_code matched the whole string only, so its mount read "not stated".
TEST_CASE("Walsin dual wide-terminal codes settle and read as SMD", "[w7][abt4062]") {
    CHECK(canonical_chip_case("1225(3264)") == "1225");
    CHECK(canonical_chip_case("0612(1632)") == "0612");
    CHECK(canonical_chip_case("1020(2550)") == "1020");
    CHECK(mount_class("", "1225(3264)") == "smd");
    CHECK(compare_mount("", "tht", "1225(3264)", "Axial") == MountMatch::Incompatible);
    // No evidence on file for these pairs: left as written.
    CHECK(canonical_chip_case("1218(3248)") == "12183248");
    CHECK(canonical_chip_case("1225(3263)") == "12253263");
    CHECK(mount_class("", "1218(3248)").empty());
}

// Before: recommended / drop_in with no automotive row.
TEST_CASE("a KEMET AUTO7210 original holds a substitute to its automotive grade", "[w7][abt4061]") {
    const auto r = specs("capacitor");
    const json c = rank_one("capacitor", r.at("C0805C225K3RACAUTO7210"), r.at("C2012X7R1E225K125AE"));
    CHECK(verdict_of(c, "automotive_grade") == "unverified");
    CHECK(c.at("status") == "partial");
    CHECK(has_note(c, "original is an automotive (AEC-Q) grade part"));
}

// Before: footprint different_case and mounting unverified for the same 1225 body, so the axial
// part ranked first.
TEST_CASE("Walsin 1225(3264) and KOA 1225 are one case", "[w7][abt4062]") {
    const auto r = specs("resistor");
    const json& o = r.at("WW25L0R39JTL");
    const json c = rank_one("resistor", o, r.at("WK73S3ATTER390F"));
    CHECK(c.at("footprint") == "fits");
    CHECK(verdict_of(c, "mounting") != "unverified");
    CHECK_FALSE(has_note(c, "different land pattern"));
    const json both = cross_reference(
        "resistor", o, json::array({r.at("FMP200JR-52-0R39"), r.at("WK73S3ATTER390F")}));
    CHECK(both.at("candidates").at(0).at("mpn") == "WK73S3ATTER390F");
}

// Before: the note said the recorded body is bigger, beside a footprint note saying "not a larger
// case". WF25P3R83FTL, whose land is bigger, keeps the claim.
TEST_CASE("a crossed land is not a bigger body in the over-rating note", "[w7][abt3407]") {
    const auto r = specs("resistor");
    const json& o = r.at("RLR07C3R83FMB14");
    const json crossed = rank_one("resistor", o, r.at("WF20P3R83FTL"));
    CHECK(has_note(crossed, "different land, not a larger case"));
    CHECK(has_note(crossed, "power rating 1 W is 4x the original's 0.25 W"));
    CHECK_FALSE(has_note(crossed, "the recorded body is bigger"));
    CHECK(has_note(rank_one("resistor", o, r.at("WF25P3R83FTL")), "the recorded body is bigger"));
}

// Before: both directions read 'upgrade'. Grade and penalty of the first pair stay as they were.
TEST_CASE("C0G to SL / SL0 is not called an upgrade", "[w7][abt4063]") {
    const auto r = specs("capacitor");
    const json sl = rank_one("capacitor", r.at("1808J2000390KCR"), r.at("GA342A1XGF390JW31L"));
    CHECK(verdict_of(sl, "dielectric_code") == "unverified");
    CHECK(sl.at("direction") == "unknown");
    CHECK(sl.at("grade") == "drop_in");
    const json sl0 = rank_one("capacitor", r.at("C631C101KHG5TA"), r.at("S101J75SL0U83L7R"));
    CHECK(sl0.at("direction") == "unknown");
}

// Before: no ESR row and no word on ESR.
TEST_CASE("an ESR curve on one record only is noted", "[w7][abt3217]") {
    const auto r = specs("capacitor");
    const json& curve = r.at("GJM0335C2A3R9WB01W");
    REQUIRE(curve.at("esr").is_null());
    REQUIRE(curve.at("esr_curve").is_object());
    const json c = rank_one("capacitor", curve, r.at("0603J2003P90HUT"));
    CHECK(verdict_of(c, "esr_curve") == "unverified");
    CHECK(has_note(c, "only the original's record states an ESR, as a curve"));
}

// Before: footprint 'unknown', UNVERIFIED, for the 144-ball and the 196-ball package.
TEST_CASE("a package with more leads than the original's pinout is a different case",
          "[w7][abt4066]") {
    const auto r = specs("analog");
    const json& o = r.at("ADS42JB49");
    REQUIRE(o.at("pinout_pins") == 64);
    for (const char* mpn : {"AD9652", "AD9684", "AD9250"}) {
        CAPTURE(mpn);
        const json c = rank_one("analog", o, r.at(mpn));
        CHECK(c.at("footprint") == "different_case");
        CHECK(verdict_of(c, "footprint") == "warn");
        CHECK(has_note(c, "the original's pinout runs to pin 64; the substitute's package has "));
    }
    // In-test variants of the original, against the 48-lead AD9250: one extra lead may be a
    // numbered exposed pad and stays unverified; two are another package.
    json variant = o;
    variant["pinout_pins"] = 47;
    CHECK(rank_one("analog", variant, r.at("AD9250")).at("footprint") == "unknown");
    variant["pinout_pins"] = 46;
    CHECK(rank_one("analog", variant, r.at("AD9250")).at("footprint") == "different_case");
}

// Before: height_max was empty on both rows, so no maximum was compared with a maximum.
TEST_CASE("an axial capacitor's maximum diameter is its maximum height", "[w7][abt4060]") {
    const auto r = specs("capacitor");
    const json &o = r.at("T322F476M035ASTR"), &s = r.at("M39003/03-0171");
    REQUIRE(o.at("lead_form") == "axial");
    REQUIRE(s.at("lead_form") == "axial");
    CHECK(o.at("height_max") == o.at("height_m"));
    CHECK(o.at("height_max") == 0.00762);
    CHECK(s.at("height_m") == 0.00734);
    CHECK(s.at("height_max") == 0.00775);
    CHECK(has_note(rank_one("capacitor", o, s), "height compared maximum against maximum"));
}

// Before: no termination row and no note; the row field did not exist. 27,180 records state
// 'flexible' and none 'standard', so the standard side is an in-test variant of the real KEMET
// C0805C270J1HACAUTO, whose record states no termination.
TEST_CASE("a flexible termination is not silently lost", "[w7][abt2783]") {
    const auto r = specs("capacitor");
    const json &flex = r.at("C0805X270J1HACAUTO"), &unstated = r.at("C0805C270J1HACAUTO");
    REQUIRE(flex.at("termination") == "flexible");
    REQUIRE(unstated.at("termination").is_null());
    json standard = unstated;
    standard["termination"] = "standard";

    const json none = rank_one("capacitor", flex, unstated);
    const json lost = rank_one("capacitor", flex, standard);
    CHECK(verdict_of(lost, "flexible_termination") == "warn");
    CHECK(has_note(lost, "the original has flexible terminations, the substitute standard ones"));
    CHECK(lost.at("grade") == "major_review");
    CHECK(lost.at("status") == "partial");
    CHECK(lost.at("penalty").get<double>() > none.at("penalty").get<double>());
    CHECK(lost.at("direction") != "upgrade");
    CHECK(lost.at("direction") != "equivalent");

    const json gained = rank_one("capacitor", standard, flex);
    CHECK(verdict_of(gained, "flexible_termination") == "pass");
    CHECK_FALSE(has_note(gained, "flexible terminations"));
    CHECK(gained.at("direction") == "upgrade");
    CHECK(gained.at("penalty") == rank_one("capacitor", unstated, flex).at("penalty"));

    // Either side unstated: no row and no note (Alf 2026-12-03).
    CHECK(verdict_of(none, "flexible_termination").empty());
    CHECK_FALSE(has_note(none, "flexible terminations"));
    CHECK(verdict_of(rank_one("capacitor", unstated, flex), "flexible_termination").empty());

    standard["termination"] = "soft";
    CHECK_THROWS_AS(rank_one("capacitor", flex, standard), std::invalid_argument);
}

// A termination outside the schema's enum is a data error, never read as one of the two.
TEST_CASE("an unknown capacitor termination throws at extraction", "[w7][abt2783]") {
    std::ifstream in(fixture("w7_pass_capacitors.ndjson"));
    for (std::string line; std::getline(in, line);) {
        json rec = json::parse(line);
        json& mi = rec.at("capacitor").at("manufacturerInfo");
        if (mi.at("reference") != "C0805X270J1HACAUTO") continue;
        CHECK(kelvin::extract_capacitor(rec)->termination ==
              kelvin::CapacitorTermination::Flexible);
        mi["datasheetInfo"]["part"]["termination"] = "soft";
        CHECK_THROWS_AS(kelvin::extract_capacitor(rec), std::invalid_argument);
        return;
    }
    FAIL("C0805X270J1HACAUTO is not in the fixture");
}

// Before: recommended / drop_in with no automotive row; the AEC-Q200 the original's record states
// was on no resistor row, and the part-number decode knows only YAGEO's AC series.
TEST_CASE("a resistor's stated AEC-Q200 is compared", "[w7][abt3327]") {
    const auto r = specs("resistor");
    const json &crcw = r.at("CRCW1206180RFKEA"), &rc = r.at("RC1206FR-07180RL");
    CHECK(crcw.at("qualification") == "AEC-Q200");
    CHECK(r.at("MR06X334 JTLV").at("qualification") == "AEC-Q200");  // "(AEC-Q200 compliant)"
    CHECK(rc.at("qualification") == "");
    for (const json& c : {rank_one("resistor", crcw, rc),
                          rank_one("resistor", r.at("MR06X334 JTLV"), r.at("RC0603JR-07330KL"))}) {
        CAPTURE(c.at("mpn"));
        CHECK(verdict_of(c, "automotive_grade") == "unverified");
        CHECK(c.at("status") == "partial");
        CHECK(has_note(c, "the substitute's record states no qualification"));
    }
    // A substitute stating AEC-Q200 has nothing to answer for.
    const json same = rank_one("resistor", crcw, r.at("AC1206FR-07180RL"));
    CHECK(verdict_of(same, "automotive_grade").empty());
    CHECK(same.at("status") == "recommended");
    // An original that states no grade asks for none.
    CHECK(verdict_of(rank_one("resistor", rc, crcw), "automotive_grade").empty());
}
