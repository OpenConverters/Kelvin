// Analog cross-reference rules for digital potentiometers (ABT #4107), DACs (ABT #4108) and bare
// delta-sigma modulators (the cap of ABT #3304), as decided on 2026-12-25. Real records, copied
// verbatim from the public data (TAS 179d9a8) into tests/fixtures/w7_3304_*, w7_4107_*, w7_4108_*,
// extracted into a shard, browsed (the row the web receives), projected with the table of what
// web/src/crossref.js sends (crossref_spec_table.json) and ranked.
#include <fstream>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "Index.hpp"
#include "Views.hpp"

using nlohmann::json;

namespace {
std::string fixture(const std::string& f) {
    return std::string(KELVIN_TEST_DIR) + "/fixtures/" + f;
}

// The analog spec crossref.js builds from a browse row. A projection this file does not know
// throws: it would be a different value in JavaScript than here.
json analog_spec(const json& row) {
    static const json fields = [] {
        std::ifstream in(fixture("crossref_spec_table.json"));
        if (!in) throw std::runtime_error("no crossref_spec_table.json");
        return json::parse(in).at("models").at("analog").at("fields");
    }();
    json spec;
    for (const json& f : fields) {
        const std::string key = f.at("key"), kind = f.at("kind");
        const auto it = row.find(f.at("row").get<std::string>());
        const json v = it == row.end() ? json(nullptr) : *it;
        if (kind == "verbatim") {
            if (it != row.end()) spec[key] = v;
        } else if (kind == "positive")
            spec[key] = v.is_number() && v.get<double>() > 0 ? v : json(nullptr);
        else if (kind == "orNull")
            spec[key] = v;
        else if (kind == "orEmpty")
            spec[key] = v.is_null() ? json("") : v;
        else if (kind == "truthyOrNull")
            spec[key] = v == json("") ? json(nullptr) : v;
        else if (kind == "isTrue")
            spec[key] = v == json(true);
        else if (kind == "arrayOrEmpty")
            spec[key] = v.is_array() ? v : json::array();
        else
            throw std::runtime_error("analog_spec: unknown projection '" + kind + "' of " + key);
    }
    return spec;
}

template <class Shard>
json rows_by_mpn(const Shard& sh) {
    json m = json::object();
    const json b = kelvin::browse::browse_rows(sh, json{{"limit", 100}});
    for (const auto& r : b.at("rows")) m[r.at("mpn").get<std::string>()] = r;
    return m;
}
json rows(const char* f) { return rows_by_mpn(kelvin::build_analog_shard(fixture(f))); }

json rank(const json& orig_spec, const std::vector<json>& subs) {
    return kelvin::crossref::cross_reference("analog", orig_spec, json(subs));
}
json xref(const json& r, const char* orig, std::initializer_list<const char*> subs) {
    std::vector<json> pool;
    for (const char* s : subs) pool.push_back(analog_spec(r.at(s)));
    return rank(analog_spec(r.at(orig)), pool);
}
// The one candidate `sub` of `orig`, scored.
json one(const json& r, const char* orig, const char* sub) {
    return xref(r, orig, {sub}).at("candidates").at(0);
}
// The verdict of a row; "" when the candidate has no such row.
std::string verdict_of(const json& c, const std::string& name) {
    for (const auto& p : c.at("params"))
        if (p.at("name") == name) return p.at("verdict").get<std::string>();
    return "";
}
bool has_note(const json& c, const std::string& needle) {
    if (!c.contains("notes")) return false;
    for (const auto& n : c.at("notes"))
        if (n.get<std::string>().find(needle) != std::string::npos) return true;
    return false;
}
}  // namespace

