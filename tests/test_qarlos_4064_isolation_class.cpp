// ABT #4064 (Qarlos rounds 50-51, Alf 2026-12-24): the insulation class of an isolation barrier.
// ISOW7741DFMR (reinforced) took ISOW7741BDFMR (basic) as a drop-in with no word, live. Real
// records, copied verbatim from the public v33 data (TAS 2bf5301) into
// tests/fixtures/qarlos_4064_isolation_class.ndjson, extracted into a shard, browsed (the row the
// web receives), turned into the ranker spec the way web/src/crossref.js builds it, and ranked.
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "Index.hpp"
#include "Views.hpp"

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
    s["output_current"] = num_at(r, "output_current");                 // v33 (ABT #3731)
    s["isolation_class"] = raw(r, "isolation_class");                  // v33 (ABT #4064)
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

namespace {
const char* const kFixture = "qarlos_4064_isolation_class.ndjson";
bool has_row(const json& c, const std::string& name) {
    for (const auto& p : c.at("params"))
        if (p.value("name", "") == name) return true;
    return false;
}
// The fixture record with its class replaced (null removes it), for what no real record states.
std::optional<kelvin::AnalogRow> with_class(const std::string& mpn, const json& cls) {
    std::ifstream in(fixture(kFixture));
    for (std::string line; std::getline(in, line);) {
        json env = json::parse(line);
        json& mi = env.at("analog").begin()->at("manufacturerInfo");
        if (mi.at("reference") != mpn) continue;
        json& iso = mi.at("datasheetInfo").at("electrical").at("isolation");
        if (cls.is_null()) iso.erase("isolationType");
        else iso["isolationType"] = cls;
        return kelvin::extract_analog(env);
    }
    throw std::runtime_error("no fixture record " + mpn);
}
}  // namespace

TEST_CASE("ABT #4064: the row carries the stated insulation class, on every subtype",
          "[qarlos-4064][analog]") {
    const json r = rows(kFixture);
    CHECK(r.at("ISOW7741DFMR").at("isolation_class") == "reinforced");
    CHECK(r.at("ISOW7741BDFMR").at("isolation_class") == "basic");
    CHECK(r.at("ISO6540").at("isolation_class") == "functional");
    CHECK(r.at("AMC1300").at("isolation_class") == "reinforced");
    CHECK(r.at("AMC1200").at("isolation_class") == "basic");
    CHECK(r.at("DCL540C01").at("isolation_class").is_null());
    CHECK(r.at("INA106").at("isolation_class").is_null());
}

TEST_CASE("ABT #4064: the class survives writing and reading the shard",
          "[qarlos-4064][analog][index]") {
    const auto built = kelvin::build_analog_shard(fixture(kFixture));
    const auto back = kelvin::deserialize_analog_shard(kelvin::serialize_shard(built));
    REQUIRE(back.rows.size() == built.rows.size());
    int stated = 0;
    for (std::size_t i = 0; i < back.rows.size(); ++i) {
        CHECK(back.rows[i].isolation_class == built.rows[i].isolation_class);
        stated += back.rows[i].isolation_class != kelvin::IsolationClass::Unstated;
    }
    CHECK(stated == 13);
}

TEST_CASE("ABT #4064: a lower insulation class fails and is at best major_review",
          "[qarlos-4064][crossref][analog]") {
    const json r = rows(kFixture);
    const auto check_lower = [&](const char* orig, const char* sub, const char* o, const char* s) {
        const json x = xref(r, orig, {sub});
        const json* c = cand(x, sub);
        REQUIRE(c != nullptr);
        INFO(c->dump(1));
        CHECK(verdict_of(*c, "isolation_class") == "fail");
        CHECK(c->at("grade") == "major_review");
        CHECK(c->at("status") != "recommended");
        CHECK(c->at("direction") != "equivalent");
        CHECK(c->at("direction") != "upgrade");
        CHECK(has_note(*c, std::string("lower insulation class: the original's barrier is "
                                       "certified as ") + o + " insulation, the substitute's as " +
                               s));
    };
    check_lower("ISOW7741DFMR", "ISOW7741BDFMR", "reinforced", "basic");  // was drop_in, live
    check_lower("SI86SL41BC-AS1", "ISO7641FM", "reinforced", "basic");    // was minor_review
    check_lower("AMC0300D", "AMC0200D", "reinforced", "basic");  // an amplifier, was minor_review
    check_lower("AMC0206M05", "AMC0106M25", "basic", "functional");  // an ADC, was drop_in
}

