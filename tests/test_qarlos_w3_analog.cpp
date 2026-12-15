// Qarlos wave 3 analog batch (rounds 45-47). Real catalogue records, copied verbatim from the live
// data (Kelvin public-data/analog_ics.ndjson, TAS 53b1116) into tests/fixtures/qarlos_<id>_*.ndjson.
// Each is extracted into a shard, browsed (the row the web receives), turned into the ranker spec
// the way web/src/crossref.js builds it, and ranked.
#include <cmath>
#include <string>
#include <utility>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "Index.hpp"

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

// web/src/crossref.js XREF analog spec().
json analog_spec(const json& r) {
    json s = base(r);
    s["subtype"] = str_or_null(r, "device_type");
    s["channels"] = num_at(r, "channels");
    s["supply_min_V"] = num_at(r, "vsupply_min");
    s["supply_max_V"] = num_at(r, "vsupply_max");
    s["gbw"] = num_at(r, "gain_bandwidth");
    s["slew_rate"] = num_at(r, "slew_rate");
    s["input_offset_voltage"] = raw(r, "input_offset_voltage");
    s["input_bias_current"] = raw(r, "input_bias_current");
    s["cmrr_db"] = num_at(r, "cmrr");
    s["resolution"] = num_at(r, "resolution");
    s["sample_rate"] = num_at(r, "sample_rate");
    s["offset_drift"] = num_at(r, "offset_drift");
    s["quiescent_current"] = num_at(r, "quiescent_current");
    s["propagation_delay"] = num_at(r, "propagation_delay");
    s["on_resistance"] = num_at(r, "on_resistance");
    for (const char* k : {"rail_to_rail_input", "rail_to_rail_output", "output_stage",
                          "architecture", "configuration"})
        s[k] = str_or_null(r, k);
    s["forward_channels"] = raw(r, "forward_channels");
    s["reverse_channels"] = raw(r, "reverse_channels");
    s["gain_min"] = num_at(r, "minimum_gain");
    s["gain_max"] = num_at(r, "maximum_gain");
    s["isolation_voltage_V"] = num_at(r, "isolation_voltage_rms");
    s["isolation_duration_s"] = num_at(r, "isolation_duration_s");
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["fixed_gain"] = num_at(r, "fixed_gain");
    s["snr_db"] = num_at(r, "snr");
    s["snr_frequency"] = raw(r, "snr_frequency");
    s["qualification"] = r.value("qualification", "");
    s["data_rate"] = num_at(r, "data_rate");
    s["bandwidth"] = num_at(r, "bandwidth");
    s["charge_injection"] = raw(r, "charge_injection");
    s["default_output_state"] = str_or_null(r, "default_output_state");
    s["shutdown_pins"] = raw(r, "shutdown_pins");
    s["sfdr_db"] = num_at(r, "sfdr");                                  // v27 (ABT #3146)
    s["pinout_pins"] = raw(r, "pinout_pins");                          // v27 (ABT #3125)
    s["output_enable"] = str_or_null(r, "output_enable");              // v27 (ABT #3170)
    s["isolated_power_current"] = num_at(r, "isolated_power_current");    // v27 (ABT #3169)
    s["isolated_power_vout_min"] = num_at(r, "isolated_power_vout_min");  // v27 (ABT #3169)
    s["isolated_power_vout_max"] = num_at(r, "isolated_power_vout_max");  // v27 (ABT #3169)
    s["cmti"] = num_at(r, "cmti");                                     // v27 (ABT #3171)
    return s;
}

template <class Shard>
json rows_by_mpn(const Shard& sh) {
    json m = json::object();
    const json b = kelvin::browse::browse_rows(sh, json{{"limit", 100}});
    for (const auto& r : b.at("rows")) m[r.at("mpn").get<std::string>()] = r;
    return m;
}
json rows(const char* f) { return rows_by_mpn(kelvin::build_analog_shard(fixture(f))); }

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
json xref(const json& r, const char* orig, std::initializer_list<const char*> subs) {
    json pool = json::array();
    for (const char* s : subs) pool.push_back(analog_spec(r.at(s)));
    return kelvin::crossref::cross_reference("analog", analog_spec(r.at(orig)), pool);
}
}  // namespace

