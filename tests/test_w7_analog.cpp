// Analog cross-reference rules of the r50/r51 fix wave. Real records, copied verbatim from the
// public data (TAS 179d9a8) into tests/fixtures/w7_*.ndjson, extracted into a shard, browsed (the
// row the web receives), projected with the table of what web/src/crossref.js sends
// (crossref_spec_table.json, kept in step by the fuzz suite) and ranked.
#include <fstream>
#include <initializer_list>
#include <stdexcept>
#include <string>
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
