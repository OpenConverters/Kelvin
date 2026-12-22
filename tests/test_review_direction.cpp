// Kelvin code review of 2026-12-22, tickets #3934 and #3935: retracted source fields and a
// missing primary value; the upgrade / downgrade direction against the verdict rows.
// The specs are the shape web/src/crossref.js builds. Rules of the ranker, not of one record.
#include <algorithm>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "CrossRef.hpp"
#include "CrossRefParams.hpp"

using nlohmann::json;

namespace {
kelvin::crossref::Options no_footprint() {
    kelvin::crossref::Options opt;
    opt.check_footprint = false;
    return opt;
}
json rank_one(const char* cat, const json& orig, const json& sub,
              const kelvin::crossref::Options& opt = no_footprint()) {
    const json r = kelvin::crossref::cross_reference(cat, orig, json::array({sub}), opt);
    REQUIRE(r.at("candidates").size() == 1);
    return r.at("candidates")[0];
}
std::string verdict_of(const json& c, const std::string& name) {
    for (const auto& p : c.at("params"))
        if (p.at("name") == name) return p.at("verdict").get<std::string>();
    return "";
}
size_t rows_named(const json& c, const std::string& name) {
    size_t n = 0;
    for (const auto& p : c.at("params"))
        if (p.at("name") == name) ++n;
    return n;
}
bool has_note(const json& c, const std::string& text) {
    if (!c.contains("notes")) return false;
    for (const auto& n : c.at("notes"))
        if (n.get<std::string>().find(text) != std::string::npos) return true;
    return false;
}
json as_sub(json s, const char* mpn) {
    s["mpn"] = mpn;
    s["lifecycle_status"] = "production";
    return s;
}
json with(json s, const json& changes) {
    s.update(changes);
    return s;
}
json resistor() {
    return {{"mpn", "O"},           {"value_si", 1000.0},  {"power_rating", 0.25},
            {"tolerance_pct", 1.0}, {"tcr", 1e-4},         {"max_voltage_V", 100.0},
            {"temp_min_C", -55.0},  {"temp_max_C", 155.0}, {"max_overload_voltage_V", 200.0},
            {"technology", "thickFilm"}};
}
}  // namespace

// ── #3934 ────────────────────────────────────────────────────────────────────

// Every compared parameter names the record fields it is read from, or is listed here with the
// reason it has none. A new table row without either fails this test: a retraction would
// silently not apply to it (no resistor row was mapped).
TEST_CASE("ABT #3934: every compared parameter names its source fields or is exempt",
          "[review-3934][crossref]") {
    const std::set<std::pair<std::string, std::string>> exempt = {
        // The envelope key the record is filed under, not a datasheet field.
        {"analog", "subtype"},
        {"timeBase", "subtype"},
    };
    size_t checked = 0;
    for (const char* cat : {"resistor", "capacitor", "magnetic", "chipBead", "mosfet", "diode",
                            "igbt", "bjt", "connector", "analog", "timeBase", "varistor"}) {
        const auto& specs = kelvin::crossref::params_for(cat);
        REQUIRE_FALSE(specs.empty());
        std::vector<std::string> names;
        for (const auto& s : specs) names.push_back(s.key);
        for (const auto& r : kelvin::crossref::critical_ratings(cat)) names.push_back(r.key);
        for (const std::string& name : names) {
            INFO(cat << " " << name);
            const auto fields =
                kelvin::crossref::comparison_source_fields(cat, name, json::object());
            CHECK(fields.empty() == (exempt.count({cat, name}) > 0));
            // retracted_only_fields cuts a path to two segments: a longer one never matches.
            for (const std::string& f : fields)
                CHECK(std::count(f.begin(), f.end(), '.') <= 1);
            ++checked;
        }
    }
    CHECK(checked > 100);
    // bias_r1 / bias_r2 are BJT identity rows outside the table; same two-segment limit.
    for (const char* name : {"bias_r1", "bias_r2"})
        CHECK(kelvin::crossref::comparison_source_fields("bjt", name, json::object()) ==
              std::vector<std::string>{"electrical.biasResistors"});
}

