// Analog cross-reference rules of the r50/r51 fix wave. Real records, copied verbatim from the
// public data (TAS 179d9a8) into tests/fixtures/w7_*.ndjson, extracted into a shard, browsed (the
// row the web receives), projected with the table of what web/src/crossref.js sends
// (crossref_spec_table.json, kept in step by the fuzz suite) and ranked.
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

// ---- ABT #4065 ---------------------------------------------------------------------------------
// AD7273 (10 bit, 0.5 LSB) took MAX11117 (10 bit, 1 LSB) as recommended / upgrade with no word. On
// the old code no row carries integral_nonlinearity, so every verdict below reads "".
TEST_CASE("ABT #4065: a converter's INL is carried in LSB, unstated stays null",
          "[w7][abt-4065][analog]") {
    const json r = rows("w7_4065_adc_inl.ndjson");
    CHECK(r.at("AD7273").at("integral_nonlinearity") == 0.5);
    CHECK(r.at("MAX11117").at("integral_nonlinearity") == 1.0);
    CHECK(r.at("TLV5606").at("integral_nonlinearity") == 1.5);
    CHECK(r.at("ADC3581").at("integral_nonlinearity").is_null());

    const json back = rows_by_mpn(kelvin::deserialize_analog_shard(
        kelvin::serialize_shard(kelvin::build_analog_shard(fixture("w7_4065_adc_inl.ndjson")))));
    CHECK(back == r);
}

TEST_CASE("ABT #4065: a higher INL warns and is named, for an ADC and a DAC",
          "[w7][abt-4065][crossref][analog]") {
    const json r = rows("w7_4065_adc_inl.ndjson");
    const json adc = one(r, "AD7273", "MAX11117");
    INFO(adc.dump(1));
    CHECK(verdict_of(adc, "integral_nonlinearity") == "warn");
    CHECK(has_note(adc, "1 LSB at 10 bits"));
    CHECK(has_note(adc, "0.5 LSB at 10 bits"));
    CHECK(adc.at("status") == "partial");
    CHECK(adc.at("direction") != "upgrade");
    CHECK(adc.at("direction") != "equivalent");
    const json dac = one(r, "TLC5615", "TLV5606");
    INFO(dac.dump(1));
    CHECK(verdict_of(dac, "integral_nonlinearity") == "warn");
}

TEST_CASE("ABT #4065: INL is compared as a fraction of full scale, not as the bare LSB figure",
          "[w7][abt-4065][crossref][analog]") {
    const json r = rows("w7_4065_adc_inl.ndjson");
    // 1 LSB at 12 bits (244 ppm) is straighter than 0.5 LSB at 10 bits (488 ppm).
    const json c = one(r, "AD7273", "AD7274");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "integral_nonlinearity") == "pass");
    CHECK_FALSE(has_note(c, "INL"));
    CHECK(verdict_of(one(r, "AD7274", "AD7273"), "integral_nonlinearity") == "warn");
}

TEST_CASE("ABT #4065: an INL one record states is unverified with a note, no figure is assumed",
          "[w7][abt-4065][crossref][analog]") {
    const json r = rows("w7_4065_adc_inl.ndjson");
    const json c = one(r, "AD7273", "ADC3581");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "integral_nonlinearity") == "unverified");
    CHECK(has_note(c, "the original's integral nonlinearity (INL) is 0.5 LSB"));
    // The same record without its resolution: an LSB of unknown size is not comparable.
    json bare = analog_spec(r.at("MAX11117"));
    bare["resolution"] = nullptr;
    const json x = rank(analog_spec(r.at("AD7273")), {bare}).at("candidates").at(0);
    CHECK(verdict_of(x, "integral_nonlinearity") == "unverified");
    CHECK(has_note(x, "not both records state the resolution"));
    // Neither states it: no row.
    CHECK(verdict_of(one(r, "ADC3581", "ADC3581"), "integral_nonlinearity") == "");
}

