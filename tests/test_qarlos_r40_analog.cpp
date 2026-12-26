// Qarlos rounds 40-42 analog batch (ABT #3076, #3125, #3146, #3169, #3170, #3171). Real
// catalogue records, copied verbatim from the live data
// (tools/qarlos/bench/refresh-1203/public-data) into tests/fixtures/qarlos_3076_* / qarlos_31*.
// Each is extracted into a shard, browsed (the row the web receives), turned into the ranker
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

// ABT #3076. ADA4857-2 states a 410 MHz gain-bandwidth product and a 2800 V/us slew rate; TL103W
// states neither. Both rows came back UNVERIFIED with no word, and the direction read 'upgrade'
// on the supply range alone. Rule R1: one side unstated is UNVERIFIED with a note; rule R4: the
// direction may not claim the substitute is not behind on axes never weighed — 'unknown'.
TEST_CASE("ABT #3076: an op-amp whose record states no GBW or slew rate is noted and its "
          "direction is unknown",
          "[qarlos-3076][crossref][analog]") {
    const json r = rows("qarlos_3076_opamps.ndjson");
    REQUIRE(r.at("ADA4857-2").value("gain_bandwidth", 0.0) == 410e6);
    REQUIRE(r.at("TL103W").at("gain_bandwidth").is_null());
    const json x = xref(r, "ADA4857-2", {"TL103W"});
    const json* c = cand(x, "TL103W");
    REQUIRE(c != nullptr);
    INFO(c->dump(1));
    CHECK(verdict_of(*c, "gbw") == "unverified");
    CHECK(verdict_of(*c, "slew_rate") == "unverified");
    CHECK(has_note(*c, "the original's gain-bandwidth product is 410 MHz"));
    CHECK(has_note(*c, "the original's slew rate is 2800 V/us"));
    CHECK(c->value("direction", "") == "unknown");
}

// ABT #3125. ADS9810's record states no package but a pinout numbered 1..56; LTC2335-18's states
// "48-Lead LQFP (7mm x 7mm)". With no land on the original the footprint was UNVERIFIED and not
// capped (owner N1b), so LTC2335-18 came back drop_in. A package with fewer leads than the
// original's pinout has pins cannot carry it: different_case, WARN, below drop_in. AD7606C-18
// (64-Lead LQFP) has eight more: another package too (ABT #4066; the expectation changed from
// 'unknown' with Alf's yes on 2026-12-26).
TEST_CASE("ABT #3125: a package with fewer leads than the original's pinout is a different case",
          "[qarlos-3125][crossref][analog]") {
    const json r = rows("qarlos_3125_adcs.ndjson");
    REQUIRE(r.at("ADS9810").value("pinout_pins", 0.0) == 56.0);
    REQUIRE(r.at("LTC2335-18").at("pinout_pins").is_null());
    const json x = xref(r, "ADS9810", {"LTC2335-18", "AD7606C-18"});
    const json* c = cand(x, "LTC2335-18");
    REQUIRE(c != nullptr);
    {
        INFO(c->dump(1));
        CHECK(c->value("footprint", "") == "different_case");
        CHECK(verdict_of(*c, "footprint") == "warn");
        CHECK(c->value("grade", "") != "drop_in");
        CHECK(has_note(*c, "the original's pinout runs to pin 56; the substitute's package has 48"));
    }
    const json* wide = cand(x, "AD7606C-18");
    REQUIRE(wide != nullptr);
    INFO(wide->dump(1));
    CHECK(wide->value("footprint", "") == "different_case");
    CHECK(verdict_of(*wide, "footprint") == "warn");
    CHECK(has_note(*wide, "the original's pinout runs to pin 56; the substitute's package has 64"));
}

