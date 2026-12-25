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