// ---- ABT #4067 ---------------------------------------------------------------------------------
// The rows were UNVERIFIED on the old code too, with no note: the has_note checks fail there.
TEST_CASE("ABT #4067: a sample rate or CMRR one record states is unverified with a note",
          "[w7][abt-4067][crossref][analog]") {
    const json r = rows("w7_4067_one_sided.ndjson");
    const json fs = one(r, "ADC3581", "ADE9153B");
    INFO(fs.dump(1));
    CHECK(verdict_of(fs, "sample_rate") == "unverified");
    CHECK(has_note(fs, "the original's sample rate is 10 MS/s; the substitute's record states "
                       "none"));
    const json fs_back = one(r, "ADE9153B", "ADC3581");
    CHECK(has_note(fs_back, "the substitute's sample rate is 10 MS/s; the original's record "
                            "states none"));
    // A difference amplifier (the note, not a cap).
    const json cmrr = one(r, "INA106", "LT6376");
    INFO(cmrr.dump(1));
    CHECK(verdict_of(cmrr, "cmrr_db") == "unverified");
    CHECK(has_note(cmrr, "the original's common-mode rejection ratio (CMRR) is 86 dB; the "
                         "substitute's record states none"));
    // Stated by both: no such note.
    const json self = one(r, "INA106", "INA106");
    CHECK(verdict_of(self, "cmrr_db") == "pass");
    CHECK_FALSE(has_note(self, "CMRR"));
}

// ---- ABT #3145 / #3304 -------------------------------------------------------------------------
// On the old code no row carries digital_interface: every verdict below reads "".
TEST_CASE("ABT #3145: the stated digital interfaces are carried, unstated stays null",
          "[w7][abt-3145][analog]") {
    const json r = rows("w7_3145_interfaces.ndjson");
    CHECK(r.at("LM12H458").at("digital_interface") == json::array({"parallel"}));
    CHECK(r.at("ADC810-Q1").at("digital_interface") == json::array({"I2C"}));
    CHECK(r.at("AD5121BCPZ10RL7").at("digital_interface") == json::array({"SPI", "I2C"}));
    CHECK(r.at("TLA2528").at("digital_interface").is_null());

    const auto built = kelvin::build_analog_shard(fixture("w7_3145_interfaces.ndjson"));
    const json back =
        rows_by_mpn(kelvin::deserialize_analog_shard(kelvin::serialize_shard(built)));
    CHECK(back == r);

    // A string outside the schema's enum is refused, never dropped.
    std::ifstream in(fixture("w7_3145_interfaces.ndjson"));
    std::string line;
    REQUIRE(std::getline(in, line));
    json env = json::parse(line);
    env.at("analog").begin()->at("manufacturerInfo").at("datasheetInfo").at("electrical")
        ["digitalInterface"] = json::array({"serial"});
    CHECK_THROWS_AS(kelvin::extract_analog(env), std::invalid_argument);
}

TEST_CASE("ABT #3145: no common digital interface fails and is at best major_review",
          "[w7][abt-3145][crossref][analog]") {
    const json r = rows("w7_3145_interfaces.ndjson");
    // Same 8 channels, 12 bits, SAR: parallel against I2C, and I2C against SPI.
    for (const auto& [o, s] : {std::pair{"LM12H458", "ADC810-Q1"}, std::pair{"ADC810-Q1", "AD7949"}}) {
        const json c = one(r, o, s);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "digital_interface") == "fail");
        CHECK(has_note(c, "digital interface differs"));
        CHECK(c.at("status") != "recommended");
        CHECK(c.at("grade") != "drop_in");
        CHECK(c.at("grade") != "minor_review");
        CHECK(c.at("direction") != "upgrade");
        CHECK(c.at("direction") != "equivalent");
    }
    // The interface alone sets the cap: the same part, its interface replaced.
    const json orig = analog_spec(r.at("AD7949"));
    json other = orig;
    other["mpn"] = "AD7949 with a parallel bus";
    other["digital_interface"] = json::array({"parallel"});
    CHECK(rank(orig, {orig}).at("candidates").at(0).at("grade") != "major_review");
    CHECK(rank(orig, {other}).at("candidates").at(0).at("grade") == "major_review");
}