// ---- ABT #3304, the cap ------------------------------------------------------------------------
// AD7701 states no interface; ADS1203, ADS1202 and AMC1035 are bare modulators. Their records state
// no interface yet either (TAS #3304), so the values of the prepared correction are filled in
// here; everything else is the records'. On the old code the row is UNVERIFIED and noted with no
// cap: the status, grade and direction checks fail there.
TEST_CASE("ABT #3304: a substitute stating only a modulator's bitstream is at best major_review "
          "when the original states no interface",
          "[w7-dac][abt-3304][crossref][analog]") {
    const json r = rows("w7_3304_modulators.ndjson");
    for (const char* o : {"AD7701", "LTC2451"}) {
        const json orig = analog_spec(r.at(o));
        REQUIRE(orig.at("digital_interface").is_null());
        for (const char* s : {"ADS1203", "ADS1202", "AMC1035", "AMC1035-Q1"}) {
            json sub = analog_spec(r.at(s));
            sub["digital_interface"] = json::array({"bitstreamCmos", "manchester"});
            const json c = rank(orig, {sub}).at("candidates").at(0);
            INFO(c.dump(1));
            CHECK(verdict_of(c, "digital_interface") == "unverified");
            CHECK(has_note(c, "decimation filter"));
            CHECK(c.at("status") != "recommended");
            CHECK(c.at("grade") != "drop_in");
            CHECK(c.at("grade") != "minor_review");
            CHECK(c.at("direction") != "upgrade");
            CHECK(c.at("direction") != "equivalent");
        }
    }
    // The cap is the bitstream's alone: the same part with a host interface beside it, with a host
    // interface only, and as the original, is not capped by it.
    const json orig = analog_spec(r.at("AD7701"));
    json same = orig;
    auto grade_with = [&](const json& interfaces) {
        same["digital_interface"] = interfaces;
        return rank(orig, {same}).at("candidates").at(0).at("grade").get<std::string>();
    };
    const std::string unstated = grade_with(nullptr);
    CHECK(grade_with(json::array({"bitstreamCmos"})) == "major_review");
    CHECK(unstated != "major_review");
    CHECK(grade_with(json::array({"SPI"})) == unstated);
    CHECK(grade_with(json::array({"SPI", "bitstreamCmos"})) == unstated);
    same["digital_interface"] = json::array({"bitstreamCmos"});
    CHECK(rank(same, {orig}).at("candidates").at(0).at("grade") == unstated);
}

// ---- ABT #4107 ---------------------------------------------------------------------------------
// AD5270BCPZ20RL7 (20 kohm +/-1 %, 1024 positions) took the 100 kohm and 50 kohm parts of its
// series as recommended / drop_in, and TPL0401A-10 (10 kohm +/-20 %, 128 positions) as recommended
// / minor_review. On the old code no row carries any of these fields: every verdict reads "" and
// no pair below is rejected.
TEST_CASE("ABT #4107: a digital potentiometer's own ratings are carried, unstated stays null",
          "[w7-dac][abt-4107][analog]") {
    const json r = rows("w7_4107_digipots.ndjson");
    const json& ad = r.at("AD5270BCPZ20RL7");
    CHECK(ad.at("total_resistance") == 20000.0);
    CHECK(ad.at("wiper_positions") == 1024.0);
    CHECK(ad.at("resistance_tolerance") == 0.01);
    CHECK(ad.at("temperature_coefficient") == 5.0);
    CHECK(ad.at("potentiometer_configuration").is_null());
    // TPL0401A-10 states its tolerance as the window 8 / 10 / 12 kohm.
    const json& tpl = r.at("TPL0401A-10");
    CHECK(tpl.at("total_resistance") == 10000.0);
    CHECK(tpl.at("resistance_tolerance") == 0.2);
    CHECK(tpl.at("potentiometer_configuration") == "potentiometer");
    // Another subtype carries none.
    const json adc = rows("w7_3304_modulators.ndjson").at("AD7701");
    CHECK(adc.at("total_resistance").is_null());
    CHECK(adc.at("wiper_positions").is_null());

    const auto built = kelvin::build_analog_shard(fixture("w7_4107_digipots.ndjson"));
    CHECK(rows_by_mpn(kelvin::deserialize_analog_shard(kelvin::serialize_shard(built))) == r);

    // A configuration outside the schema's enum is refused, never dropped.
    std::ifstream in(fixture("w7_4107_digipots.ndjson"));
    std::string line;
    REQUIRE(std::getline(in, line));
    json env = json::parse(line);
    env.at("analog").at("digitalPotentiometer").at("manufacturerInfo").at("datasheetInfo")
        .at("electrical")["configuration"] = "divider";
    CHECK_THROWS_AS(kelvin::extract_analog(env), std::invalid_argument);
}