// ABT #3638. LF347DT states a supply of at least 6 V and no maximum; MCP6284 states 2.2-6 V. The
// windows meet at 6 V only: the substitute runs only on a rail of exactly 6 V. It was ranked top
// at minor_review with the supply_max_V row UNVERIFIED. Now that row is a FAIL (major_review, not
// rejected: touching ends still overlap). The mirror case: CD74HC4051-Q1 states at most 10 V and
// no minimum, MUX508 states 10-36 V; the supply_min_V row fails. An original stated at one voltage
// (ADA4312-1, 12 V) is covered by a substitute whose window ends there (OPA2690, 5-12 V).
TEST_CASE("ABT #3638: a supply window that meets the original's at one voltage only fails that end",
          "[qarlos-3638][crossref][analog]") {
    const json r = rows("qarlos_3638_supply_touch.ndjson");
    REQUIRE(r.at("LF347DT").value("vsupply_min", 0.0) == 6.0);
    REQUIRE(r.at("LF347DT").at("vsupply_max").is_null());
    REQUIRE(r.at("MCP6284").value("vsupply_max", 0.0) == 6.0);
    {
        const json x = xref(r, "LF347DT", {"MCP6284"});
        const json* c = cand(x, "MCP6284");
        REQUIRE(c != nullptr);
        INFO(c->dump(1));
        CHECK(c->value("status", "") == "partial");
        CHECK(verdict_of(*c, "supply_max_V") == "fail");
        CHECK(verdict_of(*c, "supply_min_V") == "pass");
        CHECK(c->value("grade", "") == "major_review");
        CHECK(c->value("direction", "") != "upgrade");
        CHECK(c->value("direction", "") != "equivalent");
        CHECK(has_note(*c, "one voltage only"));
    }
    REQUIRE(r.at("CD74HC4051-Q1").at("vsupply_min").is_null());
    REQUIRE(r.at("CD74HC4051-Q1").value("vsupply_max", 0.0) == 10.0);
    REQUIRE(r.at("MUX508").value("vsupply_min", 0.0) == 10.0);
    {
        const json x = xref(r, "CD74HC4051-Q1", {"MUX508"});
        const json* c = cand(x, "MUX508");
        REQUIRE(c != nullptr);
        INFO(c->dump(1));
        CHECK(c->value("status", "") == "partial");
        CHECK(verdict_of(*c, "supply_min_V") == "fail");
        CHECK(verdict_of(*c, "supply_max_V") == "pass");
        CHECK(has_note(*c, "one voltage only"));
    }
    REQUIRE(r.at("ADA4312-1").value("vsupply_min", 0.0) == 12.0);
    REQUIRE(r.at("ADA4312-1").value("vsupply_max", 0.0) == 12.0);
    {
        const json x = xref(r, "ADA4312-1", {"OPA2690"});
        const json* c = cand(x, "OPA2690");
        REQUIRE(c != nullptr);
        INFO(c->dump(1));
        CHECK(verdict_of(*c, "supply_min_V") == "pass");
        CHECK(verdict_of(*c, "supply_max_V") == "pass");
        CHECK(!has_note(*c, "one voltage only"));
    }
}

// ABT #3649 (item 3649.6). ADA4941-1 states architecture fullyDifferential, TLE2071A none: a fully
// differential amplifier (differential output pair, output common-mode pin) stated by one record
// only is an UNVERIFIED 'architecture' row, capped below drop_in, and the direction is 'unknown'.
// AD8476 (fullyDifferential) as the original: NCS20071XV53T2G was recommended / minor_review and
// LM8261 minor_review / 'upgrade'. A zero-drift architecture stays note-only (ABT #3391, its own
// test).
TEST_CASE("ABT #3649: a fully differential amplifier stated by one record only is unverified",
          "[qarlos-3649][crossref][analog]") {
    const json r = rows("qarlos_3649_fully_differential.ndjson");
    REQUIRE(r.at("ADA4941-1").value("architecture", "") == "fullyDifferential");
    REQUIRE(r.at("AD8476").value("architecture", "") == "fullyDifferential");
    REQUIRE(r.at("TLE2071A").value("architecture", "") == "");
    {
        const json x = xref(r, "TLE2071A", {"ADA4941-1"});
        const json* c = cand(x, "ADA4941-1");
        REQUIRE(c != nullptr);
        INFO(c->dump(1));
        CHECK(verdict_of(*c, "architecture") == "unverified");
        CHECK(has_note(*c, "fully differential"));
    }
    const json x = xref(r, "AD8476", {"NCS20071XV53T2G", "LM8261"});
    for (const char* m : {"NCS20071XV53T2G", "LM8261"}) {
        REQUIRE(r.at(m).value("architecture", "") == "");
        const json* c = cand(x, m);
        REQUIRE(c != nullptr);
        INFO(c->dump(1));
        CHECK(verdict_of(*c, "architecture") == "unverified");
        CHECK(c->value("status", "") == "partial");
        CHECK(c->value("grade", "") != "drop_in");
        CHECK(c->value("direction", "") == "unknown");
        CHECK(has_note(*c, "fully differential"));
    }
}