TEST_CASE("ABT #3145: a shared interface passes, a partly shared or one-sided one is unverified",
          "[w7][abt-3145][crossref][analog]") {
    const json r = rows("w7_3145_interfaces.ndjson");
    const json same = one(r, "AD7949", "AD7699");  // SPI on both
    INFO(same.dump(1));
    CHECK(verdict_of(same, "digital_interface") == "pass");
    CHECK_FALSE(has_note(same, "digital interface"));

    const json one_side = one(r, "ADC810-Q1", "TLA2528");  // I2C, none stated
    INFO(one_side.dump(1));
    CHECK(verdict_of(one_side, "digital_interface") == "unverified");
    CHECK(has_note(one_side, "digital interface stated by one record only: the original's is I2C"));
    CHECK(verdict_of(one(r, "TLA2528", "TLA2528"), "digital_interface") == "");

    // SPI and I2C (AD5121) against the same part offering SPI only, and the other way round.
    const json both = analog_spec(r.at("AD5121BCPZ10RL7"));
    json spi = both;
    spi["digital_interface"] = json::array({"SPI"});
    const json lost = rank(both, {spi}).at("candidates").at(0);
    CHECK(verdict_of(lost, "digital_interface") == "unverified");
    CHECK(has_note(lost, "uses the original's I2C"));
    CHECK(verdict_of(rank(spi, {both}).at("candidates").at(0), "digital_interface") == "pass");
}

// ABT #3304: LTC2451 (16 bit, delta-sigma) was offered ADS1203, a bare modulator. No record states
// a bitstream interface yet (TAS #3304), so the two records' interfaces are filled in here with
// the schema's own values; everything else is the records'.
TEST_CASE("ABT #3304: a modulator's bitstream is a different class from a host interface",
          "[w7][abt-3304][crossref][analog]") {
    const json r = rows("w7_3145_interfaces.ndjson");
    json host = analog_spec(r.at("LTC2451")), modulator = analog_spec(r.at("ADS1203"));
    host["digital_interface"] = json::array({"I2C"});
    for (const char* stream : {"bitstreamCmos", "bitstreamLvds", "manchester"}) {
        modulator["digital_interface"] = json::array({stream});
        const json c = rank(host, {modulator}).at("candidates").at(0);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "digital_interface") == "fail");
        CHECK(has_note(c, "a different class of part"));
        CHECK(c.at("grade") != "drop_in");
        CHECK(c.at("grade") != "minor_review");
        // The other way round, and against a record that states no interface.
        CHECK(has_note(rank(modulator, {host}).at("candidates").at(0), "a different class of part"));
        const json bare = rank(analog_spec(r.at("LTC2451")), {modulator}).at("candidates").at(0);
        CHECK(verdict_of(bare, "digital_interface") == "unverified");
        CHECK(has_note(bare, "decimation filter"));
    }
    // A value outside the enum is an error, not a mismatch.
    modulator["digital_interface"] = json::array({"bitstream"});
    CHECK_THROWS_AS(rank(host, {modulator}), std::invalid_argument);
}

// ---- ABT #2874 ---------------------------------------------------------------------------------
// LM293-N (2-36 V, 700 ns). HMC974 (88 ps) and ADCMP563 (700 ps) state no supply; ST's LM293PT and
// LM393WDT state the same 2-36 V. The old order is ADCMP563, HMC974, LM293PT, LM393WDT, all
// minor_review (v33 binary, 2026-12-25).
TEST_CASE("ABT #2874: within a grade, an analog part whose primary ratings pass ranks above one "
          "whose primary ratings are unknown",
          "[w7][abt-2874][crossref][analog]") {
    const json r = rows("w7_2874_comparators.ndjson");
    const json x = xref(r, "LM293-N", {"ADCMP563", "HMC974", "LM293PT", "LM393WDT"});
    INFO(x.dump(1));
    std::vector<std::string> order;
    for (const auto& c : x.at("candidates")) {
        CHECK(c.at("grade") == "minor_review");
        order.push_back(c.at("mpn"));
    }
    CHECK(order == std::vector<std::string>{"LM293PT", "LM393WDT", "ADCMP563", "HMC974"});
}