TEST_CASE("ABT #4107: a resistance outside the original's tolerance is rejected and named",
          "[w7-dac][abt-4107][crossref][analog]") {
    const json r = rows("w7_4107_digipots.ndjson");
    struct Pair { const char *orig, *sub, *o_text, *s_text; };
    for (const Pair& p : {Pair{"AD5270BCPZ20RL7", "AD5270BCPZ100RL7", "20 kohm +/-1 %", "100 kohm"},
                          Pair{"AD5270BCPZ20RL7", "AD5270BRMZ50", "20 kohm +/-1 %", "50 kohm"},
                          Pair{"AD5270BCPZ20RL7", "TPL0401A-10", "20 kohm +/-1 %", "10 kohm"},
                          Pair{"AD7376AR10REEL", "AD7376AN50", "10 kohm +/-30 %", "50 kohm"},
                          Pair{"AD7376AR10REEL", "AD7376AR50", "10 kohm +/-30 %", "50 kohm"},
                          Pair{"AD7376AR10REEL", "MAX5423", "10 kohm +/-30 %", "100 kohm"}}) {
        const json c = one(r, p.orig, p.sub);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "total_resistance") == "fail");
        CHECK(c.at("status") == "no_substitute");
        CHECK(c.at("grade") == "no_substitute");
        CHECK(has_note(c, std::string("the original's is ") + p.o_text + ", the substitute's " +
                              p.s_text));
    }
    // A rejected part still carries what it was graded on.
    const json tpl = one(r, "AD5270BCPZ20RL7", "TPL0401A-10");
    INFO(tpl.dump(1));
    CHECK(verdict_of(tpl, "wiper_positions") == "fail");
    CHECK(has_note(tpl, "fewer wiper positions: 128 against the original's 1024"));
    CHECK(verdict_of(tpl, "resistance_tolerance") == "warn");
    CHECK(has_note(tpl, "+/-20 % against the original's +/-1 %"));
    CHECK(verdict_of(tpl, "temperature_coefficient") == "warn");
    CHECK(has_note(tpl, "22 ppm/K against the original's 5 ppm/K"));
    CHECK(verdict_of(tpl, "potentiometer_configuration") == "unverified");
    CHECK(has_note(tpl, "the substitute's configuration is potentiometer; the original's record "
                        "states none"));
    // The same 10 kohm: AD7376 (+/-30 %, 128 positions) against AD5121 (+/-8 %, 128 positions).
    const json same = one(r, "AD7376AR10REEL", "AD5121BCPZ10RL7");
    INFO(same.dump(1));
    for (const char* n : {"total_resistance", "wiper_positions", "resistance_tolerance",
                          "temperature_coefficient"})
        CHECK(verdict_of(same, n) == "pass");
    CHECK_FALSE(has_note(same, "end-to-end resistance"));
}