TEST_CASE("ABT #3934: a resistor rating resting on a retracted source is unverified",
          "[review-3934][crossref][resistor]") {
    const json o = resistor();
    // Premise: with nothing retracted the copy passes on every row.
    const json clean = rank_one("resistor", o, as_sub(o, "S"));
    INFO(clean.dump(1));
    REQUIRE(clean.at("grade") == "drop_in");
    REQUIRE(clean.at("direction") == "equivalent");

    struct Case { const char* row; const char* field; };
    for (const Case& k : {Case{"power_rating", "electrical.powerRating"},
                          Case{"tolerance_pct", "electrical.tolerance"},
                          Case{"tcr", "electrical.temperatureCoefficient"},
                          Case{"max_voltage_V", "electrical.maxVoltage"},
                          Case{"max_overload_voltage_V", "electrical.maxOverloadVoltage"},
                          Case{"temp_min_C", "thermal.operatingTemperature"},
                          Case{"temp_max_C", "thermal.operatingTemperature"}}) {
        REQUIRE(verdict_of(clean, k.row) == "pass");
        json s = as_sub(o, "S");
        s["retracted_fields"] = json::array({k.field});
        const json c = rank_one("resistor", o, s);
        INFO(k.row << " " << c.dump(1));
        CHECK(verdict_of(c, k.row) == "unverified");
        CHECK(c.at("direction") == "unknown");
        CHECK(has_note(c, "rest only on a source its record has retracted"));
    }
    // An unrelated field touches none of them.
    json s = as_sub(o, "S");
    s["retracted_fields"] = json::array({"electrical.numberOfElements"});
    CHECK(rank_one("resistor", o, s).at("direction") == "equivalent");
}

TEST_CASE("ABT #3934: a maximum temperature read off a retracted derating curve is unverified",
          "[review-3934][crossref][resistor]") {
    json o = resistor();
    json s = as_sub(o, "S");
    s.erase("temp_max_C");
    s["power_rating_temperature"] = 70.0;
    s["derating_temperature"] = {70.0, 155.0};
    s["derating_amplitude"] = {1.0, 0.0};
    REQUIRE(verdict_of(rank_one("resistor", o, s), "temp_max_C") == "pass");
    s["retracted_fields"] = json::array({"factors.powerDerating"});
    CHECK(verdict_of(rank_one("resistor", o, s), "temp_max_C") == "unverified");
}

TEST_CASE("ABT #3934: capacitor rows that were unmapped follow a retraction",
          "[review-3934][crossref][capacitor]") {
    const json o = {{"mpn", "O"}, {"value_si", 1e-7}, {"voltage", 50.0},
                    {"technology", "ceramic-class-2"}, {"dielectric_code", "X7R"},
                    {"temp_min_C", -55.0}, {"temp_max_C", 125.0}};
    json s = as_sub(o, "S");
    REQUIRE(verdict_of(rank_one("capacitor", o, s), "temp_min_C") == "pass");
    s["retracted_fields"] = json::array({"thermal.operatingTemperature"});
    const json c = rank_one("capacitor", o, s);
    CHECK(verdict_of(c, "temp_min_C") == "unverified");
    CHECK(verdict_of(c, "temp_max_C") == "unverified");
}

TEST_CASE("ABT #3934: a substitute stating no primary value is missing required data",
          "[review-3934][crossref]") {
    const json cap = {{"mpn", "O"}, {"value_si", 1e-7}, {"voltage", 50.0},
                      {"technology", "ceramic-class-2"}};
    const json ind = {{"mpn", "O"}, {"value_si", 1e-5}, {"saturation_current", 5.0},
                      {"dcr", 0.05}, {"rated_current", 4.0}};
    struct Case { const char* cat; json orig; const char* what; };
    for (const Case& k : {Case{"capacitor", cap, "capacitance"},
                          Case{"resistor", resistor(), "resistance"},
                          Case{"magnetic", ind, "inductance"}}) {
        const json none = with(as_sub(k.orig, "NOVAL"), {{"value_si", nullptr}});
        const json near = with(as_sub(k.orig, "NEAR"),
                               {{"value_si", k.orig.at("value_si").get<double>() * 1.04}});
        const json r = kelvin::crossref::cross_reference(k.cat, k.orig, json::array({none, near}),
                                                         no_footprint());
        INFO(k.cat << " " << r.dump(1));
        const json& cands = r.at("candidates");
        REQUIRE(cands.size() == 2);
        const json& c = cands[0].at("mpn") == "NOVAL" ? cands[0] : cands[1];
        CHECK(verdict_of(c, "value") == "unverified");
        CHECK(c.at("status") == "partial");
        CHECK(c.at("grade") == "major_review");
        CHECK(has_note(c, std::string("substitute's record carries no ") + k.what));
        const json& other = cands[0].at("mpn") == "NOVAL" ? cands[1] : cands[0];
        CHECK(c.at("penalty").get<double>() > other.at("penalty").get<double>());
    }
    // Stated by neither record: the original asks for nothing, so nothing is missing.
    json blank = resistor();
    blank["value_si"] = nullptr;
    const json self = rank_one("resistor", blank, as_sub(blank, "S"));
    CHECK(self.at("grade") != "major_review");
    CHECK_FALSE(has_note(self, "carries no resistance"));
}

