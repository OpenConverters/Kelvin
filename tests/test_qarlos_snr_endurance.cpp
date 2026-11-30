// ABT #2660 (a converter's signal-to-noise ratio). Real catalogue records, copied verbatim from
// the live data into tests/fixtures/qarlos_2660_adc_snr.ndjson. Each is extracted into a shard,
// written and read back (the shard format), browsed (the row the web receives), turned into the
// ranker spec the way web/src/crossref.js builds it, and ranked.
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <string>

#include <unistd.h>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "Index.hpp"

using nlohmann::json;

namespace {
std::string fixture_path(const char* f) { return std::string(KELVIN_TEST_DIR) + "/fixtures/" + f; }
std::string tmp_path(const char* f) {
    return (std::filesystem::temp_directory_path() /
            (std::to_string(static_cast<long>(::getpid())) + "_" + f))
        .string();
}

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
    return s;
}

// mpn -> browse row, from a shard written to disk and read back.
const std::map<std::string, json>& analog_rows() {
    static const std::map<std::string, json> rows = [] {
        const std::string out = tmp_path("kelvin_test_2660_analog.kidx");
        kelvin::write_shard(
            out, kelvin::build_analog_shard(fixture_path("qarlos_2660_adc_snr.ndjson")));
        const auto sh = kelvin::read_analog_shard(out);
        std::map<std::string, json> m;
        const json b = kelvin::browse::browse_rows(sh, json{{"limit", 100}});
        for (const auto& r : b.at("rows")) m[r.at("mpn").get<std::string>()] = r;
        return m;
    }();
    return rows;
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
std::string notes_of(const json& c) { return c.contains("notes") ? c["notes"].dump(1) : ""; }
}  // namespace

// ABT #2660. TI ADS8684 (4-channel 16-bit SAR, 500 kSPS) states
// electrical.dynamics.signalToNoiseRatio 92 dB. Its Analog Devices substitutes state 86
// (AD7655), 87.5 (AD4684, AD4685), 90 (AD7654), 90.5 (AD7389-4) and 94.6 dB (AD4853). The SNR
// never reached the shard, so AD7655 / AD4684 / AD7389-4 came back 'upgrade' on sample rate
// alone and AD4685 / AD7654 'equivalent', none with a word about the noisier conversion. No
// record states the input frequency the SNR is specified at, so the figures are compared as
// stated (neither states a basis).
TEST_CASE("ABT #2660: a converter's SNR is carried and graded, lower = regression",
          "[qarlos-2660][crossref][analog]") {
    const auto& rows = analog_rows();
    REQUIRE(rows.size() == 9);
    // Premise: the shard row carries the record's SNR; an unstated one is null, never 0, and
    // so is the unstated input frequency.
    CHECK(rows.at("ADS8684").value("snr", json()) == json(92.0));
    CHECK(rows.at("AD7655").value("snr", json()) == json(86.0));
    CHECK(rows.at("AD4684").value("snr", json()) == json(87.5));
    CHECK(rows.at("AD7389-4").value("snr", json()) == json(90.5));
    CHECK(rows.at("AD4853").value("snr", json()) == json(94.6));
    REQUIRE(rows.at("ADS131B04-Q1").contains("snr"));
    CHECK(rows.at("ADS131B04-Q1")["snr"].is_null());
    REQUIRE(rows.at("ADS8684").contains("snr_frequency"));
    CHECK(rows.at("ADS8684")["snr_frequency"].is_null());

    json cands = json::array();
    for (const char* m : {"AD7655", "AD4684", "AD7389-4", "AD4685", "AD7654", "AD4853"})
        cands.push_back(analog_spec(rows.at(m)));
    const json r =
        kelvin::crossref::cross_reference("analog", analog_spec(rows.at("ADS8684")), cands);

    // Lower SNR, within the 6 dB band: a WARN, a regression, never 'upgrade' / 'equivalent'.
    const std::map<std::string, std::string> lower = {
        {"AD7655", "signal-to-noise ratio (SNR) 86 dB against the original's 92 dB (6 dB lower)"},
        {"AD4684", "signal-to-noise ratio (SNR) 87.5 dB against the original's 92 dB (4.5 dB "
                   "lower)"},
        {"AD7389-4", "signal-to-noise ratio (SNR) 90.5 dB against the original's 92 dB (1.5 dB "
                     "lower)"},
        {"AD4685", "signal-to-noise ratio (SNR) 87.5 dB against the original's 92 dB (4.5 dB "
                   "lower)"},
        {"AD7654", "signal-to-noise ratio (SNR) 90 dB against the original's 92 dB (2 dB lower)"}};
    for (const auto& [m, note] : lower) {
        const json* c = cand(r, m);
        REQUIRE(c != nullptr);
        INFO(m << " " << c->value("direction", "") << " " << notes_of(*c));
        CHECK(verdict_of(*c, "snr_db") == "warn");
        CHECK(c->value("direction", "") != "upgrade");
        CHECK(c->value("direction", "") != "equivalent");
        CHECK(has_note(*c, note));
    }
    // Higher SNR passes, no SNR note.
    const json* ad4853 = cand(r, "AD4853");
    REQUIRE(ad4853 != nullptr);
    INFO("AD4853 " << notes_of(*ad4853));
    CHECK(verdict_of(*ad4853, "snr_db") == "pass");
    CHECK_FALSE(has_note(*ad4853, "signal-to-noise ratio"));
    // A 6 dB noisier part ranks below a better one that matches it otherwise.
    const json* ad7655 = cand(r, "AD7655");
    REQUIRE(ad7655 != nullptr);
    CHECK(ad7655->value("penalty", 0.0) > ad4853->value("penalty", 0.0));

    // More than 6 dB lower FAILs: AD4853 (94.6 dB) as the original, AD7655 (86 dB) offered.
    const json fail = kelvin::crossref::cross_reference(
        "analog", analog_spec(rows.at("AD4853")), json::array({analog_spec(rows.at("AD7655"))}));
    REQUIRE(fail["candidates"].size() == 1);
    CHECK(verdict_of(fail["candidates"][0], "snr_db") == "fail");
    CHECK(has_note(fail["candidates"][0], "(8.6 dB lower)"));

    // The substitute states none: UNVERIFIED and named, not a pass and not a FAIL. TI
    // ADS131M04-Q1 (100 dB) against ADS131B04-Q1 (same 4-channel delta-sigma, no SNR).
    const json one = kelvin::crossref::cross_reference(
        "analog", analog_spec(rows.at("ADS131M04-Q1")),
        json::array({analog_spec(rows.at("ADS131B04-Q1"))}));
    REQUIRE(one["candidates"].size() == 1);
    INFO(notes_of(one["candidates"][0]));
    CHECK(verdict_of(one["candidates"][0], "snr_db") == "unverified");
    CHECK(has_note(one["candidates"][0], "the original's signal-to-noise ratio (SNR) is 100 dB; "
                                         "the substitute's record states none"));
}