// AD7376AR10REEL (10 kohm +/-30 %, 128 positions, 300 ppm/K) against itself with ONE value
// replaced, so that value alone decides.
TEST_CASE("ABT #4107: each digital-potentiometer axis on its own",
          "[w7-dac][abt-4107][crossref][analog]") {
    const json r = rows("w7_4107_digipots.ndjson");
    const json orig = analog_spec(r.at("AD7376AR10REEL"));
    const auto with = [&](const char* key, const json& v) {
        json sub = orig;
        sub["mpn"] = "AD7376AR10REEL with one value replaced";
        sub[key] = v;
        return rank(orig, {sub}).at("candidates").at(0);
    };
    const json base = with("total_resistance", 10000.0);
    INFO(base.dump(1));
    CHECK(base.at("status") == "recommended");
    CHECK(base.at("direction") == "equivalent");
    CHECK(base.at("grade") != "major_review");

    // Inside, on and outside the +/-30 % window.
    const json inside = with("total_resistance", 12500.0);
    CHECK(verdict_of(inside, "total_resistance") == "pass");
    CHECK(has_note(inside, "within the original's tolerance but not the same value"));
    CHECK(inside.at("grade") == base.at("grade"));
    CHECK(verdict_of(with("total_resistance", 13000.0), "total_resistance") == "pass");
    CHECK(verdict_of(with("total_resistance", 7000.0), "total_resistance") == "pass");
    CHECK(with("total_resistance", 13100.0).at("status") == "no_substitute");
    CHECK(with("total_resistance", 6900.0).at("status") == "no_substitute");
    // An original stating no tolerance passes only its own value.
    json untol = orig, near_value = orig;
    untol["resistance_tolerance"] = nullptr;
    near_value["total_resistance"] = 10100.0;
    CHECK(rank(untol, {near_value}).at("candidates").at(0).at("status") == "no_substitute");
    CHECK(verdict_of(rank(untol, {orig}).at("candidates").at(0), "total_resistance") == "pass");
    CHECK(verdict_of(rank(untol, {orig}).at("candidates").at(0), "resistance_tolerance") ==
          "unverified");
    // Stated by one record only: a primary axis.
    const json none = with("total_resistance", nullptr);
    INFO(none.dump(1));
    CHECK(verdict_of(none, "total_resistance") == "unverified");
    CHECK(has_note(none, "the original's end-to-end resistance is 10 kohm; the substitute's record "
                         "states none"));
    CHECK(none.at("status") == "partial");
    CHECK(none.at("grade") == "minor_review");
    CHECK(none.at("direction") == "unknown");

    const json fewer = with("wiper_positions", 64);
    CHECK(verdict_of(fewer, "wiper_positions") == "fail");
    CHECK(fewer.at("status") == "partial");
    CHECK(fewer.at("grade") == "major_review");
    CHECK(fewer.at("direction") == "downgrade");
    const json more = with("wiper_positions", 256);
    CHECK(verdict_of(more, "wiper_positions") == "warn");
    CHECK(has_note(more, "codes must be rescaled"));
    CHECK(more.at("grade") == "minor_review");

    CHECK(verdict_of(with("resistance_tolerance", 0.35), "resistance_tolerance") == "warn");
    CHECK(verdict_of(with("resistance_tolerance", 0.08), "resistance_tolerance") == "pass");
    // The coefficient is compared by magnitude.
    CHECK(verdict_of(with("temperature_coefficient", -500), "temperature_coefficient") == "warn");
    CHECK(verdict_of(with("temperature_coefficient", -300), "temperature_coefficient") == "pass");

    // No record is stated a rheostat (TAS 179d9a8), so the two are filled in with the schema's
    // values.
    json pot = orig, rheo = orig;
    pot["potentiometer_configuration"] = "potentiometer";
    rheo["potentiometer_configuration"] = "rheostat";
    const json cfg = rank(pot, {rheo}).at("candidates").at(0);
    CHECK(verdict_of(cfg, "potentiometer_configuration") == "fail");
    CHECK(cfg.at("grade") == "major_review");
    CHECK(has_note(cfg, "the original is a potentiometer, the substitute a rheostat"));
    CHECK(verdict_of(rank(pot, {pot}).at("candidates").at(0), "potentiometer_configuration") ==
          "pass");
    rheo["potentiometer_configuration"] = "divider";
    CHECK_THROWS_AS(rank(pot, {rheo}), std::invalid_argument);
}

