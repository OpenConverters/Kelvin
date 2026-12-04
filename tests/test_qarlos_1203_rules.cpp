// Owner rules of 2026-12-03 (Alf) on Qarlos tickets ABT #2790, #2862, #2820, #2803. Every case
// runs on real catalogue records, copied verbatim from the live data (refresh-1203) into
// tests/fixtures/qarlos_28xx_*.ndjson / qarlos_2790_*.ndjson, indexed by the real shard
// builder, read back through browse_rows (the row the web receives), turned into the ranker
// spec the way web/src/crossref.js builds it, and ranked.
#include <string>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "Index.hpp"

using nlohmann::json;

namespace {
std::string fixture(const char* f) { return std::string(KELVIN_TEST_DIR) + "/fixtures/" + f; }

json nz(const json& v) { return v.is_number() && v.get<double>() > 0 ? v : json(nullptr); }
json num_at(const json& r, const char* k) { return r.contains(k) ? nz(r[k]) : json(nullptr); }
json raw(const json& r, const char* k) {
    return r.contains(k) && !r[k].is_null() ? r[k] : json(nullptr);
}
json str_or_null(const json& r, const char* k) {
    const std::string v = r.contains(k) && r[k].is_string() ? r[k].get<std::string>() : "";
    return v.empty() ? json(nullptr) : json(v);
}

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

// web/src/crossref.js XREF resistor spec().
json resistor_spec(const json& r) {
    json s = base(r);
    s["value_si"] = num_at(r, "resistance");
    s["power_rating"] = num_at(r, "power_rating");
    s["tolerance_pct"] = r.contains("tolerance") && r["tolerance"].is_number() &&
                                 r["tolerance"].get<double>() > 0
                             ? json(r["tolerance"].get<double>() * 100)
                             : json(nullptr);
    s["family"] = r.value("family", "");
    s["power_rating_temperature"] = raw(r, "power_rating_temperature");
    s["derating_temperature"] = raw(r, "derating_temperature");
    s["derating_amplitude"] = raw(r, "derating_amplitude");
    s["technology"] = r.value("technology", "");
    s["tcr"] = raw(r, "tcr");
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["current_sense"] = r.value("current_sense", false) == true;
    s["pulse_withstanding"] = r.value("pulse_withstanding", false) == true;
    s["max_voltage_V"] = num_at(r, "max_voltage");
    s["number_of_elements"] = num_at(r, "number_of_elements");
    s["internal_connection"] = str_or_null(r, "internal_connection");
    return s;
}

// web/src/crossref.js XREF magnetic spec(), the fields these cases read.
json magnetic_spec(const json& r) {
    json s = base(r);
    s["value_si"] = num_at(r, "inductance");
    s["saturation_current"] = num_at(r, "saturation_current");
    s["device_type"] = r.value("device_type", "");
    s["saturation_points"] = r.contains("saturation_points") && r["saturation_points"].is_array() &&
                                     !r["saturation_points"].empty()
                                 ? r["saturation_points"]
                                 : json(nullptr);
    s["rated_current"] = num_at(r, "rated_current");
    s["dcr"] = num_at(r, "dcr");
    s["srf"] = num_at(r, "srf");
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["tolerance_minus_pct"] = raw(r, "inductance_tol_minus_pct");
    s["tolerance_plus_pct"] = raw(r, "inductance_tol_plus_pct");
    s["shielded"] = str_or_null(r, "shielded");
    return s;
}

template <class Shard>
json rows_by_mpn(const Shard& sh) {
    json m = json::object();
    const json page = kelvin::browse::browse_rows(sh, json{{"limit", 100}});
    for (const auto& r : page.at("rows"))
        m[r.at("mpn").template get<std::string>()] = r;
    return m;
}

const json* cand(const json& result, const std::string& mpn) {
    for (const auto& c : result.at("candidates"))
        if (c.value("mpn", "") == mpn) return &c;
    return nullptr;
}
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

// ── ABT #2803: a failed feature row blocks 'upgrade' ─────────────────────────
// Panasonic ERJS02F1202X (anti-sulfurated thick film, 0.1 W) against YAGEO RC0402FR-7W12KL and
// AC0402FR-7W12KL (0.125 W, no sulfur resistance stated). Ahead on power, behind on the
// anti-sulfuration the original was chosen for: 'mixed', never 'upgrade' (owner 2026-12-03).
TEST_CASE("ABT #2803: a failed sulfur_resistance row makes an upgrade read mixed",
          "[qarlos-2803][crossref][resistor]") {
    const json rows = rows_by_mpn(
        kelvin::build_resistor_shard(fixture("qarlos_2803_resistor_sulfur_direction.ndjson")));
    REQUIRE(rows.size() == 3);
    const json r = kelvin::crossref::cross_reference(
        "resistor", resistor_spec(rows.at("ERJS02F1202X")),
        json::array({resistor_spec(rows.at("RC0402FR-7W12KL")),
                     resistor_spec(rows.at("AC0402FR-7W12KL"))}));
    for (const char* m : {"RC0402FR-7W12KL", "AC0402FR-7W12KL"}) {
        const json* c = cand(r, m);
        REQUIRE(c != nullptr);
        INFO(m << " " << c->dump(1));
        // Premise: the feature row fails and the power rating is a gain.
        REQUIRE(verdict_of(*c, "sulfur_resistance") == "fail");
        REQUIRE(verdict_of(*c, "power_rating") == "pass");
        CHECK(c->value("direction", "") == "mixed");
    }
}

// YAGEO AF0603FR-0718KL (anti-sulfurated) against RC0603FR-0718KL and AC0603FR-0718KL: the same
// value, tolerance, power, voltage, range, derating and body, no sulfur resistance stated. Level
// on every rating and behind on the anti-sulfuration: 'mixed', never 'equivalent' (owner
// 2026-12-03).
TEST_CASE("ABT #2803: a failed sulfur_resistance row makes an equivalent read mixed",
          "[qarlos-2803][crossref][resistor]") {
    const json rows = rows_by_mpn(
        kelvin::build_resistor_shard(fixture("qarlos_2803_resistor_sulfur_equivalent.ndjson")));
    REQUIRE(rows.size() == 3);
    const json r = kelvin::crossref::cross_reference(
        "resistor", resistor_spec(rows.at("AF0603FR-0718KL")),
        json::array({resistor_spec(rows.at("RC0603FR-0718KL")),
                     resistor_spec(rows.at("AC0603FR-0718KL"))}));
    for (const char* m : {"RC0603FR-0718KL", "AC0603FR-0718KL"}) {
        const json* c = cand(r, m);
        REQUIRE(c != nullptr);
        INFO(m << " " << c->dump(1));
        // Premise: the feature row fails and every stated rating is level.
        REQUIRE(verdict_of(*c, "sulfur_resistance") == "fail");
        REQUIRE(verdict_of(*c, "power_rating") == "pass");
        CHECK(c->value("direction", "") == "mixed");
    }
}

// ── ABT #2790: a maximum temperature read from the derating curve ────────────
// Vishay RH0102K000FE02 (wirewound, rated to 250 degC) against YAGEO MFR1WSFTE52-2K and
// MFR3WSFTE73-2K, whose records state no operating temperature but derate to 0 W at 155 degC.
TEST_CASE("ABT #2790: a record with no maximum temperature takes its curve's 0 W point",
          "[qarlos-2790][crossref][resistor]") {
    const json rows = rows_by_mpn(
        kelvin::build_resistor_shard(fixture("qarlos_2790_resistor_derating_tmax.ndjson")));
    REQUIRE(rows.size() == 3);
    const json r = kelvin::crossref::cross_reference(
        "resistor", resistor_spec(rows.at("RH0102K000FE02")),
        json::array({resistor_spec(rows.at("MFR1WSFTE52-2K")),
                     resistor_spec(rows.at("MFR3WSFTE73-2K"))}));
    for (const char* m : {"MFR1WSFTE52-2K", "MFR3WSFTE73-2K"}) {
        // Premise: no stated maximum, a curve that reaches 0 W at 155 degC.
        REQUIRE(rows.at(m).at("temp_max_c").is_null());
        REQUIRE(rows.at(m).at("derating_amplitude").back().get<double>() == 0.0);
        REQUIRE(rows.at(m).at("derating_temperature").back().get<double>() == 155.0);
        const json* c = cand(r, m);
        REQUIRE(c != nullptr);
        INFO(m << " " << c->dump(1));
        CHECK(verdict_of(*c, "temp_max_C") == "fail");
        CHECK(has_note(*c, "the substitute's record states no maximum operating temperature; its "
                           "derating curve reaches 0 W at +155 degC, read as its maximum — the "
                           "substitute carries no load from +155 degC up to the original's +250 "
                           "degC"));
        CHECK_FALSE(has_note(*c, "no maximum operating temperature — confirm it from the datasheet"));
    }
}

// ── ABT #2862: power compared at 70 degC from both curves ────────────────────
// Vishay TNPW040282K0DEED (0.13 W at 70 degC, curve to 175 degC) against YAGEO RP0402DRD0782KL
// (0.063 W, curve to 155 degC). Behind at 70 degC and below, not only above the knee.
TEST_CASE("ABT #2862: a substitute short of the original at 70 degC is reported there",
          "[qarlos-2862][crossref][resistor]") {
    const json rows = rows_by_mpn(
        kelvin::build_resistor_shard(fixture("qarlos_2862_resistor_power_70c.ndjson")));
    REQUIRE(rows.size() == 2);
    const json r = kelvin::crossref::cross_reference(
        "resistor", resistor_spec(rows.at("TNPW040282K0DEED")),
        json::array({resistor_spec(rows.at("RP0402DRD0782KL"))}));
    const json* c = cand(r, "RP0402DRD0782KL");
    REQUIRE(c != nullptr);
    INFO(c->dump(1));
    REQUIRE(verdict_of(*c, "power_rating") == "fail");
    CHECK(has_note(*c, "power rating below the original's at 70 degC: the substitute delivers "
                       "0.063 W against the original's 0.13 W (48 %) there, read from both "
                       "records' derating curves"));
    CHECK(has_note(*c, "it also derates to 0 W at 155 degC, where the original still delivers "
                       "0.0248 W"));
    CHECK_FALSE(has_note(*c, "it derates more steeply above the original's knee"));
}

// ── ABT #2820: a small body within 0.1 mm is the same size ───────────────────
// Johanson LRW0603WJ39NGG001E (drawn 1.397-1.803 x 0.838-1.245 mm: 1.6 x 1.04 mm) against Pulse
// PM0603-39NJ-RC (1.65 x 1.05 mm nominal): +0.05 mm on a body under 2 mm.
TEST_CASE("ABT #2820: a 0.05 mm longer 0603 body fits, with a note",
          "[qarlos-2820][crossref][magnetic]") {
    const json rows = rows_by_mpn(
        kelvin::build_magnetic_shard(fixture("qarlos_2820_magnetic_0603_spread.ndjson")));
    REQUIRE(rows.size() == 2);
    const json r = kelvin::crossref::cross_reference(
        "magnetic", magnetic_spec(rows.at("LRW0603WJ39NGG001E")),
        json::array({magnetic_spec(rows.at("PM0603-39NJ-RC"))}));
    const json* c = cand(r, "PM0603-39NJ-RC");
    REQUIRE(c != nullptr);
    INFO(c->dump(1));
    CHECK(c->value("footprint", "") == "fits");
    CHECK(verdict_of(*c, "footprint") == "pass");
    CHECK(has_note(*c, "body slightly larger than the original's (1.65 x 1.05 mm vs 1.6 x 1.04 "
                       "mm), by at most 0.1 mm on a body under 2 mm"));
    CHECK_FALSE(has_note(*c, "about one case size larger"));
}