// The basis rule (ABT #2660): two SNR figures are compared only when both state the same input
// frequency or neither states one. No live record states the frequency yet, so the stated
// frequency is set on the projected specs of the same live parts.
TEST_CASE("ABT #2660: SNR on different input frequencies is UNVERIFIED, counted in neither "
          "direction",
          "[qarlos-2660][crossref][analog]") {
    const auto& rows = analog_rows();
    json orig = analog_spec(rows.at("ADS8684"));
    json sub = analog_spec(rows.at("AD7655"));
    auto run = [&] {
        const json r = kelvin::crossref::cross_reference("analog", orig, json::array({sub}));
        REQUIRE(r["candidates"].size() == 1);
        return r["candidates"][0];
    };
    // Same frequency on both: compared as stated.
    orig["snr_frequency"] = 10000.0;
    sub["snr_frequency"] = 10000.0;
    CHECK(verdict_of(run(), "snr_db") == "warn");
    // Different frequencies: UNVERIFIED with both bases named; the 2x sample rate alone then
    // reads 'upgrade', with the SNR note beside it.
    sub["snr_frequency"] = 1000.0;
    {
        const json c = run();
        INFO(notes_of(c));
        CHECK(verdict_of(c, "snr_db") == "unverified");
        CHECK(has_note(c, "signal-to-noise ratio (SNR) stated on different bases: the original "
                          "92 dB at 10000 Hz, the substitute 86 dB at 1000 Hz"));
        CHECK_FALSE(has_note(c, "dB lower"));
    }
    // One side states a frequency, the other none: UNVERIFIED too.
    sub["snr_frequency"] = nullptr;
    {
        const json c = run();
        INFO(notes_of(c));
        CHECK(verdict_of(c, "snr_db") == "unverified");
        CHECK(has_note(c, "the substitute 86 dB at no stated input frequency"));
    }
}