// ---- ABT #4108 ---------------------------------------------------------------------------------
// DAC5681 (1 GS/s, 10.4 ns) took AD5666 (10 us) as drop_in / equivalent, DAC70504 took the current
// steering DAC38RF82 and DAC38RF85 as drop_in and AD5762R as drop_in / upgrade. On the old code no
// row carries the three fields and a DAC's architecture has no verdict: every check below that
// reads a verdict finds "".
TEST_CASE("ABT #4108: a DAC's update rate, settling time and output type are carried",
          "[w7-dac][abt-4108][analog]") {
    const json r = rows("w7_4108_dacs.ndjson");
    CHECK(r.at("DAC5681").at("update_rate") == 1e9);
    CHECK(r.at("DAC5681").at("settling_time") == 1.04e-8);
    CHECK(r.at("DAC5681").at("dac_output_type").is_null());
    CHECK(r.at("AD5666").at("update_rate").is_null());
    CHECK(r.at("AD5666").at("dac_output_type") == "voltageBuffered");
    CHECK(r.at("DAC8811").at("dac_output_type") == "current");
    // The rate is a DAC's own field, never an ADC's sample rate, and the other way round.
    for (const auto& [mpn, row] : r.items()) {
        INFO(mpn);
        CHECK(row.at("sample_rate").is_null());
    }
    const json adc = rows("w7_3304_modulators.ndjson").at("AD7701");
    CHECK(adc.at("sample_rate") == 4000.0);
    CHECK(adc.at("update_rate").is_null());

    const auto built = kelvin::build_analog_shard(fixture("w7_4108_dacs.ndjson"));
    CHECK(rows_by_mpn(kelvin::deserialize_analog_shard(kelvin::serialize_shard(built))) == r);

    // An output type outside the schema's enum is refused, never dropped.
    std::ifstream in(fixture("w7_4108_dacs.ndjson"));
    std::string line;
    REQUIRE(std::getline(in, line));
    json env = json::parse(line);
    env.at("analog").at("dac").at("manufacturerInfo").at("datasheetInfo").at("electrical")
        ["outputType"] = "voltage";
    CHECK_THROWS_AS(kelvin::extract_analog(env), std::invalid_argument);
}

TEST_CASE("ABT #4108: the ticket's pairs are no longer drop_in",
          "[w7-dac][abt-4108][crossref][analog]") {
    const json r = rows("w7_4108_dacs.ndjson");
    const json slow = one(r, "DAC5681", "AD5666");
    INFO(slow.dump(1));
    CHECK(verdict_of(slow, "settling_time") == "fail");
    CHECK(has_note(slow, "longer settling time: 10 us against the original's 10.4 ns"));
    CHECK(verdict_of(slow, "update_rate") == "unverified");
    CHECK(has_note(slow, "the original's update rate is 1 GS/s; the substitute's record states "
                         "none"));
    CHECK(verdict_of(slow, "dac_output_type") == "unverified");
    CHECK(has_note(slow, "the substitute's output is a buffered voltage; the original's record "
                         "states none"));
    CHECK(verdict_of(slow, "architecture") == "warn");
    CHECK(has_note(slow, "the original is currentSteering, the substitute stringDac"));
    CHECK(slow.at("status") == "partial");
    CHECK(slow.at("grade") == "major_review");

    // DAC38RF82 / 85 state no output type, so nothing can reject them: a current output is not
    // read from their architecture.
    for (const char* s : {"DAC38RF82", "DAC38RF85"}) {
        const json rf = one(r, "DAC70504", s);
        INFO(rf.dump(1));
        CHECK(verdict_of(rf, "update_rate") == "pass");
        CHECK(verdict_of(rf, "settling_time") == "unverified");
        CHECK(verdict_of(rf, "dac_output_type") == "unverified");
        CHECK(has_note(rf, "the original's output is a buffered voltage; the substitute's record "
                           "states none"));
        CHECK(verdict_of(rf, "architecture") == "warn");
        CHECK(rf.at("status") == "partial");
        CHECK(rf.at("grade") == "minor_review");
        CHECK(rf.at("direction") != "upgrade");
        CHECK(rf.at("direction") != "equivalent");
    }

    const json bip = one(r, "DAC70504", "AD5762R");
    INFO(bip.dump(1));
    CHECK(verdict_of(bip, "settling_time") == "fail");
    CHECK(has_note(bip, "10 us against the original's 5 us"));
    CHECK(verdict_of(bip, "dac_output_type") == "unverified");
    CHECK(bip.at("grade") == "major_review");
    CHECK(bip.at("direction") != "upgrade");
    CHECK(bip.at("direction") != "equivalent");
}