// ABT #3146. ADS42JB46 states an SFDR of 100 dB, AD9652 94 dB (AAS electrical.dynamics
// .spuriousFreeDynamicRange); the field was not extracted, so the 6 dB loss was never shown and
// AD9652 came back 'recommended / upgrade'. Rule R1: a lower SFDR is a WARN with a note naming
// both, a regression in the direction.
TEST_CASE("ABT #3146: a lower ADC SFDR is extracted, warned and named",
          "[qarlos-3146][crossref][analog]") {
    const json r = rows("qarlos_3146_adcs.ndjson");
    REQUIRE(r.at("ADS42JB46").value("sfdr", 0.0) == 100.0);
    REQUIRE(r.at("AD9652").value("sfdr", 0.0) == 94.0);
    const json x = xref(r, "ADS42JB46", {"AD9652"});
    const json* c = cand(x, "AD9652");
    REQUIRE(c != nullptr);
    INFO(c->dump(1));
    CHECK(verdict_of(*c, "sfdr_db") == "warn");
    CHECK(c->value("status", "") == "partial");
    CHECK(c->value("direction", "") != "upgrade");
    CHECK(has_note(*c, "spurious-free dynamic range (SFDR) 94 dB against the original's 100 dB"));
}

// ABT #3169 / #3170 / #3171. SI86SM42EC-AS1 (Skyworks): output enable, no integrated isolated
// power on record, CMTI 100 kV/us. ISOW7742QDFMRQ1 (TI): integrated isolated DC-DC 3.135-5.25 V /
// 0.14 A, CMTI 85 kV/us. ISOW7842DWE (TI): outputEnable false, CMTI 100 kV/us. None of the three
// fields was extracted, so neither substitute carried a word on any of them.
TEST_CASE("ABT #3169: an isolator's integrated isolated power on one record only is unverified "
          "and named",
          "[qarlos-3169][crossref][analog]") {
    const json r = rows("qarlos_3169_isolators.ndjson");
    REQUIRE(r.at("ISOW7742QDFMRQ1").value("isolated_power_current", 0.0) == 0.14);
    REQUIRE(r.at("SI86SM42EC-AS1").at("isolated_power_current").is_null());
    const json x = xref(r, "SI86SM42EC-AS1", {"ISOW7742QDFMRQ1"});
    const json* c = cand(x, "ISOW7742QDFMRQ1");
    REQUIRE(c != nullptr);
    INFO(c->dump(1));
    CHECK(verdict_of(*c, "integrated_isolated_power") == "unverified");
    CHECK(has_note(*c, "the substitute integrates an isolated DC-DC supply (3.135-5.25 V, up to "
                       "140 mA); the original's record states none"));
}

TEST_CASE("ABT #3170: an isolator that loses the original's output enable warns",
          "[qarlos-3170][crossref][analog]") {
    const json r = rows("qarlos_3169_isolators.ndjson");
    REQUIRE(r.at("SI86SM42EC-AS1").value("output_enable", "") == "yes");
    REQUIRE(r.at("ISOW7842DWE").value("output_enable", "") == "no");
    const json x = xref(r, "SI86SM42EC-AS1", {"ISOW7842DWE", "ISOW7742QDFMRQ1"});
    const json* lost = cand(x, "ISOW7842DWE");
    REQUIRE(lost != nullptr);
    {
        INFO(lost->dump(1));
        CHECK(verdict_of(*lost, "output_enable") == "warn");
        CHECK(lost->value("status", "") == "partial");
        CHECK(has_note(*lost, "the enable function is lost"));
    }
    const json* kept = cand(x, "ISOW7742QDFMRQ1");
    REQUIRE(kept != nullptr);
    INFO(kept->dump(1));
    CHECK(verdict_of(*kept, "output_enable") == "pass");
}

TEST_CASE("ABT #3171: a lower isolator CMTI warns and is named",
          "[qarlos-3171][crossref][analog]") {
    const json r = rows("qarlos_3169_isolators.ndjson");
    REQUIRE(r.at("SI86SM42EC-AS1").value("cmti", 0.0) == 1e11);
    REQUIRE(r.at("ISOW7742QDFMRQ1").value("cmti", 0.0) == 8.5e10);
    const json x = xref(r, "SI86SM42EC-AS1", {"ISOW7742QDFMRQ1", "ISOW7842DWE"});
    const json* low = cand(x, "ISOW7742QDFMRQ1");
    REQUIRE(low != nullptr);
    {
        INFO(low->dump(1));
        CHECK(verdict_of(*low, "cmti") == "warn");
        CHECK(has_note(*low, "lower common-mode transient immunity (CMTI): 85 kV/us against the "
                             "original's 100 kV/us"));
    }
    const json* same = cand(x, "ISOW7842DWE");
    REQUIRE(same != nullptr);
    INFO(same->dump(1));
    CHECK(verdict_of(*same, "cmti") == "pass");
}