TEST_CASE("ABT #4064: the same or a higher class passes and keeps the grade",
          "[qarlos-4064][crossref][analog]") {
    const json r = rows(kFixture);
    const json x = xref(r, "ISOW7741DFMR", {"ISOW7741QDFMRQ1"});
    const json* same = cand(x, "ISOW7741QDFMRQ1");
    REQUIRE(same != nullptr);
    {
        INFO(same->dump(1));
        CHECK(verdict_of(*same, "isolation_class") == "pass");
        CHECK(same->at("grade") == "drop_in");
        CHECK_FALSE(has_note(*same, "insulation class"));
    }
    const json y = xref(r, "ISOW7741BDFMR", {"ISOW7741DFMR"});  // basic -> reinforced
    const json* up = cand(y, "ISOW7741DFMR");
    REQUIRE(up != nullptr);
    INFO(up->dump(1));
    CHECK(verdict_of(*up, "isolation_class") == "pass");
    CHECK(up->at("grade") == "drop_in");
    CHECK_FALSE(has_note(*up, "insulation class"));
}

TEST_CASE("ABT #4064: a class stated by one record only is noted and at most minor_review",
          "[qarlos-4064][crossref][analog]") {
    json r = rows(kFixture);
    r["ISOW7741QDFMRQ1"]["isolation_class"] = nullptr;  // the drop-in pair above, class unstated
    for (const auto& [orig, sub, who] :
         {std::tuple{"ISOW7741DFMR", "ISOW7741QDFMRQ1", "the substitute's record states no class"},
          std::tuple{"ISOW7741QDFMRQ1", "ISOW7741DFMR", "the original's record states no class"}}) {
        const json x = xref(r, orig, {sub});
        const json* c = cand(x, sub);
        REQUIRE(c != nullptr);
        INFO(c->dump(1));
        CHECK(verdict_of(*c, "isolation_class") == "unverified");
        CHECK(c->at("grade") == "minor_review");
        CHECK(c->at("direction") == "unknown");
        CHECK(has_note(*c, who));
    }
}

TEST_CASE("ABT #4064: a class stated by neither record adds nothing",
          "[qarlos-4064][crossref][analog]") {
    const json r = rows(kFixture);
    const json x = xref(r, "INA106", {"LT6376"});
    const json* c = cand(x, "LT6376");
    REQUIRE(c != nullptr);
    INFO(c->dump(1));
    CHECK_FALSE(has_row(*c, "isolation_class"));
    CHECK_FALSE(has_note(*c, "insulation class"));
}

TEST_CASE("ABT #4064: double and reinforced give the same protection; the rest is ordered",
          "[qarlos-4064][analog]") {
    using kelvin::IsolationClass;
    using kelvin::isolation_class_level;
    CHECK(isolation_class_level(IsolationClass::Functional) <
          isolation_class_level(IsolationClass::Basic));
    CHECK(isolation_class_level(IsolationClass::Basic) <
          isolation_class_level(IsolationClass::Supplementary));
    CHECK(isolation_class_level(IsolationClass::Supplementary) <
          isolation_class_level(IsolationClass::Double));
    CHECK(isolation_class_level(IsolationClass::Double) ==
          isolation_class_level(IsolationClass::Reinforced));
    CHECK_THROWS_AS(isolation_class_level(IsolationClass::Unstated), std::logic_error);
}

TEST_CASE("ABT #4064: a class outside the schema's enum is a data error, never a guess",
          "[qarlos-4064][analog]") {
    REQUIRE(with_class("ISOW7741DFMR", "double")->isolation_class ==
            kelvin::IsolationClass::Double);
    REQUIRE(with_class("ISOW7741DFMR", nullptr)->isolation_class ==
            kelvin::IsolationClass::Unstated);
    CHECK_THROWS_AS(with_class("ISOW7741DFMR", "Reinforced"), std::invalid_argument);
    CHECK_THROWS_AS(with_class("ISOW7741DFMR", true), std::invalid_argument);
    json r = rows(kFixture);
    r["ISOW7741BDFMR"]["isolation_class"] = "strong";
    CHECK_THROWS_AS(xref(r, "ISOW7741DFMR", {"ISOW7741BDFMR"}), std::invalid_argument);
}