TEST_CASE("ABT #4108: a current output against a voltage one is rejected, a slower DAC is not",
          "[w7-dac][abt-4108][crossref][analog]") {
    const json r = rows("w7_4108_dacs.ndjson");
    // DAC8551 (buffered voltage) against DAC8811 (multiplying, current), both ways, 16 bits both.
    for (const auto& [o, s] : {std::pair{"DAC8551", "DAC8811"}, std::pair{"DAC8811", "DAC8551"}}) {
        const json c = one(r, o, s);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "dac_output_type") == "fail");
        CHECK(c.at("status") == "no_substitute");
        CHECK(has_note(c, "output type differs"));
        CHECK(has_note(c, "a current output"));
        // What it was graded on is still there.
        CHECK(verdict_of(c, "update_rate") != "");
        CHECK(verdict_of(c, "architecture") == "warn");
    }
    // TLV5606 (102 kS/s, 3 us) -> TLC5615 (75 kS/s, 12.5 us), both buffered string DACs.
    const json slow = one(r, "TLV5606", "TLC5615");
    INFO(slow.dump(1));
    CHECK(verdict_of(slow, "update_rate") == "fail");
    CHECK(has_note(slow, "lower update rate: 75 kS/s against the original's 102 kS/s"));
    CHECK(verdict_of(slow, "settling_time") == "fail");
    CHECK(verdict_of(slow, "dac_output_type") == "pass");
    CHECK(verdict_of(slow, "architecture") == "pass");
    CHECK(slow.at("status") != "no_substitute");
    CHECK(slow.at("grade") != "drop_in");
    CHECK(slow.at("grade") != "minor_review");
    const json fast = one(r, "TLC5615", "TLV5606");
    CHECK(verdict_of(fast, "update_rate") == "pass");
    CHECK(verdict_of(fast, "settling_time") == "pass");
}

// DAC8551 (200 kS/s, 10 us, buffered voltage, string) against itself with ONE value replaced.
TEST_CASE("ABT #4108: each DAC axis on its own", "[w7-dac][abt-4108][crossref][analog]") {
    const json r = rows("w7_4108_dacs.ndjson");
    const json orig = analog_spec(r.at("DAC8551"));
    const auto with = [&](const char* key, const json& v) {
        json sub = orig;
        sub["mpn"] = "DAC8551 with one value replaced";
        sub[key] = v;
        return rank(orig, {sub}).at("candidates").at(0);
    };
    const json base = with("update_rate", 200e3);
    INFO(base.dump(1));
    // 'partial', not 'recommended': three G4 order codes name no package (ABT #3642).
    CHECK(base.at("status") == "partial");
    CHECK(base.at("direction") == "equivalent");
    CHECK(base.at("grade") != "major_review");

    for (const json& c : {with("update_rate", 199e3), with("settling_time", 11e-6)}) {
        CHECK(c.at("status") == "partial");
        CHECK(c.at("grade") == "major_review");
        CHECK(c.at("direction") == "downgrade");
    }
    for (const char* key : {"update_rate", "settling_time", "dac_output_type"}) {
        const json c = with(key, nullptr);
        INFO(c.dump(1));
        CHECK(verdict_of(c, key) == "unverified");
        CHECK(c.at("status") == "partial");
        CHECK(c.at("grade") == "minor_review");
        CHECK(c.at("direction") == "unknown");
    }
    // Two voltage outputs, one buffered and one not: a note, not a rejection.
    const json unbuffered = with("dac_output_type", "voltageUnbuffered");
    CHECK(verdict_of(unbuffered, "dac_output_type") == "warn");
    CHECK(has_note(unbuffered, "a buffered voltage output, the substitute an unbuffered voltage"));
    CHECK(unbuffered.at("grade") == "minor_review");
    const json arch = with("architecture", "r2r");
    CHECK(verdict_of(arch, "architecture") == "warn");
    CHECK(arch.at("status") == "partial");
    CHECK(arch.at("grade") == "minor_review");
    CHECK_THROWS_AS(with("dac_output_type", "voltage"), std::invalid_argument);
}