TEST_CASE("ABT #2874: a comparator 10x or more faster is noted and not counted as better",
          "[w7][abt-2874][crossref][analog]") {
    const json r = rows("w7_2874_comparators.ndjson");
    const json hmc = one(r, "LM293-N", "HMC974");
    INFO(hmc.dump(1));
    CHECK(verdict_of(hmc, "propagation_delay") == "pass");
    CHECK(has_note(hmc, "a different speed class, not counted as better"));
    // The same record with only its delay replaced: 700 ns against 70 ns (exactly 10x) and 140 ns.
    const json orig = analog_spec(r.at("LM293-N"));
    json fast = orig, faster = orig;
    fast["propagation_delay"] = 140e-9;
    faster["propagation_delay"] = 70e-9;
    const json in_class = rank(orig, {fast}).at("candidates").at(0);
    CHECK(in_class.at("direction") == "upgrade");
    CHECK_FALSE(has_note(in_class, "speed class"));
    const json other_class = rank(orig, {faster}).at("candidates").at(0);
    CHECK(other_class.at("direction") == "equivalent");
    CHECK(has_note(other_class, "a different speed class"));
    // The slower way round is the table's own FAIL, untouched.
    CHECK(verdict_of(rank(faster, {orig}).at("candidates").at(0), "propagation_delay") == "fail");
}

// ---- ABT #3652, the isolation-barrier item -----------------------------------------------------
// On the old code none of the three is on the row: every verdict below reads "".
TEST_CASE("ABT #3652: an isolator's surge voltage, creepage and clearance are carried",
          "[w7][abt-3652][analog]") {
    const json r = rows("w7_3652_isolators.ndjson");
    CHECK(r.at("ADUM6424A").at("surge_isolation_voltage") == 8000.0);
    CHECK(r.at("ADUM6424A").at("creepage") == 0.0083);
    CHECK(r.at("ADUM6424A").at("clearance").is_null());
    CHECK(r.at("ISOW7844DWE").at("surge_isolation_voltage") == 6250.0);
    CHECK(r.at("ISOW7844DWE").at("creepage") == 0.008);
    CHECK(r.at("ISOW7844DWE").at("clearance") == 0.008);
    const auto built = kelvin::build_analog_shard(fixture("w7_3652_isolators.ndjson"));
    CHECK(rows_by_mpn(kelvin::deserialize_analog_shard(kelvin::serialize_shard(built))) == r);
}

TEST_CASE("ABT #3652: a lower surge voltage or creepage warns, a one-sided figure is noted",
          "[w7][abt-3652][crossref][analog]") {
    const json r = rows("w7_3652_isolators.ndjson");
    const json c = one(r, "ADUM6424A", "ISOW7844DWE");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "surge_isolation_voltage") == "warn");
    CHECK(has_note(c, "lower surge isolation voltage: 6250 V against the original's 8000 V"));
    CHECK(verdict_of(c, "creepage_m") == "warn");
    CHECK(has_note(c, "lower creepage distance: 8 mm against the original's 8.3 mm"));
    CHECK(verdict_of(c, "clearance_m") == "unverified");
    CHECK(has_note(c, "the substitute's clearance distance is 8 mm; the original's record states "
                      "none"));
    CHECK(c.at("status") == "partial");
    CHECK(c.at("direction") != "upgrade");
    CHECK(c.at("direction") != "equivalent");
    // The other way round both are met.
    const json back = one(r, "ISOW7844DWE", "ADUM6424A");
    CHECK(verdict_of(back, "surge_isolation_voltage") == "pass");
    CHECK(verdict_of(back, "creepage_m") == "pass");
    CHECK(verdict_of(back, "clearance_m") == "unverified");
}