// ── #3935 ────────────────────────────────────────────────────────────────────

TEST_CASE("ABT #3935: isolation voltages tested for different durations set no direction",
          "[review-3935][crossref][analog]") {
    const json o = {{"mpn", "O"}, {"subtype", "digitalIsolator"}, {"channels", 4.0},
                    {"forward_channels", 4.0}, {"reverse_channels", 0.0},
                    {"supply_min_V", 3.0}, {"supply_max_V", 5.5}, {"temp_min_C", -40.0},
                    {"temp_max_C", 125.0}, {"isolation_voltage_V", 3000.0},
                    {"isolation_duration_s", 60.0}};
    // Premise: at one duration the two voltages do decide.
    CHECK(rank_one("analog", o, with(as_sub(o, "S"), {{"isolation_voltage_V", 3600.0}}))
              .at("direction") == "upgrade");
    for (double v : {3600.0, 2500.0}) {
        const json c = rank_one("analog", o, with(as_sub(o, "S"), {{"isolation_voltage_V", v},
                                                                   {"isolation_duration_s", 1.0}}));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "isolation_voltage_V") == "unverified");
        CHECK(c.at("direction") == "equivalent");
        CHECK(c.at("status") == "partial");
        CHECK(c.at("grade") == "minor_review");
    }
    // One duration unstated: compared as stated, noted, no cap.
    const json one = rank_one("analog", o, with(as_sub(o, "S"), {{"isolation_duration_s", nullptr}}));
    INFO(one.dump(1));
    CHECK(verdict_of(one, "isolation_voltage_V") == "pass");
    CHECK(has_note(one, "record states no test duration"));
    CHECK(one.at("status") == "recommended");
}

TEST_CASE("ABT #3935: a power-limited working voltage gives no direction and no penalty",
          "[review-3935][crossref][resistor]") {
    // 12.4 ohm, 0.25 W: both limited to 1.76 V by the power, whatever the stated maximum.
    const json o = with(resistor(), {{"value_si", 12.4}, {"max_voltage_V", 200.0}});
    const double level = rank_one("resistor", o, as_sub(o, "S")).at("penalty").get<double>();
    for (double v : {150.0, 400.0}) {
        const json c = rank_one("resistor", o, with(as_sub(o, "S"), {{"max_voltage_V", v}}));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "max_voltage_V") == "pass");
        CHECK(c.at("direction") == "equivalent");
        CHECK(c.at("penalty").get<double>() == level);
    }
}

TEST_CASE("ABT #3935: a breakdown grade ruled the same is no regression; a tighter one is a gain",
          "[review-3935][crossref][diode]") {
    const json o = {{"mpn", "O"}, {"technology", "tvs"}, {"vrrm", 40.0},
                    {"vz_tolerance_pct", 4.7}};
    const json same = rank_one("diode", o, with(as_sub(o, "S"), {{"vz_tolerance_pct", 5.0}}));
    INFO(same.dump(1));
    CHECK(verdict_of(same, "vz_tolerance_pct") == "pass");
    CHECK(same.at("direction") != "downgrade");
    CHECK(same.at("direction") != "mixed");
    // Outside the slack a tighter grade is still a gain: beside a lower Tj max the pair is
    // 'mixed', where a grade ruled the same leaves the regression alone.
    const json hot = with(o, {{"tj_max", 175.0}});
    const json cooler = with(as_sub(o, "S"), {{"tj_max", 125.0}});
    const json tight = rank_one("diode", hot, with(cooler, {{"vz_tolerance_pct", 2.0}}));
    INFO(tight.dump(1));
    CHECK(tight.at("direction") == "mixed");
    CHECK(rank_one("diode", hot, with(cooler, {{"vz_tolerance_pct", 5.0}})).at("direction") ==
          "downgrade");
}

