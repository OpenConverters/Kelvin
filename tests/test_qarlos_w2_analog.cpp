// Qarlos rounds 42-44 analog batch. Real catalogue records, copied verbatim from the live data
// (tools/qarlos/bench/refresh-1203/public-data) into tests/fixtures/qarlos_<id>_*.ndjson. Each is
// extracted into a shard, browsed (the row the web receives), turned into the ranker spec the way
// web/src/crossref.js builds it, and ranked.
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

// ABT #3347 / #3364 / #3377 / #3418. The supply range and the output stage are stated by one
// record only, or the output stage by neither: the direction read 'upgrade' / 'equivalent' on the
// propagation delay alone, with no word on the output.
TEST_CASE("ABT #3347: a one-sided supply range leaves the direction unknown, and an output stage "
          "nobody compared is noted",
          "[qarlos-3347][qarlos-3364][qarlos-3377][qarlos-3418][crossref][analog]") {
    const json r = rows("qarlos_3347_comparators.ndjson");
    struct Pair { const char *orig, *sub, *stage_verdict; };
    for (const Pair& p : {Pair{"TL391B-Q1", "HMC674LC3C", "unverified"},   // original states both
                          Pair{"LM111JAN", "HMC674LC3C", "unverified"},
                          Pair{"AD96687", "TLV3512", "unverified"},        // substitute states both
                          Pair{"MAX9203", "HMC674LC3C", ""}}) {            // no stage on either
        const json x = xref(r, p.orig, {p.sub});
        const json* c = cand(x, p.sub);
        REQUIRE(c != nullptr);
        INFO(p.orig << " " << c->dump(1));
        CHECK(verdict_of(*c, "supply_max_V") == "unverified");
        CHECK(verdict_of(*c, "propagation_delay") == "pass");
        CHECK(verdict_of(*c, "output_stage") == p.stage_verdict);
        CHECK(c->value("direction", "") == "unknown");
        CHECK(c->value("grade", "") == "minor_review");
        CHECK(has_note(*c, "output stage"));
    }
}

// ABT #3432. LM224PT states a 1.3 MHz gain-bandwidth product; ADA4084-4S and OP484S state none and
// came back drop_in / recommended. Capped at minor_review.
TEST_CASE("ABT #3432: a substitute stating no GBW for an op-amp that does is at most minor_review",
          "[qarlos-3432][crossref][analog]") {
    const json r = rows("qarlos_3432_opamps.ndjson");
    REQUIRE(r.at("LM224PT").value("gain_bandwidth", 0.0) == 1.3e6);
    const json x = xref(r, "LM224PT", {"ADA4084-4S", "OP484S"});
    for (const char* m : {"ADA4084-4S", "OP484S"}) {
        REQUIRE(r.at(m).at("gain_bandwidth").is_null());
        const json* c = cand(x, m);
        REQUIRE(c != nullptr);
        INFO(c->dump(1));
        CHECK(verdict_of(*c, "gbw") == "unverified");
        CHECK(c->value("grade", "") == "minor_review");
        CHECK(c->value("direction", "") == "unknown");
    }
}

// ABT #3391. OPA2188-Q1 states architecture zeroDrift, AD706 none: disclosed in a note, with no
// row (the architecture is a compared identity for ADCs only).
TEST_CASE("ABT #3391: an op-amp architecture only one record states is disclosed",
          "[qarlos-3391][crossref][analog]") {
    const json r = rows("qarlos_3391_opamps.ndjson");
    REQUIRE(r.at("OPA2188-Q1").value("architecture", "") == "zeroDrift");
    REQUIRE(r.at("AD706").value("architecture", "") == "");
    for (const auto& [o, s] : {std::pair{"AD706", "OPA2188-Q1"}, std::pair{"OPA2188-Q1", "AD706"}}) {
        const json x = xref(r, o, {s});
        const json* c = cand(x, s);
        REQUIRE(c != nullptr);
        INFO(c->dump(1));
        CHECK(has_note(*c, "zero-drift"));
        CHECK(verdict_of(*c, "architecture") == "");
    }
}

// ABT #3287. INA151 (difference amplifier, pin 8 EN) and OPA363 (op-amp, pin 8 Enable) state their
// shutdown control as function 'enable': the row said 0 shutdown pins. A comparator's 'enable' pins
// are latch enables (TLV3901 LE) and are not counted.
TEST_CASE("ABT #3287: an amplifier's enable pin counts as a shutdown pin",
          "[qarlos-3287][extract][analog]") {
    const json r = rows("qarlos_3287_enable.ndjson");
    CHECK(r.at("INA151").value("shutdown_pins", -1.0) == 1.0);
    CHECK(r.at("OPA363").value("shutdown_pins", -1.0) == 1.0);
    CHECK(r.at("TLV3901").value("shutdown_pins", -1.0) == 0.0);
}

// ABT #3470. OPA387's record says "SOT-23" and draws a 5-pin pinout: it was sized as the 3-lead
// outline, 2.9 x 1.3 mm. TI drawing DBV0005A (OPA387 datasheet): body 2.75-3.05 x 1.45-1.75 mm.
TEST_CASE("ABT #3470: a 5-pin SOT-23 is not sized as the 3-lead outline",
          "[qarlos-3470][crossref][analog]") {
    const json r = rows("qarlos_3470_sot23.ndjson");
    const json opa = analog_spec(r.at("OPA387"));
    REQUIRE(opa.at("case_code") == "SOT-23");
    REQUIRE(opa.at("pinout_pins") == 5.0);
    const auto d = kelvin::crossref::dims_of(opa, "analog");
    REQUIRE(d.has_value());
    CHECK(std::abs(*d->length - 2.9e-3) < 1e-9);
    CHECK(std::abs(*d->width - 1.6e-3) < 1e-9);
    const json x = xref(r, "MCP6V06", {"OPA387"});
    const json* c = cand(x, "OPA387");
    REQUIRE(c != nullptr);
    INFO(c->dump(1));
    CHECK(has_note(*c, "2.9 x 1.6 mm"));
    CHECK(!has_note(*c, "2.9 x 1.3 mm"));

    // INA151: "SOT-23" with an 8-pin pinout. The table holds no 8-lead outline: none is claimed.
    const json ina = analog_spec(rows("qarlos_3287_enable.ndjson").at("INA151"));
    REQUIRE(ina.at("case_code") == "SOT-23");
    REQUIRE(ina.at("pinout_pins") == 8.0);
    CHECK(!kelvin::crossref::dims_of(ina, "analog").has_value());

    // The same case name with no pinout count on the other record: the fit is not decided on two
    // different outlines of one name.
    json unnumbered = opa;
    unnumbered["mpn"] = "OPA387-NOPINOUT";  // a synthetic MPN in no TAS record
    unnumbered["pinout_pins"] = nullptr;
    const json y = kelvin::crossref::cross_reference("analog", opa, json::array({unnumbered}));
    const json* u = cand(y, "OPA387-NOPINOUT");
    REQUIRE(u != nullptr);
    INFO(u->dump(1));
    CHECK(verdict_of(*u, "footprint") == "pass");
}