TEST_CASE("ABT #3935: an established WARN or FAIL never stands beside 'upgrade'",
          "[review-3935][crossref]") {
    // Resistor technology: more power, a different construction class.
    const json r = resistor();
    const json tech = rank_one("resistor", r, with(as_sub(r, "S"), {{"power_rating", 0.5},
                                                                    {"technology", "thinFilm"}}));
    INFO(tech.dump(1));
    REQUIRE(verdict_of(tech, "technology") == "warn");
    CHECK(tech.at("direction") == "mixed");
    const json level = rank_one("resistor", r, with(as_sub(r, "S"), {{"technology", "thinFilm"}}));
    CHECK(level.at("direction") == "downgrade");

    // Lifecycle is availability, not performance: exempt.
    json nrnd = with(as_sub(r, "S"), {{"power_rating", 0.5}});
    nrnd["lifecycle_status"] = "nrnd";
    const json life = rank_one("resistor", r, nrnd);
    REQUIRE(verdict_of(life, "lifecycle") == "warn");
    CHECK(life.at("direction") == "upgrade");
}

TEST_CASE("ABT #3935: Rds(on) quoted at a higher gate drive is not a gain",
          "[review-3935][crossref][mosfet]") {
    const json o = {{"mpn", "O"}, {"vds", 60.0}, {"id", 10.0}, {"rds_on", 0.010},
                    {"rds_on_vgs", 4.5}, {"vgs_max", 20.0}};
    const json better = with(as_sub(o, "S"), {{"rds_on", 0.005}, {"rds_on_vgs", 10.0}});
    const json c = rank_one("mosfet", o, better);
    INFO(c.dump(1));
    CHECK(verdict_of(c, "rds_on") == "pass");
    CHECK(verdict_of(c, "rds_on_basis") == "warn");
    CHECK(c.at("direction") == "downgrade");  // was 'upgrade': the only lead was the Rds(on)
    // At the same drive it is one.
    CHECK(rank_one("mosfet", o, with(as_sub(o, "S"), {{"rds_on", 0.005}})).at("direction") ==
          "upgrade");

    // The original states no test Vgs: unverified and noted, once, as the mirror already was.
    const json m = rank_one("mosfet", with(o, {{"rds_on_vgs", nullptr}}),
                            with(as_sub(o, "S"), {{"rds_on_vgs", 10.0}}));
    INFO(m.dump(1));
    CHECK(rows_named(m, "rds_on_basis") == 1);
    CHECK(verdict_of(m, "rds_on_basis") == "unverified");
    CHECK(has_note(m, "the original's record does not state the Vgs its Rds(on)"));
}

TEST_CASE("ABT #3935: a DC-bias capacitance on one record only is noted",
          "[review-3935][crossref][capacitor]") {
    const json o = {{"mpn", "O"}, {"value_si", 1e-6}, {"voltage", 50.0},
                    {"technology", "ceramic-class-2"},
                    {"capacitance_saturation_mlcc", 2e-7}, {"vth_mlcc", 10.0}};
    auto opt = no_footprint();
    opt.operating_voltage = 25.0;
    const json both = rank_one("capacitor", o, as_sub(o, "S"), opt);
    REQUIRE(verdict_of(both, "c_bias") == "pass");
    CHECK_FALSE(has_note(both, "DC bias not compared"));
    const json c = rank_one("capacitor", o,
                            with(as_sub(o, "S"), {{"capacitance_saturation_mlcc", nullptr},
                                                  {"vth_mlcc", nullptr}}), opt);
    INFO(c.dump(1));
    CHECK(verdict_of(c, "c_bias") == "unverified");
    CHECK(has_note(c, "DC bias not compared: the substitute's record carries no bias data"));
}
