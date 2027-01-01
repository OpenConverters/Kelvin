// Regression tests for the Qarlos cross-reference audit of 2026-10-24
// (ABT #2029-#2051). Each case reproduces the reported row in miniature.
#include <cmath>
#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "Index.hpp"
#include "CrossRef.hpp"
#include "Select.hpp"
#include "Views.hpp"
#include "TempDir.hpp"
#include "RequireParam.hpp"

using nlohmann::json;
using Catch::Approx;

namespace {
// A substitute spec carries its record's manufacturerInfo.status as `lifecycle_status`
// (null = the record states none); the ranker throws without it (ABT #2432). The value
// passed for each fixture below is its TAS record's status (2026-11-20 lookup), or
// "production" for a synthetic MPN that is in no TAS record (owner 2026-11-20).
json with_status(json spec, json status) {
    spec["lifecycle_status"] = std::move(status);
    return spec;
}
std::string verdict_of(const json& c, const std::string& name) {
    for (const auto& p : c.at("params"))
        if (p.value("name", "") == name) return p.value("verdict", "");
    return "";
}
bool has_note(const json& c, const std::string& needle) {
    if (!c.contains("notes")) return false;
    for (const auto& n : c["notes"])
        if (n.get<std::string>().find(needle) != std::string::npos) return true;
    return false;
}
// Y2 (owner 2026-11-13): the note of the cap a primary rating missing on the ORIGINAL only
// puts on every candidate ("the original's record states no <axis>; the substitute's does ...
// capped below drop_in"). Its cap is the only one these notes name.
const char* kY2CapNote = "; the substitute's does, but nothing holds it to the original's "
                         "requirement there — capped below drop_in";
}  // namespace

// ABT #2045: a nominal-only (or minimum-only) gate threshold is not a maximum.
TEST_CASE("qarlos #2045: vgs_threshold_max is read only from a stated maximum",
          "[qarlos][views]") {
    auto mos = [](json gtv) {
        return json{{"semiconductor", {{"mosfet", {{"manufacturerInfo",
            {{"name", "Infineon"}, {"datasheetInfo", {{"part", {{"partNumber", "BSC028N08NS5"},
                                                                 {"subType", "nChannel"}}},
                {"electrical", {{"drainSourceVoltage", 80.0}, {"continuousDrainCurrent", 100.0},
                                {"onResistance", 0.0028}, {"gateThresholdVoltage", gtv}}}}}}}}}}}};
    };
    auto nominal = kelvin::extract_mosfet(mos({{"nominal", 2.3}}));
    REQUIRE(nominal.has_value());
    // Unknown, not 2.3 — and ABSENT (NaN), not the 0 V the row used to report (Qarlos
    // 2026-11-08).
    CHECK(std::isnan(nominal->vgs_threshold_max));
    auto minimum = kelvin::extract_mosfet(mos({{"minimum", 1.2}}));
    REQUIRE(minimum.has_value());
    CHECK(std::isnan(minimum->vgs_threshold_max));
    auto stated = kelvin::extract_mosfet(mos({{"minimum", 1.2}, {"nominal", 1.8}, {"maximum", 2.35}}));
    REQUIRE(stated.has_value());
    CHECK(stated->vgs_threshold_max == 2.35);
}

TEST_CASE("qarlos #2045: an Rds(on) with no stated Vgs against a stated one is flagged",
          "[qarlos][crossref]") {
    json orig = {{"mpn", "NVMFS4C306NT1G"}, {"vds", 30.0}, {"id", 100.0}, {"rds_on", 0.0034},
                 {"rds_on_vgs", 10.0}};
    json cand = {{"mpn", "BSC028N08NS5"}, {"lifecycle_status", "production"}, {"vds", 80.0}, {"id", 100.0}, {"rds_on", 0.0028}};
    auto r = kelvin::crossref::cross_reference("mosfet", orig, json::array({cand}));
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "rds_on_basis") == "unverified");
    CHECK(has_note(c, "does not state the Vgs its Rds(on)"));
}

// ABT #2030: a three-token LxWxH case code reads its height from the third token.
TEST_CASE("qarlos #2030: LxWxH case codes give the third token as height",
          "[qarlos][dims]") {
    using kelvin::crossref::resolve_dimensions;
    auto a = resolve_dimensions("6.3x6.3x5.8", "capacitor");
    REQUIRE(a.has_value());
    CHECK(*a->length == Approx(6.3e-3));
    CHECK(*a->width == Approx(6.3e-3));
    CHECK(*a->height == Approx(5.8e-3));
    auto b = resolve_dimensions("8x8x11.7", "capacitor");
    REQUIRE(b.has_value());
    CHECK(*b->height == Approx(11.7e-3));
    // the two-token DxL can code still folds as before
    auto c = resolve_dimensions("6.3x11", "capacitor");
    REQUIRE(c.has_value());
    CHECK(*c->length == Approx(6.3e-3));
    CHECK(*c->height == Approx(11e-3));
}

// ABT #2031: a capacitor with an ESR curve and no scalar reads the curve at 100 kHz.
TEST_CASE("qarlos #2031: ESR is interpolated from esrPoints at 100 kHz", "[qarlos][views]") {
    auto cap = [](json esr_points) {
        json elec = {{"capacitance", {{"nominal", 2.2e-8}}}, {"ratedVoltage", 100.0}};
        if (!esr_points.is_null()) elec["esrPoints"] = esr_points;
        return json{{"capacitor", {{"manufacturerInfo", {{"name", "TDK"}, {"reference", "CGA4J2X7R2A223K125AE"},
            {"datasheetInfo", {{"part", {{"technology", "ceramic-class-2"}}}, {"electrical", elec}}}}}}}};
    };
    json curve = {{"xLabel", "Frequency [Hz]"}, {"yLabel", "ESR [Ohm]"},
                  {"xData", {1e3, 99983.69962, 104693.003, 1e6}},
                  {"yData", {48.0, 0.614709973, 0.592105985, 0.1}}};
    auto r = kelvin::extract_capacitor(cap(curve));
    REQUIRE(r.has_value());
    REQUIRE(kelvin::present(r->esr));
    CHECK(r->esr == Approx(0.6146).epsilon(1e-3));
    CHECK(r->esr_frequency == 1e5);
    // a curve that does not reach 100 kHz is not extrapolated
    json short_curve = {{"xData", {1e3, 1e4}}, {"yData", {48.0, 5.0}}};
    auto s = kelvin::extract_capacitor(cap(short_curve));
    REQUIRE(s.has_value());
    CHECK_FALSE(kelvin::present(s->esr));
    CHECK_FALSE(kelvin::present(s->esr_frequency));
}

// ABT #2032: an axial resistor lies flat — length is the length, diameter is W and H.
TEST_CASE("qarlos #2032: an axial resistor's diameter is its width and height", "[qarlos][views]") {
    json env = {{"resistor", {{"manufacturerInfo", {{"name", "Vishay"}, {"reference", "PTF6595K300BZBF"},
        {"datasheetInfo", {{"part", json::object()},
                           {"electrical", {{"resistance", 95300.0}, {"powerRating", 0.5}}},
                           {"mechanical", {{"length", 9.53e-3}, {"diameter", 3.68e-3}}}}}}}}}};
    auto r = kelvin::extract_resistor(env);
    REQUIRE(r.has_value());
    CHECK(r->length_m == Approx(9.53e-3));
    CHECK(r->width_m == Approx(3.68e-3));
    CHECK(r->height_m == Approx(3.68e-3));
}

// ABT #2039: a WARN on a directional parameter counts as a regression for direction.
TEST_CASE("qarlos #2039: a warned Isat makes the direction mixed, not upgrade",
          "[qarlos][crossref]") {
    json orig = {{"mpn", "AMELH6030S-R38MT"}, {"value_si", 0.38e-6}, {"saturation_current", 36.0},
                 {"rated_current", 29.0}, {"dcr", 0.0012}};
    json cand = {{"mpn", "SPM10054T-R47M-HZ"}, {"lifecycle_status", "nrnd"}, {"value_si", 0.38e-6}, {"saturation_current", 34.9},
                 {"rated_current", 36.0}, {"dcr", 0.0008}};
    kelvin::crossref::Options opt;
    opt.check_footprint = false;
    auto r = kelvin::crossref::cross_reference("magnetic", orig, json::array({cand}), opt);
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "saturation_current") == "warn");
    CHECK(c["direction"] == "mixed");
}

// ABT #2042: Isat at 30 % drop is not compared against Isat at 10 % drop as if equal.
TEST_CASE("qarlos #2042: Isat across different drop criteria warns and names both",
          "[qarlos][crossref][isat]") {
    json orig = {{"mpn", "744774218"}, {"value_si", 150e-6}, {"saturation_current", 0.5},
                 {"saturation_points", json::array({{{"percent_drop", 10.0}, {"current", 0.5}}})},
                 {"rated_current", 0.42}};
    json cand = {{"mpn", "VLS5045EX-151M"}, {"lifecycle_status", "production"}, {"value_si", 150e-6}, {"saturation_current", 0.56},
                 {"saturation_points", json::array({{{"percent_drop", 30.0}, {"current", 0.56}}})},
                 {"rated_current", 0.42}};
    kelvin::crossref::Options opt;
    opt.check_footprint = false;
    auto r = kelvin::crossref::cross_reference("magnetic", orig, json::array({cand}), opt);
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "saturation_current") == "warn");
    CHECK(has_note(c, "different criteria"));
    CHECK(c["direction"] == "unknown");
    // the extractor records the criterion of the headline point
    json env = {{"magnetic", {{"manufacturerInfo", {{"name", "TDK"}, {"reference", "VLS5045EX-151M"},
        {"datasheetInfo", {{"electrical", json::array({{{"inductance", {{"nominal", 150e-6}}},
            {"saturationCurrentPeak", 0.56},
            {"saturationCurrents", json::array({{{"percentInductanceDrop", 30.0}, {"current", 0.56}}})}}})}}}}}}}};
    auto row = kelvin::extract_magnetic(env);
    REQUIRE(row.has_value());
    CHECK(row->saturation_percent_drop == 30.0);
}

// ABT #2029: a known original height against an unknown candidate height is reported
// UNVERIFIED with a note. Height is a secondary axis (owner, 2026-11-09): no cap any more.
TEST_CASE("qarlos #2029: unknown candidate height on a magnetic is unverified and noted",
          "[qarlos][crossref][dims]") {
    json orig = {{"mpn", "LQH2HPH100MGR"}, {"value_si", 10e-6}, {"saturation_current", 0.6},
                 {"rated_current", 0.5}, {"length_m", 2.5e-3}, {"width_m", 2.0e-3},
                 {"height_m", 1.0e-3}};
    json cand = {{"mpn", "VLS252012HBX-100M-1"}, {"lifecycle_status", "production"}, {"value_si", 10e-6}, {"saturation_current", 0.7},
                 {"rated_current", 0.6}, {"length_m", 2.5e-3}, {"width_m", 2.0e-3}};
    auto r = kelvin::crossref::cross_reference("magnetic", orig, json::array({cand}));
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "height") == "unverified");
    CHECK(c["grade"] == "drop_in");  // owner 2026-11-09: height is secondary, no cap
    CHECK(has_note(c, "states no height"));
}

// ABT #2033 / #2046: a timing device's operating-temperature range is extracted and compared.
TEST_CASE("qarlos #2033/#2046: timing temperature range is extracted and gates",
          "[qarlos][views][crossref]") {
    json env = {{"timeBase", {{"oscillator", {{"manufacturerInfo", {{"name", "TXC CORPORATION"},
        {"reference", "7V-25.000MAKV-T"},
        {"datasheetInfo", {{"electrical", {{"frequency", 25e6}, {"technology", "quartzCrystal"}}},
                           {"thermal", {{"operatingTemperature", {{"minimum", -40.0}, {"maximum", 125.0}}}}}}}}}}}}}};
    auto row = kelvin::extract_timing(env);
    REQUIRE(row.has_value());
    CHECK(row->temp_min_c == -40.0);
    CHECK(row->temp_max_c == 125.0);

    json orig = {{"mpn", "7V-25.000MAKV-T"}, {"subtype", "oscillator"}, {"technology", "quartzCrystal"},
                 {"frequency", 25e6}, {"temp_min_C", -40.0}, {"temp_max_C", 125.0}};
    json narrow = {{"mpn", "FA-238 25.0000MD-AJ0"}, {"lifecycle_status", nullptr}, {"subtype", "oscillator"},
                   {"technology", "quartzCrystal"}, {"frequency", 25e6},
                   {"temp_min_C", -20.0}, {"temp_max_C", 70.0}};
    auto r = kelvin::crossref::cross_reference("timeBase", orig, json::array({narrow}));
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "temp_max_C") == "fail");
    CHECK(c["grade"] == "major_review");
    CHECK(c["direction"] == "downgrade");
    CHECK(has_note(c, "rated only to +70"));
}

// ── TVS / ESD (ABT #2034, #2036, #2038, #2040, #2041, #2047-#2051) ───────────
namespace {
json tvs_env(const std::string& mpn, json elec, json extra_di = json::object()) {
    json di = {{"part", {{"partNumber", mpn}, {"subType", "tvs"}}}, {"electrical", elec}};
    for (auto& [k, v] : extra_di.items()) di[k] = v;
    return {{"semiconductor", {{"diode", {{"manufacturerInfo",
        {{"name", "Littelfuse"}, {"reference", mpn}, {"datasheetInfo", di}}}}}}}};
}
json tvs(const std::string& mpn, double standoff) {
    return {{"mpn", mpn}, {"technology", "tvs"}, {"vrrm", standoff}};
}
}  // namespace

// #2047: a TVS's working rating is its standoff, never the reverseVoltage some importers
// filled with the breakdown maximum. The surge specs are extracted with their waveforms.
TEST_CASE("qarlos #2047: tvs vrrm is the standoff; surge specs carry their waveform",
          "[qarlos][views]") {
    auto row = kelvin::extract_diode(tvs_env("P6KE180A",
        {{"standoffVoltage", 180.0}, {"reverseVoltage", 221.0},
         {"peakPulsePower", 600.0}, {"peakPulsePowerWaveform", "10/1000"},
         {"peakPulseCurrent", 2.1}, {"clampingVoltage", 290.0}, {"clampingCurrent", 2.1},
         {"clampingWaveform", "10/1000"}, {"junctionCapacitance", 5e-11}}));
    REQUIRE(row.has_value());
    CHECK(row->vrrm_rated == 180.0);
    CHECK(row->peak_pulse_power == 600.0);
    CHECK(row->peak_pulse_power_waveform == "10/1000");
    CHECK(row->peak_pulse_current == 2.1);
    CHECK(row->peak_pulse_current_waveform.empty());
    CHECK(row->clamping_voltage == 290.0);
    CHECK(row->junction_capacitance == 5e-11);
    CHECK_FALSE(row->provenance_retracted);
}

// #2036 / #2041 / #2048: surge ratings are compared at equal waveforms and a shortfall
// is a regression; an unstated or different waveform is unverified and caps the grade.
TEST_CASE("qarlos #2036/#2041/#2048: peak pulse power compared at equal waveforms only",
          "[qarlos][crossref]") {
    json orig = tvs("15KP30A", 30.0);
    orig.update({{"peak_pulse_power", 15000.0}, {"peak_pulse_power_waveform", "10/1000"},
                 {"peak_pulse_current", 296.0}, {"peak_pulse_current_waveform", "10/1000"}});
    json weak = with_status(tvs("SMAJ30A", 30.0), "production");
    weak.update({{"peak_pulse_power", 400.0}, {"peak_pulse_power_waveform", "10/1000"},
                 {"peak_pulse_current", 8.3}, {"peak_pulse_current_waveform", "10/1000"}});
    json other_wf = with_status(tvs("SMBJ30A", 30.0), "production");
    other_wf.update({{"peak_pulse_power", 20000.0}, {"peak_pulse_power_waveform", "8/20"}});
    auto r = kelvin::crossref::cross_reference("diode", orig, json::array({weak, other_wf}));
    const json* w = nullptr; const json* o = nullptr;
    for (const auto& c : r["candidates"]) (c["mpn"] == "SMAJ30A" ? w : o) = &c;
    REQUIRE(w); REQUIRE(o);
    CHECK(verdict_of(*w, "peak_pulse_power") == "fail");
    CHECK(verdict_of(*w, "peak_pulse_current") == "fail");
    CHECK((*w)["grade"] == "major_review");
    CHECK((*w)["direction"] == "downgrade");
    CHECK((*w)["status"] != "no_substitute");  // a demotion, not a hard reject
    CHECK(has_note(*w, "peak pulse power 400 W against the original's 15000 W at 10/1000 us"));
    CHECK(verdict_of(*o, "peak_pulse_power") == "unverified");
    CHECK(verdict_of(*o, "peak_pulse_current") == "unverified");
    CHECK((*o)["grade"] == "major_review");
    CHECK((*o)["direction"] == "unknown");  // the surge axis went unweighed
    CHECK(has_note(*o, "different or unstated impulses"));
}

// #2034: a higher standoff is not an upgrade; a breakdown window above the original's warns.
TEST_CASE("qarlos #2034: higher standoff is no upgrade; breakdown window above warns",
          "[qarlos][crossref]") {
    json orig = tvs("SMBJ5.0A", 5.0);
    orig.update({{"vz_min_V", 6.4}, {"vz_max_V", 7.0}});
    json high = with_status(tvs("SMBJ12A", 12.0), "production");
    high.update({{"vz_min_V", 13.3}, {"vz_max_V", 14.7}});
    auto r = kelvin::crossref::cross_reference("diode", orig, json::array({high}));
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "vrrm") == "pass");
    CHECK(verdict_of(c, "breakdown_window") == "warn");
    CHECK(c["direction"] == "downgrade");
    CHECK(c["grade"] != "drop_in");
    CHECK(has_note(c, "protection level rises"));
    // Without the breakdown data the standoff alone may not read as an upgrade either:
    // within the 10 % band it is equivalent, beyond it a WARN capped at minor_review.
    auto r2 = kelvin::crossref::cross_reference("diode", tvs("SMBJ5.0A", 5.0),
                                                json::array({with_status(tvs("SMBJ5.0B", 5.4), "production")}));
    CHECK(r2["candidates"][0]["direction"] == "equivalent");
    CHECK(verdict_of(r2["candidates"][0], "standoff_band") == "");
}

TEST_CASE("qarlos #2034: standoff more than 10 % above the original's warns",
          "[qarlos][crossref]") {
    json orig = {{"mpn", "SP0518CAAT"}, {"lifecycle_status", "obsolete"}, {"technology", "esd"}, {"vrrm", 5.5}, {"case_code", "SOD-323"}};
    json cand = {{"mpn", "SD12T1G"}, {"lifecycle_status", "production"}, {"technology", "esd"}, {"vrrm", 12.0}, {"case_code", "SOD-323"}};
    auto r = kelvin::crossref::cross_reference("diode", orig, json::array({cand}));
    const json& c = r["candidates"][0];
    // Owner, 2026-11-13 (approved assertion change): the 1.5x standoff FAIL extends to ESD
    // originals, and 12 V against 5.5 V is 2.18x — FAIL, major_review (was WARN, minor_review).
    CHECK(verdict_of(c, "standoff_band") == "fail");
    CHECK(verdict_of(c, "vrrm") == "pass");
    CHECK(c["grade"] == "major_review");
    CHECK(c["status"] != "no_substitute");
    CHECK(has_note(c, "standoff 12 V against the original's 5.5 V"));
}

TEST_CASE("ESD standoff between 1.1x and 1.5x the original's still warns",
          "[qarlos][crossref][dec-1113]") {
    // Boundary for the owner's 2026-11-13 extension of the 1.5x standoff FAIL to ESD originals.
    json orig = {{"mpn", "ESD-O"}, {"technology", "esd"}, {"vrrm", 5.5}, {"case_code", "SOD-323"}};
    json cand = {{"mpn", "ESD-C"}, {"lifecycle_status", "production"}, {"technology", "esd"}, {"vrrm", 7.5}, {"case_code", "SOD-323"}};
    const json c = kelvin::crossref::cross_reference("diode", orig, json::array({cand}))["candidates"][0];
    CHECK(verdict_of(c, "standoff_band") == "warn");
    CHECK(c["grade"] == "minor_review");
}

// #2040 / #2049: clamping voltage compared at equal waveforms; #2050: Cj compared.
TEST_CASE("qarlos #2040/#2049/#2050: clamping voltage and junction capacitance are compared",
          "[qarlos][crossref]") {
    json orig = tvs("P4KE300A", 256.0);
    orig.update({{"clamping_voltage", 414.0}, {"clamping_waveform", "10/1000"},
                 {"junction_capacitance", 1.2e-12}});
    json cand = with_status(tvs("SMAJ300A", 300.0), "production");
    cand.update({{"clamping_voltage", 602.0}, {"clamping_waveform", "10/1000"},
                 {"junction_capacitance", 9e-11}});
    auto r = kelvin::crossref::cross_reference("diode", orig, json::array({cand}));
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "clamping_voltage") == "fail");
    CHECK(verdict_of(c, "junction_capacitance") == "fail");
    CHECK(c["grade"] == "major_review");
    CHECK(c["direction"] == "downgrade");
    CHECK(has_note(c, "clamping voltage 602 V"));
    // An unstated clamping waveform leaves it unverified, without capping the grade.
    json nowf = with_status(tvs("SMAJ300A", 300.0), "production");
    nowf["clamping_voltage"] = 300.0;
    auto r2 = kelvin::crossref::cross_reference("diode", orig, json::array({nowf}));
    CHECK(verdict_of(r2["candidates"][0], "clamping_voltage") == "unverified");
}

// #2038 / #2049: polarity decoded from the classic series order code.
TEST_CASE("qarlos #2038/#2049: unidirectional for bidirectional fails; unknown is unverified",
          "[qarlos][crossref]") {
    using kelvin::crossref::TvsPolarity;
    using kelvin::crossref::tvs_polarity_from_mpn;
    CHECK(tvs_polarity_from_mpn("15KP30CA") == TvsPolarity::Bi);
    CHECK(tvs_polarity_from_mpn("3KP210C") == TvsPolarity::Bi);
    CHECK(tvs_polarity_from_mpn("1.5KE30CA") == TvsPolarity::Bi);
    CHECK(tvs_polarity_from_mpn("SMBJ5.0CA-13-F") == TvsPolarity::Bi);
    CHECK(tvs_polarity_from_mpn("30KPA39A-HRA") == TvsPolarity::Uni);
    CHECK(tvs_polarity_from_mpn("SMAJ26A") == TvsPolarity::Uni);
    CHECK(tvs_polarity_from_mpn("SMBJ15-E3/52") == TvsPolarity::Uni);
    CHECK(tvs_polarity_from_mpn("PTVS3-380C-TH") == TvsPolarity::Unknown);
    CHECK(tvs_polarity_from_mpn("SM5S40ATHE3/I") == TvsPolarity::Unknown);

    json orig = tvs("15KP30CA", 30.0);
    auto r = kelvin::crossref::cross_reference(
        "diode", orig, json::array({with_status(tvs("SMAJ30A", 30.0), "production"), with_status(tvs("PTVS3-380C", 30.0), "obsolete"),
                                    with_status(tvs("SMCJ30CA", 30.0), "production")}));
    for (const auto& c : r["candidates"]) {
        if (c["mpn"] == "SMAJ30A") {
            CHECK(verdict_of(c, "polarity") == "fail");
            CHECK(c["grade"] == "major_review");
            CHECK(has_note(c, "unidirectional substitute for a bidirectional original"));
        } else if (c["mpn"] == "PTVS3-380C") {
            CHECK(verdict_of(c, "polarity") == "unverified");
            CHECK(has_note(c, "confirm it clamps both polarities"));
        } else {
            CHECK(verdict_of(c, "polarity") == "pass");
        }
    }
}

// Owner 2026-11-13: the 5KSMC series decodes too (...CAH bi, ...AH uni). 30KPA72CA-B ->
// 5KSMC75AH and 5.0SMDJ70CA-T7 -> 5KSMC70AH passed with no polarity mismatch.
TEST_CASE("qarlos 2026-11-13: 5KSMC polarity decodes; uni 5KSMC fails a bidirectional original",
          "[qarlos][crossref]") {
    using kelvin::crossref::TvsPolarity;
    using kelvin::crossref::tvs_polarity_from_mpn;
    CHECK(tvs_polarity_from_mpn("5KSMC75AH") == TvsPolarity::Uni);
    CHECK(tvs_polarity_from_mpn("5KSMC75CAH") == TvsPolarity::Bi);
    CHECK(tvs_polarity_from_mpn("5KSMC10AH") == TvsPolarity::Uni);
    CHECK(tvs_polarity_from_mpn("5KSMC10CAH") == TvsPolarity::Bi);
    for (auto [o, s, v] : {std::tuple{"30KPA72CA-B", "5KSMC75AH", 72.0},
                           std::tuple{"5.0SMDJ70CA-T7", "5KSMC70AH", 70.0}}) {
        auto r = kelvin::crossref::cross_reference(
            "diode", tvs(o, v), json::array({with_status(tvs(s, v), "production")}));
        const json& c = r["candidates"][0];
        CHECK(verdict_of(c, "polarity") == "fail");
        CHECK(c["grade"] == "major_review");
        CHECK(has_note(c, "unidirectional substitute for a bidirectional original"));
    }
}

// Qarlos r23 (seeds 30629280, 30524551): Taiwan Semiconductor's 1V5KE series (its 1.5KE)
// carries the same grade letter — 1V5KE120A "Unidirectional", 1V5KE170CA "Bidirectional"
// per the records' own descriptions — but was not decoded, so 30KPA144A-HR (uni) took
// 1V5KE170CA (bi) with polarity only 'unverified'. Standoffs from the records (144 V / 145 V).
TEST_CASE("qarlos r23: 1V5KE polarity decodes; bi 1V5KE fails a unidirectional original",
          "[qarlos][crossref]") {
    using kelvin::crossref::TvsPolarity;
    using kelvin::crossref::tvs_polarity_from_mpn;
    CHECK(tvs_polarity_from_mpn("1V5KE120A") == TvsPolarity::Uni);
    CHECK(tvs_polarity_from_mpn("1V5KE170CA") == TvsPolarity::Bi);
    // V as the decimal point: not read, stays unknown.
    CHECK(tvs_polarity_from_mpn("1V5KE6V8CA") == TvsPolarity::Unknown);
    auto r = kelvin::crossref::cross_reference("diode", tvs("30KPA144A-HR", 144.0),
                                               json::array({with_status(tvs("1V5KE170CA", 145.0), "production")}));
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "polarity") == "fail");
    CHECK(c["grade"] == "major_review");
}

// Qarlos r29 (seed 33561692): Taiwan Semiconductor's SMF26AH (record: "Unidirectional", standoff
// 26 V) came back with its polarity unreadable. SMF decodes with the strict grade grammar
// (A uni, CA bi); onsemi's SMF05CT1G ESD array (an 'esd' record, SC-88) is NOT read as 'C' = bi.
TEST_CASE("qarlos r29: SMF polarity decodes strictly; Littelfuse SMF26CA fails TSC SMF26AH",
          "[qarlos][crossref]") {
    using kelvin::crossref::TvsPolarity;
    using kelvin::crossref::tvs_polarity_from_mpn;
    CHECK(tvs_polarity_from_mpn("SMF26AH") == TvsPolarity::Uni);
    CHECK(tvs_polarity_from_mpn("SMF26A") == TvsPolarity::Uni);
    CHECK(tvs_polarity_from_mpn("SMF26CA") == TvsPolarity::Bi);
    CHECK(tvs_polarity_from_mpn("SMF05CT1G") == TvsPolarity::Unknown);
    CHECK(tvs_polarity_from_mpn("SMF05T1G") == TvsPolarity::Unknown);
    CHECK(tvs_polarity_from_mpn("SMF10VTR") == TvsPolarity::Unknown);
    CHECK(tvs_polarity_from_mpn("SMF4L10A") == TvsPolarity::Unknown);
    CHECK(tvs_polarity_from_mpn("SMFE100CA") == TvsPolarity::Unknown);
    auto r = kelvin::crossref::cross_reference(
        "diode", tvs("SMF26AH", 26.0), json::array({with_status(tvs("SMF26CA", 26.0), "production"), with_status(tvs("SMF26A", 26.0), "production")}));
    for (const auto& c : r["candidates"]) {
        if (c["mpn"] == "SMF26CA") {
            CHECK(verdict_of(c, "polarity") == "fail");
            CHECK(c["grade"] == "major_review");
        } else {
            CHECK(verdict_of(c, "polarity") == "pass");
        }
    }
}

// #2035: a record whose every provenance entry is retracted verifies nothing.
TEST_CASE("qarlos #2035: all-retracted provenance is flagged and verifies nothing",
          "[qarlos][views][crossref]") {
    json retracted = json::array({{{"source", "manufacturerParametric"}, {"retracted", true}}});
    json mixed = json::array({{{"source", "a"}, {"retracted", true}}, {{"source", "b"}}});
    CHECK(kelvin::all_provenance_retracted(
        tvs_env("VLIN1626-02G", {{"standoffVoltage", 16.0}}, {{"provenance", retracted}})));
    CHECK_FALSE(kelvin::all_provenance_retracted(
        tvs_env("X", {{"standoffVoltage", 16.0}}, {{"provenance", mixed}})));
    CHECK_FALSE(kelvin::all_provenance_retracted(tvs_env("X", {{"standoffVoltage", 16.0}})));
    CHECK(kelvin::all_provenance_retracted(json{{"capacitor", {{"manufacturerInfo",
        {{"datasheetInfo", {{"provenance", retracted}}}}}}}}));

    json orig = {{"mpn", "SP0518CAAT"}, {"lifecycle_status", "obsolete"}, {"technology", "esd"}, {"vrrm", 5.5}, {"case_code", "SOD-323"}};
    json cand = {{"mpn", "VLIN1626-02G"}, {"lifecycle_status", "production"}, {"technology", "esd"}, {"vrrm", 5.5},
                 {"case_code", "SOD-323"}, {"provenance_retracted", true}};
    auto r = kelvin::crossref::cross_reference("diode", orig, json::array({cand}));
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "vrrm") == "unverified");
    CHECK(c["grade"] == "major_review");
    CHECK(c["status"] == "partial");
    CHECK(c["direction"] == "unknown");
    CHECK(has_note(c, "retracted"));
    // As the original: the result is not a verified one.
    json o2 = cand; json c2 = orig;
    auto r2 = kelvin::crossref::cross_reference("diode", o2, json::array({c2}));
    CHECK(r2["original_verified"] == false);
    CHECK(r2["candidates"][0]["status"] == "partial");
}

// ── Qarlos audit of 2026-11-08 ───────────────────────────────────────────────

namespace {
json mosfet_env(const char* mpn, const char* channel, json elec) {
    json part = {{"partNumber", mpn}, {"subType", channel}};
    return json{{"semiconductor", {{"mosfet", {{"manufacturerInfo",
        {{"name", "Vendor"}, {"reference", mpn}, {"status", "production"},
         {"datasheetInfo", {{"part", part}, {"electrical", elec}}}}}}}}}};
}
}  // namespace

// A threshold with no stated worst-case bound, and a record with no Qg, are ABSENT in the
// row (NaN -> browse null -> ranker UNVERIFIED), never 0. Seen on SQSA82CENW (nominal 5 V
// only), BSC020N04LS (nominal 2 V), IGO60R040D1 (GaN, nominal only) and others in 5 of 5
// runs: the row reported vgs_threshold_max = 0 V.
TEST_CASE("qarlos 2026-11-08: absent threshold and Qg are absent in the MOSFET row, not 0",
          "[qarlos][views]") {
    json base = {{"drainSourceVoltage", 100.0}, {"continuousDrainCurrent", 20.0},
                 {"onResistance", 0.01}};
    json nominal = base;
    nominal["gateThresholdVoltage"] = {{"nominal", 5.0}};
    auto r = kelvin::extract_mosfet(mosfet_env("SQSA82CENW", "nChannel", nominal));
    REQUIRE(r.has_value());
    CHECK(std::isnan(r->vgs_threshold_max));
    CHECK(std::isnan(r->qg_total));           // no totalGateCharge key
    CHECK(r->evidence_incomplete());          // an absent Qg is still incomplete evidence
    json max_only = base;
    max_only["gateThresholdVoltage"] = {{"maximum", 3.5}};
    max_only["totalGateCharge"] = 4.2e-8;
    auto m = kelvin::extract_mosfet(mosfet_env("X", "nChannel", max_only));
    REQUIRE(m.has_value());
    CHECK(m->vgs_threshold_max == 3.5);
    CHECK(m->qg_total == Approx(4.2e-8));
    // P-channel nominal-only: no stated bound either.
    json p_nom = base;
    p_nom["drainSourceVoltage"] = -40.0;
    p_nom["gateThresholdVoltage"] = {{"nominal", -2.0}};
    auto p = kelvin::extract_mosfet(mosfet_env("SQJ409EP", "pChannel", p_nom));
    REQUIRE(p.has_value());
    CHECK(std::isnan(p->vgs_threshold_max));
}

// DMP1011LFV (AEC-Q101) against SQ4153EY, whose TAS record states no qualification: the
// substitute's grade is UNKNOWN, not "commercial".
TEST_CASE("qarlos 2026-11-08: a MOSFET with no stated qualification is unknown-grade, not commercial",
          "[qarlos][crossref]") {
    json orig = {{"mpn", "DMP1011LFV"}, {"vds", 12.0}, {"id", 10.0}, {"rds_on", 0.01},
                 {"technology", "Si"}, {"qualification", "Automotive (AEC-Q101)"}};
    json silent = {{"mpn", "SQ4153EY"}, {"lifecycle_status", "production"}, {"vds", 12.0}, {"id", 25.0}, {"rds_on", 0.008},
                   {"technology", "Si"}, {"qualification", ""}};
    json market = silent;
    market["mpn"] = "MARKET1";
    market["lifecycle_status"] = "production";
    market["qualification"] = "Automotive";
    json stated = silent;
    stated["mpn"] = "INDUSTRIAL1";
    stated["lifecycle_status"] = "production";
    stated["qualification"] = "Industrial";
    auto r = kelvin::crossref::cross_reference("mosfet", orig,
                                               json::array({silent, market, stated}));
    const json* cs = nullptr; const json* cm = nullptr; const json* ci = nullptr;
    for (const auto& c : r["candidates"]) {
        if (c["mpn"] == "SQ4153EY") cs = &c;
        if (c["mpn"] == "MARKET1") cm = &c;
        if (c["mpn"] == "INDUSTRIAL1") ci = &c;
    }
    REQUIRE(cs); REQUIRE(cm); REQUIRE(ci);
    CHECK(verdict_of(*cs, "automotive_grade") == "unverified");
    CHECK_FALSE(has_note(*cs, "substitute is commercial"));
    CHECK(has_note(*cs, "states no qualification"));
    CHECK((*cs)["status"] == "partial");     // not a drop-in on the record's word
    // "Automotive" names a market, not AEC-Q: unknown too, never "commercial".
    CHECK(verdict_of(*cm, "automotive_grade") == "unverified");
    CHECK_FALSE(has_note(*cm, "substitute is commercial"));
    // A STATED non-automotive grade is still a fail.
    CHECK(verdict_of(*ci, "automotive_grade") == "fail");
    CHECK(has_note(*ci, "substitute is commercial"));
}

// ── Qarlos audit of 2026-11-08: magnetics + capacitors ───────────────────────

// PL8132NLT (iNRCORE) states only a rated current (2.7 A); VLCF4020T-270MR48 states only an
// Isat (0.48 A). Neither like-for-like compare had both operands, so both axes came back
// unverified and the row was graded minor_review (run2 seed 20263126). A substitute that
// saturates below the original's rated current is saturated at a current the original is
// specified to carry: that is a regression, not an unknown.
TEST_CASE("qarlos 2026-11-08: Isat below the original's rated current fails the magnetic",
          "[qarlos][crossref][isat]") {
    // spec blocks exactly as web/src/crossref.js builds them from the two shard rows
    json orig = {{"mpn", "PL8132NLT"}, {"value_si", 2.91e-5}, {"rated_current", 2.7}};
    json cand = {{"mpn", "VLCF4020T-270MR48"}, {"lifecycle_status", "production"}, {"value_si", 2.7e-5},
                 {"saturation_current", 0.48}, {"dcr", 0.496}};
    kelvin::crossref::Options opt;
    opt.check_footprint = false;
    auto r = kelvin::crossref::cross_reference("magnetic", orig, json::array({cand}), opt);
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "saturation_current") == "fail");
    CHECK(c["grade"] == "major_review");
    CHECK(c["direction"] == "downgrade");
    CHECK(has_note(c, "saturates below the original's rated current"));
    CHECK_FALSE(has_note(c, "could not be weighed"));

    // just under the rating (inside the 0.9 tolerance) warns
    json near = cand;
    near["saturation_current"] = 2.6;
    auto rn = kelvin::crossref::cross_reference("magnetic", orig, json::array({near}), opt);
    CHECK(verdict_of(rn["candidates"][0], "saturation_current") == "warn");

    // at or above the rating proves nothing about the original's own Isat: still unverified,
    // still direction-blind (the one-way rule is not an equivalence)
    json above = cand;
    above["saturation_current"] = 3.0;
    auto ra = kelvin::crossref::cross_reference("magnetic", orig, json::array({above}), opt);
    CHECK(verdict_of(ra["candidates"][0], "saturation_current") == "unverified");
    CHECK(has_note(ra["candidates"][0], "could not be weighed"));

    // the substitute is read at its most lenient stated criterion: a 10 % figure below the
    // rating does not fail a part whose 30 % figure clears it
    json pts = cand;
    pts["saturation_current"] = 2.0;
    pts["saturation_points"] = json::array({{{"percent_drop", 10.0}, {"current", 2.0}},
                                            {{"percent_drop", 30.0}, {"current", 2.9}}});
    auto rp = kelvin::crossref::cross_reference("magnetic", orig, json::array({pts}), opt);
    CHECK(verdict_of(rp["candidates"][0], "saturation_current") == "unverified");
}

// Run5 seed 20300704: BWVS00606045150T00 states Isat 3.06 A with no drop criterion;
// MSS6132T-123MLC states 1.3 / 1.5 / 1.7 A at 10 / 20 / 30 %. The 1.9x criterion band
// excused the 1.5 A headline, so the part was warned and graded minor_review. Wherever in
// the 10-30 % span the original's criterion lies, the substitute delivers at most 1.7 A.
TEST_CASE("qarlos 2026-11-08 r3: an unknown-basis Isat is held against the substitute's whole curve",
          "[qarlos][crossref][isat]") {
    json orig = {{"mpn", "BWVS00606045150T00"}, {"value_si", 1.5e-5}, {"saturation_current", 3.06},
                 {"rated_current", 1.98}, {"dcr", 0.08}};
    json mss = {{"mpn", "MSS6132T-123MLC"}, {"value_si", 1.2e-5}, {"saturation_current", 1.5},
                {"saturation_points", json::array({{{"percent_drop", 10.0}, {"current", 1.3}},
                                                   {{"percent_drop", 20.0}, {"current", 1.5}},
                                                   {{"percent_drop", 30.0}, {"current", 1.7}}})},
                {"rated_current", 1.98}, {"dcr", 0.079}};
    kelvin::crossref::Options opt;
    opt.check_footprint = false;
    auto r = kelvin::crossref::cross_reference("magnetic", orig, json::array({mss}), opt);
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "saturation_current") == "fail");
    CHECK(c["grade"] == "no_substitute");  // Isat is a hard gate for magnetics

    // A substitute whose 30 % figure clears the original keeps the band: still uncertain.
    json close = mss;
    close["mpn"] = "CLOSE";
    close["lifecycle_status"] = "production";
    close["saturation_points"][2]["current"] = 2.9;
    auto rc = kelvin::crossref::cross_reference("magnetic", orig, json::array({close}), opt);
    CHECK(verdict_of(rc["candidates"][0], "saturation_current") == "warn");

    // A curve that stops short of 30 % does not bound the original's criterion: band rules.
    json short_curve = mss;
    short_curve["mpn"] = "SHORT";
    short_curve["lifecycle_status"] = "production";
    short_curve["saturation_points"] = json::array({{{"percent_drop", 10.0}, {"current", 1.7}}});
    auto rs = kelvin::crossref::cross_reference("magnetic", orig, json::array({short_curve}), opt);
    CHECK(verdict_of(rs["candidates"][0], "saturation_current") == "warn");

    // Mirror: a based original (10 % figure 3.06 A) against an unknown-basis 1.5 A substitute.
    json based = orig;
    based["saturation_points"] = json::array({{{"percent_drop", 10.0}, {"current", 3.06}}});
    json bare = {{"mpn", "BARE"}, {"lifecycle_status", "production"}, {"value_si", 1.5e-5}, {"saturation_current", 1.5},
                 {"rated_current", 1.98}, {"dcr", 0.08}};
    auto rm = kelvin::crossref::cross_reference("magnetic", based, json::array({bare}), opt);
    CHECK(verdict_of(rm["candidates"][0], "saturation_current") == "fail");
}

// EEEHC0J221XP (Panasonic) states its range as thermal.operatingTemperature, the PEAS key;
// the extractor read only CAS's thermal.temperature, so the -40..105 C range was dropped and
// 85 C substitutes got no temperature verdict (run3 seed 20264135).
TEST_CASE("qarlos 2026-11-08: capacitor temperature range is read from operatingTemperature too",
          "[qarlos][views][crossref]") {
    auto cap = [](json thermal) {
        return json{{"capacitor", {{"manufacturerInfo", {{"name", "Panasonic"},
            {"reference", "EEEHC0J221XP"}, {"status", "production"},
            {"datasheetInfo", {{"part", {{"technology", "aluminum-electrolytic-wet"}}},
                {"electrical", {{"capacitance", {{"nominal", 220e-6}}}, {"ratedVoltage", 6.3}}},
                {"thermal", thermal}}}}}}}};
    };
    auto pea = kelvin::extract_capacitor(
        cap({{"operatingTemperature", {{"minimum", -40.0}, {"maximum", 105.0}}}}));
    REQUIRE(pea.has_value());
    CHECK(pea->temp_min_c == -40.0);
    CHECK(pea->temp_max_c == 105.0);

    auto cas = kelvin::extract_capacitor(cap({{"temperature", {{"minimum", -55.0}, {"maximum", 85.0}}}}));
    REQUIRE(cas.has_value());
    CHECK(cas->temp_min_c == -55.0);
    CHECK(cas->temp_max_c == 85.0);

    // both keys stating the same range: read once
    auto both = kelvin::extract_capacitor(
        cap({{"temperature", {{"minimum", -55.0}, {"maximum", 105.0}}},
             {"operatingTemperature", {{"minimum", -55.0}, {"maximum", 105.0}}}}));
    REQUIRE(both.has_value());
    CHECK(both->temp_min_c == -55.0);
    CHECK(both->temp_max_c == 105.0);

    // contradicting ends are not silently resolved; a stated end on one key only is kept
    auto clash = kelvin::extract_capacitor(
        cap({{"temperature", {{"maximum", 85.0}}},
             {"operatingTemperature", {{"minimum", -40.0}, {"maximum", 105.0}}}}));
    REQUIRE(clash.has_value());
    CHECK(clash->temp_min_c == -40.0);
    CHECK(std::isnan(clash->temp_max_c));

    // and the range now gates: an 85 C substitute for the 105 C original fails temp_max_C
    json orig = {{"mpn", "EEEHC0J221XP"}, {"value_si", 220e-6}, {"voltage", 6.3},
                 {"technology", "aluminum-electrolytic-wet"},
                 {"temp_min_C", pea->temp_min_c}, {"temp_max_C", pea->temp_max_c}};
    json sub = {{"mpn", "MAL202124221E3"}, {"lifecycle_status", "production"}, {"value_si", 220e-6}, {"voltage", 6.3},
                {"technology", "aluminum-electrolytic-wet"}, {"temp_min_C", -40.0},
                {"temp_max_C", 85.0}};
    kelvin::crossref::Options opt;
    opt.check_footprint = false;
    auto r = kelvin::crossref::cross_reference("capacitor", orig, json::array({sub}), opt);
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "temp_max_C") == "fail");
    CHECK(c["direction"] == "downgrade");
}

namespace {
json xo(const std::string& mpn, std::optional<double> vmin, std::optional<double> vmax) {
    // The spec web/src/crossref.js builds for a timing row (supply_min_V / supply_max_V
    // from vsupply_min / vsupply_max, null when unstated).
    json o = {{"mpn", mpn}, {"subtype", "oscillator"}, {"technology", "crystalOscillator"},
              {"frequency", 644531250.0}, {"output_type", "lvds"}};
    o["supply_min_V"] = vmin ? json(*vmin) : json(nullptr);
    o["supply_max_V"] = vmax ? json(*vmax) : json(nullptr);
    return o;
}
const json* cand_by_mpn(const json& r, const std::string& mpn) {
    for (const auto& c : r["candidates"])
        if (c.value("mpn", "") == mpn) return &c;
    return nullptr;
}
}  // namespace

// EG-2121CA 644.53125M-LGPAL3 (EPSON, fixed 2.5 V) took 3.3 V and 1.8 V XOs as
// minor_review / upgrade (seed 20264135). The substitute's supply range must COVER the
// original's, with no warn band; unknown is unverified.
TEST_CASE("qarlos 2026-11-08: oscillator supply range must cover the original's",
          "[qarlos][crossref]") {
    const json orig = xo("EG-2121CA 644.53125M-LGPAL3", 2.5, 2.5);
    json cands = json::array({xo("ASG2-D-V-A-644.53125MHZ", 3.3, 3.3), xo("XO-18", 1.8, 1.8),
                              xo("XO-27", 2.7, 2.7), xo("XO-24", 2.4, 2.4),
                              with_status(xo("XO-WIDE", 2.25, 2.75), "production"),
                              with_status(xo("XO-NOSUPPLY", std::nullopt, std::nullopt), "production")});
    auto r = kelvin::crossref::cross_reference("timeBase", orig, cands);

    const json* c33 = cand_by_mpn(r, "ASG2-D-V-A-644.53125MHZ");
    REQUIRE(c33);
    CHECK(verdict_of(*c33, "supply_min_V") == "fail");
    // Owner decision 2026-11-13: a supply range that does not cover the original's is
    // REJECTED (was capped at major_review). Fixture unchanged; only the expected grade.
    CHECK((*c33)["grade"] == "no_substitute");
    CHECK(has_note(*c33, "the original runs from 2.5 V, the substitute from 3.3 V"));

    const json* c18 = cand_by_mpn(r, "XO-18");
    REQUIRE(c18);
    CHECK(verdict_of(*c18, "supply_max_V") == "fail");
    CHECK((*c18)["grade"] == "no_substitute");  // owner 2026-11-13, as above

    // Inside the analog family's old 0.3 V / 10 % warn bands: still a different rail.
    const json* c27 = cand_by_mpn(r, "XO-27");
    REQUIRE(c27);
    CHECK(verdict_of(*c27, "supply_min_V") == "fail");
    const json* c24 = cand_by_mpn(r, "XO-24");
    REQUIRE(c24);
    CHECK(verdict_of(*c24, "supply_max_V") == "fail");

    const json* wide = cand_by_mpn(r, "XO-WIDE");
    REQUIRE(wide);
    CHECK(verdict_of(*wide, "supply_min_V") == "pass");
    CHECK(verdict_of(*wide, "supply_max_V") == "pass");
    CHECK_FALSE(has_note(*wide, "supply range"));

    const json* none = cand_by_mpn(r, "XO-NOSUPPLY");
    REQUIRE(none);
    CHECK(verdict_of(*none, "supply_min_V") == "unverified");
    CHECK(none->value("status", "") != "no_substitute");
    CHECK(has_note(*none, "states no supply range"));

    // A passive crystal has no supply: the keys are not compared even if present.
    json xtal = {{"mpn", "XTAL"}, {"subtype", "oscillator"}, {"technology", "quartzCrystal"},
                 {"frequency", 25e6}, {"supply_min_V", 2.5}, {"supply_max_V", 2.5}};
    json xtal2 = xtal;
    xtal2["mpn"] = "XTAL2";
    xtal2["lifecycle_status"] = "production";
    xtal2["supply_min_V"] = 3.3;
    xtal2["supply_max_V"] = 3.3;
    auto rx = kelvin::crossref::cross_reference("timeBase", xtal, json::array({xtal2}));
    CHECK(verdict_of(rx["candidates"][0], "supply_min_V") == "");
    CHECK(verdict_of(rx["candidates"][0], "supply_max_V") == "");
}

// FTMH-108-02-F-DH (Samtec, SMT) took 1-6450840-0 (TE, press-fit) with no mount verdict
// (seed 20262117). The board attach is a hard identity key; unknown is unverified.
TEST_CASE("qarlos 2026-11-08: connector board mount is compared and a change rejects",
          "[qarlos][crossref]") {
    auto con = [](const std::string& mpn, const char* mounting) {
        json o = {{"mpn", mpn}, {"family", "boardToBoard"}, {"positions", 16.0},
                  {"rated_current_A", 3.0}};
        o["mounting"] = mounting ? json(mounting) : json(nullptr);
        return o;
    };
    const json orig = con("FTMH-108-02-F-DH", "smt");
    auto r = kelvin::crossref::cross_reference(
        "connector", orig,
        json::array({con("1-6450840-0", "pressFit"), with_status(con("SAME", "smt"), "production"), with_status(con("UNSTATED", nullptr), "production")}));
    const json* pf = cand_by_mpn(r, "1-6450840-0");
    REQUIRE(pf);
    CHECK(verdict_of(*pf, "mounting") == "fail");
    CHECK((*pf)["status"] == "no_substitute");
    CHECK(has_note(*pf, "board mount differs: smt -> pressFit"));
    const json* same = cand_by_mpn(r, "SAME");
    REQUIRE(same);
    CHECK(verdict_of(*same, "mounting") == "pass");
    const json* un = cand_by_mpn(r, "UNSTATED");
    REQUIRE(un);
    CHECK(verdict_of(*un, "mounting") == "unverified");
    CHECK(un->value("status", "") != "no_substitute");
    // Unknown board attach against a stated one is not a drop-in (WT16PRD8CD, same seed).
    CHECK((*same)["grade"] == "drop_in");
    CHECK((*un)["grade"] == "minor_review");
    CHECK(has_note(*un, "states no board mount"));
}

// ── Qarlos audit of 2026-11-08: diodes ──────────────────────────────────────
namespace {
json find_mpn(const json& r, const std::string& mpn) {
    for (const auto& c : r.at("candidates"))
        if (c.value("mpn", "") == mpn) return c;
    FAIL("candidate " << mpn << " missing from the result");
    return json();
}
json zener(const std::string& mpn, std::optional<double> vz, std::optional<double> lo = std::nullopt,
           std::optional<double> hi = std::nullopt, std::optional<double> pd = std::nullopt) {
    json z = {{"mpn", mpn}, {"technology", "zener"}, {"case_code", "SOD-323"}};
    if (vz) z["vrrm"] = *vz;
    if (lo) z["vz_min_V"] = *lo;
    if (hi) z["vz_max_V"] = *hi;
    if (pd) z["power_dissipation"] = *pd;
    return z;
}
}  // namespace

// Run 3 seed 20264135 / run 4 seed 20265144: Vz was never compared, so a 24 V zener was
// drop_in/upgrade for TFZVTR22B (20.64-21.71 V) and 11-20 V zeners drop_in for a 9.1 V one.
TEST_CASE("qarlos 2026-11-08: a zener's Vz must lie inside the original's window",
          "[qarlos][crossref]") {
    // TFZVTR22B states only the band; vrrm is its midpoint.
    const json orig = zener("TFZVTR22B", 21.175, 20.64, 21.71, 0.5);
    auto r = kelvin::crossref::cross_reference(
        "diode", orig,
        json::array({zener("MM3Z24VT1G", 24.0, std::nullopt, std::nullopt, 0.5),
                     zener("SZMM3Z22VT1G", 22.0, std::nullopt, std::nullopt, 0.5),
                     with_status(zener("INSIDE", 21.2, 20.8, 21.6, 0.5), "production"),
                     with_status(zener("REACHES_OUT", 21.2, 20.1, 22.3, 0.5), "production"),
                     with_status(zener("NOMINAL_ONLY", 21.2, std::nullopt, std::nullopt, 0.5), "production")}));
    for (const char* m : {"MM3Z24VT1G", "SZMM3Z22VT1G"}) {
        const json c = find_mpn(r, m);
        CHECK(c["status"] == "no_substitute");
        CHECK(verdict_of(c, "zener_voltage") == "fail");
        CHECK(has_note(c, "outside the original's 20.64-21.71 V"));
    }
    const json in = find_mpn(r, "INSIDE");
    CHECK(verdict_of(in, "zener_voltage") == "pass");
    CHECK(in["grade"] == "drop_in");
    CHECK(in["direction"] != "upgrade");
    const json out = find_mpn(r, "REACHES_OUT");
    CHECK(verdict_of(out, "zener_voltage") == "fail");
    CHECK(out["grade"] == "major_review");
    CHECK(has_note(out, "reaching outside the original's"));
    // an absent band is unknown, not a pass (and, per ABT #488, not a regression)
    CHECK(verdict_of(find_mpn(r, "NOMINAL_ONLY"), "zener_voltage") == "unverified");
    // A Vz a little BELOW the original's marking but inside its window is a match, not a
    // shortfall: vrrm is no HigherBetter rating on a zener (SZMMSZ5251ET1G, 21.0 V, warned).
    auto rl = kelvin::crossref::cross_reference(
        "diode", orig, json::array({with_status(zener("LOWER_INSIDE", 20.9, 20.7, 21.1, 0.5), "production")}));
    const json li = rl["candidates"][0];
    // owner 2026-11-29 (ABT #2625): a zener is graded on Vz alone; was "vrrm == pass".
    CHECK(verdict_of(li, "vrrm").empty());
    CHECK(verdict_of(li, "zener_voltage") == "pass");
    CHECK(li["grade"] == "drop_in");
    CHECK(li["direction"] == "equivalent");

    // BZT52-C9V1-Q: 9.1 V, 8.5-9.6 V.
    const json o2 = zener("BZT52-C9V1-Q", 9.1, 8.5, 9.6);
    auto r2 = kelvin::crossref::cross_reference(
        "diode", o2, json::array({zener("SZMMSZ11T1G", 11.0), zener("MMSZ20T1G", 20.0),
                                  with_status(zener("MMSZ9V1T1G", 9.1), "production")}));
    CHECK(find_mpn(r2, "SZMMSZ11T1G")["status"] == "no_substitute");
    CHECK(find_mpn(r2, "MMSZ20T1G")["status"] == "no_substitute");
    CHECK(find_mpn(r2, "MMSZ9V1T1G")["status"] != "no_substitute");

    // A band-less original: the window is its Vz +/- 1 %.
    auto r3 = kelvin::crossref::cross_reference(
        "diode", zener("NOM", 9.1),
        json::array({with_status(zener("SAME", 9.1, 8.5, 9.6), "production"), zener("NEXT", 10.0, 9.4, 10.6)}));
    // owner 2026-11-29 (ABT #2625, a nominal is not a window): was "pass".
    CHECK(verdict_of(find_mpn(r3, "SAME"), "zener_voltage") == "unverified");
    CHECK(find_mpn(r3, "SAME")["grade"] != "drop_in");
    CHECK(find_mpn(r3, "NEXT")["status"] == "no_substitute");

    // A substitute with no Vz at all is never passed nor left uncapped.
    auto r4 = kelvin::crossref::cross_reference("diode", o2,
                                                json::array({with_status(zener("NOVZ", std::nullopt), "production")}));
    const json nv = r4["candidates"][0];
    CHECK(verdict_of(nv, "zener_voltage") != "pass");
    CHECK(nv["grade"] != "drop_in");
    CHECK(nv["grade"] != "minor_review");
}

// Run 3 seed 20264135: SZMM3Z22VT1G (0.3 W) graded drop_in for TFZVTR22B (0.5 W).
TEST_CASE("qarlos 2026-11-08: a lower diode power dissipation is a downgrade",
          "[qarlos][crossref][views]") {
    json env = {{"semiconductor", {{"diode", {{"manufacturerInfo",
        {{"name", "ROHM"}, {"reference", "TFZVTR22B"}, {"datasheetInfo",
            {{"part", {{"partNumber", "TFZVTR22B"}, {"subType", "zener"}}},
             {"electrical", {{"breakdownVoltage", {{"minimum", 20.64}, {"maximum", 21.71}}},
                             {"reverseVoltage", 17.0}, {"powerDissipation", 0.5}}}}}}}}}}}};
    auto row = kelvin::extract_diode(env);
    REQUIRE(row.has_value());
    CHECK(row->power_dissipation == 0.5);
    // a zener's vrrm is its Vz (the band midpoint here), never the leakage-test reverseVoltage
    CHECK(row->vrrm_rated == Approx(21.175));

    const json orig = zener("TFZVTR22B", 21.175, 20.64, 21.71, 0.5);
    auto r = kelvin::crossref::cross_reference(
        "diode", orig, json::array({with_status(zener("LOW_PD", 21.2, 20.8, 21.6, 0.3), "production"),
                                    with_status(zener("SAME_PD", 21.2, 20.8, 21.6, 0.5), "production")}));
    const json low = find_mpn(r, "LOW_PD");
    CHECK(verdict_of(low, "power_dissipation") == "fail");
    CHECK(low["grade"] == "major_review");
    CHECK(low["direction"] == "downgrade");
    CHECK(verdict_of(find_mpn(r, "SAME_PD"), "power_dissipation") == "pass");
}

// Run 5 seed 20266153: SMCJ58CA (bidirectional) graded polarity 'pass' for SMBJ58A-Q.
TEST_CASE("qarlos 2026-11-08: bidirectional for unidirectional TVS fails",
          "[qarlos][crossref]") {
    auto r = kelvin::crossref::cross_reference(
        "diode", tvs("SMBJ58A-Q", 58.0),
        json::array({with_status(tvs("SMCJ58CA-M3/57T", 58.0), nullptr), with_status(tvs("SMCJ58A", 58.0), "production")}));
    const json bi = find_mpn(r, "SMCJ58CA-M3/57T");
    CHECK(verdict_of(bi, "polarity") == "fail");
    CHECK(bi["grade"] == "major_review");
    CHECK(has_note(bi, "bidirectional substitute for a unidirectional original"));
    CHECK(verdict_of(find_mpn(r, "SMCJ58A"), "polarity") == "pass");
}

// Run 4 seed 20265144: 15KPA066C-SD-Q (66 V standoff, Vbr min 66.4 V) minor_review for
// 15KP70 (70 V standoff).
TEST_CASE("qarlos 2026-11-08: a TVS standoff below the original's is no minor_review",
          "[qarlos][crossref]") {
    json orig = tvs("15KP70", 70.0);
    orig["vz_min_V"] = 77.8;
    json conducts = tvs("15KPA066C-SD-Q", 66.0);
    conducts.update({{"vz_min_V", 66.4}, {"vz_max_V", 80.0}});
    json lower = with_status(tvs("LOWER_STANDOFF", 66.0), "production");
    lower.update({{"vz_min_V", 73.3}});
    auto r = kelvin::crossref::cross_reference("diode", orig, json::array({conducts, lower}));
    const json c = find_mpn(r, "15KPA066C-SD-Q");
    CHECK(c["status"] == "no_substitute");
    CHECK(has_note(c, "can conduct at the circuit's working voltage"));
    const json l = find_mpn(r, "LOWER_STANDOFF");
    CHECK(verdict_of(l, "standoff_band") == "fail");
    CHECK(l["grade"] == "major_review");
    CHECK(l["direction"] == "downgrade");
}

// Run 3 seed 20264135: 'DO-214AB' vs 'SMC (DO-214AB)' read as a different land pattern.
TEST_CASE("qarlos 2026-11-08: diode package aliases name the same outline",
          "[qarlos][crossref][dims]") {
    using kelvin::crossref::canonical_diode_case;
    CHECK(canonical_diode_case("SMC (DO-214AB)") == canonical_diode_case("DO-214AB"));
    CHECK(canonical_diode_case("DO-214AB (SMC)") == canonical_diode_case("SMC"));
    CHECK(canonical_diode_case("SMB (DO-214AA)") == canonical_diode_case("DO-214AA"));
    CHECK(canonical_diode_case("SMA") == canonical_diode_case("DO-214AC (SMA)"));
    CHECK(canonical_diode_case("DO-41 (DO-204AL)") == canonical_diode_case("DO-204AL"));
    CHECK(canonical_diode_case("MiniMELF (SOD-80)") == canonical_diode_case("SOD-80"));
    // different outlines stay different; unlisted variants are not guessed at
    CHECK(canonical_diode_case("SMC") != canonical_diode_case("SMB"));
    CHECK(canonical_diode_case("SMC-2") != canonical_diode_case("SMC"));
    CHECK(canonical_diode_case("SMB Flat") != canonical_diode_case("SMB"));
    CHECK(canonical_diode_case("SMC (DO-214AA)") != canonical_diode_case("SMC"));

    json orig = tvs("SMLJ36CA-QH", 36.0);
    orig["case_code"] = "DO-214AB";
    json same = with_status(tvs("3KASMC36AHE3_B/H", 36.0), nullptr);
    same["case_code"] = "SMC (DO-214AB)";
    json other = with_status(tvs("SMBJ36CA", 36.0), "production");
    other["case_code"] = "SMB (DO-214AA)";
    auto r = kelvin::crossref::cross_reference("diode", orig, json::array({same, other}));
    const json s = find_mpn(r, "3KASMC36AHE3_B/H");
    CHECK(s.value("footprint", "") != "different_case");
    CHECK_FALSE(has_note(s, "different package/case"));
    CHECK(find_mpn(r, "SMBJ36CA").value("footprint", "") == "different_case");
}

// ── Qarlos audit 2026-11-08 (resistor family) ────────────────────────────────

// Run3 seed 20264135 / run5 seed 20266153: a chip resistor whose record states no height
// (Bourns CR0603-FX-1743ELF: case code only) had its height graded 'pass' from the case-code
// table's typical 0.45 mm against an original that states 0.45 mm.
TEST_CASE("qarlos 2026-11-08: a case-code table height is not the record's height",
          "[qarlos][crossref][dims]") {
    json orig = {{"mpn", "RC0603FR-07174KL"}, {"value_si", 174000.0}, {"power_rating", 0.1},
                 {"tolerance_pct", 1.0}, {"case_code", "0603"}, {"length_m", 1.6e-3},
                 {"width_m", 0.8e-3}, {"height_m", 0.45e-3}};
    json table_only = {{"mpn", "CR0603-FX-1743ELF"}, {"lifecycle_status", "production"}, {"value_si", 174000.0}, {"power_rating", 0.1},
                       {"tolerance_pct", 1.0}, {"case_code", "0603"}};
    // Land stated, no height (the Panasonic ERJ shape): the axis used to vanish.
    json land_only = {{"mpn", "ERJ3EKF1743V"}, {"lifecycle_status", "production"}, {"value_si", 174000.0}, {"power_rating", 0.1},
                      {"tolerance_pct", 1.0}, {"case_code", "0603"}, {"length_m", 1.6e-3},
                      {"width_m", 0.8e-3}};
    json stated = {{"mpn", "STATED"}, {"lifecycle_status", "production"}, {"value_si", 174000.0}, {"power_rating", 0.1},
                   {"tolerance_pct", 1.0}, {"case_code", "0603"}, {"length_m", 1.6e-3},
                   {"width_m", 0.8e-3}, {"height_m", 0.45e-3}};
    kelvin::crossref::Options opt;
    opt.max_results = 10;
    auto r = kelvin::crossref::cross_reference("resistor", orig,
                                               json::array({table_only, land_only, stated}), opt);
    auto by = [&](const std::string& m) {
        for (const auto& c : r["candidates"])
            if (c["mpn"] == m) return c;
        return json(nullptr);
    };
    for (const char* m : {"CR0603-FX-1743ELF", "ERJ3EKF1743V"}) {
        const json c = by(m);
        REQUIRE(!c.is_null());
        CHECK(verdict_of(c, "height") == "unverified");
        CHECK(c["height_fit"] == "unknown");
        CHECK(c["grade"] == "drop_in");  // owner 2026-11-09: height is secondary
        CHECK(has_note(c, "states no height"));
    }
    // The footprint still follows from the case code (the code IS the land).
    CHECK(verdict_of(by("CR0603-FX-1743ELF"), "footprint") == "pass");
    // A record that states its height is judged and can still be a drop-in.
    CHECK(verdict_of(by("STATED"), "height") == "pass");
    CHECK(by("STATED")["grade"] == "drop_in");
}

// The same rule on another family through the shared code: a SOT-23 MOSFET's JEDEC table
// height is not a record height either.
TEST_CASE("qarlos 2026-11-08: a package table height is not judged on a mosfet",
          "[qarlos][crossref][dims]") {
    json orig = {{"mpn", "O"}, {"vds", 30.0}, {"id", 3.0}, {"rds_on", 0.05}, {"case_code", "SOT-23"},
                 {"height_m", 1.0e-3}};
    json cand = {{"mpn", "C"}, {"lifecycle_status", "production"}, {"vds", 30.0}, {"id", 3.0}, {"rds_on", 0.05}, {"case_code", "SOT-23"}};
    auto r = kelvin::crossref::cross_reference("mosfet", orig, json::array({cand}));
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "height") == "unverified");
    CHECK(c["grade"] == "drop_in");  // owner 2026-11-09: height is secondary
}

// Run2 seed 20263126: RN50C5000FR36 is 0.05 W at 125 degC (flat to 125, zero at 175);
// CR0603-FX-5100ELF is 0.1 W, flat to 70 degC and zero at 125 degC. Power is compared at the
// original's rating temperature, where the thick-film part delivers nothing.
TEST_CASE("qarlos 2026-11-08: resistor power is compared at the original's rating temperature",
          "[qarlos][crossref]") {
    json orig = {{"mpn", "RN50C5000FR36"}, {"value_si", 500.0}, {"power_rating", 0.05},
                 {"tolerance_pct", 1.0}, {"power_rating_temperature", 125.0},
                 {"derating_temperature", {-65.0, 125.0, 175.0}},
                 {"derating_amplitude", {1.0, 1.0, 0.0}}};
    auto cand = [](const char* mpn, json extra) {
        json c = {{"mpn", mpn}, {"value_si", 510.0}, {"power_rating", 0.1}, {"tolerance_pct", 1.0}};
        c.update(extra);
        return c;
    };
    json cands = json::array({
        with_status(cand("CR0603-FX-5100ELF", {{"derating_temperature", {-55.0, 70.0, 125.0}},
                                   {"derating_amplitude", {1.0, 1.0, 0.0}}}), "production"),
        // 0.1 W flat to 70, zero at 155: at 125 degC it delivers 0.1 * 30/85 = 0.0353 W.
        with_status(cand("CURVE_155", {{"power_rating_temperature", 70.0},
                           {"derating_temperature", {-55.0, 70.0, 155.0}},
                           {"derating_amplitude", {1.0, 1.0, 0.0}}}), "production"),
        // Its rating holds to 125 degC by its own statement: full 0.1 W there.
        with_status(cand("RATED_125", {{"power_rating_temperature", 125.0}}), "production"),
        // Rated at 70 degC with no curve: nothing says what it delivers at 125.
        with_status(cand("RATED_70_NO_CURVE", {{"power_rating_temperature", 70.0}}), "production"),
        // Nothing about temperature at all.
        with_status(cand("NO_BASIS", json::object()), "production"),
        // Curve reaches 175 degC: at 125 degC 0.1 * (1 - 55/105) = 0.0476 W -> warn (>= 0.9x).
        with_status(cand("CURVE_175", {{"derating_temperature", {-55.0, 70.0, 175.0}},
                           {"derating_amplitude", {1.0, 1.0, 0.0}}}), "production"),
    });
    kelvin::crossref::Options opt;
    opt.max_results = 10;
    auto r = kelvin::crossref::cross_reference("resistor", orig, cands, opt);
    auto by = [&](const std::string& m) {
        for (const auto& c : r["candidates"])
            if (c["mpn"] == m) return c;
        return json(nullptr);
    };
    const json z = by("CR0603-FX-5100ELF");
    REQUIRE(!z.is_null());
    CHECK(verdict_of(z, "power_rating") == "fail");
    CHECK(has_note(z, "ends at 125 degC") == false);  // 125 is ON the curve: interpolated, 0 W
    CHECK(has_note(z, "delivers 0 W"));
    CHECK(z["grade"] == "major_review");

    CHECK(verdict_of(by("CURVE_155"), "power_rating") == "fail");
    CHECK(verdict_of(by("CURVE_175"), "power_rating") == "warn");
    CHECK(verdict_of(by("RATED_125"), "power_rating") == "pass");
    for (const char* m : {"RATED_70_NO_CURVE", "NO_BASIS"}) {
        const json c = by(m);
        REQUIRE(!c.is_null());
        CHECK(verdict_of(c, "power_rating") == "unverified");
        CHECK(c["grade"] != "drop_in");
        CHECK(has_note(c, "not comparable at the original's rating temperature"));
    }

    // Beyond the substitute's curve: not rated to operate there at all.
    json hot = orig;
    hot["power_rating_temperature"] = 150.0;
    auto r2 = kelvin::crossref::cross_reference("resistor", hot, json::array({cands[0]}), opt);
    CHECK(verdict_of(r2["candidates"][0], "power_rating") == "fail");
    CHECK(has_note(r2["candidates"][0], "ends at 125 degC"));

    // No basis for the substitute, and a nominal below the original's: at most 0.04 W at
    // 125 degC whatever its derating, so it is a FAIL and the downgrade counts.
    for (json low : {with_status(cand("NO_BASIS_LOW", json::object()), "production"),
                     with_status(cand("RATED_70_LOW", {{"power_rating_temperature", 70.0}}), "production")}) {
        low["power_rating"] = 0.04;
        auto rl = kelvin::crossref::cross_reference("resistor", orig, json::array({low}), opt);
        const json c = rl["candidates"][0];
        CHECK(verdict_of(c, "power_rating") == "fail");
        CHECK(c["grade"] == "major_review");
        CHECK(c["direction"] != "equivalent");
        CHECK(c["direction"] != "upgrade");
        CHECK(has_note(c, "power rating below the original's"));
    }

    // An original with no temperature basis keeps the plain nominal compare.
    json plain = {{"mpn", "P"}, {"value_si", 500.0}, {"power_rating", 0.05}, {"tolerance_pct", 1.0}};
    auto r3 = kelvin::crossref::cross_reference("resistor", plain, json::array({cands[4]}), opt);
    CHECK(verdict_of(r3["candidates"][0], "power_rating") == "pass");
}

TEST_CASE("qarlos 2026-11-08: the resistor extractor carries the power-rating basis",
          "[qarlos][views]") {
    auto env = [](json elec, json factors) {
        json di = {{"part", json::object()}, {"electrical", elec}};
        if (!factors.is_null()) di["factors"] = factors;
        return json{{"resistor", {{"manufacturerInfo",
            {{"name", "Vishay"}, {"reference", "RN50C5000FR36"}, {"datasheetInfo", di}}}}}};
    };
    auto r = kelvin::extract_resistor(env(
        {{"resistance", {{"nominal", 500.0}}}, {"powerRating", 0.05}, {"powerRatingTemperature", 125}},
        {{"powerDerating", {{"temperature", {-65, 125, 175}}, {"amplitude", {1, 1, 0}}}}}));
    REQUIRE(r.has_value());
    CHECK(r->power_rating_temperature == Approx(125.0));
    REQUIRE(r->derating_temperature.size() == 3);
    CHECK(r->derating_temperature[2] == Approx(175.0));
    CHECK(r->derating_amplitude[2] == Approx(0.0));

    auto bare = kelvin::extract_resistor(env({{"resistance", 500.0}, {"powerRating", 0.05}}, nullptr));
    REQUIRE(bare.has_value());
    CHECK(std::isnan(bare->power_rating_temperature));
    CHECK(bare->derating_temperature.empty());

    // A curve the ranker cannot read is loud, never half-read.
    CHECK_THROWS(kelvin::extract_resistor(env({{"resistance", 500.0}, {"powerRating", 0.05}},
        {{"powerDerating", {{"temperature", {125, 70}}, {"amplitude", {1, 0}}}}})));
}

// Seed 20264135 (full family set): MF1/2CC3573F is an axial through-hole resistor
// (assemblyType "tht", no case code); ERJS14F3573U is a 1210 chip with no assemblyType.
// The old pairwise rule fell back to BOTH package strings, found none on the axial part
// and graded the pair with no mount caveat.
TEST_CASE("qarlos 2026-11-08: an explicit tht against a bare chip case code is a mount FAIL",
          "[qarlos][crossref][dims]") {
    using kelvin::crossref::compare_mount;
    using kelvin::crossref::MountMatch;
    CHECK(compare_mount("tht", "", "", "1210") == MountMatch::Incompatible);
    CHECK(compare_mount("tht", "", "", "") == MountMatch::Unknown);
    CHECK(compare_mount("smt", "", "", "0603") == MountMatch::Same);

    json orig = {{"mpn", "MF1/2CC3573F"}, {"value_si", 357000.0}, {"power_rating", 0.5},
                 {"tolerance_pct", 1.0}, {"mount", "tht"}, {"length_m", 9e-3},
                 {"width_m", 3.5e-3}, {"height_m", 3.5e-3}};
    json chip = {{"mpn", "ERJS14F3573U"}, {"value_si", 357000.0}, {"power_rating", 0.5},
                 {"tolerance_pct", 1.0}, {"case_code", "1210"}, {"length_m", 3.2e-3},
                 {"width_m", 2.5e-3}};
    json silent = {{"mpn", "NO_MOUNT"}, {"lifecycle_status", "production"}, {"value_si", 357000.0}, {"power_rating", 0.5},
                   {"tolerance_pct", 1.0}, {"length_m", 9e-3}, {"width_m", 3.5e-3},
                   {"height_m", 3.5e-3}};
    json axial = silent;
    axial["mpn"] = "AXIAL";
    axial["lifecycle_status"] = "production";
    axial["mount"] = "axial";
    kelvin::crossref::Options opt;
    opt.max_results = 10;
    auto r = kelvin::crossref::cross_reference("resistor", orig,
                                               json::array({chip, silent, axial}), opt);
    auto by = [&](const std::string& m) {
        for (const auto& c : r["candidates"])
            if (c["mpn"] == m) return c;
        return json(nullptr);
    };
    // The chip is never offered as a substitute for the axial part (rejected, or dropped).
    const json c = by("ERJS14F3573U");
    CHECK((c.is_null() || c["status"] == "no_substitute"));
    // A substitute that states no mount against a stated one: UNVERIFIED, capped.
    const json s = by("NO_MOUNT");
    REQUIRE(!s.is_null());
    CHECK(verdict_of(s, "mounting") == "unverified");
    CHECK(s["grade"] != "drop_in");
    CHECK(has_note(s, "mount type not established"));
    // Same mount class: no mount verdict, no cap from it.
    REQUIRE(!by("AXIAL").is_null());
    CHECK(verdict_of(by("AXIAL"), "mounting") == "");
}

// ── Qarlos audit of 2026-11-08, round 2: connectors and capacitors ─────────
namespace {
size_t count_params(const json& c, const std::string& name) {
    size_t n = 0;
    for (const auto& p : c.at("params"))
        if (p.value("name", "") == name) ++n;
    return n;
}
size_t count_notes(const json& c, const std::string& needle) {
    size_t n = 0;
    if (!c.contains("notes")) return 0;
    for (const auto& s : c["notes"])
        if (s.get<std::string>().find(needle) != std::string::npos) ++n;
    return n;
}
json fpc(const std::string& mpn, const char* orientation) {
    // The shape web/src/crossref.js sends: base()'s `mount` AND the connector's `mounting`.
    json o = {{"mpn", mpn},      {"family", "fpcFfc"},     {"positions", 24.0},
              {"pitch_mm", 0.5}, {"rated_current_A", 0.5}, {"mount", "smt"},
              {"mounting", "smt"}};
    o["orientation"] = orientation ? json(orientation) : json(nullptr);
    return o;
}
}  // namespace

// F32Q-1A7H1-11024 (Amphenol, right-angle ZIF FPC) took 2-2492142-4 and other VERTICAL FPC
// connectors with no orientation verdict or note (seed 20269028).
TEST_CASE("qarlos 2026-11-08: connector orientation is compared; a change rejects",
          "[qarlos][crossref]") {
    const json orig = fpc("F32Q-1A7H1-11024", "rightAngle");
    kelvin::crossref::Options opt;
    opt.max_results = 10;
    auto r = kelvin::crossref::cross_reference(
        "connector", orig,
        json::array({fpc("VERT", "vertical"), with_status(fpc("RA", "rightAngle"), "production"),
                     with_status(fpc("2-2492142-4", nullptr), "production"), with_status(fpc("HORIZ", "horizontal"), "production")}),
        opt);
    const json* vert = cand_by_mpn(r, "VERT");
    REQUIRE(vert);
    CHECK(verdict_of(*vert, "orientation") == "fail");
    CHECK((*vert)["status"] == "no_substitute");
    CHECK(has_note(*vert, "orientation differs: rightAngle -> vertical"));

    const json* ra = cand_by_mpn(r, "RA");
    REQUIRE(ra);
    CHECK(verdict_of(*ra, "orientation") == "pass");
    CHECK((*ra)["grade"] == "drop_in");

    // The real candidate states no orientation in its record: unverified, noted, capped.
    const json* un = cand_by_mpn(r, "2-2492142-4");
    REQUIRE(un);
    CHECK(verdict_of(*un, "orientation") == "unverified");
    CHECK(un->value("status", "") != "no_substitute");
    CHECK((*un)["grade"] != "drop_in");
    CHECK(has_note(*un,
                   "orientation not established (original: rightAngle, substitute: not stated)"));

    // horizontal vs rightAngle: not asserted either way (decision recorded in CrossRef.hpp).
    const json* hz = cand_by_mpn(r, "HORIZ");
    REQUIRE(hz);
    CHECK(verdict_of(*hz, "orientation") == "unverified");
    CHECK((*hz)["grade"] != "drop_in");
    CHECK(has_note(*hz, "confirm from the drawings"));

    // Neither record states one: the axis stays silent.
    auto r2 = kelvin::crossref::cross_reference("connector", fpc("A", nullptr),
                                                json::array({with_status(fpc("B", nullptr), "production")}));
    CHECK(verdict_of(r2["candidates"][0], "orientation") == "");
}

TEST_CASE("qarlos 2026-11-08: the connector extractor carries mechanical.orientation",
          "[qarlos][views]") {
    auto env = [](json mech) {
        return json{{"connector",
                     {{"manufacturerInfo",
                       {{"name", "Amphenol CS"},
                        {"reference", "F32Q-1A7H1-11024"},
                        {"status", "production"},
                        {"datasheetInfo",
                         {{"part", {{"partNumber", "F32Q-1A7H1-11024"}}},
                          {"mechanical", mech}}}}}}}};
    };
    auto a = kelvin::extract_connector(env({{"positions", 24},
                                            {"pitch", 0.0005},
                                            {"orientation", "rightAngle"},
                                            {"mountingStyle", "smt"}}));
    REQUIRE(a.has_value());
    CHECK(a->orientation == "rightAngle");
    CHECK(a->mount == "smt");
    auto b = kelvin::extract_connector(env({{"positions", 24}, {"pitch", 0.0005}}));
    REQUIRE(b.has_value());
    CHECK(b->orientation.empty());
    // The contact pitch is the connector's own axis, never a lead pitch.
    CHECK(std::isnan(b->lead_pitch_m));
}

// 395337424 (Molex Eurostyle, 24 positions, 1 row, 5.08 mm) took 739-124 (WAGO, 24 positions,
// 5.00 mm) with pitch "pass", no note and no penalty (seed 20784754): the old 2 % relative
// band let 0.08 mm through, and over 23 pitches the end pin is 1.84 mm off its hole. The pin
// field must line up: (positions_per_row - 1) x |dpitch| <= 0.1 mm.
TEST_CASE("qarlos 2026-11-08: a connector pitch difference is judged at the end pin",
          "[qarlos][crossref]") {
    auto tb = [](const std::string& mpn, double pitch_mm, json positions, json rows) {
        // The shape web/src/crossref.js sends for a terminal block.
        json o = {{"mpn", mpn},           {"family", "terminalBlock"}, {"pitch_mm", pitch_mm},
                  {"rated_current_A", 18.0}, {"mount", nullptr},       {"mounting", nullptr}};
        o["positions"] = positions;
        o["rows"] = rows;
        return o;
    };
    const json orig = tb("395337424", 5.08, 24.0, 1.0);
    kelvin::crossref::Options opt;
    opt.max_results = 10;
    auto r = kelvin::crossref::cross_reference(
        "connector", orig,
        json::array({with_status(tb("739-124", 5.00, 24.0, nullptr), "production"), with_status(tb("SAME", 5.08, 24.0, nullptr), "production")}), opt);

    const json* wago = cand_by_mpn(r, "739-124");
    REQUIRE(wago);
    CHECK(verdict_of(*wago, "pitch_mm") == "fail");
    CHECK((*wago)["footprint"] == "different_land_pattern");
    CHECK((*wago)["status"] == "partial");
    CHECK((*wago)["grade"] != "drop_in");
    CHECK(has_note(*wago, "pitch differs: 5.08 -> 5 mm"));
    CHECK(has_note(*wago, "over 24 positions per row the last contact sits 1.84 mm off its pad"));
    const json* same = cand_by_mpn(r, "SAME");
    REQUIRE(same);
    CHECK(verdict_of(*same, "pitch_mm") == "pass");
    CHECK(r["candidates"][0]["mpn"] == "SAME");

    // The same 0.08 mm on a 2-way part: 1 x 0.08 mm, inside 0.1 mm — the pin field lines up.
    auto r2 = kelvin::crossref::cross_reference(
        "connector", tb("O2", 5.08, 2.0, 1.0), json::array({with_status(tb("C2", 5.00, 2.0, nullptr), "production")}), opt);
    CHECK(verdict_of(r2["candidates"][0], "pitch_mm") == "pass");

    // 24 positions in 2 rows of 12: 11 x 0.08 = 0.88 mm, still a different land pattern.
    auto r3 = kelvin::crossref::cross_reference(
        "connector", tb("O3", 5.08, 24.0, 2.0), json::array({with_status(tb("C3", 5.00, 24.0, 2.0), "production")}), opt);
    CHECK(verdict_of(r3["candidates"][0], "pitch_mm") == "fail");
    CHECK(has_note(r3["candidates"][0], "over 12 positions per row the last contact sits 0.88 mm"));

    // No row count on either record: 24 positions may be one row (1.84 mm) or several; the
    // arrangement decides and nobody stated it -> unverified, noted, capped. Not a pass.
    auto r4 = kelvin::crossref::cross_reference(
        "connector", tb("O4", 5.08, 24.0, nullptr), json::array({with_status(tb("C4", 5.00, 24.0, nullptr), "production")}),
        opt);
    const json& c4 = r4["candidates"][0];
    CHECK(verdict_of(c4, "pitch_mm") == "unverified");
    CHECK(c4["grade"] != "drop_in");
    CHECK(has_note(c4, "neither record states how the 24 positions are split into rows"));

    // No position count at all: a non-zero difference is unverified — two positions is not
    // assumed.
    auto r5 = kelvin::crossref::cross_reference(
        "connector", tb("O5", 5.08, nullptr, nullptr),
        json::array({with_status(tb("C5", 5.00, nullptr, nullptr), "production")}), opt);
    const json& c5 = r5["candidates"][0];
    CHECK(verdict_of(c5, "pitch_mm") == "unverified");
    CHECK(c5["grade"] != "drop_in");
    CHECK(has_note(c5, "neither record states a position count"));

    // The extractor carries mechanical.rows into the row (v20).
    auto env = json{{"connector",
                     {{"manufacturerInfo",
                       {{"name", "Molex"},
                        {"reference", "395337424"},
                        {"status", "production"},
                        {"datasheetInfo",
                         {{"part", {{"partNumber", "395337424"}}},
                          {"mechanical", {{"positions", 24}, {"rows", 1}, {"pitch", 0.00508}}},
                          {"familyDetails", {{"family", "terminalBlock"}}}}}}}}}};
    auto row = kelvin::extract_connector(env);
    REQUIRE(row.has_value());
    CHECK(row->rows == Approx(1.0));
}

// Both records state mechanical.rows and they differ: a different pin field, whatever the
// pitch. One side only: rows UNVERIFIED with a note, capped below drop_in (Qarlos
// 2026-11-09, 54202-G0804-B02LF; the same rule as orientation and pluggable). Neither: silent.
TEST_CASE("qarlos 2026-11-08: a connector with a different row count is a different pin field",
          "[qarlos][crossref]") {
    auto hdr = [](const std::string& mpn, json pitch_mm, json rows) {
        json o = {{"mpn", mpn},      {"family", "pinHeaderSocket"}, {"positions", 24.0},
                  {"rated_current_A", 3.0}, {"mount", nullptr},     {"mounting", nullptr}};
        o["pitch_mm"] = pitch_mm;
        o["rows"] = rows;
        return o;
    };
    kelvin::crossref::Options opt;
    opt.max_results = 10;
    auto r = kelvin::crossref::cross_reference(
        "connector", hdr("ORIG", 2.54, 1.0),
        json::array({with_status(hdr("TWO_ROWS", 2.54, 2.0), "production"), with_status(hdr("TWO_ROWS_NO_PITCH", nullptr, 2.0), "production"),
                     with_status(hdr("ONE_ROW", 2.54, 1.0), "production"), with_status(hdr("ROWS_UNSTATED", 2.54, nullptr), "production")}),
        opt);
    const json* two = cand_by_mpn(r, "TWO_ROWS");
    REQUIRE(two);
    CHECK(verdict_of(*two, "pitch_mm") == "fail");
    CHECK((*two)["footprint"] == "different_land_pattern");
    CHECK((*two)["status"] == "partial");
    CHECK(has_note(*two, "contact rows differ: 1 -> 2 rows"));
    // The arrangement alone settles it, even with no pitch on the substitute's record.
    const json* np = cand_by_mpn(r, "TWO_ROWS_NO_PITCH");
    REQUIRE(np);
    CHECK((*np)["footprint"] == "different_land_pattern");
    CHECK((*np)["status"] == "partial");
    CHECK(has_note(*np, "contact rows differ: 1 -> 2 rows"));
    const json* one = cand_by_mpn(r, "ONE_ROW");
    REQUIRE(one);
    CHECK(verdict_of(*one, "pitch_mm") == "pass");
    CHECK_FALSE(one->contains("footprint"));
    const json* un = cand_by_mpn(r, "ROWS_UNSTATED");
    REQUIRE(un);
    CHECK(verdict_of(*un, "pitch_mm") == "pass");
    CHECK_FALSE(un->contains("footprint"));
    CHECK(count_notes(*un, "contact rows differ") == 0);
    // Added 2026-11-09: rows stated by the original only is unverified, noted, and capped.
    CHECK(verdict_of(*un, "rows") == "unverified");
    CHECK(has_note(*un, "contact rows not established (original: 1, substitute: not stated)"));
    CHECK((*un)["grade"] == "minor_review");
    // The like-for-like part reports no rows note and stays a drop-in.
    CHECK(count_notes(*one, "contact rows") == 0);
    CHECK((*one)["grade"] == "drop_in");
    // Neither record states rows: silent, and nothing caps the grade.
    auto r2 = kelvin::crossref::cross_reference("connector", hdr("ORIG_NO_ROWS", 2.54, nullptr),
                                                json::array({with_status(hdr("CAND_NO_ROWS", 2.54, nullptr), "production")}),
                                                opt);
    const json* neither = cand_by_mpn(r2, "CAND_NO_ROWS");
    REQUIRE(neither);
    CHECK(verdict_of(*neither, "rows") == "");
    CHECK(count_notes(*neither, "contact rows") == 0);
    CHECK((*neither)["grade"] == "drop_in");
}

// 395337424 (Molex Eurostyle pluggable plug) took WAGO 739-124 fixed PCB strips with no
// form-factor note (seed 20784754). CONAS familyTerminalBlock.pluggable is the structured
// field; it is tri-state and an unstated one is never read as "fixed".
TEST_CASE("qarlos 2026-11-08: a pluggable terminal-block plug is not a fixed block",
          "[qarlos][crossref]") {
    auto tb = [](const std::string& mpn, json pluggable) {
        json o = {{"mpn", mpn},        {"family", "terminalBlock"}, {"positions", 24.0},
                  {"pitch_mm", 5.08},  {"rows", 1.0},               {"rated_current_A", 18.0},
                  {"mount", nullptr},  {"mounting", nullptr}};
        o["pluggable"] = pluggable;
        return o;
    };
    kelvin::crossref::Options opt;
    opt.max_results = 10;
    auto r = kelvin::crossref::cross_reference(
        "connector", tb("PLUG", true),
        json::array({tb("FIXED", false), with_status(tb("PLUG2", true), "production"), with_status(tb("UNSTATED", nullptr), "production")}), opt);
    const json* fixed = cand_by_mpn(r, "FIXED");
    REQUIRE(fixed);
    CHECK(verdict_of(*fixed, "pluggable") == "fail");
    CHECK((*fixed)["status"] == "no_substitute");
    CHECK(has_note(*fixed, "terminal block form differs: pluggable -> fixed"));
    const json* plug2 = cand_by_mpn(r, "PLUG2");
    REQUIRE(plug2);
    CHECK(verdict_of(*plug2, "pluggable") == "pass");
    CHECK((*plug2)["grade"] == "drop_in");
    const json* un = cand_by_mpn(r, "UNSTATED");
    REQUIRE(un);
    CHECK(verdict_of(*un, "pluggable") == "unverified");
    CHECK(un->value("status", "") != "no_substitute");
    CHECK((*un)["grade"] != "drop_in");
    CHECK(has_note(*un, "pluggable vs fixed not established (original: pluggable, substitute: "
                        "not stated)"));
    // Neither record states it: silent.
    auto r2 = kelvin::crossref::cross_reference("connector", tb("A", nullptr),
                                                json::array({with_status(tb("B", nullptr), "production")}), opt);
    CHECK(verdict_of(r2["candidates"][0], "pluggable") == "");

    // The extractor: tri-state, unstated stays empty (never "false").
    auto env = [](json fd) {
        return json{{"connector",
                     {{"manufacturerInfo",
                       {{"name", "Würth Elektronik"},
                        {"reference", "X"},
                        {"status", "production"},
                        {"datasheetInfo",
                         {{"part", {{"partNumber", "X"}}},
                          {"mechanical", {{"positions", 4}, {"pitch", 0.00508}}},
                          {"familyDetails", fd}}}}}}}};
    };
    auto t = kelvin::extract_connector(env({{"family", "terminalBlock"}, {"pluggable", true}}));
    auto f = kelvin::extract_connector(env({{"family", "terminalBlock"}, {"pluggable", false}}));
    auto n = kelvin::extract_connector(env({{"family", "terminalBlock"}}));
    REQUIRE((t && f && n));
    CHECK(t->pluggable == "true");
    CHECK(f->pluggable == "false");
    CHECK(n->pluggable.empty());
}

// Round-1 merge left connectors with TWO mount checks (a PARAM_SPECS 'mounting' key and the
// shared compare_mount gate): a connector whose substitute states no board attach came back
// with two 'mounting' verdicts and two notes. One gate now decides it.
TEST_CASE("qarlos 2026-11-08: a connector gets exactly one mount verdict and one note",
          "[qarlos][crossref]") {
    json orig = fpc("ORIG", "rightAngle");
    json none = with_status(fpc("NONE", "rightAngle"), "production");
    none.erase("mount");
    none["mounting"] = nullptr;
    json pf = fpc("PF", "rightAngle");
    pf["mount"] = "pressFit";
    pf["mounting"] = "pressFit";
    json tht = fpc("THT", "rightAngle");
    tht["mount"] = "tht";
    tht["mounting"] = "tht";
    kelvin::crossref::Options opt;
    opt.max_results = 10;
    auto r = kelvin::crossref::cross_reference(
        "connector", orig, json::array({none, pf, tht, with_status(fpc("SAME", "rightAngle"), "production")}), opt);
    const json* n = cand_by_mpn(r, "NONE");
    REQUIRE(n);
    CHECK(count_params(*n, "mounting") == 1);
    CHECK(verdict_of(*n, "mounting") == "unverified");
    CHECK(count_notes(*n, "mount") == 1);
    CHECK((*n)["grade"] == "minor_review");
    for (const char* m : {"PF", "THT"}) {
        const json* c = cand_by_mpn(r, m);
        REQUIRE(c);
        CHECK(count_params(*c, "mounting") == 1);
        CHECK(verdict_of(*c, "mounting") == "fail");
        CHECK((*c)["status"] == "no_substitute");
        CHECK(count_notes(*c, "mount") == 1);
        CHECK(has_note(*c, "board mount differs: smt -> "));
    }
    const json* same = cand_by_mpn(r, "SAME");
    REQUIRE(same);
    CHECK(count_params(*same, "mounting") == 1);
    CHECK(verdict_of(*same, "mounting") == "pass");
    // The connector board-attach classes are classes of the shared comparison itself.
    using kelvin::crossref::compare_mount;
    using kelvin::crossref::MountMatch;
    CHECK(compare_mount("smt", "pressFit", "", "") == MountMatch::Incompatible);
    CHECK(compare_mount("tht", "pressFit", "", "") == MountMatch::Incompatible);
    CHECK(compare_mount("panel", "cable", "", "") == MountMatch::Incompatible);
    CHECK(compare_mount("pressFit", "pressFit", "", "") == MountMatch::Same);
    CHECK(compare_mount("skedd", "", "", "") == MountMatch::Unknown);
}

// MKP4D034704D00MSSD (WIMA, PCM 15, two-hole land) took R60II34705030K (KEMET R60, no lead
// pitch, no land pattern on record) graded footprint 'pass' / 'fits' on the box size alone
// (seed 20276947). A leaded body's land is its lead pitch.
TEST_CASE("qarlos 2026-11-08: a leaded part's footprint is not a pass without its lead pitch",
          "[qarlos][crossref]") {
    auto film = [](const std::string& mpn, std::optional<double> pitch, double w) {
        json c = {{"mpn", mpn},        {"value_si", 4.7e-7}, {"voltage", 250.0},
                  {"mount", "THT"},    {"length_m", 18e-3},  {"width_m", w},
                  {"height_m", 12e-3}, {"technology", "film-polypropylene"}};
        c["lead_pitch_m"] = pitch ? json(*pitch) : json(nullptr);
        return c;
    };
    const json orig = film("MKP4D034704D00MSSD", 15e-3, 7e-3);
    kelvin::crossref::Options opt;
    opt.max_results = 10;
    auto r = kelvin::crossref::cross_reference(
        "capacitor", orig,
        json::array({with_status(film("R60II34705030K", std::nullopt, 6e-3), "production"), with_status(film("PCM15", 15e-3, 6e-3), "production"),
                     with_status(film("PCM10", 10e-3, 6e-3), "production")}),
        opt);
    const json* un = cand_by_mpn(r, "R60II34705030K");
    REQUIRE(un);
    CHECK(verdict_of(*un, "footprint") == "unverified");
    CHECK((*un)["footprint"] == "unknown");
    CHECK((*un)["grade"] != "drop_in");
    CHECK(has_note(*un, "lead pitch"));
    CHECK(has_note(*un, "substitute: not stated"));

    const json* same = cand_by_mpn(r, "PCM15");
    REQUIRE(same);
    CHECK(verdict_of(*same, "footprint") == "pass");

    const json* other = cand_by_mpn(r, "PCM10");
    REQUIRE(other);
    CHECK(verdict_of(*other, "footprint") == "fail");
    CHECK((*other)["footprint"] == "different_land_pattern");
    CHECK(has_note(*other, "lead pitch differs"));

    // Two equal case codes name the hole pattern: established without a pitch.
    json a = film("A", std::nullopt, 7e-3), b = with_status(film("B", std::nullopt, 7e-3), "production");
    a["case_code"] = "PCM 15";
    b["case_code"] = "PCM 15";
    auto rc = kelvin::crossref::cross_reference("capacitor", a, json::array({b}));
    CHECK(verdict_of(rc["candidates"][0], "footprint") == "pass");

    // An SMD pair is untouched: its land is its body.
    json s1 = film("S1", std::nullopt, 7e-3), s2 = with_status(film("S2", std::nullopt, 7e-3), "production");
    s1["mount"] = "SMT";
    s2["mount"] = "SMT";
    auto rs = kelvin::crossref::cross_reference("capacitor", s1, json::array({s2}));
    CHECK(verdict_of(rs["candidates"][0], "footprint") == "pass");
}

TEST_CASE("qarlos 2026-11-08: the lead pitch is read from dimensions.pitch or a two-hole land",
          "[qarlos][views]") {
    auto cap = [](json mech) {
        return json{
            {"capacitor",
             {{"manufacturerInfo",
               {{"name", "WIMA"},
                {"reference", "MKP4D034704D00MSSD"},
                {"status", "production"},
                {"datasheetInfo",
                 {{"part",
                   {{"partNumber", "MKP4D034704D00MSSD"}, {"technology", "film-polypropylene"}}},
                  {"electrical",
                   {{"capacitance", {{"nominal", 4.7e-7}}}, {"ratedVoltage", 100.0}}},
                  {"mechanical", mech}}}}}}}};
    };
    const json shape = {{"assembly", "THT"}};
    auto a = kelvin::extract_capacitor(
        cap({{"shape", shape},
             {"dimensions", {{"length", {{"nominal", 0.018}}}, {"pitch", {{"nominal", 0.015}}}}}}));
    REQUIRE(a.has_value());
    CHECK(a->lead_pitch_m == Approx(0.015));
    const json drilled = json::array({{{"id", "1"}, {"x", -0.0075}, {"y", 0.0}, {"drill", 0.0011}},
                                      {{"id", "2"}, {"x", 0.0075}, {"y", 0.0}, {"drill", 0.0011}}});
    auto b = kelvin::extract_capacitor(cap({{"shape", shape},
                                            {"dimensions", {{"length", {{"nominal", 0.018}}}}},
                                            {"landPattern", {{"pads", drilled}}}}));
    REQUIRE(b.has_value());
    CHECK(b->lead_pitch_m == Approx(0.015));
    // Undrilled (SMD) pads are not a lead pitch; nothing stated stays NaN.
    const json flat = json::array({{{"x", -0.0075}, {"y", 0.0}}, {{"x", 0.0075}, {"y", 0.0}}});
    auto c = kelvin::extract_capacitor(cap({{"shape", shape},
                                            {"dimensions", {{"length", {{"nominal", 0.018}}}}},
                                            {"landPattern", {{"pads", flat}}}}));
    REQUIRE(c.has_value());
    CHECK(std::isnan(c->lead_pitch_m));
}


// Owner's rule (2026-11-09): a connector's board attach is an identity of the part and is
// compared even when the caller switches the footprint check off — one verdict, one note.
TEST_CASE("qarlos 2026-11-08: connector mount is compared with check_footprint off",
          "[qarlos][crossref]") {
    json orig = fpc("SMT", "rightAngle");
    json pf = fpc("PF", "rightAngle");
    pf["mount"] = "pressFit";
    pf["mounting"] = "pressFit";
    kelvin::crossref::Options opt;
    opt.max_results = 10;
    opt.check_footprint = false;
    auto r = kelvin::crossref::cross_reference("connector", orig,
                                               json::array({pf, with_status(fpc("SAME", "rightAngle"), "production")}), opt);
    const json* c = cand_by_mpn(r, "PF");
    REQUIRE(c);
    CHECK(count_params(*c, "mounting") == 1);
    CHECK(verdict_of(*c, "mounting") == "fail");
    CHECK((*c)["status"] == "no_substitute");
    CHECK(count_notes(*c, "mount") == 1);
    CHECK(has_note(*c, "board mount differs: smt -> pressFit"));
    const json* same = cand_by_mpn(r, "SAME");
    REQUIRE(same);
    CHECK(count_params(*same, "mounting") == 1);
    CHECK(verdict_of(*same, "mounting") == "pass");
    // Other families keep the mount inside the footprint gate: off means not compared.
    json rorig = {{"mpn", "O"}, {"value_si", 1e-7}, {"voltage", 50.0}, {"mount", "THT"}};
    json rsmd = {{"mpn", "S"}, {"lifecycle_status", "production"}, {"value_si", 1e-7}, {"voltage", 50.0}, {"mount", "SMT"}};
    auto rc = kelvin::crossref::cross_reference("capacitor", rorig, json::array({rsmd}), opt);
    CHECK(verdict_of(rc["candidates"][0], "mounting") == "");
}

// ── Qarlos audit of 2026-11-08 round 2: dual-diode current basis ─────────────
namespace {
json rect(const std::string& mpn, double if_avg, const std::string& dc = "",
          const std::string& ic = "") {
    json d = {{"mpn", mpn}, {"technology", "schottky"}, {"case_code", "ITO-220AB"},
              {"vrrm", 60.0}, {"if_avg", if_avg}, {"vf", 0.65}};
    d["die_configuration"] = dc.empty() ? json() : json(dc);
    d["internal_connection"] = ic.empty() ? json() : json(ic);
    return d;
}
}  // namespace

// Run 4 seed 20292785: VFT2060C-M3/4W (dual common-cathode, forwardCurrent 10 A per leg)
// against MBRF1560CT (record states no die configuration; 15 A is the vendor table's
// whole-device figure). if_avg was graded 'pass' on per-leg vs whole-device numbers.
TEST_CASE("qarlos 2026-11-08: a dual diode's per-leg current is compared like with like",
          "[qarlos][crossref][views]") {
    // Extraction carries the stated basis verbatim; absent stays empty.
    json env = {{"semiconductor", {{"diode", {{"manufacturerInfo",
        {{"name", "Vishay"}, {"reference", "VFT2060C-M3/4W"}, {"datasheetInfo",
            {{"part", {{"partNumber", "VFT2060C-M3/4W"}, {"subType", "schottky"},
                       {"dieConfiguration", "dual"}, {"internalConnection", "commonCathode"}}},
             {"electrical", {{"reverseVoltage", 60.0}, {"forwardCurrent", 10.0},
                             {"forwardVoltage", 0.65}}}}}}}}}}}};
    auto row = kelvin::extract_diode(env);
    REQUIRE(row.has_value());
    CHECK(row->die_configuration == "dual");
    CHECK(row->internal_connection == "commonCathode");
    CHECK(row->if_avg_rated == 10.0);
    json& part = env["semiconductor"]["diode"]["manufacturerInfo"]["datasheetInfo"]["part"];
    part.erase("dieConfiguration");
    part.erase("internalConnection");
    auto bare = kelvin::extract_diode(env);
    REQUIRE(bare.has_value());
    CHECK(bare->die_configuration.empty());
    CHECK(bare->internal_connection.empty());

    const json orig = rect("VFT2060C-M3/4W", 10.0, "dual", "commonCathode");
    auto r = kelvin::crossref::cross_reference(
        "diode", orig,
        json::array({with_status(rect("MBRF1560CT", 15.0), "production"),
                     with_status(rect("DUAL_PER_LEG_10", 10.0, "dual", "commonCathode"), "production"),
                     with_status(rect("DUAL_PER_LEG_5", 5.0, "dual", "commonCathode"), "production")}));
    // Unknown basis on the substitute: never a pass, the grade is capped, no reassuring
    // direction, and the note says why.
    const json mb = find_mpn(r, "MBRF1560CT");
    CHECK(verdict_of(mb, "if_avg") == "unverified");
    CHECK(mb["grade"] == "major_review");
    CHECK(mb["direction"] == "unknown");
    CHECK(mb["status"] != "no_substitute");
    CHECK(has_note(mb, "forward current not comparable"));
    CHECK(has_note(mb, "states no die configuration"));
    // Both per leg: compared as usual.
    CHECK(verdict_of(find_mpn(r, "DUAL_PER_LEG_10"), "if_avg") == "pass");
    CHECK(verdict_of(find_mpn(r, "DUAL_PER_LEG_5"), "if_avg") == "fail");
    // Settled under every reading (same seed, PMEG6010CEJ,115): 1 A is below 10 A per leg
    // even read as per leg, so it FAILS rather than hiding behind 'unverified'.
    auto r1 = kelvin::crossref::cross_reference("diode", orig,
                                                json::array({with_status(rect("PMEG6010CEJ,115", 1.0), "production")}));
    CHECK(verdict_of(r1["candidates"][0], "if_avg") == "fail");
    CHECK_FALSE(has_note(r1["candidates"][0], "forward current not comparable"));

    // The mirror image: an original stating no configuration against a stated dual.
    auto r2 = kelvin::crossref::cross_reference(
        "diode", with_status(rect("UNSTATED", 10.0), "production"),
        json::array({with_status(rect("DUAL_15", 15.0, "dual", "commonCathode"), "production"),
                     with_status(rect("DUAL_8", 8.0, "dual", "commonCathode"), "production"), with_status(rect("PLAIN_8", 8.0), "production")}));
    // 15 A per leg meets even the strictest reading of the original's 10 A: a pass.
    CHECK(verdict_of(find_mpn(r2, "DUAL_15"), "if_avg") == "pass");
    // 8 A per leg against 10 A that may be per leg or the whole device: unknown.
    CHECK(verdict_of(find_mpn(r2, "DUAL_8"), "if_avg") == "unverified");
    CHECK(find_mpn(r2, "DUAL_8")["grade"] == "major_review");
    CHECK(has_note(find_mpn(r2, "DUAL_8"), "the original's 10 A (its record states no die"));
    // Neither side multi-die: the schema's one-die reading, compared as stated.
    CHECK(verdict_of(find_mpn(r2, "PLAIN_8"), "if_avg") == "warn");
}

// Round-2 follow-up: a dual common-cathode rectifier is not a common-anode one, a series
// pair or a single diode. A stated mismatch rejects; a one-sided statement is unverified
// and keeps the row off drop_in; silence on both sides stays silent.
TEST_CASE("qarlos 2026-11-08: diode package topology must match where both records state it",
          "[qarlos][crossref]") {
    const json orig = rect("VFT2060C-M3/4W", 10.0, "dual", "commonCathode");
    auto r = kelvin::crossref::cross_reference(
        "diode", orig,
        json::array({with_status(rect("SAME_TOPO", 10.0, "dual", "commonCathode"), "production"),
                     rect("COMMON_ANODE", 10.0, "dual", "commonAnode"),
                     rect("SERIES_PAIR", 10.0, "dual", "series"),
                     rect("SINGLE_DIE", 10.0, "single"),
                     with_status(rect("NO_CONNECTION", 10.0, "dual"), "production")}));
    const json same = find_mpn(r, "SAME_TOPO");
    CHECK(verdict_of(same, "die_configuration") == "pass");
    CHECK(verdict_of(same, "internal_connection") == "pass");
    CHECK(same["grade"] == "drop_in");

    const json ca = find_mpn(r, "COMMON_ANODE");
    CHECK(ca["status"] == "no_substitute");
    CHECK(verdict_of(ca, "internal_connection") == "fail");
    CHECK(has_note(ca, "the original is 'commonCathode', the substitute 'commonAnode'"));
    CHECK(find_mpn(r, "SERIES_PAIR")["status"] == "no_substitute");

    const json single = find_mpn(r, "SINGLE_DIE");
    CHECK(single["status"] == "no_substitute");
    CHECK(verdict_of(single, "die_configuration") == "fail");
    CHECK(has_note(single, "the original is 'dual', the substitute 'single'"));

    // Configuration matches, connection stated on one side only: unverified, below drop_in,
    // but not a regression.
    const json nc = find_mpn(r, "NO_CONNECTION");
    CHECK(nc["status"] != "no_substitute");
    CHECK(verdict_of(nc, "internal_connection") == "unverified");
    CHECK(nc["grade"] == "minor_review");
    CHECK(has_note(nc, "internal connection 'commonCathode' and the substitute's states none"));

    // Neither side states either field: no topology verdict at all, drop_in stays reachable.
    auto r2 = kelvin::crossref::cross_reference("diode", rect("PLAIN_A", 10.0),
                                                json::array({with_status(rect("PLAIN_B", 10.0), "production")}));
    const json pb = r2["candidates"][0];
    CHECK(verdict_of(pb, "die_configuration") == "");
    CHECK(verdict_of(pb, "internal_connection") == "");
    CHECK(pb["grade"] == "drop_in");
}
// ── Resistors, Qarlos audit of 2026-11-08 (round 2; seeds 20269028, 20276947, 20284866,
// 20292785, 20300704). Each spec below is what web/src/crossref.js builds from the v19 row of
// the named TAS record (values copied from resistors.ndjson).
namespace {
json res_spec(const std::string& mpn, double r_ohm, double p_w, double tol_pct, json extra) {
    json o = {{"mpn", mpn}, {"value_si", r_ohm}, {"power_rating", p_w}, {"tolerance_pct", tol_pct}};
    o.update(extra);
    return o;
}
json res_by(const json& r, const std::string& mpn) {
    for (const auto& c : r["candidates"])
        if (c["mpn"] == mpn) return c;
    return json(nullptr);
}
kelvin::crossref::Options res_opt() {
    kelvin::crossref::Options opt;
    opt.max_results = 10;
    opt.check_footprint = false;  // the footprint cases below turn it back on
    return opt;
}
}  // namespace

TEST_CASE("qarlos 2026-11-08 r2: the resistor extractor carries technology, TCR, range, function",
          "[qarlos][views]") {
    auto env = [](json part, json mi_extra, json thermal) {
        json di = {{"part", part},
                   {"electrical", {{"resistance", {{"nominal", 4.7}}}, {"tolerance", 0.2},
                                   {"powerRating", 0.1}, {"temperatureCoefficient", 400}}}};
        if (!thermal.is_null()) di["thermal"] = thermal;
        json mi = {{"name", "KOA Speer"}, {"reference", "SG731JTTD4R7M"}, {"datasheetInfo", di}};
        mi.update(mi_extra);
        return json{{"resistor", {{"manufacturerInfo", mi}}}};
    };
    // SG731JTTD4R7M: the anti-pulse class is stated only in part.description.
    auto sg = kelvin::extract_resistor(
        env({{"partNumber", "SG731JTTD4R7M"}, {"series", "SG731JTTD"}, {"technology", "thickFilm"},
             {"case", "0603"}, {"description", "Anti Pulse Chip Resistors"}},
            json::object(), {{"operatingTemperature", {{"minimum", -55}, {"maximum", 155}}}}));
    REQUIRE(sg.has_value());
    CHECK(sg->technology == "thickFilm");
    CHECK(sg->tcr == Approx(400.0));
    CHECK(sg->temp_min_c == Approx(-55.0));
    CHECK(sg->temp_max_c == Approx(155.0));
    CHECK(sg->pulse_withstanding);
    CHECK_FALSE(sg->current_sense);
    // ERJ6DQJ1R5V: current sensing from the technology enum.
    auto erj = kelvin::extract_resistor(
        env({{"partNumber", "ERJ6DQJ1R5V"}, {"technology", "currentSenseShunt"}},
            {{"family", "Current Sensing Resistors Thick Film Type"}}, nullptr));
    REQUIRE(erj.has_value());
    CHECK(erj->current_sense);
    CHECK(std::isnan(erj->temp_max_c));
    // Panasonic ERJ-P: "Anti-Surge" in the family string, hyphenated.
    CHECK(kelvin::resistor_function_class("thickFilm",
                                          {"Anti-Surge High Power Thick Film Chip Resistors"})
              .pulse_withstanding);
    // A general-purpose chip states neither; the MPN is never read.
    auto aa = kelvin::resistor_function_class("thickFilm", {"AA"});
    CHECK_FALSE(aa.pulse_withstanding);
    CHECK_FALSE(aa.current_sense);
}

// Run2 RNC55K1472FSB14 (-65..175 degC) took MF0204FTE52-14K7 (-55..155 degC) as a clean
// pass; run5 M55342H12B20E0PT5 (150 degC) took RN73H1JTTD2002B05 (125 degC) as minor_review.
TEST_CASE("qarlos 2026-11-08 r2: a resistor's operating range must cover the original's",
          "[qarlos][crossref]") {
    json orig = res_spec("RNC55K1472FSB14", 14700.0, 0.125, 1.0,
                         {{"technology", "metalFilm"}, {"temp_min_C", -65.0}, {"temp_max_C", 175.0}});
    json mf0 = with_status(res_spec("MF0204FTE52-14K7", 14700.0, 0.4, 1.0,
                        {{"technology", "metalFilm"}, {"temp_min_C", -65.0}, {"temp_max_C", 155.0}}), "production");
    json silent = with_status(res_spec("NO_RANGE", 14700.0, 0.4, 1.0, {{"technology", "metalFilm"}}), "production");
    json same = with_status(res_spec("SAME_RANGE", 14700.0, 0.125, 1.0,
                         {{"technology", "metalFilm"}, {"temp_min_C", -65.0}, {"temp_max_C", 175.0}}), "production");
    auto r = kelvin::crossref::cross_reference("resistor", orig, json::array({mf0, silent, same}),
                                               res_opt());
    const json m = res_by(r, "MF0204FTE52-14K7");
    REQUIRE(!m.is_null());
    CHECK(verdict_of(m, "temp_max_C") == "fail");
    CHECK(m["grade"] == "major_review");
    CHECK(m["direction"] != "upgrade");
    CHECK(has_note(m, "rated only to +155"));
    // Unknown is UNVERIFIED and noted (secondary since 2026-11-09: no cap).
    const json s = res_by(r, "NO_RANGE");
    REQUIRE(!s.is_null());
    CHECK(verdict_of(s, "temp_max_C") == "unverified");
    CHECK(s["grade"] == "drop_in");  // owner 2026-11-09: operating range is secondary
    CHECK(has_note(s, "states no maximum operating temperature"));
    // The same range: no cap from it.
    CHECK(res_by(r, "SAME_RANGE")["grade"] == "drop_in");
    // A warmer minimum is the same rule at the other end.
    json warm = mf0;
    warm["mpn"] = "WARM_MIN";
    warm["lifecycle_status"] = "production";
    warm["temp_min_C"] = -55.0;
    warm["temp_max_C"] = 175.0;
    auto r2 = kelvin::crossref::cross_reference("resistor", orig, json::array({warm}), res_opt());
    CHECK(verdict_of(r2["candidates"][0], "temp_min_C") == "fail");
}

// Run2 RN55E90R9BRE6: 0.125 W at 70 degC, curve 70/125/175 -> 100/80/0 %. MFP-25BRD52-91R
// (0.25 W, 70/155 -> 100/0 %) and RT0805BRD0790R9L (0.125 W, same curve) were graded
// power_rating pass / upgrade / equivalent: at 125 degC they carry 0.088 W and 0.044 W
// against the original's 0.1 W.
TEST_CASE("qarlos 2026-11-08 r2: resistor power must hold along the original's derating curve",
          "[qarlos][crossref]") {
    json orig = res_spec("RN55E90R9BRE6", 90.9, 0.125, 0.1,
                         {{"power_rating_temperature", 70.0},
                          {"derating_temperature", {-65.0, 70.0, 125.0, 175.0}},
                          {"derating_amplitude", {1.0, 1.0, 0.8, 0.0}}});
    auto curve155 = [](const char* mpn, double p) {
        return res_spec(mpn, 90.9, p, 0.1,
                        {{"derating_temperature", {-55.0, 70.0, 155.0}},
                         {"derating_amplitude", {1.0, 1.0, 0.0}}});
    };
    // Same curve shape as the original, twice the power: ahead everywhere.
    json strong = with_status(res_spec("STRONG", 90.9, 0.25, 0.1,
                           {{"derating_temperature", {-65.0, 70.0, 125.0, 175.0}},
                            {"derating_amplitude", {1.0, 1.0, 0.8, 0.0}}}), "production");
    auto r = kelvin::crossref::cross_reference(
        "resistor", orig,
        json::array({with_status(curve155("MFP-25BRD52-91R", 0.25), "production"), with_status(curve155("RT0805BRD0790R9L", 0.125), "production"), strong}),
        res_opt());
    for (const char* m : {"MFP-25BRD52-91R", "RT0805BRD0790R9L"}) {
        const json c = res_by(r, m);
        REQUIRE(!c.is_null());
        CHECK(verdict_of(c, "power_rating") == "fail");
        CHECK(c["direction"] != "upgrade");
        CHECK(c["direction"] != "equivalent");
        CHECK(c["grade"] == "major_review");
        CHECK(has_note(c, "power compared along both derating curves"));
    }
    CHECK(verdict_of(res_by(r, "STRONG"), "power_rating") == "pass");
    CHECK(res_by(r, "STRONG")["direction"] == "upgrade");
}

// Run1 ERJ6DQJ1R5V (currentSenseShunt) took SR0805JR-471R5L (thickFilm) as drop_in; run3
// SG731JTTD4R7M (anti pulse) took AA0603JR-074R7L as drop_in; run4 M55342H09B10D0PWS
// (thinFilm) took ERJA1AF100U (currentSenseShunt) as equivalent with no caveat.
TEST_CASE("qarlos 2026-11-08 r2: a resistor technology or function change is not a drop-in",
          "[qarlos][crossref]") {
    json erj = res_spec("ERJ6DQJ1R5V", 1.5, 0.5, 5.0,
                        {{"technology", "currentSenseShunt"}, {"current_sense", true},
                         {"tcr", 100.0}});
    json sr = with_status(res_spec("SR0805JR-471R5L", 1.5, 0.5, 5.0,
                       {{"technology", "thickFilm"}, {"current_sense", false}}), "production");
    // A thick-film record whose series says current sensing: the same class written two ways.
    json rl73 = with_status(res_spec("RL73_SENSE", 1.5, 0.5, 5.0,
                         {{"technology", "thickFilm"}, {"current_sense", true}, {"tcr", 100.0}}), "production");
    auto r = kelvin::crossref::cross_reference("resistor", erj, json::array({sr, rl73}), res_opt());
    const json s = res_by(r, "SR0805JR-471R5L");
    REQUIRE(!s.is_null());
    CHECK(verdict_of(s, "current_sense") == "fail");
    CHECK(s["grade"] == "major_review");
    CHECK(s["direction"] == "downgrade");
    CHECK(has_note(s, "current-sense resistor by its record"));
    const json k = res_by(r, "RL73_SENSE");
    CHECK(verdict_of(k, "current_sense") == "pass");
    CHECK(verdict_of(k, "technology") == "");
    CHECK(k["grade"] == "drop_in");

    json sg = res_spec("SG731JTTD4R7M", 4.7, 0.1, 20.0,
                       {{"technology", "thickFilm"}, {"pulse_withstanding", true}});
    json aa = with_status(res_spec("AA0603JR-074R7L", 4.7, 0.1, 5.0, {{"technology", "thickFilm"}}), "production");
    auto r2 = kelvin::crossref::cross_reference("resistor", sg, json::array({aa}), res_opt());
    const json a = r2["candidates"][0];
    CHECK(verdict_of(a, "pulse_withstanding") == "fail");
    CHECK(a["grade"] == "major_review");
    CHECK(has_note(a, "pulse/surge-withstanding"));

    json m55 = res_spec("M55342H09B10D0PWS", 10.0, 1.0, 1.0, {{"technology", "thinFilm"}});
    json erja = with_status(res_spec("ERJA1AF100U", 10.0, 1.33, 1.0,
                         {{"technology", "currentSenseShunt"}, {"current_sense", true}}), "production");
    auto r3 = kelvin::crossref::cross_reference("resistor", m55, json::array({erja}), res_opt());
    const json e = r3["candidates"][0];
    CHECK(verdict_of(e, "technology") == "warn");
    CHECK(e["grade"] != "drop_in");
    CHECK(has_note(e, "thinFilm -> currentSenseShunt"));
}

// Run3 TNPW0805680RDETA (thin film, 25 ppm/K) took ERJS06D6800V (thick film, 100 ppm/K)
// with nothing said about either.
TEST_CASE("qarlos 2026-11-08 r2: a worse resistor TCR is flagged with both values",
          "[qarlos][crossref]") {
    json tnpw = res_spec("TNPW0805680RDETA", 680.0, 0.125, 0.5,
                         {{"technology", "thinFilm"}, {"tcr", 25.0}});
    json erjs = with_status(res_spec("ERJS06D6800V", 680.0, 0.125, 0.5,
                         {{"technology", "thickFilm"}, {"tcr", 100.0}}), "production");
    auto r = kelvin::crossref::cross_reference("resistor", tnpw, json::array({erjs}), res_opt());
    const json c = r["candidates"][0];
    const std::string tv = verdict_of(c, "tcr");
    CHECK((tv == "warn" || tv == "fail"));
    CHECK(has_note(c, "TCR +/-100 ppm/K vs the original's +/-25 ppm/K"));
    CHECK(verdict_of(c, "technology") == "warn");
    CHECK(c["grade"] != "drop_in");
}

// Run4 M55342H09B10D0PWS (drawn 6.58 x 3.15 mm, no case code) took AC1225FK-0710RL (1225,
// 3.2 x 6.4 mm, terminations on the long sides) as footprint "fits".
TEST_CASE("qarlos 2026-11-08 r2: a wide-terminal 1225 does not fit a conventional land",
          "[qarlos][crossref][dims]") {
    using kelvin::crossref::wide_terminal_chip_code;
    CHECK(wide_terminal_chip_code("1225"));
    CHECK(wide_terminal_chip_code("0612"));
    CHECK_FALSE(wide_terminal_chip_code("2512"));
    CHECK_FALSE(wide_terminal_chip_code("0204"));  // MELF size code, not a chip
    json m55 = res_spec("M55342H09B10D0PWS", 10.0, 1.0, 1.0,
                        {{"length_m", 6.5786e-3}, {"width_m", 3.1496e-3}});
    json ac = with_status(res_spec("AC1225FK-0710RL", 10.0, 2.0, 1.0,
                       {{"case_code", "1225"}, {"length_m", 3.2e-3}, {"width_m", 6.4e-3},
                        {"height_m", 0.55e-3}}), "production");
    kelvin::crossref::Options opt;
    opt.max_results = 10;
    auto r = kelvin::crossref::cross_reference("resistor", m55, json::array({ac}), opt);
    const json c = r["candidates"][0];
    CHECK(c["footprint"] == "unknown");
    CHECK(verdict_of(c, "footprint") == "unverified");
    CHECK(c["grade"] != "drop_in");
    CHECK(has_note(c, "wide-terminal 1225"));
    // 1225 against 1225 is the same land.
    json ac2 = ac;
    ac2["mpn"] = "ERJA1AF100U";
    ac2["lifecycle_status"] = "production";
    auto r2 = kelvin::crossref::cross_reference("resistor", ac, json::array({ac2}), opt);
    CHECK(r2["candidates"][0]["footprint"] == "fits");
}

// Run4 CRCW060333K2DHECP (0603, drawn 1.55 x 0.85 mm) took AT0603DRD0733K2L (0603, drawn
// 1.6 x 0.8 mm) flagged "about one case size larger".
TEST_CASE("qarlos 2026-11-08 r2: two 0603 drawings a few percent apart are the same land",
          "[qarlos][crossref][dims]") {
    json crcw = res_spec("CRCW060333K2DHECP", 33200.0, 0.1, 0.5,
                         {{"case_code", "0603"}, {"length_m", 1.55e-3}, {"width_m", 0.85e-3},
                          {"height_m", 0.45e-3}});
    json at = with_status(res_spec("AT0603DRD0733K2L", 33200.0, 0.1, 0.5,
                       {{"case_code", "0603"}, {"length_m", 1.6e-3}, {"width_m", 0.8e-3},
                        {"height_m", 0.45e-3}}), "production");
    // A record that writes 0603 but draws a body 20 % longer is still flagged.
    json odd = at;
    odd["mpn"] = "ODD_0603";
    odd["lifecycle_status"] = "production";
    odd["length_m"] = 1.86e-3;
    kelvin::crossref::Options opt;
    opt.max_results = 10;
    auto r = kelvin::crossref::cross_reference("resistor", crcw, json::array({at, odd}), opt);
    const json a = res_by(r, "AT0603DRD0733K2L");
    REQUIRE(!a.is_null());
    CHECK(a["footprint"] == "fits");
    CHECK(verdict_of(a, "footprint") == "pass");
    CHECK_FALSE(has_note(a, "one case size larger"));
    CHECK(res_by(r, "ODD_0603")["footprint"] == "one_size_larger");
}

// Run2 seed 20276947: RNC55K1472FSB14 (6.35 x 2.39 mm) took ERJS14F1472U (3.2 x 2.5 mm) and
// ERJS12F1472U (4.5 x 3.2 mm) as "about one case size larger". Half as long and 5 % wider
// is a different land, not a larger case; ERJS1TF1472U (6.4 x 3.2 mm) really is larger.
TEST_CASE("qarlos 2026-11-08 r3: a body longer on one axis and shorter on the other is a different land",
          "[qarlos][crossref][dims]") {
    json rnc = res_spec("RNC55K1472FSB14", 14700.0, 0.1, 1.0,
                        {{"length_m", 6.35e-3}, {"width_m", 2.39e-3}});
    json s14 = with_status(res_spec("ERJS14F1472U", 14700.0, 0.5, 1.0,
                        {{"length_m", 3.2e-3}, {"width_m", 2.5e-3}}), "production");
    json s12 = with_status(res_spec("ERJS12F1472U", 14700.0, 0.75, 1.0,
                        {{"length_m", 4.5e-3}, {"width_m", 3.2e-3}}), "production");
    json s1t = with_status(res_spec("ERJS1TF1472U", 14700.0, 1.0, 1.0,
                        {{"length_m", 6.4e-3}, {"width_m", 3.2e-3}}), "production");
    kelvin::crossref::Options opt;
    opt.max_results = 10;
    auto r = kelvin::crossref::cross_reference("resistor", rnc, json::array({s14, s12, s1t}), opt);
    for (const char* m : {"ERJS14F1472U", "ERJS12F1472U"}) {
        const json c = res_by(r, m);
        REQUIRE(!c.is_null());
        CHECK(c["footprint"] == "different_case");
        CHECK(verdict_of(c, "footprint") == "warn");
        CHECK(c["grade"] == "minor_review");
        CHECK_FALSE(has_note(c, "one case size larger"));
        CHECK(has_note(c, "different land, not a larger case"));
    }
    CHECK(has_note(res_by(r, "ERJS14F1472U"), "3.2 x 2.5 mm vs 6.35 x 2.39 mm"));
    const json t = res_by(r, "ERJS1TF1472U");
    CHECK(t["footprint"] == "one_size_larger");
    CHECK(has_note(t, "about one case size larger"));

    // Chip against chip with crossed axes, on a capacitor (no resistor same-code rule):
    // a 2.0 x 2.0 mm body for a 3.2 x 1.6 mm one is 25 % wider and 37 % shorter.
    json cap_o = {{"mpn", "CAP_O"}, {"value_si", 1e-6}, {"voltage", 50.0},
                  {"length_m", 3.2e-3}, {"width_m", 1.6e-3}};
    json cap_s = {{"mpn", "CAP_S"}, {"lifecycle_status", "production"}, {"value_si", 1e-6}, {"voltage", 50.0},
                  {"length_m", 2.0e-3}, {"width_m", 2.0e-3}};
    auto rc = kelvin::crossref::cross_reference("capacitor", cap_o, json::array({cap_s}), opt);
    const json cs = rc["candidates"][0];
    CHECK(cs["footprint"] == "different_case");
    CHECK(has_note(cs, "different land, not a larger case (2 x 2 mm vs 3.2 x 1.6 mm)"));
}

// The resistor extractor used to put a "typical" +/-5 % on every record whose
// electrical.tolerance was absent or 0, so an unstated part was compared — and selected — as a
// 5 % one. Absent stays absent: NaN in the row, null tolerance_pct in the spec (crossref.js),
// UNVERIFIED in the ranker, and rejected as tolerance_unknown by the selector.
TEST_CASE("qarlos 2026-11-08 r2: an unstated resistor tolerance stays unverified",
          "[qarlos][views][crossref]") {
    auto env = [](json elec) {
        json di = {{"part", {{"partNumber", "NO_TOL"}, {"technology", "thickFilm"}}},
                   {"electrical", elec}};
        return json{{"resistor",
                     {{"manufacturerInfo",
                       {{"name", "X"}, {"reference", "NO_TOL"}, {"datasheetInfo", di}}}}}};
    };
    auto absent = kelvin::extract_resistor(env({{"resistance", {{"nominal", 100.0}}}}));
    REQUIRE(absent.has_value());
    CHECK(std::isnan(absent->tolerance));
    auto zero = kelvin::extract_resistor(
        env({{"resistance", {{"nominal", 100.0}}}, {"tolerance", 0.0}}));
    REQUIRE(zero.has_value());
    CHECK(std::isnan(zero->tolerance));
    auto stated = kelvin::extract_resistor(
        env({{"resistance", {{"nominal", 100.0}}}, {"tolerance", 0.01}}));
    REQUIRE(stated.has_value());
    CHECK(stated->tolerance == Approx(0.01));

    // The ranker: a candidate with no tolerance on record is UNVERIFIED on tolerance.
    json orig = res_spec("ORIG", 100.0, 0.1, 1.0, json::object());
    json cand = {{"mpn", "NO_TOL"}, {"lifecycle_status", "production"}, {"value_si", 100.0}, {"power_rating", 0.1},
                 {"tolerance_pct", nullptr}};
    auto r = kelvin::crossref::cross_reference("resistor", orig, json::array({cand}), res_opt());
    REQUIRE(r["candidates"].size() == 1);
    CHECK(verdict_of(r["candidates"][0], "tolerance_pct") == "unverified");

    // The selector: the unstated row is not passed as a tight one.
    kelvin::Shard<kelvin::ResistorRow> shard;
    shard.rows.push_back(*absent);
    shard.meta.source_line_count = 1;
    kelvin::ResistorConstraints rc;
    rc.target_ohms = 100.0;
    rc.max_tolerance = 0.05;
    try {
        kelvin::select_resistor(shard, rc);
        FAIL("an unstated tolerance passed a 5 % limit");
    } catch (const kelvin::NoCandidates& e) {
        CHECK(e.rejections.value("tolerance_unknown", 0) == 1);
    }
}


// ── Qarlos 2026-11-09 (seeds 20365838, 20575296, 20680025, 20784754) ─────────

// 380LX151M450K022 (1.7 A @ 20 kHz) against MAL219857151E3 (1.36 A @ 100 Hz): the ripple
// rating was failed across two frequencies with no caveat. Different stated frequencies, or a
// stated original frequency against an unstated one, are UNVERIFIED, noted, capped at
// minor_review and directionless; same frequency or an unstated original compare as before.
TEST_CASE("qarlos 2026-11-09: ripple current is compared only at a common frequency",
          "[qarlos][views][crossref]") {
    auto env = [](json elec) {
        elec["capacitance"] = {{"nominal", 150e-6}};
        elec["ratedVoltage"] = 450.0;
        json di = {{"part", {{"partNumber", "380LX151M450K022"},
                             {"technology", "aluminum-electrolytic-wet"}}},
                   {"electrical", elec}};
        return json{{"capacitor", {{"manufacturerInfo", {{"name", "Cornell Dubilier"},
                                                         {"reference", "380LX151M450K022"},
                                                         {"datasheetInfo", di}}}}}};
    };
    auto row = kelvin::extract_capacitor(env({{"rippleCurrent", 1.7},
                                              {"rippleCurrentFrequency", 20000.0}}));
    REQUIRE(row.has_value());
    CHECK(row->ripple_current_frequency == 20000.0);
    // a frequency with no ripple value quoted at it is not carried
    auto bare = kelvin::extract_capacitor(env({{"rippleCurrentFrequency", 120.0}}));
    REQUIRE(bare.has_value());
    CHECK(std::isnan(bare->ripple_current_frequency));

    auto cap = [](const char* mpn, double ir, std::optional<double> f) {
        json j = {{"mpn", mpn}, {"value_si", 150e-6}, {"voltage", 450.0},
                  {"technology", "aluminum-electrolytic-wet"}, {"esr", 0.44},
                  {"ripple_current", ir}};
        j["ripple_current_frequency"] = f ? json(*f) : json(nullptr);
        return j;
    };
    const json orig = cap("380LX151M450K022", 1.7, 20000.0);
    kelvin::crossref::Options opt;
    opt.check_footprint = false;
    // different frequencies: unverified, both values and frequencies named
    {
        auto r = kelvin::crossref::cross_reference(
            "capacitor", orig, json::array({with_status(cap("MAL219857151E3", 1.36, 100.0), "production")}), opt);
        const json& c = r["candidates"][0];
        CHECK(verdict_of(c, "ripple_current") == "unverified");
        CHECK(has_note(c, "original 1.7 A at 20000 Hz, substitute 1.36 A at 100 Hz"));
        CHECK(c["status"] == "partial");
        CHECK(c["grade"] == "minor_review");
        CHECK(c["direction"] != "downgrade");
    }
    // the substitute states no frequency: unverified too
    {
        auto r = kelvin::crossref::cross_reference(
            "capacitor", orig, json::array({with_status(cap("NOFREQ", 1.36, std::nullopt), "production")}), opt);
        const json& c = r["candidates"][0];
        CHECK(verdict_of(c, "ripple_current") == "unverified");
        CHECK(has_note(c, "states 1.36 A at no frequency"));
        CHECK(c["grade"] == "minor_review");
    }
    // same frequency: compared as stated, a real shortfall still fails
    {
        auto r = kelvin::crossref::cross_reference(
            "capacitor", orig, json::array({with_status(cap("SAMEF", 1.36, 20000.0), "production")}), opt);
        CHECK(verdict_of(r["candidates"][0], "ripple_current") == "fail");
    }
    // the original states no frequency: compared as stated, as before
    {
        auto r = kelvin::crossref::cross_reference(
            "capacitor", cap("ORIG_NOF", 1.7, std::nullopt),
            json::array({with_status(cap("SUB", 1.36, 100.0), "production")}), opt);
        CHECK(verdict_of(r["candidates"][0], "ripple_current") == "fail");
    }
}

// 380LX151M450K022 / 475VXH330MEFCSN35X35 state shape.assembly "Snap-In" (a CAS enum value);
// Kelvin did not classify it and the note called the original's mount "not stated". Snap-In
// is a through-hole board process; a stated but unclassifiable mount is quoted as stated.
TEST_CASE("qarlos 2026-11-09: a stated Snap-In mount is classified and never 'not stated'",
          "[qarlos][crossref][dims]") {
    using kelvin::crossref::normalize_mount;
    CHECK(normalize_mount("Snap-In") == "leaded");
    // Screw Type is classified since the round-5..7 fix (its own class, "screw"; see the
    // screw-terminal test below). Chassis Mount is the CAS value that stays unclassified.
    CHECK(normalize_mount("Screw Type") == "screw");
    CHECK(normalize_mount("Chassis Mount").empty());
    json orig = {{"mpn", "380LX151M450K022"}, {"value_si", 150e-6}, {"voltage", 450.0},
                 {"technology", "aluminum-electrolytic-wet"}, {"mount", "Snap-In"}};
    json tht = {{"mpn", "THT_CAN"}, {"lifecycle_status", "production"}, {"value_si", 150e-6}, {"voltage", 450.0},
                {"technology", "aluminum-electrolytic-wet"}, {"mount", "THT"}};
    json smt = tht;
    smt["mpn"] = "SMT_CAN";
    smt["mount"] = "SMT";
    json unstated = tht;
    unstated["mpn"] = "NO_MOUNT";
    unstated["lifecycle_status"] = "production";
    unstated["mount"] = "";
    auto r = kelvin::crossref::cross_reference("capacitor", orig,
                                               json::array({tht, smt, unstated}));
    int seen = 0;
    for (const auto& c : r["candidates"]) {
        CHECK_FALSE(has_note(c, "original: not stated"));
        if (c["mpn"] == "SMT_CAN") {
            ++seen;
            CHECK(c["status"] == "no_substitute");
            CHECK(has_note(c, "mount type incompatible: Snap-In -> SMT"));
        }
        if (c["mpn"] == "THT_CAN") {
            ++seen;
            CHECK(verdict_of(c, "mounting") != "fail");
        }
        if (c["mpn"] == "NO_MOUNT") {
            ++seen;
            CHECK(has_note(c, "original: leaded"));
        }
    }
    CHECK(seen == 3);
    // A stated mount Kelvin cannot classify is quoted, not called absent. This used "Screw
    // Type", which is now classified (a screw-terminal original against a THT can is an
    // established mismatch, asserted here); the unclassifiable case is CAS "Chassis Mount".
    json screw = orig;
    screw["mount"] = "Screw Type";
    auto r2 = kelvin::crossref::cross_reference("capacitor", screw, json::array({tht}));
    CHECK(r2["candidates"][0]["status"] == "no_substitute");
    CHECK(has_note(r2["candidates"][0], "mount type incompatible: Screw Type -> THT"));
    json chassis = orig;
    chassis["mount"] = "Chassis Mount";
    auto r3 = kelvin::crossref::cross_reference("capacitor", chassis, json::array({tht}));
    CHECK(has_note(r3["candidates"][0], "original: \"Chassis Mount\""));
}

// F339MX252231KIM2T0 states part.safetyClass x2 at 310 VAC and no series name, so the
// series-name gate never engaged and non-safety DC film parts came back 'recommended'.
TEST_CASE("qarlos 2026-11-09: a stated safety class and AC rating are extracted and compared",
          "[qarlos][views][crossref]") {
    json elec = {{"capacitance", {{"nominal", 2.2e-6}}}, {"ratedVoltage", 310.0},
                 {"voltageRatedAcMax", 310.0}};
    json env = {{"capacitor", {{"manufacturerInfo", {{"name", "Vishay"},
        {"reference", "F339MX252231KIM2T0"},
        {"datasheetInfo", {{"part", {{"partNumber", "F339MX252231KIM2T0"},
                                     {"technology", "film-polypropylene"},
                                     {"safetyClass", {{"class", "x2"}}}}},
                           {"electrical", elec}}}}}}}};
    auto row = kelvin::extract_capacitor(env);
    REQUIRE(row.has_value());
    CHECK(row->safety_class == "x2");
    CHECK(row->v_rated_ac == 310.0);

    auto cap = [](const char* mpn, json cls, json vac) {
        return json{{"mpn", mpn}, {"value_si", 2.2e-6}, {"voltage", 400.0},
                    {"technology", "film-polypropylene"}, {"family", ""},
                    {"safety_class", cls}, {"voltage_ac", vac}};
    };
    json orig = cap("F339MX252231KIM2T0", "x2", 310.0);
    orig["voltage"] = 310.0;
    kelvin::crossref::Options opt;
    opt.check_footprint = false;
    auto run = [&](const json& c) {
        return kelvin::crossref::cross_reference("capacitor", orig, json::array({c}), opt)
            ["candidates"][0];
    };
    // R75MR422050H4J: a DC film part with no class and no AC rating is never recommended
    {
        json c = run(with_status(cap("R75MR422050H4J", nullptr, nullptr), "production"));
        CHECK(c["status"] != "recommended");
        CHECK(verdict_of(c, "safety_class") == "unverified");
        CHECK(verdict_of(c, "voltage_ac") == "unverified");
        CHECK(c["grade"] == "major_review");
    }
    // X1 covers X2
    CHECK(run(with_status(cap("X1PART", "x1", 310.0), "production"))["status"] == "recommended");
    CHECK(verdict_of(run(with_status(cap("X1Y2PART", "x1y2", 310.0), "production")), "safety_class") == "pass");
    // a stated class on the other axis, or a stated "none", is a mismatch and rejects
    {
        json c = run(cap("Y2PART", "y2", 310.0));
        CHECK(c["status"] == "no_substitute");
        CHECK(verdict_of(c, "safety_class") == "fail");
        CHECK(has_note(c, "holds no X-class approval"));
        json n = run(with_status(cap("NONE", "none", 310.0), "production"));
        CHECK(n["status"] == "no_substitute");
        CHECK(has_note(n, "NO safety-class approval"));
    }
    // a lower AC rating is a FAIL and rejects
    {
        json c = run(cap("X2_275", "x2", 275.0));
        CHECK(c["status"] == "no_substitute");
        CHECK(verdict_of(c, "voltage_ac") == "fail");
        CHECK(has_note(c, "275 V AC vs the original's 310 V AC"));
    }
    // Y1 covers Y2; an original with no class compares nothing
    {
        json y2 = cap("Y2ORIG", "y2", 300.0);
        auto r = kelvin::crossref::cross_reference(
            "capacitor", y2, json::array({with_status(cap("Y1PART", "y1", 300.0), "production")}), opt);
        CHECK(verdict_of(r["candidates"][0], "safety_class") == "pass");
        json plain = cap("PLAIN", nullptr, nullptr);
        auto r2 = kelvin::crossref::cross_reference(
            "capacitor", plain, json::array({with_status(cap("NONE", "none", nullptr), "production")}), opt);
        CHECK(verdict_of(r2["candidates"][0], "safety_class").empty());
        CHECK(verdict_of(r2["candidates"][0], "voltage_ac").empty());
    }
    // a token outside the CAS enum is malformed data, not "no class"
    CHECK_THROWS_AS(run(cap("BAD", "x9", 310.0)), std::invalid_argument);
}

// XT26008-T-K (-55..200 degC) took 125 degC chip inductors with no caveat: the magnetic row
// carried no temperature range. Extracted now, and compared with the resistor rule.
TEST_CASE("qarlos 2026-11-09: a magnetic's operating range is extracted and must be covered",
          "[qarlos][views][crossref]") {
    json env = {{"magnetic", {{"manufacturerInfo", {{"name", "Vanguard Electronics"},
        {"reference", "XT26008-T-K"},
        {"datasheetInfo", {{"electrical", json::array({{{"subtype", "inductor"},
                                                        {"inductance", {{"nominal", 4.7e-8}}},
                                                        {"ratedCurrents", {0.55}}}})},
                           {"thermal", {{"operatingTemperature",
                                         {{"minimum", -55.0}, {"maximum", 200.0}}}}}}}}}}}};
    auto row = kelvin::extract_magnetic(env);
    REQUIRE(row.has_value());
    CHECK(row->temp_min_c == -55.0);
    CHECK(row->temp_max_c == 200.0);

    auto ind = [](const char* mpn, json lo, json hi) {
        return json{{"mpn", mpn}, {"value_si", 4.7e-8}, {"rated_current", 0.55},
                    {"saturation_current", 0.7}, {"dcr", 0.08}, {"temp_min_C", lo},
                    {"temp_max_C", hi}};
    };
    json orig = ind("XT26008-T-K", -55.0, 200.0);
    kelvin::crossref::Options opt;
    opt.check_footprint = false;
    auto r = kelvin::crossref::cross_reference(
        "magnetic", orig,
        json::array({with_status(ind("LQW18AS47NG00", -40.0, 125.0), "production"), with_status(ind("COVERS", -55.0, 200.0), "production"),
                     with_status(ind("NO_RANGE", nullptr, nullptr), "production")}),
        opt);
    int seen = 0;
    for (const auto& c : r["candidates"]) {
        if (c["mpn"] == "LQW18AS47NG00") {
            ++seen;
            CHECK(verdict_of(c, "temp_max_C") == "fail");
            CHECK(verdict_of(c, "temp_min_C") == "fail");
            CHECK(c["grade"] == "major_review");
            CHECK(has_note(c, "rated only to +125"));
        }
        if (c["mpn"] == "COVERS") {
            ++seen;
            CHECK(verdict_of(c, "temp_max_C") == "pass");
            CHECK(c["grade"] == "drop_in");
        }
        if (c["mpn"] == "NO_RANGE") {
            ++seen;
            CHECK(verdict_of(c, "temp_max_C") == "unverified");
            CHECK(c["grade"] == "drop_in");  // owner 2026-11-09: range is secondary
            CHECK(has_note(c, "states no maximum operating temperature"));
        }
    }
    CHECK(seen == 3);
    // a one-degree shortfall is still a FAIL: no warn band
    auto r2 = kelvin::crossref::cross_reference(
        "magnetic", orig, json::array({with_status(ind("ONE_SHORT", -55.0, 199.0), "production")}), opt);
    CHECK(verdict_of(r2["candidates"][0], "temp_max_C") == "fail");
}

// ── Resistors, Qarlos audit rounds 5-7 (2026-11-09). Every record below is the REAL TAS record
// from resistors.ndjson (provenance dropped), run through extract_resistor and turned into the
// ranker spec exactly as web/src/crossref.js builds it (base() + the resistor spec()).
namespace {
json res_record_spec(const char* raw) {
    const auto row = kelvin::extract_resistor(json::parse(raw));
    REQUIRE(row.has_value());
    auto num_or_null = [](double v) { return std::isnan(v) ? json(nullptr) : json(v); };
    auto pos_or_null = [](double v) { return (!std::isnan(v) && v > 0) ? json(v) : json(nullptr); };
    json s = {{"mpn", row->mpn},
              {"length_m", pos_or_null(row->length_m)},
              {"width_m", pos_or_null(row->width_m)},
              {"height_m", pos_or_null(row->height_m)},
              {"case_code", row->case_code},
              {"mount", row->mount},
              {"lead_pitch_m", pos_or_null(row->lead_pitch_m)},
              {"is_production", row->is_production},
              {"lifecycle_status", row->status.empty() ? json(nullptr) : json(row->status)},
              {"provenance_retracted", row->provenance_retracted},
              {"provenance_inferred_only", row->provenance_inferred_only},
              {"value_si", pos_or_null(row->resistance)},
              {"power_rating", pos_or_null(row->power_rating)},
              {"tolerance_pct", (!std::isnan(row->tolerance) && row->tolerance > 0)
                                    ? json(row->tolerance * 100)
                                    : json(nullptr)},
              {"family", row->family},
              {"power_rating_temperature", num_or_null(row->power_rating_temperature)},
              {"technology", row->technology},
              {"tcr", num_or_null(row->tcr)},
              {"temp_min_C", num_or_null(row->temp_min_c)},
              {"temp_max_C", num_or_null(row->temp_max_c)},
              {"current_sense", row->current_sense},
              {"pulse_withstanding", row->pulse_withstanding},
              {"max_voltage_V", pos_or_null(row->max_voltage)},
              {"number_of_elements", pos_or_null(row->number_of_elements)},
              {"internal_connection", row->internal_connection.empty()
                                          ? json(nullptr)
                                          : json(row->internal_connection)}};
    s["derating_temperature"] =
        row->derating_temperature.empty() ? json(nullptr) : json(row->derating_temperature);
    s["derating_amplitude"] =
        row->derating_amplitude.empty() ? json(nullptr) : json(row->derating_amplitude);
    return s;
}
json res_find(const json& r, const std::string& mpn) {
    for (const auto& c : r["candidates"])
        if (c["mpn"] == mpn) return c;
    return json(nullptr);
}

// Originals.
const char* kRWR80S28R0FSRSL = R"J({"resistor":{"manufacturerInfo":{"name":"Vishay","reference":"RWR80S28R0FSRSL","datasheetInfo":{"part":{"partNumber":"RWR80S28R0FSRSL","technology":"wirewound","series":"RWR80"},"electrical":{"resistance":{"nominal":28.0},"tolerance":0.01,"powerRating":2,"temperatureCoefficient":20,"powerRatingTemperature":25},"thermal":{"operatingTemperature":{"minimum":-55,"maximum":250}},"factors":{"powerDerating":{"temperature":[-60,25,250],"amplitude":[1,1,0]}},"mechanical":{"length":{"nominal":0.01031,"minimum":0.009523,"maximum":0.011097},"diameter":{"nominal":0.00239,"minimum":0.001603,"maximum":0.003177}}}}}})J";
const char* kRLR32C2701GRRSL = R"J({"resistor":{"manufacturerInfo":{"name":"Vishay","reference":"RLR32C2701GRRSL","datasheetInfo":{"part":{"partNumber":"RLR32C2701GRRSL","technology":"metalFilm","series":"RLR32"},"electrical":{"resistance":{"nominal":2700.0},"tolerance":0.02,"powerRating":1.0,"temperatureCoefficient":100,"powerRatingTemperature":70,"maxVoltage":500},"thermal":{"operatingTemperature":{"minimum":-65,"maximum":150}},"factors":{"powerDerating":{"temperature":[-65,70,150],"amplitude":[1,1,0]}},"mechanical":{"length":{"nominal":0.01427,"minimum":0.01348,"maximum":0.01506},"diameter":{"nominal":0.00483,"minimum":0.00445,"maximum":0.00521}}}}}})J";
const char* kERJB2CJR024V = R"J({"resistor":{"manufacturerInfo":{"name":"Panasonic","reference":"ERJB2CJR024V","status":"production","family":"High Power Current Sensing Resistors, Wide Terminal Type","datasheetInfo":{"part":{"partNumber":"ERJB2CJR024V","technology":"currentSenseShunt","series":"High Power Current Sensing Resistors, Wide Terminal Type","case":"0612"},"electrical":{"resistance":{"nominal":0.024},"tolerance":0.05,"powerRating":1.5},"mechanical":{"length":{"nominal":0.0016},"width":{"nominal":0.0032},"landPattern":{"pattern":"singleRow","originDatum":"padCentroid","pads":[{"id":"1","x":-0.00075,"y":0.0,"shape":"rectangle","width":0.001,"height":0.0034},{"id":"2","x":0.00075,"y":0.0,"shape":"rectangle","width":0.001,"height":0.0034}]}}}}}})J";
const char* kCMF5586R600DHEA = R"J({"resistor":{"manufacturerInfo":{"name":"Vishay","reference":"CMF5586R600DHEA","datasheetInfo":{"part":{"partNumber":"CMF5586R600DHEA","technology":"metalFilm","series":"CMF55"},"electrical":{"resistance":{"nominal":86.6},"tolerance":0.005,"powerRating":0.6,"temperatureCoefficient":50,"powerRatingTemperature":70,"maxVoltage":350},"thermal":{"operatingTemperature":{"minimum":-55,"maximum":155}},"factors":{"powerDerating":{"temperature":[-55,70,155],"amplitude":[1,1,0]}},"mechanical":{"length":{"maximum":0.0065},"diameter":{"maximum":0.0025}}}}}})J";
const char* kRK73H2AATTE3324F = R"J({"resistor":{"manufacturerInfo":{"name":"KOA Speer","reference":"RK73H2AATTE3324F","datasheetInfo":{"part":{"partNumber":"RK73H2AATTE3324F","series":"RK73H2AATTE","technology":"thickFilm","case":"0805","description":"Flat Chip Resistors(Precision Grade)"},"electrical":{"resistance":{"nominal":3320000},"tolerance":0.01,"temperatureCoefficient":400,"powerRating":0.25,"powerRatingTemperature":70,"maxVoltage":150,"maxOverloadVoltage":200},"thermal":{"operatingTemperature":{"minimum":-55,"maximum":155}},"mechanical":{"length":{"nominal":0.002,"minimum":0.0018,"maximum":0.0022},"width":{"nominal":0.00125,"minimum":0.00115,"maximum":0.00135},"height":{"nominal":0.00055,"minimum":0.00045,"maximum":0.00065},"assemblyType":"smt"}}}}})J";
const char* kSR732ATTDR412F = R"J({"resistor":{"manufacturerInfo":{"name":"KOA Speer","reference":"SR732ATTDR412F","datasheetInfo":{"part":{"partNumber":"SR732ATTDR412F","series":"SR732ATTD","technology":"thickFilm","case":"0805","description":"Low Resistance Flat Chip Resistors"},"electrical":{"resistance":{"nominal":0.412},"tolerance":0.01,"temperatureCoefficient":100,"powerRating":0.5,"powerRatingTemperature":70},"thermal":{"operatingTemperature":{"minimum":-55,"maximum":150}},"mechanical":{"length":{"nominal":0.002,"minimum":0.0018,"maximum":0.0022},"width":{"nominal":0.00125,"minimum":0.00115,"maximum":0.00135},"height":{"nominal":0.0005,"minimum":0.0004,"maximum":0.0006},"assemblyType":"smt"}}}}})J";
const char* kMFR25FTE52422K = R"J({"resistor":{"manufacturerInfo":{"name":"YAGEO","reference":"MFR-25FTE52-422K","datasheetInfo":{"part":{"partNumber":"MFR-25FTE52-422K","technology":"thinFilm","series":"MFR"},"electrical":{"resistance":{"nominal":422000.0},"tolerance":0.01,"powerRating":0.25,"powerRatingTemperature":70,"temperatureCoefficient":50.0},"thermal":{"operatingTemperature":{"minimum":-55.0,"maximum":155.0}},"factors":{"powerDerating":{"temperature":[-55,70,155],"amplitude":[1,1,0]}}}}}})J";
const char* kCRCW080530R0JNTA = R"J({"resistor":{"manufacturerInfo":{"name":"Vishay","reference":"CRCW080530R0JNTA","datasheetInfo":{"part":{"partNumber":"CRCW080530R0JNTA","technology":"thickFilm","series":"CRCW0805","case":"0805"},"electrical":{"resistance":{"nominal":30.0},"tolerance":0.05,"powerRating":0.125,"temperatureCoefficient":200,"powerRatingTemperature":70,"maxVoltage":150},"thermal":{"operatingTemperature":{"minimum":-55,"maximum":155}},"factors":{"powerDerating":{"temperature":[-55,70,155],"amplitude":[1,1,0]}},"mechanical":{"length":{"nominal":0.002,"minimum":0.0019,"maximum":0.0022},"width":{"nominal":0.00125,"minimum":0.0011,"maximum":0.0014},"height":{"nominal":0.0005,"minimum":0.0004,"maximum":0.0006}}}}}})J";

// Candidates.
const char* kAC0612FR0727RL = R"J({"resistor":{"manufacturerInfo":{"name":"YAGEO","reference":"AC0612FR-0727RL","status":"production","family":"AC Wide Terminal","datasheetInfo":{"part":{"partNumber":"AC0612FR-0727RL","technology":"thickFilm","case":"0612"},"electrical":{"resistance":{"nominal":27.0},"tolerance":0.01,"powerRating":1.0},"mechanical":{"length":{"nominal":0.0016},"height":{"nominal":0.00055},"width":{"nominal":0.0032,"minimum":0.003,"maximum":0.0034}},"thermal":{"operatingTemperature":{"minimum":-55.0,"maximum":155.0}}}}}})J";
const char* kERJA1AF272U = R"J({"resistor":{"manufacturerInfo":{"name":"Panasonic","reference":"ERJA1AF272U","status":"production","family":"High Power Current Sensing Resistors, Wide Terminal Type","datasheetInfo":{"part":{"partNumber":"ERJA1AF272U","technology":"currentSenseShunt","series":"High Power Current Sensing Resistors, Wide Terminal Type","case":"1225"},"electrical":{"resistance":{"nominal":2700.0},"tolerance":0.01,"powerRating":1.33,"temperatureCoefficient":100.0},"mechanical":{"length":{"nominal":0.0032},"width":{"nominal":0.0064}}}}}})J";
const char* kERJB2AF272V = R"J({"resistor":{"manufacturerInfo":{"name":"Panasonic","reference":"ERJB2AF272V","status":"production","family":"High Power Current Sensing Resistors, Wide Terminal Type","datasheetInfo":{"part":{"partNumber":"ERJB2AF272V","technology":"currentSenseShunt","series":"High Power Current Sensing Resistors, Wide Terminal Type","case":"0612"},"electrical":{"resistance":{"nominal":2700.0},"tolerance":0.01,"powerRating":0.75,"temperatureCoefficient":100.0},"mechanical":{"length":{"nominal":0.0016},"width":{"nominal":0.0032}}}}}})J";
const char* kLVR03R0250FE70 = R"J({"resistor":{"manufacturerInfo":{"name":"Vishay","reference":"LVR03R0250FE70","datasheetInfo":{"part":{"partNumber":"LVR03R0250FE70","technology":"currentSenseShunt","series":"LVR03"},"electrical":{"resistance":{"nominal":0.025},"tolerance":0.01,"powerRating":3.0,"powerRatingTemperature":25}}}}})J";
const char* k4_1879645_6 = R"J({"resistor":{"manufacturerInfo":{"name":"TE Connectivity","reference":"4-1879645-6","datasheetInfo":{"part":{"partNumber":"4-1879645-6","description":"86.6 ohm, Thin Film, Precision Resistor, .5 %, .25 W, ±50 ppm/°C, Axial-Leaded, Copper Termination, 7.2 x 2.5 mm, Bandoliered, Holsworthy Holco","technology":"thinFilm","series":"Holsworthy"},"electrical":{"resistance":{"nominal":86.6},"tolerance":0.005,"powerRating":0.25,"temperatureCoefficient":50.0}}}}})J";
const char* kMF1_2CC86R6D = R"J({"resistor":{"manufacturerInfo":{"name":"KOA Speer","reference":"MF1/2CC86R6D","datasheetInfo":{"part":{"partNumber":"MF1/2CC86R6D","series":"MF1/2","technology":"metalFilm","description":"Coat-Insulated Fixed Metal Film Resistors"},"electrical":{"resistance":{"nominal":86.6},"tolerance":0.005,"powerRating":0.5,"powerRatingTemperature":70,"maxVoltage":350,"maxOverloadVoltage":700,"temperatureCoefficient":50},"thermal":{"operatingTemperature":{"minimum":-55,"maximum":155}},"mechanical":{"length":{"nominal":0.009,"minimum":0.008,"maximum":0.01},"diameter":{"nominal":0.0035,"minimum":0.0031,"maximum":0.0039},"assemblyType":"tht"}}}}})J";
const char* k1623220_1 = R"J({"resistor":{"manufacturerInfo":{"name":"TE Connectivity","reference":"1623220-1","datasheetInfo":{"part":{"partNumber":"1623220-1","description":"3.3M ohm, Thick Film, General Purpose Resistor, 1 %, 0805, .125 W, ±100 ppm/°C, Solder, 2 Terminations, .55 mm [.022 in] Height, NEOHM CRG","technology":"thickFilm","series":"Neohm","case":"0805"},"electrical":{"resistance":{"nominal":3300000.0},"tolerance":0.01,"powerRating":0.125,"temperatureCoefficient":100.0}}}}})J";
const char* kERJU6QFR43V = R"J({"resistor":{"manufacturerInfo":{"name":"Panasonic","reference":"ERJU6QFR43V","family":"Anti-Sulfurated Thick Film Chip Resistors","datasheetInfo":{"part":{"partNumber":"ERJU6QFR43V","technology":"thickFilm","series":"Anti-Sulfurated Thick Film Chip Resistors","case":"0805"},"electrical":{"resistance":{"nominal":0.43},"tolerance":0.01,"powerRating":0.25},"mechanical":{"length":{"nominal":0.002},"width":{"nominal":0.00125}}}}}})J";
const char* kERJ6BQFR43V = R"J({"resistor":{"manufacturerInfo":{"name":"Panasonic","reference":"ERJ6BQFR43V","family":"Current Sensing Resistors Thick Film Type","datasheetInfo":{"part":{"partNumber":"ERJ6BQFR43V","technology":"currentSenseShunt","series":"Current Sensing Resistors Thick Film Type","case":"0805"},"electrical":{"resistance":{"nominal":0.43},"tolerance":0.01,"powerRating":0.33},"mechanical":{"length":{"nominal":0.002},"width":{"nominal":0.00125}}}}}})J";
const char* kERA6AED4223V = R"J({"resistor":{"manufacturerInfo":{"name":"Panasonic","reference":"ERA6AED4223V","family":"Thin film chip resistors (High reliability type)","datasheetInfo":{"part":{"partNumber":"ERA6AED4223V","technology":"thinFilm","series":"Thin film chip resistors (High reliability type)","case":"0805"},"electrical":{"resistance":{"nominal":422000.0},"tolerance":0.005,"powerRating":0.125,"temperatureCoefficient":25.0},"mechanical":{"length":{"nominal":0.002},"width":{"nominal":0.00125}}}}}})J";
const char* kAC0805JR0730RL = R"J({"resistor":{"manufacturerInfo":{"name":"YAGEO","reference":"AC0805JR-0730RL","status":"production","family":"AC","datasheetInfo":{"part":{"partNumber":"AC0805JR-0730RL","technology":"thickFilm","case":"0805"},"electrical":{"resistance":{"nominal":30.0},"tolerance":0.05,"powerRating":0.125},"mechanical":{"length":{"nominal":0.002},"height":{"nominal":0.0005},"width":{"nominal":0.00125,"minimum":0.00115,"maximum":0.00135}},"thermal":{"operatingTemperature":{"minimum":-55.0,"maximum":155.0}},"factors":{"powerDerating":{"temperature":[-55,70,155],"amplitude":[1,1,0]}}}}}})J";
}  // namespace

// r5.2 RWR80S28R0FSRSL -> AC0612FR-0727RL, r5.3 RLR32C2701GRRSL -> ERJA1AF272U, r6.5
// ERJB2CJR024V -> LVR03R0250FE70: the wide-terminal note said the outlines "match when
// turned" for a 10 mm axial body, a 14 mm axial body and a part with no dimensions at all.
TEST_CASE("qarlos 2026-11-09 r5-7: the wide-terminal note claims only the outline it compared",
          "[qarlos][crossref][dims]") {
    kelvin::crossref::Options opt;
    opt.max_results = 10;
    auto one = [&](const char* o, const char* c) {
        auto r = kelvin::crossref::cross_reference("resistor", res_record_spec(o),
                                                   json::array({res_record_spec(c)}), opt);
        REQUIRE(r["candidates"].size() == 1);
        return r["candidates"][0];
    };
    struct Wide { const char* orig; const char* cand; const char* wide; const char* plain; };
    for (const Wide& w : {Wide{kRWR80S28R0FSRSL, kAC0612FR0727RL, "substitute 1.6 x 3.2 mm",
                               "original 10.31 x 2.39 mm"},
                          Wide{kRLR32C2701GRRSL, kERJA1AF272U, "substitute 3.2 x 6.4 mm",
                               "original 14.27 x 4.83 mm"}}) {
        INFO(w.wide);
        const json k = one(w.orig, w.cand);
        CHECK(verdict_of(k, "footprint") == "unverified");
        CHECK(has_note(k, "wide-terminal"));
        CHECK_FALSE(has_note(k, "match only when turned"));
        CHECK(has_note(k, "the outlines differ as well"));
        CHECK(has_note(k, w.wide));
        CHECK(has_note(k, w.plain));
        CHECK(k["grade"] != "drop_in");
    }
    // The LVR candidate states neither a case code nor any dimension.
    const json lvr = one(kERJB2CJR024V, kLVR03R0250FE70);
    CHECK(verdict_of(lvr, "footprint") == "unverified");
    CHECK(lvr["grade"] != "drop_in");
    CHECK(has_note(lvr, "wide-terminal 0612"));
    CHECK_FALSE(has_note(lvr, "match only when turned"));
    CHECK(has_note(lvr, "the substitute's record states no complete outline dimensions"));
    // The established case: M55342H09B10D0PWS's 6.58 x 3.15 mm drawing is the 1225 box turned.
    json m55 = {{"mpn", "M55342H09B10D0PWS"}, {"value_si", 2700.0}, {"power_rating", 1.0},
                {"tolerance_pct", 1.0}, {"length_m", 6.5786e-3}, {"width_m", 3.1496e-3}};
    auto r = kelvin::crossref::cross_reference("resistor", m55,
                                               json::array({res_record_spec(kERJA1AF272U)}), opt);
    REQUIRE(r["candidates"].size() == 1);
    CHECK(has_note(r["candidates"][0], "the outlines match only when turned"));
}

// r5.3, r5.4, r7.1, r7.2, r7.4: a lower nominal power against an original whose rating is
// stated at a temperature. e537384 made the no-basis shortfall a FAIL; these are the audited
// pairs from their real records, plus a substitute WITH a stated basis (KOA MF1/2CC86R6D,
// 0.5 W at 70 degC) against CMF55's 0.6 W at 70 degC.
TEST_CASE("qarlos 2026-11-09 r5-7: a lower resistor power is never graded upgrade or equivalent",
          "[qarlos][crossref]") {
    auto opt = res_opt();
    // status: the substitute's TAS record status (its fixture copy states none).
    struct Pair { const char* orig; const char* cand; const char* mpn; const char* status; };
    for (const Pair& p : {Pair{kRLR32C2701GRRSL, kERJB2AF272V, "ERJB2AF272V", "production"},
                          Pair{kCMF5586R600DHEA, k4_1879645_6, "4-1879645-6", "production"},
                          Pair{kCMF5586R600DHEA, kMF1_2CC86R6D, "MF1/2CC86R6D", "production"},
                          Pair{kRK73H2AATTE3324F, k1623220_1, "1623220-1", "production"},
                          Pair{kSR732ATTDR412F, kERJU6QFR43V, "ERJU6QFR43V", "production"},
                          Pair{kSR732ATTDR412F, kERJ6BQFR43V, "ERJ6BQFR43V", "production"},
                          Pair{kMFR25FTE52422K, kERA6AED4223V, "ERA6AED4223V", "production"}}) {
        INFO(p.mpn);
        auto r = kelvin::crossref::cross_reference("resistor", res_record_spec(p.orig),
                                                   json::array({with_status(res_record_spec(p.cand), p.status)}), opt);
        const json c = res_find(r, p.mpn);
        REQUIRE(!c.is_null());
        CHECK(verdict_of(c, "power_rating") == "fail");
        CHECK(c["direction"] != "upgrade");
        CHECK(c["direction"] != "equivalent");
        CHECK(c["grade"] != "drop_in");
        CHECK(c["grade"] != "minor_review");
    }
}

// r7.3 CRCW080530R0JNTA (200 ppm/K) took three YAGEO AC0805 parts, whose records state no TCR,
// as drop_in with no note.
TEST_CASE("qarlos 2026-11-09 r5-7: a TCR the substitute does not state is unverified and noted",
          "[qarlos][crossref]") {
    auto opt = res_opt();
    auto r = kelvin::crossref::cross_reference("resistor", res_record_spec(kCRCW080530R0JNTA),
                                               json::array({res_record_spec(kAC0805JR0730RL)}),
                                               opt);
    const json c = res_find(r, "AC0805JR-0730RL");
    REQUIRE(!c.is_null());
    CHECK(verdict_of(c, "tcr") == "unverified");
    CHECK(c["grade"] == "drop_in");  // owner 2026-11-09: TCR is secondary, no cap
    CHECK(has_note(c, "the original states a TCR of +/-200 ppm/K"));
    CHECK(has_note(c, "substitute's record states none"));
    // Neither side states a TCR: the gap is common to every candidate, nothing is said.
    json o = res_record_spec(kCRCW080530R0JNTA);
    o["tcr"] = nullptr;
    auto r2 = kelvin::crossref::cross_reference("resistor", o,
                                                json::array({res_record_spec(kAC0805JR0730RL)}),
                                                opt);
    REQUIRE(r2["candidates"].size() == 1);
    CHECK_FALSE(has_note(r2["candidates"][0], "states a TCR"));
    CHECK(r2["candidates"][0]["grade"] == "drop_in");
}

// ── Qarlos 2026-11-09 rounds 5-6: timing frequency identity, stability, control pin; MOSFET Qg ──
namespace {
// The spec web/src/crossref.js builds for a timing row, from the REAL TAS record fields
// (frequency, frequencyStability x 1e6, supply, operating range, outputType, enableFunction).
json osc(const std::string& mpn, double f, double stability_frac, double vmin, double vmax,
         double tmin, double tmax, const char* enable) {
    json o = {{"mpn", mpn}, {"subtype", "oscillator"}, {"technology", "crystalOscillator"},
              {"device_type", "oscillator"}, {"frequency", f},
              {"stability_ppm", stability_frac * 1e6}, {"output_type", "cmos"},
              {"supply_min_V", vmin}, {"supply_max_V", vmax},
              {"temp_min_C", tmin}, {"temp_max_C", tmax}};
    o["enable_function"] = enable ? json(enable) : json(nullptr);
    return o;
}
json run_timing(const json& orig, const json& cands) {
    kelvin::crossref::Options opt;
    opt.check_footprint = false;
    return kelvin::crossref::cross_reference("timeBase", orig, cands, opt);
}
}  // namespace

// ECS-3225SMVQ-250-DS-TR (25 MHz, 20 ppm) took SG-8018CA 25.001250M-TJHSA0 (+50 ppm) as a
// frequency 'pass' (seed 20889483); ASSVP-14.7456MHZ-R-C16 took SG-8018CA 14.7450M-TJHPA0
// (-40.7 ppm) the same way (seed 21622586). The 1e-4 relative band was 100 ppm. A different
// nominal frequency rejects, with both frequencies and the offset in ppm.
TEST_CASE("qarlos 2026-11-09: an oscillator's nominal frequency is identity, not a band",
          "[qarlos][crossref]") {
    const json ecs = osc("ECS-3225SMVQ-250-DS-TR", 25000000.0, 1.9999999999999998e-05, 1.62,
                         3.63, -40.0, 125.0, nullptr);
    auto r = run_timing(ecs, json::array({
        osc("SG-8018CA 25.001250M-TJHSA0", 25001250.0, 4.9999999999999996e-05, 1.62, 3.63,
            -40.0, 105.0, nullptr),
        with_status(osc("SAME-25M-20PPM", 25000000.0, 2e-05, 1.62, 3.63, -40.0, 125.0, nullptr), "production")}));
    const json* off = cand_by_mpn(r, "SG-8018CA 25.001250M-TJHSA0");
    REQUIRE(off);
    CHECK(verdict_of(*off, "frequency") == "fail");
    CHECK((*off)["status"] == "no_substitute");
    CHECK(has_note(*off, "the original is 25000000 Hz, the substitute 25001250 Hz (+50.0 ppm)"));
    // Equal nominal (and 2e-05 vs 1.9999999999999998e-05 is the same 20 ppm): a pass,
    // and the stability compare is equal, not looser.
    const json* same = cand_by_mpn(r, "SAME-25M-20PPM");
    REQUIRE(same);
    CHECK(verdict_of(*same, "frequency") == "pass");
    CHECK(verdict_of(*same, "stability_ppm") == "pass");
    CHECK((*same)["grade"] == "drop_in");

    const json assvp = osc("ASSVP-14.7456MHZ-R-C16", 14745600.0, 2.4999999999999998e-05, 3.3,
                           3.3, -40.0, 85.0, "standby");
    auto r2 = run_timing(assvp, json::array({osc("SG-8018CA 14.7450M-TJHPA0", 14745000.0,
                                                 4.9999999999999996e-05, 1.62, 3.63, -40.0,
                                                 105.0, nullptr)}));
    const json& c2 = r2["candidates"][0];
    CHECK(c2["status"] == "no_substitute");
    CHECK(has_note(c2, "(-40.7 ppm)"));
}

// Stability (+/- ppm) is a separate axis from the nominal: equal or tighter passes, looser
// by any amount FAILs (the old 2x band warned a 50 ppm part for a 25 ppm one), unstated on
// the substitute is UNVERIFIED and noted (secondary since 2026-11-09: no cap).
TEST_CASE("qarlos 2026-11-09: a looser oscillator stability fails; unstated is unverified",
          "[qarlos][crossref]") {
    const json orig = osc("ASSVP-14.7456MHZ-R-C16", 14745600.0, 2.4999999999999998e-05, 3.3,
                          3.3, -40.0, 85.0, "standby");
    json nostab = with_status(osc("NOSTAB", 14745600.0, 0.0, 3.3, 3.3, -40.0, 85.0, "standby"), "production");
    nostab["stability_ppm"] = nullptr;
    auto r = run_timing(orig, json::array({
        with_status(osc("LOOSER-50", 14745600.0, 4.9999999999999996e-05, 3.3, 3.3, -40.0, 85.0, "standby"), "production"),
        with_status(osc("TIGHTER-20", 14745600.0, 2e-05, 3.3, 3.3, -40.0, 85.0, "standby"), "production"), nostab}));
    const json* loose = cand_by_mpn(r, "LOOSER-50");
    REQUIRE(loose);
    CHECK(verdict_of(*loose, "stability_ppm") == "fail");
    CHECK((*loose)["grade"] == "major_review");
    CHECK(has_note(*loose, "looser frequency stability: the substitute is +/-50 ppm against "
                           "the original's +/-25 ppm"));
    const json* tight = cand_by_mpn(r, "TIGHTER-20");
    REQUIRE(tight);
    CHECK(verdict_of(*tight, "stability_ppm") == "pass");
    const json* none = cand_by_mpn(r, "NOSTAB");
    REQUIRE(none);
    CHECK(verdict_of(*none, "stability_ppm") == "unverified");
    CHECK((*none)["grade"] == "drop_in");  // owner 2026-11-09: stability is secondary
    CHECK(has_note(*none, "the original's frequency stability is +/-25 ppm; the substitute's "
                          "record states none"));
}

// ISM92-3251BH-25.000 MHZ (ILSI, enableFunction outputEnable) took ASFL1-25.000MHZ-LC-T
// (standby) and every other standby part as drop_in with no note (seed 21832044). The pin-1
// function is pinout identity: both stated and different rejects; one side only is
// UNVERIFIED and capped.
TEST_CASE("qarlos 2026-11-09: an oscillator's control-pin function is pinout identity",
          "[qarlos][views][crossref]") {
    json env = {{"timeBase", {{"oscillator", {{"manufacturerInfo", {{"name", "ILSI"},
        {"reference", "ISM92-3251BH-25.000 MHZ"}, {"status", "production"},
        {"datasheetInfo", {{"part", {{"partNumber", "ISM92-3251BH-25.000 MHZ"},
                                     {"package", "5032 4-SMD"}}},
            {"electrical", {{"technology", "crystalOscillator"}, {"frequency", 25000000.0},
                            {"frequencyStability", 4.9999999999999996e-05},
                            {"outputType", "cmos"},
                            {"supply", {{"minimumSupplyVoltage", 3.3},
                                        {"maximumSupplyVoltage", 3.3},
                                        {"currentConsumption", 0.04}}},
                            {"enableFunction", "outputEnable"}}},
            {"thermal", {{"operatingTemperature", {{"minimum", -40.0},
                                                    {"maximum", 85.0}}}}}}}}}}}}}};
    auto row = kelvin::extract_timing(env);
    REQUIRE(row.has_value());
    CHECK(row->enable_function == "outputEnable");

    const json ism = osc("ISM92-3251BH-25.000 MHZ", 25000000.0, 4.9999999999999996e-05, 3.3,
                         3.3, -40.0, 85.0, "outputEnable");
    auto r = run_timing(ism, json::array({
        osc("ASFL1-25.000MHZ-LC-T", 25000000.0, 4.9999999999999996e-05, 3.3, 3.3, -40.0, 85.0,
            "standby"),
        with_status(osc("NO-PIN-FN", 25000000.0, 4.9999999999999996e-05, 3.3, 3.3, -40.0, 85.0, nullptr), "production"),
        with_status(osc("OE-TOO", 25000000.0, 4.9999999999999996e-05, 3.3, 3.3, -40.0, 85.0,
            "outputEnable"), "production")}));
    const json* sb = cand_by_mpn(r, "ASFL1-25.000MHZ-LC-T");
    REQUIRE(sb);
    CHECK(verdict_of(*sb, "enable_function") == "fail");
    CHECK((*sb)["status"] == "no_substitute");
    CHECK(has_note(*sb, "control-pin function differs: the original's is 'outputEnable', the "
                        "substitute's 'standby'"));
    const json* unk = cand_by_mpn(r, "NO-PIN-FN");
    REQUIRE(unk);
    CHECK(verdict_of(*unk, "enable_function") == "unverified");
    CHECK((*unk)["status"] != "no_substitute");
    CHECK((*unk)["grade"] != "drop_in");
    CHECK(has_note(*unk, "the original's control pin is 'outputEnable'"));
    const json* oe = cand_by_mpn(r, "OE-TOO");
    REQUIRE(oe);
    CHECK(verdict_of(*oe, "enable_function") == "pass");
    CHECK((*oe)["grade"] == "drop_in");
    // Stated on the substitute only: unverified the other way round, also capped.
    auto r2 = run_timing(osc("ORIG-NOFN", 25000000.0, 5e-05, 3.3, 3.3, -40.0, 85.0, nullptr),
                         json::array({with_status(osc("SUB-SB", 25000000.0, 5e-05, 3.3, 3.3, -40.0, 85.0,
                                          "standby"), "production")}));
    CHECK(verdict_of(r2["candidates"][0], "enable_function") == "unverified");
    CHECK(r2["candidates"][0]["grade"] != "drop_in");
    CHECK(has_note(r2["candidates"][0], "the substitute's control pin is 'standby'"));
}

// Owner decision 2026-11-09: output enable and tri-state are ONE pin function (both gate
// the output to high impedance with the oscillator running), so OE against triState passes
// with no note; standby is a different function and still rejects with its note. The
// original is the real ISM92-3251BH-25.000 MHZ record (outputEnable). No TAS timing record
// states "triState" today (2,484 outputEnable, 7,247 standby, 1,061 none), so the triState
// side is the same part with only its control-pin function changed.
TEST_CASE("qarlos 2026-11-09: output enable and tri-state are one control-pin function",
          "[qarlos][crossref]") {
    const json ism = osc("ISM92-3251BH-25.000 MHZ", 25000000.0, 4.9999999999999996e-05, 3.3,
                         3.3, -40.0, 85.0, "outputEnable");
    auto r = run_timing(ism, json::array({
        with_status(osc("TRISTATE-SAME", 25000000.0, 4.9999999999999996e-05, 3.3, 3.3, -40.0, 85.0,
            "triState"), "production"),
        osc("ASFL1-25.000MHZ-LC-T", 25000000.0, 4.9999999999999996e-05, 3.3, 3.3, -40.0, 85.0,
            "standby")}));
    const json* ts = cand_by_mpn(r, "TRISTATE-SAME");
    REQUIRE(ts);
    CHECK(verdict_of(*ts, "enable_function") == "pass");
    CHECK((*ts)["grade"] == "drop_in");
    CHECK_FALSE(has_note(*ts, "control-pin function differs"));
    CHECK_FALSE(has_note(*ts, "control pin is"));
    const json* sb = cand_by_mpn(r, "ASFL1-25.000MHZ-LC-T");
    REQUIRE(sb);
    CHECK(verdict_of(*sb, "enable_function") == "fail");
    CHECK((*sb)["status"] == "no_substitute");
    CHECK(has_note(*sb, "control-pin function differs: the original's is 'outputEnable', the "
                        "substitute's 'standby'"));
    // The same equivalence the other way round: a triState original takes an OE part.
    auto r2 = run_timing(osc("TRISTATE-ORIG", 25000000.0, 5e-05, 3.3, 3.3, -40.0, 85.0,
                             "triState"),
                         json::array({with_status(osc("OE-SUB", 25000000.0, 5e-05, 3.3, 3.3, -40.0, 85.0,
                                          "outputEnable"), "production"),
                                      osc("NONE-SUB", 25000000.0, 5e-05, 3.3, 3.3, -40.0, 85.0,
                                          "none")}));
    const json* oe = cand_by_mpn(r2, "OE-SUB");
    REQUIRE(oe);
    CHECK(verdict_of(*oe, "enable_function") == "pass");
    const json* none = cand_by_mpn(r2, "NONE-SUB");
    REQUIRE(none);
    CHECK(verdict_of(*none, "enable_function") == "fail");
    CHECK(has_note(*none, "the original's is 'triState', the substitute's 'none'"));
}

// SSM3J132TU (Toshiba, 33 nC) took SiA477EDJT (Vishay, 3.3000000000000004e-08 in its record)
// with Qg 'warn' (seed 20889483): the strict `sv <= ov` read the last-bit difference as a
// higher Qg. Equal is a pass; lower is better; higher still warns / fails.
TEST_CASE("qarlos 2026-11-09: an equal MOSFET Qg is a pass, not a warn", "[qarlos][crossref]") {
    auto orig_row = kelvin::extract_mosfet(mosfet_env("SSM3J132TU", "pChannel",
        {{"drainSourceVoltage", -12.0}, {"gateSourceVoltageMax", 6.0},
         {"continuousDrainCurrent", -5.4}, {"powerDissipation", 0.5},
         {"inputCapacitance", 2.7e-09}, {"totalGateCharge", 3.3e-08}, {"onResistance", 0.017},
         {"onResistanceVgs", 4.5},
         {"gateThresholdVoltage", {{"minimum", -1.0}, {"maximum", -0.3}}}}));
    auto sub_row = kelvin::extract_mosfet(mosfet_env("SiA477EDJT", "pChannel",
        {{"drainSourceVoltage", -12.0}, {"continuousDrainCurrent", -12},
         {"gateSourceVoltageMax", 8}, {"powerDissipation", 19},
         {"outputCapacitance", 7.25e-10}, {"totalGateCharge", 3.3000000000000004e-08},
         {"onResistance", 0.013000000000000001},
         {"gateThresholdVoltage", {{"minimum", -1.0}}}}));
    REQUIRE(orig_row.has_value());
    REQUIRE(sub_row.has_value());
    auto spec = [](const kelvin::MosfetRow& m) {
        // The fields web/src/crossref.js passes for the Qg compare (qg = qg_total).
        return json{{"mpn", m.mpn}, {"vds", m.vds_rated}, {"id", m.id_continuous},
                    {"rds_on", m.rds_on}, {"qg", m.qg_total}, {"channel", m.channel}};
    };
    kelvin::crossref::Options opt;
    opt.check_footprint = false;
    auto r = kelvin::crossref::cross_reference("mosfet", spec(*orig_row),
                                               json::array({with_status(spec(*sub_row), "production")}), opt);
    CHECK(verdict_of(r["candidates"][0], "qg") == "pass");
    // Direction is unchanged: a real increase still warns, a decrease passes.
    json higher = spec(*sub_row);
    higher["mpn"] = "HIGHER";
    higher["lifecycle_status"] = "production";
    higher["qg"] = 4.0e-08;
    json lower = spec(*sub_row);
    lower["mpn"] = "LOWER";
    lower["lifecycle_status"] = "production";
    lower["qg"] = 2.0e-08;
    auto r2 = kelvin::crossref::cross_reference("mosfet", spec(*orig_row),
                                                json::array({higher, lower}), opt);
    const json* hi = cand_by_mpn(r2, "HIGHER");
    const json* lo = cand_by_mpn(r2, "LOWER");
    REQUIRE(hi);
    REQUIRE(lo);
    CHECK(verdict_of(*hi, "qg") == "warn");
    CHECK(verdict_of(*lo, "qg") == "pass");
}

// ── Qarlos rounds 5-7 (2026-11-09), magnetic + capacitor ─────────────────────
namespace {
json mag_env(const char* mfr, const char* mpn, json elec) {
    return json{{"magnetic", {{"manufacturerInfo", {{"name", mfr}, {"reference", mpn},
        {"datasheetInfo", {{"electrical", json::array({elec})}}}}}}}};
}
json cap_env(const char* mfr, const char* mpn, json part, json mech, json elec) {
    part["partNumber"] = mpn;
    return json{{"capacitor", {{"manufacturerInfo", {{"name", mfr}, {"reference", mpn},
        {"datasheetInfo", {{"part", part}, {"mechanical", mech}, {"electrical", elec}}}}}}}};
}
// The magnetic spec block exactly as web/src/crossref.js builds it from the browse row.
json mag_spec(const kelvin::MagneticRow& r) {
    json row;
    kelvin::browse::extra_row_json(r, row);
    auto nz = [](double v) { return std::isnan(v) || !(v > 0) ? json(nullptr) : json(v); };
    return json{{"mpn", r.mpn}, {"value_si", nz(r.inductance)},
                {"lifecycle_status", r.status.empty() ? json(nullptr) : json(r.status)},
                {"saturation_current", nz(r.saturation_current)},
                {"saturation_points", row["saturation_points"]},
                {"rated_current", nz(r.rated_current)}, {"dcr", nz(r.dcr)}, {"srf", nz(r.srf)}};
}
}  // namespace

// Owner decision A: the v20 row carries the whole saturationCurrents table, and the real pair
// BWVS00606045150T00 (Pulse, 3.06 A, no criterion) vs MSS6132T-123MLC (Coilcraft 1.3 / 1.5 /
// 1.7 A at 10 / 20 / 30 %, TAS record values) is decided by isat::compare as a reject.
TEST_CASE("qarlos r5-7: the magnetic row carries the whole Isat table; the real pair rejects",
          "[qarlos][views][crossref][isat]") {
    auto mss = kelvin::extract_magnetic(mag_env("Coilcraft", "MSS6132T-123MLC",
        {{"subtype", "inductor"}, {"inductance", {{"nominal", 1.2e-05}}},
         {"dcResistance", {{"nominal", 0.079}}},
         {"saturationCurrents", json::array({{{"percentInductanceDrop", 10.0}, {"current", 1.3}},
                                             {{"percentInductanceDrop", 20.0}, {"current", 1.5}},
                                             {{"percentInductanceDrop", 30.0}, {"current", 1.7}}})}}));
    auto bwvs = kelvin::extract_magnetic(mag_env("Pulse Electronics", "BWVS00606045150T00",
        {{"subtype", "inductor"},
         {"inductance", {{"nominal", 1.5e-05}, {"minimum", 1.05e-05}, {"maximum", 1.95e-05}}},
         {"dcResistance", {{"nominal", 0.08}}}, {"ratedCurrents", {1.98}},
         {"saturationCurrentPeak", 3.06}}));
    REQUIRE(mss.has_value());
    REQUIRE(bwvs.has_value());
    REQUIRE(mss->sat_table_current.size() == 3);
    CHECK(mss->sat_table_current[2] == 1.7);
    CHECK(mss->sat_table_percent_drop[2] == 30.0);
    CHECK(std::isnan(mss->sat_table_temperature[0]));
    REQUIRE(bwvs->sat_table_current.size() == 1);  // the unqualified scalar, criterion unknown
    CHECK(std::isnan(bwvs->sat_table_percent_drop[0]));

    const json o = mag_spec(*bwvs), c = mag_spec(*mss);
    CHECK(c["saturation_points"].size() == 3);
    kelvin::crossref::Options opt;
    opt.check_footprint = false;
    auto r = kelvin::crossref::cross_reference("magnetic", o, json::array({c}), opt);
    CHECK(verdict_of(r["candidates"][0], "saturation_current") == "fail");
    CHECK(r["candidates"][0]["status"] == "no_substitute");
}

// Finding r5.3 (seed 21098941): AIML-0402HP-R20K-T (SRF 200 MHz) graded drop_in for TDK
// MHQ1005PR20GTD25 (SRF 900 MHz): the magnetic table had no SRF entry and crossref.js passed none.
TEST_CASE("qarlos r5-7: a magnetic SRF well below the original's fails",
          "[qarlos][views][crossref]") {
    auto mhq = kelvin::extract_magnetic(mag_env("TDK", "MHQ1005PR20GTD25",
        {{"subtype", "inductor"},
         {"inductance", {{"nominal", 2e-07}, {"minimum", 1.96e-07}, {"maximum", 2.04e-07}}},
         {"dcResistance", {{"maximum", 6.2}, {"nominal", 5.06}}},
         {"selfResonantFrequency", 900000000.0}, {"ratedCurrents", {0.08}}}));
    auto aiml = kelvin::extract_magnetic(mag_env("Abracon", "AIML-0402HP-R20K-T",
        {{"subtype", "inductor"}, {"inductance", {{"nominal", 2e-07}}},
         {"dcResistance", {{"maximum", 0.58}}}, {"ratedCurrents", {0.4}},
         {"saturationCurrentPeak", 0.48}, {"selfResonantFrequency", 200000000.0}}));
    REQUIRE(mhq.has_value());
    REQUIRE(aiml.has_value());
    kelvin::crossref::Options opt;
    opt.check_footprint = false;
    auto r = kelvin::crossref::cross_reference("magnetic", mag_spec(*mhq),
                                               json::array({with_status(mag_spec(*aiml), "production")}), opt);
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "srf") == "fail");
    CHECK(c["grade"] != "drop_in");
    CHECK(c["direction"] != "upgrade");
    CHECK(has_note(c, "self-resonant frequency 200 MHz vs the original's 900 MHz"));
    // inside the 0.8x band warns; at or above the original passes
    json near = with_status(mag_spec(*aiml), "production");
    near["srf"] = 8.0e8;
    auto rn = kelvin::crossref::cross_reference("magnetic", mag_spec(*mhq), json::array({near}), opt);
    CHECK(verdict_of(rn["candidates"][0], "srf") == "warn");
    near["srf"] = 1.0e9;
    auto rp = kelvin::crossref::cross_reference("magnetic", mag_spec(*mhq), json::array({near}), opt);
    CHECK(verdict_of(rp["candidates"][0], "srf") == "pass");
}

// Owner decision B: 100 Hz and 120 Hz ripple ratings are one basis. Rubycon
// 475VXH330MEFCSN35X35 (1.63 A @ 120 Hz) vs Vishay MAL226939331E3 (1.75 A @ 100 Hz), TAS values.
TEST_CASE("qarlos r5-7: a 100 Hz and a 120 Hz ripple rating are compared directly",
          "[qarlos][crossref]") {
    auto cap = [](const char* mpn, double v, double ir, double f) {
        return json{{"mpn", mpn}, {"value_si", 3.3e-4}, {"voltage", v},
                    {"technology", "aluminum-electrolytic-wet"}, {"ripple_current", ir},
                    {"ripple_current_frequency", f}};
    };
    kelvin::crossref::Options opt;
    opt.check_footprint = false;
    auto r = kelvin::crossref::cross_reference(
        "capacitor", cap("475VXH330MEFCSN35X35", 475.0, 1.63, 120.0),
        json::array({with_status(cap("MAL226939331E3", 500.0, 1.75, 100.0), "production")}), opt);
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "ripple_current") == "pass");
    CHECK_FALSE(has_note(c, "different frequencies"));
    // reversed: a 120 Hz substitute below a 100 Hz original is a real shortfall
    auto r2 = kelvin::crossref::cross_reference(
        "capacitor", with_status(cap("MAL226939331E3", 500.0, 1.75, 100.0), "production"),
        json::array({with_status(cap("LOW", 500.0, 1.2, 120.0), "production")}), opt);
    CHECK(verdict_of(r2["candidates"][0], "ripple_current") == "fail");
    // every other difference stays unverified
    auto r3 = kelvin::crossref::cross_reference(
        "capacitor", cap("475VXH330MEFCSN35X35", 475.0, 1.63, 120.0),
        json::array({with_status(cap("KHZ", 500.0, 1.75, 1000.0), "production")}), opt);
    CHECK(verdict_of(r3["candidates"][0], "ripple_current") == "unverified");
}

// Findings r6.1 / r6.3: an axial body's length is its length and its diameter its width and
// height (A50IQ4150AA60K, C114K222K1X5CA; TAS values).
TEST_CASE("qarlos r5-7: an axial capacitor lies flat", "[qarlos][views]") {
    auto a50 = kelvin::extract_capacitor(cap_env("KEMET", "A50IQ4150AA60K",
        {{"technology", "film-polypropylene"}},
        {{"shape", {{"assembly", "THT"}, {"shapeType", "Axial"}}},
         {"dimensions", {{"length", {{"nominal", 0.028}}}, {"diameter", {{"nominal", 0.01}}}}}},
        {{"capacitance", {{"nominal", 1.5e-06}}}, {"ratedVoltage", 250.0}}));
    REQUIRE(a50.has_value());
    CHECK(a50->length_m == Approx(0.028));
    CHECK(a50->width_m == Approx(0.01));
    CHECK(a50->height_m == Approx(0.01));
    auto c114 = kelvin::extract_capacitor(cap_env("KEMET", "C114K222K1X5CA",
        {{"technology", "ceramic-class-2"}},
        {{"shape", {{"assembly", "THT"}, {"shapeType", "Axial"}}},
         {"dimensions", {{"length", {{"nominal", 0.00406}}}, {"diameter", {{"nominal", 0.00229}}}}}},
        {{"capacitance", {{"nominal", 2.2e-09}}}, {"ratedVoltage", 100.0}}));
    REQUIRE(c114.has_value());
    CHECK(c114->length_m == Approx(0.00406));
    CHECK(c114->height_m == Approx(0.00229));
    // an upright radial can keeps the can fold (diameter x diameter, standing its length)
    auto can = kelvin::extract_capacitor(cap_env("Rubycon", "475VXH330MEFCSN35X35",
        {{"technology", "aluminum-electrolytic-wet"}},
        {{"shape", {{"assembly", "Snap-In"}, {"shapeType", "Radial Cylindrical"}}},
         {"dimensions", {{"length", {{"nominal", 0.04}}}, {"diameter", {{"nominal", 0.035}}}}}},
        {{"capacitance", {{"nominal", 3.3e-4}}}, {"ratedVoltage", 475.0}}));
    REQUIRE(can.has_value());
    CHECK(can->height_m == Approx(0.04));
    CHECK(can->length_m == Approx(0.035));
}

// Finding r6.2 (seed 21517857): KEMET C322C270JAG5TA (C0G) took Vishay WKO330KCPQE0KR (N750)
// as a minor_review upgrade with the dielectric verdict 'unverified'.
TEST_CASE("qarlos r5-7: a different class-1 temperature coefficient fails",
          "[qarlos][crossref]") {
    auto cap = [](const char* mpn, const char* code, double v) {
        return json{{"mpn", mpn}, {"value_si", 2.7e-11}, {"voltage", v},
                    {"technology", "ceramic-class-1"}, {"dielectric_code", code}};
    };
    kelvin::crossref::Options opt;
    opt.check_footprint = false;
    auto run = [&](const char* o, const char* s) {
        return kelvin::crossref::cross_reference("capacitor", cap("ORIG", o, 250.0),
                                                 json::array({with_status(cap("SUB", s, 440.0), "production")}), opt)
            ["candidates"][0];
    };
    {
        json c = run("C0G", "N750");
        CHECK(verdict_of(c, "dielectric_code") == "fail");
        CHECK(c["grade"] == "major_review");
        CHECK(c["direction"] != "upgrade");
        CHECK(has_note(c, "class-1 temperature coefficient differs: N750 (-750 ppm/K) for C0G"));
    }
    CHECK(verdict_of(run("C0G", "P100"), "dielectric_code") == "fail");
    CHECK(verdict_of(run("C0G", "U2J"), "dielectric_code") == "fail");
    CHECK(verdict_of(run("C0G", "C0H"), "dielectric_code") == "fail");  // wider tolerance
    CHECK(verdict_of(run("C0G", "NP0"), "dielectric_code") == "pass");
    CHECK(verdict_of(run("C0G", "BP"), "dielectric_code") == "pass");   // MIL 0 +/-30
    CHECK(verdict_of(run("C0H", "C0G"), "dielectric_code") == "pass");  // tighter
    CHECK(verdict_of(run("X7R", "Y5V"), "dielectric_code") == "fail");
    // same coefficient, a tolerance one code does not state: undecided and noted (secondary,
    // no cap since 2026-11-09)
    {
        json c = run("U2J", "N750");
        CHECK(verdict_of(c, "dielectric_code") == "unverified");
        CHECK(c["grade"] == "drop_in");  // owner 2026-11-09: dielectric is secondary
        CHECK(has_note(c, "dielectric codes differ (U2J -> N750)"));
    }
    // an undecodable code against a stated one is never silent
    CHECK(has_note(run("C0G", "SL"), "dielectric codes differ (C0G -> SL)"));
}

// Finding r7.1 (seed 21936773): CDR37BR331AJUMAC "0402" against Murata "1005M/0402" was a
// "different package/case".
TEST_CASE("qarlos r5-7: an explicitly metric chip code is its imperial equivalent",
          "[qarlos][crossref][dims]") {
    using kelvin::crossref::case_identity;
    CHECK(case_identity("capacitor", "1005M/0402") == case_identity("capacitor", "0402"));
    CHECK(case_identity("capacitor", "1005M") == "0402");
    CHECK(case_identity("capacitor", "0603M/0201") == "0201");
    CHECK(case_identity("resistor", "1608M/0603") == "0603");
    CHECK(case_identity("capacitor", "1005") != "0402");             // unmarked: never guessed
    CHECK(case_identity("capacitor", "0603") == "0603");             // bare 0603 stays itself
    CHECK(case_identity("capacitor", "1005M/0603") == "1005M0603");  // contradicts itself
    auto cap = [](const char* mpn, const char* cs, double l, double w) {
        return json{{"mpn", mpn}, {"value_si", 3.3e-10}, {"voltage", 50.0},
                    {"technology", "ceramic-class-2"}, {"dielectric_code", "X7R"},
                    {"case_code", cs}, {"mount", "SMT"}, {"length_m", l}, {"width_m", w}};
    };
    auto r = kelvin::crossref::cross_reference(
        "capacitor", cap("CDR37BR331AJUMAC", "0402", 0.00102, 0.00051),
        json::array({with_status(cap("GRM155R71H331KA01", "1005M/0402", 0.001, 0.0005), "production")}));
    const json& c = r["candidates"][0];
    CHECK_FALSE(has_note(c, "different package/case"));
    CHECK(c.value("footprint", "") != "different_case");
}

// Finding r7.1 (seed 21936773): FG26C0G2A223JNT06 states L 5.5, W 6.0, T 3.5 mm (THT disc);
// T was dropped and the L x W face became the land, while L x T x H candidates were boxed on
// their real land.
// Owner decision 2026-11-09 (verify the convention before it counts): 00f06be then read every
// such box with KEMET's convention (W across the leads, L upward: KEMET C1119 S-Series p.2,
// C1116 V-Series p.2). TDK's FG catalogue (leadmlcc_halogenfree_fg_en 20181102) draws the
// FG26 (p.14) with L = 5.5 across the leads and W = 6.0 upward, and Murata's RDE sheet does
// the same, so that read turned TDK's and Murata's boxes on their side. The record does not
// say which convention it uses, so the box is AMBIGUOUS: no land, no height, flagged, and the
// cross-reference reports the footprint UNVERIFIED (next test). Same fixture as before; the
// assertions changed from 00f06be's guessed orientation to "ambiguous".
TEST_CASE("qarlos r5-7: a leaded L x W x T box with no height keeps its thickness",
          "[qarlos][views]") {
    auto fg = kelvin::extract_capacitor(cap_env("TDK", "FG26C0G2A223JNT06",
        {{"series", "FG"}, {"technology", "ceramic-class-1"}, {"case", ""}, {"dielectricCode", "C0G"}},
        {{"dimensions", {{"length", {{"maximum", 0.0055}}}, {"pitch", {{"nominal", 0.005}}},
                         {"thickness", {{"maximum", 0.0035}}}, {"width", {{"maximum", 0.006}}}}},
         {"shape", {{"assembly", "THT"}, {"shapeType", "Disc"}}}},
        {{"capacitance", {{"nominal", 2.2e-08}}}, {"ratedVoltage", 100.0}}));
    REQUIRE(fg.has_value());
    CHECK(fg->box_axes_ambiguous);
    CHECK(std::isnan(fg->length_m));
    CHECK(std::isnan(fg->width_m));
    CHECK(std::isnan(fg->height_m));
    CHECK(fg->lead_pitch_m == Approx(0.005));
    // KEMET C322C270JAG5TA states L x T x H: unchanged (land L x T, height H)
    auto c322 = kelvin::extract_capacitor(cap_env("KEMET", "C322C270JAG5TA",
        {{"technology", "ceramic-class-1"}, {"case", "C322"}, {"dielectricCode", "C0G"}},
        {{"shape", {{"assembly", "THT"}, {"shapeType", "Radial"}}},
         {"dimensions", {{"length", {{"maximum", 0.00508}}}, {"thickness", {{"maximum", 0.00318}}},
                         {"height", {{"maximum", 0.0066}}}, {"pitch", {{"nominal", 0.00508}}}}}},
        {{"capacitance", {{"nominal", 2.7e-11}}}, {"ratedVoltage", 250.0}}));
    REQUIRE(c322.has_value());
    CHECK(c322->length_m == Approx(0.00508));
    CHECK(c322->width_m == Approx(0.00318));
    CHECK(c322->height_m == Approx(0.0066));
    CHECK_FALSE(c322->box_axes_ambiguous);
}

// Owner decision 2026-11-09: the L x W x T radial box is ambiguous for every vendor, whatever
// its own convention, because the record does not state it. Real TAS records:
//   Murata RDER72E105MUB1H03B (L 7.7, W 12.5, T 4.0 mm; the Murata sheet's drawing has L
//     across the leads, W upward) and KEMET VRR07L103KGS (L 7.62, W 7.62, T 3.81 mm; KEMET
//     C1116 p.2 has W across, L upward) are both flagged and carry no box;
//   KEMET SRA25B104KGS, an AXIAL box (shapeType "Axial Rectangular"; KEMET C1119 p.2 axial
//     view: L along the axis, W across, T upward) is NOT ambiguous: land L x W, height T.
// The ranker then reports an ambiguous side's footprint UNVERIFIED with its note, and an
// established lead-pitch mismatch still rules first.
TEST_CASE("qarlos 2026-11-09: an L x W x T radial box with no height is ambiguous; footprint "
          "unverified",
          "[qarlos][views][crossref][dims]") {
    auto rde = kelvin::extract_capacitor(cap_env("Murata", "RDER72E105MUB1H03B",
        {{"series", "RDE"}, {"technology", "ceramic-class-2"}, {"dielectricCode", "X7R"}},
        {{"shape", {{"assembly", "THT"}, {"shapeType", "Radial Leaded"}}},
         {"dimensions", {{"length", {{"maximum", 0.0077}}}, {"width", {{"maximum", 0.0125}}},
                         {"thickness", {{"maximum", 0.004}}}, {"pitch", {{"nominal", 0.005}}},
                         {"pinDiameter", {{"nominal", 0.0005}}}}}},
        {{"capacitance", {{"nominal", 1e-06}}}, {"ratedVoltage", 250.0}}));
    REQUIRE(rde.has_value());
    CHECK(rde->box_axes_ambiguous);
    CHECK(std::isnan(rde->length_m));
    CHECK(std::isnan(rde->height_m));
    auto vrr = kelvin::extract_capacitor(cap_env("KEMET", "VRR07L103KGS",
        {{"series", "VRR Indust X7R HVHT200C"}, {"technology", "ceramic-class-2"},
         {"dielectricCode", "X7R"}},
        {{"shape", {{"assembly", "THT"}, {"shapeType", "Radial"}}},
         {"dimensions", {{"length", {{"maximum", 0.00762}}}, {"thickness", {{"maximum", 0.00381}}},
                         {"width", {{"maximum", 0.00762}}},
                         {"pitch", {{"nominal", 0.00508}, {"minimum", 0.00432}, {"maximum", 0.00584}}},
                         {"pinDiameter", {{"nominal", 0.000635}}}, {"pinLength", {{"nominal", 0.03175}}}}}},
        {{"capacitance", {{"nominal", 1e-08}}}, {"ratedVoltage", 500.0}}));
    REQUIRE(vrr.has_value());
    CHECK(vrr->box_axes_ambiguous);
    CHECK(std::isnan(vrr->width_m));
    auto sra = kelvin::extract_capacitor(cap_env("KEMET", "SRA25B104KGS",
        {{"series", "SRA Comm X7R"}, {"technology", "ceramic-class-2"}, {"dielectricCode", "X7R"}},
        {{"shape", {{"assembly", "THT"}, {"shapeType", "Axial Rectangular"}}},
         {"dimensions", {{"length", {{"maximum", 0.00686}}}, {"thickness", {{"maximum", 0.00254}}},
                         {"width", {{"maximum", 0.00254}}}, {"pinDiameter", {{"nominal", 0.000508}}},
                         {"pinLength", {{"nominal", 0.03175}}}}}},
        {{"capacitance", {{"nominal", 1e-07}}}, {"ratedVoltage", 50.0}}));
    REQUIRE(sra.has_value());
    CHECK_FALSE(sra->box_axes_ambiguous);
    CHECK(sra->length_m == Approx(0.00686));
    CHECK(sra->width_m == Approx(0.00254));
    CHECK(sra->height_m == Approx(0.00254));

    // The ranker: the spec web/src/crossref.js base() builds from the browse row
    // (boxAxesAmbiguous -> box_axes_ambiguous).
    auto spec = [](const kelvin::CapacitorRow& r, double c, double v) {
        auto nz = [](double x) { return std::isnan(x) || !(x > 0) ? json(nullptr) : json(x); };
        return json{{"mpn", r.mpn}, {"value_si", c}, {"voltage", v},
                    {"technology", "ceramic-class-2"}, {"dielectric_code", "X7R"},
                    {"mount", r.mount}, {"case_code", r.case_code},
                    {"length_m", nz(r.length_m)}, {"width_m", nz(r.width_m)},
                    {"height_m", nz(r.height_m)}, {"lead_pitch_m", nz(r.lead_pitch_m)},
                    {"box_axes_ambiguous", r.box_axes_ambiguous}};
    };
    // A same-pitch radial box stated L x T x H (unambiguous) for the Murata original.
    json boxed = {{"mpn", "BOXED-5MM"}, {"lifecycle_status", "production"}, {"value_si", 1e-06}, {"voltage", 250.0},
                  {"technology", "ceramic-class-2"}, {"dielectric_code", "X7R"},
                  {"mount", "THT"}, {"length_m", 0.0077}, {"width_m", 0.004},
                  {"height_m", 0.0125}, {"lead_pitch_m", 0.005}};
    json wide = boxed;
    wide["mpn"] = "BOXED-10MM";
    wide["lifecycle_status"] = "production";
    wide["lead_pitch_m"] = 0.01;
    auto r = kelvin::crossref::cross_reference("capacitor", spec(*rde, 1e-06, 250.0),
                                               json::array({boxed, wide}));
    const json* same = cand_by_mpn(r, "BOXED-5MM");
    REQUIRE(same);
    CHECK((*same)["footprint"] == "unknown");
    CHECK(verdict_of(*same, "footprint") == "unverified");
    CHECK((*same)["grade"] != "drop_in");
    CHECK(has_note(*same, "the original's record draws its body as L x W x T with no height"));
    const json* far = cand_by_mpn(r, "BOXED-10MM");
    REQUIRE(far);
    CHECK((*far)["footprint"] == "different_land_pattern");
    CHECK(has_note(*far, "lead pitch differs"));
    // The other way round: the ambiguous KEMET part offered for an unambiguous original.
    json orig = boxed;
    orig["mpn"] = "ORIG-L-T-H";
    orig["value_si"] = 1e-08;
    orig["voltage"] = 500.0;
    orig["lead_pitch_m"] = 0.00508;
    auto r2 = kelvin::crossref::cross_reference("capacitor", orig,
                                                json::array({with_status(spec(*vrr, 1e-08, 500.0), nullptr)}));
    const json& c2 = r2["candidates"][0];
    CHECK(c2["footprint"] == "unknown");
    CHECK(has_note(c2, "the substitute's record draws its body as L x W x T with no height"));
}

// Upright disc capacitors that state only a diameter and a thickness (KEMET 1,577, TDK 871,
// Vishay 60 records) were folded like a can: a diameter x diameter land with no height, T lost.
// A disc stands on its leads in its own plane: footprint D x T, height D. Drawings: Vishay D
// Series (doc 28549) p.2 "Lead configuration"; KEMET C900 (C1065) p.3 "Lead Configurations";
// TDK CK45 (e413_ck45) p.3/3. Real TAS records.
TEST_CASE("qarlos 2026-11-09: an upright disc's footprint is diameter x thickness, its height "
          "the diameter",
          "[qarlos][views]") {
    auto d101 = kelvin::extract_capacitor(cap_env("Vishay", "D101K20Y5PL63J5R",
        {{"series", "D Series"}, {"technology", "ceramic-class-2"}, {"dielectricCode", "Y5P"}},
        {{"dimensions", {{"diameter", {{"maximum", 0.005}}}, {"thickness", {{"maximum", 0.0035}}},
                         {"pitch", {{"nominal", 0.005}}}, {"pinDiameter", {{"nominal", 0.0006}}}}},
         {"shape", {{"assembly", "THT"}, {"shapeType", "Disc"}}}},
        {{"capacitance", {{"nominal", 1e-10}}}, {"ratedVoltage", 500.0}}));
    REQUIRE(d101.has_value());
    CHECK(d101->length_m == Approx(0.005));
    CHECK(d101->width_m == Approx(0.0035));
    CHECK(d101->height_m == Approx(0.005));
    CHECK_FALSE(d101->box_axes_ambiguous);
    auto c901 = kelvin::extract_capacitor(cap_env("KEMET", "C901U100DZNDAA7317",
        {{"series", "C900AC SFTY X1-440 Y2-300"}, {"technology", "ceramic-class-1"},
         {"case", "7x5mm"}, {"dielectricCode", "C0G"}},
        {{"shape", {{"assembly", "THT"}, {"shapeType", "Radial Disc"}}},
         {"dimensions", {{"thickness", {{"maximum", 0.005}}}, {"diameter", {{"maximum", 0.007}}},
                         {"pitch", {{"nominal", 0.01}, {"minimum", 0.009}, {"maximum", 0.011}}},
                         {"pinDiameter", {{"nominal", 0.0005}}}, {"pinLength", {{"nominal", 0.02}}}}}},
        {{"capacitance", {{"nominal", 1e-11}}}, {"voltageRatedAcMax", 440.0}}));
    REQUIRE(c901.has_value());
    CHECK(c901->length_m == Approx(0.007));
    CHECK(c901->width_m == Approx(0.005));
    CHECK(c901->height_m == Approx(0.007));
    auto ck45 = kelvin::extract_capacitor(cap_env("TDK", "CK45-B3AD101KYGNA",
        {{"series", "CK"}, {"technology", "ceramic-class-2"}, {"case", ""}, {"dielectricCode", "B"}},
        {{"dimensions", {{"diameter", {{"maximum", 0.0055}}}, {"pitch", {{"nominal", 0.005}}},
                         {"thickness", {{"maximum", 0.005}}}}},
         {"shape", {{"assembly", "THT"}, {"shapeType", "Disc"}}}},
        {{"capacitance", {{"nominal", 1e-10}}}, {"ratedVoltage", 1000.0}}));
    REQUIRE(ck45.has_value());
    CHECK(ck45->length_m == Approx(0.0055));
    CHECK(ck45->width_m == Approx(0.005));
    CHECK(ck45->height_m == Approx(0.0055));
}

// Findings r5.3 / r7.3 (seeds 21098941 / 22146231): a Screw Type part (CAS shape.assembly)
// against a radial-leaded one is an established mount mismatch, and the note names the stated
// mount, never "not stated".
TEST_CASE("qarlos r5-7: screw-terminal against radial-leaded is a mount mismatch",
          "[qarlos][crossref][dims]") {
    auto cap = [](const char* mpn, const char* mount) {
        return json{{"mpn", mpn}, {"value_si", 3e-11}, {"voltage", 2000.0},
                    {"technology", "ceramic-class-1"}, {"mount", mount}};
    };
    auto r = kelvin::crossref::cross_reference("capacitor", cap("C315C300JDG5TA7303", "THT"),
                                               json::array({cap("RA012020BB30036BF1", "Screw Type")}));
    const json& c = r["candidates"][0];
    CHECK(c["status"] == "no_substitute");
    CHECK(verdict_of(c, "mounting") == "fail");
    CHECK(has_note(c, "mount type incompatible: THT -> Screw Type"));
    CHECK_FALSE(has_note(c, "not stated"));
    // LNY2W472MSEH (Screw Type) against a screw-terminal can: same class
    auto r2 = kelvin::crossref::cross_reference("capacitor", cap("LNY2W472MSEH", "Screw Type"),
                                                json::array({with_status(cap("SCREWCAN", "Screw Type"), "production")}));
    CHECK(verdict_of(r2["candidates"][0], "mounting") != "fail");
    // a record with no mount but a "Screw-Terminal" package string is a screw part, not leaded
    CHECK(kelvin::crossref::mount_class("", "Screw-Terminal") == "screw");
}


// ── Qarlos v20 re-test 2026-11-09 (connector identities stated on one side) ──
// Spec blocks exactly as web/src/crossref.js builds them from the shard rows of the named
// TAS records (connectors.ndjson): every unstated optional identity is null, never "".
namespace {
json conn_spec(const std::string& mpn, json fields) {
    json o = {{"mpn", mpn},           {"length_m", nullptr},       {"width_m", nullptr},
              {"height_m", nullptr},  {"case_code", ""},           {"mount", ""},
              {"lead_pitch_m", nullptr}, {"family", ""},           {"positions", nullptr},
              {"polarity", nullptr},  {"interface_standard", nullptr}, {"pitch_mm", nullptr},
              {"rows", nullptr},      {"rated_current_A", nullptr}, {"rated_voltage_V", nullptr},
              {"temp_min_C", nullptr}, {"temp_max_C", nullptr},    {"contact_plating", nullptr},
              {"termination", nullptr}, {"mounting", nullptr},     {"orientation", nullptr},
              {"pluggable", nullptr}, {"mating_cycles", nullptr}};
    o.update(fields);
    if (o["mounting"].is_string()) o["mount"] = o["mounting"];
    return o;
}
json conn_one(const json& orig, const json& cand) {
    kelvin::crossref::Options opt;
    opt.max_results = 10;
    auto r = kelvin::crossref::cross_reference("connector", orig, json::array({cand}), opt);
    REQUIRE(r["candidates"].size() == 1);
    return r["candidates"][0];
}
// HIF3B-10D-2.54R(63) (Hirose): an IDC socket, termination stated.
json kHIF3B() {
    return conn_spec("HIF3B-10D-2.54R(63)",
                     {{"family", "wireToBoard"}, {"positions", 10.0}, {"polarity", "female"},
                      {"pitch_mm", 2.54}, {"rows", 2.0}, {"rated_current_A", 1.0},
                      {"rated_voltage_V", 200.0}, {"temp_min_C", -55.0}, {"temp_max_C", 85.0},
                      {"termination", "idc"}, {"mating_cycles", 500.0}});
}
// 66925-005LF (Amphenol CS): the same arrangement, no termination on record.
json k66925() {
    return with_status(conn_spec("66925-005LF",
                     {{"family", "wireToBoard"}, {"positions", 10.0}, {"polarity", "female"},
                      {"pitch_mm", 2.54}, {"rows", 2.0}, {"rated_current_A", 3.0}}), "production");
}
}  // namespace

// Seed 20575296: HIF3B-10D-2.54R(63) (IDC) took 66925-005LF, which states no termination,
// as a clean drop_in with termination 'unverified'. An unverified termination never
// coexists with drop_in; a stated different one rejects.
TEST_CASE("qarlos v20: a connector termination stated on one side caps below drop_in",
          "[qarlos][crossref]") {
    const json c = conn_one(kHIF3B(), k66925());
    CHECK(verdict_of(c, "termination") == "unverified");
    CHECK(has_note(c, "wire termination not established (original: idc, substitute: not stated)"));
    CHECK(c["grade"] == "minor_review");
    // Stated on both sides and different: rejected, and the note says what changed.
    json crimp = k66925();
    crimp["termination"] = "crimp";
    const json x = conn_one(kHIF3B(), crimp);
    CHECK(x["status"] == "no_substitute");
    CHECK(verdict_of(x, "termination") == "fail");
    CHECK(has_note(x, "wire termination differs: idc -> crimp"));
    // Same termination on both: passes and stays a drop-in.
    json idc = k66925();
    idc["termination"] = "idc";
    const json same = conn_one(kHIF3B(), idc);
    CHECK(verdict_of(same, "termination") == "pass");
    CHECK(same["grade"] == "drop_in");
}

// Seed 20365838: D38999/20MG11BN (female, panel-mount receptacle) took YDIV46E21-11SNC009,
// a record stating neither gender nor mount ('Wire-to-Wire ... Plug' only in its description).
TEST_CASE("qarlos v20: a connector gender stated on one side is noted and capped",
          "[qarlos][crossref]") {
    const json orig = conn_spec("D38999/20MG11BN",
                                {{"family", "circular"}, {"positions", 11.0},
                                 {"polarity", "female"}, {"rated_current_A", 23.0},
                                 {"rated_voltage_V", 600.0}, {"mounting", "panel"}});
    const json cand = with_status(conn_spec("YDIV46E21-11SNC009",
                                {{"family", "circular"}, {"positions", 11.0},
                                 {"rated_current_A", 23.0}, {"temp_min_C", -65.0},
                                 {"temp_max_C", 200.0}}), "production");
    const json c = conn_one(orig, cand);
    CHECK(verdict_of(c, "polarity") == "unverified");
    CHECK(has_note(c, "mating gender not established (original: female, substitute: not stated)"));
    CHECK(verdict_of(c, "mounting") == "unverified");
    CHECK(has_note(c, "the original is panel-mounted"));
    CHECK(c["grade"] == "minor_review");
    // Gender stated and different: rejected with a note naming both.
    json male = cand;
    male["polarity"] = "male";
    const json m = conn_one(orig, male);
    CHECK(m["status"] == "no_substitute");
    CHECK(has_note(m, "mating gender differs: female -> male"));
    // A board-mounted part for the panel-mount original: a different attach, rejected.
    json board = cand;
    board["mounting"] = "tht";
    board["mount"] = "tht";
    const json b = conn_one(orig, board);
    CHECK(b["status"] == "no_substitute");
    CHECK(verdict_of(b, "mounting") == "fail");
}

// Seed 21413128: 713492023 (Molex C-Grid, no pitch / orientation / mount on record —
// 'Vertical, Surface Mount' is description text only) took the right-angle TE header
// 7-102570-2 (pitch 2.54 mm stated, no orientation / mount) as a clean drop_in, while the
// Sullins parts that state an orientation and mount were capped. Both sides are silent on
// orientation and mount, so those stay silent; the pitch is stated by the substitute only.
TEST_CASE("qarlos v20: a contact pitch stated on one side is noted and capped",
          "[qarlos][crossref]") {
    const json orig = conn_spec("713492023",
                                {{"family", "pinHeaderSocket"}, {"positions", 50.0},
                                 {"polarity", "male"}, {"rated_current_A", 3.0},
                                 {"rated_voltage_V", 250.0}, {"temp_min_C", -40.0},
                                 {"temp_max_C", 105.0}});
    const json cand = with_status(conn_spec("7-102570-2",
                                {{"family", "pinHeaderSocket"}, {"positions", 50.0},
                                 {"polarity", "male"}, {"pitch_mm", 2.54},
                                 {"rated_current_A", 3.0}, {"temp_min_C", -65.0},
                                 {"temp_max_C", 105.0}}), "production");
    const json c = conn_one(orig, cand);
    CHECK(verdict_of(c, "pitch_mm") == "unverified");
    CHECK(has_note(c, "contact pitch not established (original: not stated, substitute: 2.54 mm)"));
    CHECK(verdict_of(c, "orientation") == "");  // neither states it: silent
    CHECK(c["grade"] == "minor_review");
}

// Seeds 21622586 / 21727315 / 21832044: a pitch that differs on the RECORDS fails; a pitch
// that appears only in a candidate's description ('6.35mm Pitch') is not on record, so the
// pitch is unverified — now with a note and the drop_in cap (the description is TAS #2337).
TEST_CASE("qarlos v20: a stated pitch difference fails, a description-only pitch is unverified",
          "[qarlos][crossref]") {
    // 734-232/105-604 (WAGO MCS MINI): 3.81 mm, 2 positions.
    const json orig = conn_spec("734-232/105-604",
                                {{"family", "pinHeaderSocket"}, {"positions", 2.0},
                                 {"pitch_mm", 3.81}, {"polarity", "male"},
                                 {"rated_current_A", 10.0}});
    // 367590021 (Molex MLX): its record states no pitch.
    const json mlx = with_status(conn_spec("367590021",
                               {{"family", "pinHeaderSocket"}, {"positions", 2.0},
                                {"polarity", "male"}, {"rated_current_A", 12.0},
                                {"rated_voltage_V", 600.0}, {"temp_min_C", -55.0},
                                {"temp_max_C", 105.0}}), "production");
    const json c = conn_one(orig, mlx);
    CHECK(verdict_of(c, "pitch_mm") == "unverified");
    CHECK(has_note(c, "contact pitch not established (original: 3.81 mm, substitute: not stated)"));
    CHECK(c["grade"] != "drop_in");
    // Had the record stated 6.35 mm: over 0.1 mm on two contacts, a different land pattern.
    json stated = mlx;
    stated["pitch_mm"] = 6.35;
    const json s = conn_one(orig, stated);
    CHECK(verdict_of(s, "pitch_mm") == "fail");
    CHECK(s["footprint"] == "different_land_pattern");
    CHECK(s["grade"] != "drop_in");
    CHECK(s["grade"] != "minor_review");
}

// Seed 22355689: 54202-G0804-B02LF (2 rows) against 87220-7 (rows not on record).
TEST_CASE("qarlos v20: a connector row count stated on one side is compared",
          "[qarlos][crossref]") {
    const json orig = conn_spec("54202-G0804-B02LF",
                                {{"family", "boardToBoard"}, {"positions", 7.0},
                                 {"polarity", "male"}, {"pitch_mm", 2.54}, {"rows", 2.0},
                                 {"rated_current_A", 3.0}, {"rated_voltage_V", 1500.0},
                                 {"temp_min_C", -65.0}, {"temp_max_C", 125.0},
                                 {"mounting", "smt"}, {"orientation", "vertical"}});
    const json cand = with_status(conn_spec("87220-7",
                                {{"family", "boardToBoard"}, {"positions", 7.0},
                                 {"polarity", "male"}, {"pitch_mm", 2.54},
                                 {"rated_current_A", 3.0}, {"temp_min_C", -55.0},
                                 {"temp_max_C", 125.0}}), "production");
    const json c = conn_one(orig, cand);
    CHECK(verdict_of(c, "rows") == "unverified");
    CHECK(has_note(c, "contact rows not established (original: 2, substitute: not stated)"));
    CHECK(c["grade"] != "drop_in");
}

// ── Qarlos v20 re-test (2026-11-09), capacitor ───────────────────────────────
namespace {
// The capacitor spec block as web/src/crossref.js builds it from the row (base() + spec()).
json cap_spec(const kelvin::CapacitorRow& r) {
    auto nz = [](double v) { return std::isnan(v) || !(v > 0) ? json(nullptr) : json(v); };
    auto raw = [](double v) { return std::isnan(v) ? json(nullptr) : json(v); };
    auto s = [](const std::string& v) { return v.empty() ? json(nullptr) : json(v); };
    return json{{"mpn", r.mpn}, {"length_m", nz(r.length_m)}, {"width_m", nz(r.width_m)},
                {"height_m", nz(r.height_m)}, {"case_code", r.case_code}, {"mount", r.mount},
                {"lead_pitch_m", nz(r.lead_pitch_m)},
                {"lifecycle_status", r.status.empty() ? json(nullptr) : json(r.status)},
                {"value_si", nz(r.capacitance)}, {"voltage", nz(r.v_rated)}, {"esr", nz(r.esr)},
                {"ripple_current", nz(r.ripple_current_rms)}, {"technology", r.technology},
                {"dielectric_code", r.dielectric_code}, {"family", r.family},
                {"esr_frequency", nz(r.esr_frequency)}, {"temp_min_C", raw(r.temp_min_c)},
                {"temp_max_C", raw(r.temp_max_c)},
                {"ripple_current_frequency", nz(r.ripple_current_frequency)},
                {"capacitance_min", nz(r.capacitance_min)}, {"capacitance_max", nz(r.capacitance_max)},
                {"lead_form", s(r.lead_form)}, {"qualified_spec", s(r.qualified_spec)},
                {"qualified_grade", s(r.qualified_grade)},
                {"qualified_failure_rate", raw(r.qualified_failure_rate)}};
}
kelvin::CapacitorRow cap_row(json env) {
    auto r = kelvin::extract_capacitor(env);
    REQUIRE(r.has_value());
    return *r;
}
json c0g_part(const char* series, const char* dielectric = "C0G") {
    return json{{"series", series}, {"technology", "ceramic-class-1"}, {"case", "0805"},
                {"dielectricCode", dielectric}};
}
json cband(double nom, double lo, double hi) {
    return json{{"nominal", nom}, {"minimum", lo}, {"maximum", hi}};
}
json find_cand(const json& res, const char* mpn) {
    for (const auto& c : res["candidates"])
        if (c["mpn"] == mpn) return c;
    FAIL("candidate " << mpn << " missing");
    return json{};
}
}  // namespace

// Finding 1: a looser capacitance tolerance is a downgrade (TAS record values).
// CDR31BP470BFYSAB 47 pF +/-1 % vs GRM21A5C2E470JW01 +/-5 % and ...GW01 +/-2 %;
// MCARQ167SCG0R3ATRA1J 0.3 pF +/-0.05 pF vs GQM1875C2ER30BB12D +/-0.1 pF.
TEST_CASE("qarlos v20: a looser capacitance tolerance FAILs with both bands quoted",
          "[qarlos][crossref][views]") {
    kelvin::crossref::Options opt;
    opt.check_footprint = false;
    auto cdr = cap_row(cap_env("Vishay", "CDR31BP470BFYSAB", c0g_part("CDR31", "BP"), json::object(),
        {{"capacitance", cband(4.7e-11, 4.653e-11, 4.747e-11)}, {"ratedVoltage", 100.0}}));
    CHECK(cdr.capacitance_min == 4.653e-11);
    CHECK(cdr.capacitance_max == 4.747e-11);
    auto jw = cap_row(cap_env("Murata", "GRM21A5C2E470JW01", c0g_part("GRM21A5"), json::object(),
        {{"capacitance", cband(4.7e-11, 4.4649999999999996e-11, 4.935e-11)}, {"ratedVoltage", 250.0}}));
    auto gw = cap_row(cap_env("Murata", "GRM21A5C2E470GW01", c0g_part("GRM21A5"), json::object(),
        {{"capacitance", cband(4.7e-11, 4.606e-11, 4.794e-11)}, {"ratedVoltage", 250.0}}));
    auto same = cdr;  // the original's own band
    same.mpn = "SAME";
    auto r = kelvin::crossref::cross_reference(
        "capacitor", cap_spec(cdr), json::array({with_status(cap_spec(jw), "production"), with_status(cap_spec(gw), "production"),
                                     with_status(cap_spec(same), "production")}), opt);
    const json cjw = find_cand(r, "GRM21A5C2E470JW01"), cgw = find_cand(r, "GRM21A5C2E470GW01"),
               csame = find_cand(r, "SAME");
    CHECK(verdict_of(cjw, "capacitance_tolerance") == "fail");
    CHECK(verdict_of(cgw, "capacitance_tolerance") == "fail");
    CHECK(verdict_of(csame, "capacitance_tolerance") == "pass");
    CHECK(cjw["grade"] != "drop_in");
    CHECK(has_note(cjw, "looser capacitance tolerance: the substitute guarantees +/-2.35 pF (+/-5 %) "
                        "against the original's +/-0.47 pF (+/-1 %)"));
    CHECK(cjw["penalty"].get<double>() > csame["penalty"].get<double>());
    // the reverse (a tighter substitute) passes
    auto rev = kelvin::crossref::cross_reference("capacitor", cap_spec(jw),
                                                 json::array({cap_spec(cdr)}), opt);
    CHECK(verdict_of(rev["candidates"][0], "capacitance_tolerance") == "pass");

    // an absolute small-part tolerance, compared in farads
    json rf = {{"technology", "ceramic-class-1"}, {"case", "0603"}, {"dielectricCode", "C0G"}};
    auto mca = cap_row(cap_env("Taiyo Yuden", "MCARQ167SCG0R3ATRA1J", rf, json::object(),
        {{"capacitance", cband(3e-13, 2.5e-13, 3.4999999999999997e-13)}, {"ratedVoltage", 250.0}}));
    auto gqm = cap_row(cap_env("Murata", "GQM1875C2ER30BB12D", rf, json::object(),
        {{"capacitance", cband(3e-13, 2e-13, 4e-13)}, {"ratedVoltage", 250.0}}));
    auto r2 = kelvin::crossref::cross_reference("capacitor", cap_spec(mca),
                                                json::array({with_status(cap_spec(gqm), "production")}), opt);
    const json& c2 = r2["candidates"][0];
    CHECK(verdict_of(c2, "capacitance_tolerance") == "fail");
    CHECK(c2["grade"] != "drop_in");
    CHECK(has_note(c2, "+/-0.1 pF"));
    CHECK(has_note(c2, "+/-0.05 pF"));
    // a candidate with no band against a banded original: unverified (secondary, no cap
    // since 2026-11-09)
    auto bare = gqm;
    bare.mpn = "BARE";
    bare.capacitance_min = bare.capacitance_max = kelvin::kNaN();
    auto r3 = kelvin::crossref::cross_reference("capacitor", cap_spec(mca),
                                                json::array({with_status(cap_spec(bare), "production")}), opt);
    CHECK(verdict_of(r3["candidates"][0], "capacitance_tolerance") == "unverified");
    CHECK(r3["candidates"][0]["grade"] == "drop_in");  // owner 2026-11-09: secondary
    // a lone end is not a band
    auto lone = cap_row(cap_env("X", "LONE", rf, json::object(),
        {{"capacitance", {{"nominal", 3e-13}, {"maximum", 4e-13}}}, {"ratedVoltage", 50.0}}));
    CHECK(std::isnan(lone.capacitance_min));
    CHECK(std::isnan(lone.capacitance_max));
}

// Finding 2: ESR at different frequencies is not compared (TAS record values).
// 380LX151M450K022 0.44 ohm @ 20 kHz vs MAL219857151E3 0.637 ohm @ 100 Hz.
TEST_CASE("qarlos v20: ESR is compared only on a common frequency basis", "[qarlos][crossref]") {
    kelvin::crossref::Options opt;
    opt.check_footprint = false;
    json al = {{"technology", "aluminum-electrolytic-wet"}};
    auto cde = cap_row(cap_env("Cornell Dubilier", "380LX151M450K022", al, json::object(),
        {{"capacitance", cband(1.5e-4, 1.2e-4, 1.8e-4)}, {"ratedVoltage", 450.0}, {"esr", 0.44},
         {"esrFrequency", 20000}, {"rippleCurrent", 1.7}, {"rippleCurrentFrequency", 20000}}));
    auto mal = cap_row(cap_env("Vishay", "MAL219857151E3", al, json::object(),
        {{"capacitance", {{"nominal", 1.5e-4}}}, {"ratedVoltage", 450.0}, {"esr", 0.637},
         {"esrFrequency", 100}, {"rippleCurrent", 1.36}, {"rippleCurrentFrequency", 100}}));
    auto r = kelvin::crossref::cross_reference("capacitor", cap_spec(cde),
                                               json::array({with_status(cap_spec(mal), "production")}), opt);
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "esr") == "unverified");
    CHECK(verdict_of(c, "esr_basis") == "unverified");
    CHECK(c["direction"] != "downgrade");
    CHECK(c["grade"] != "drop_in");
    CHECK(has_note(c, "ESR quoted at different frequencies (original 0.44 ohm at 20000 Hz, "
                      "substitute 0.637 ohm at 100 Hz)"));
    // 100 Hz and 120 Hz are one basis: compared directly
    auto at120 = cde;
    at120.esr_frequency = 120;
    at120.esr = 0.5;
    auto r2 = kelvin::crossref::cross_reference("capacitor", cap_spec(at120),
                                                json::array({with_status(cap_spec(mal), "production")}), opt);
    CHECK(verdict_of(r2["candidates"][0], "esr") == "warn");
    CHECK(verdict_of(r2["candidates"][0], "esr_basis") == "");
    // within a decade used to be compared as bare numbers; it is not a common basis
    auto at1k = cde;
    at1k.esr_frequency = 1000;
    auto r3 = kelvin::crossref::cross_reference("capacitor", cap_spec(at1k),
                                                json::array({with_status(cap_spec(mal), "production")}), opt);
    CHECK(verdict_of(r3["candidates"][0], "esr") == "unverified");
}

// Finding 3: X8L (+15/-40 %) for X8R (+/-15 %) is a regression (TAS record values).
TEST_CASE("qarlos v20: the class-2 compare decodes all three symbols, X8L for X8R fails",
          "[qarlos][crossref][classes]") {
    auto x8l = kelvin::crossref::dielectric_envelope("X8L");
    REQUIRE(x8l.has_value());
    CHECK(x8l->delta_up_pct == 15.0);
    CHECK(x8l->delta_down_pct == 40.0);
    const std::string reg = kelvin::crossref::dielectric_regression("X8R", "X8L");
    CHECK(reg.find("capacitance change +15/-40% vs +/-15%") != std::string::npos);
    CHECK(kelvin::crossref::dielectric_regression("X8L", "X8R").empty());
    // the asymmetric letters compare side by side: Y5U (+22/-56) for Y5V (+22/-82) is no worse
    CHECK(kelvin::crossref::dielectric_regression("Y5V", "Y5U").empty());
    CHECK_FALSE(kelvin::crossref::dielectric_regression("Y5U", "Y5V").empty());
    kelvin::crossref::Options opt;
    opt.check_footprint = false;
    auto kem = cap_row(cap_env("KEMET", "C0603C392G4HAC7867",
        {{"series", "SMD Comm X8R HT150C"}, {"case", "0603"}, {"technology", "ceramic-class-2"},
         {"dielectricCode", "X8R"}},
        json::object(), {{"capacitance", cband(3.9e-9, 3.822e-9, 3.978e-9)}, {"ratedVoltage", 16.0}}));
    auto gcj = cap_row(cap_env("Murata", "GCJ188L81H392KA01",
        {{"series", "GCJ188L"}, {"case", "1608M/0603"}, {"technology", "ceramic-class-2"},
         {"dielectricCode", "X8L"}},
        json::object(), {{"capacitance", cband(3.9e-9, 3.51e-9, 4.290000000000001e-9)}, {"ratedVoltage", 50.0}}));
    auto r = kelvin::crossref::cross_reference("capacitor", cap_spec(kem),
                                               json::array({with_status(cap_spec(gcj), "production")}), opt);
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "dielectric_code") == "fail");
    CHECK(verdict_of(c, "dielectric_envelope") == "fail");
    CHECK(c["grade"] != "drop_in");
    CHECK(has_note(c, "+15/-40%"));
}

// Finding 4: a MIL-PRF-55681 grade S original against parts stating no qualification.
TEST_CASE("qarlos v20: a qualified-reliability original caps a substitute stating none",
          "[qarlos][crossref][views]") {
    kelvin::crossref::Options opt;
    opt.check_footprint = false;
    json cdr_part = c0g_part("CDR31", "BP");
    cdr_part["qualifiedReliability"] = {{"specification", "MIL-PRF-55681"}, {"grade", "S"}};
    auto cdr = cap_row(cap_env("Vishay", "CDR31BP470BFYSAB", cdr_part, json::object(),
        {{"capacitance", cband(4.7e-11, 4.653e-11, 4.747e-11)}, {"ratedVoltage", 100.0}}));
    CHECK(cdr.qualified_spec == "MIL-PRF-55681");
    CHECK(cdr.qualified_grade == "S");
    CHECK(std::isnan(cdr.qualified_failure_rate));
    // a commercial part with the original's own band, so only the qualification differs
    auto grm = cap_row(cap_env("Murata", "GRM21A5C2E470GW01", c0g_part("GRM21A5"), json::object(),
        {{"capacitance", cband(4.7e-11, 4.653e-11, 4.747e-11)}, {"ratedVoltage", 250.0}}));
    auto r = kelvin::crossref::cross_reference("capacitor", cap_spec(cdr),
                                               json::array({with_status(cap_spec(grm), "production")}), opt);
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "qualified_reliability") == "unverified");
    CHECK(c["grade"] == "minor_review");
    CHECK(has_note(c, "the original is qualified to MIL-PRF-55681 grade S; the substitute's record "
                      "states no qualified reliability level"));
    // same specification: the stated failure rates decide (M39003/01 grade R vs grade M)
    auto mil = [](const char* mpn, const char* g, double fr) {
        json p = {{"series", "M39003/01"}, {"technology", "tantalum-mno2"}, {"case", "B"},
                  {"qualifiedReliability", {{"specification", "MIL-PRF-39003"}, {"grade", g},
                                            {"failureRate", fr}, {"distribution", "exponential"}}}};
        return cap_row(cap_env("KEMET", mpn, p, json::object(),
            {{"capacitance", cband(1e-6, 9.5e-7, 1.05e-6)}, {"ratedVoltage", 35.0}}));
    };
    auto r2 = kelvin::crossref::cross_reference(
        "capacitor", cap_spec(mil("M39003/01-R", "R", 2.7778e-11)),
        json::array({with_status(cap_spec(mil("M39003/01-M", "M", 2.7778e-09)), "production"),
                     with_status(cap_spec(mil("M39003/01-R2", "R", 2.7778e-11)), "production")}),
        opt);
    CHECK(verdict_of(find_cand(r2, "M39003/01-M"), "qualified_reliability") == "fail");
    CHECK(has_note(find_cand(r2, "M39003/01-M"), "higher qualified failure rate"));
    CHECK(verdict_of(find_cand(r2, "M39003/01-R2"), "qualified_reliability") == "pass");
    // a better rate on the substitute passes
    auto r3 = kelvin::crossref::cross_reference(
        "capacitor", cap_spec(mil("M39003/01-M", "M", 2.7778e-09)),
        json::array({with_status(cap_spec(mil("M39003/01-R", "R", 2.7778e-11)), "production")}), opt);
    CHECK(verdict_of(r3["candidates"][0], "qualified_reliability") == "pass");
}

// Finding 5: axial vs radial is a different land pattern; a leaded body is never sized from a
// chip case table (TAS record values).
TEST_CASE("qarlos v20: axial vs radial is land identity; no chip table on a leaded body",
          "[qarlos][crossref][views][dimensions]") {
    kelvin::crossref::Options opt;
    auto c322 = cap_row(cap_env("KEMET", "C322C270JAG5TA",
        {{"series", "GoldMax 300 Comm C0G"}, {"case", "C322"}, {"technology", "ceramic-class-1"},
         {"dielectricCode", "C0G"}},
        {{"shape", {{"assembly", "THT"}, {"shapeType", "Radial"}}},
         {"dimensions", {{"length", {{"maximum", 0.00508}}}, {"thickness", {{"maximum", 0.00318}}},
                         {"height", {{"maximum", 0.0066}}},
                         {"pitch", {{"nominal", 0.00508}, {"minimum", 0.0043}, {"maximum", 0.00586}}}}}},
        {{"capacitance", cband(2.7e-11, 2.565e-11, 2.835e-11)}, {"ratedVoltage", 250.0}}));
    CHECK(c322.lead_form == "radial");
    auto a330 = cap_row(cap_env("KEMET", "A330J15C0GL5TAA",
        {{"technology", "ceramic-class-1"}, {"dielectricCode", "C0G"}},
        {{"shape", {{"assembly", "THT"}, {"shapeType", "Axial Leaded"}}}},
        {{"capacitance", cband(3.3e-11, 3.135e-11, 3.4650000000000004e-11)}, {"ratedVoltage", 500.0}}));
    CHECK(a330.lead_form == "axial");
    auto r = kelvin::crossref::cross_reference("capacitor", cap_spec(c322),
                                               json::array({with_status(cap_spec(a330), "production")}), opt);
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "lead_form") == "fail");
    CHECK(c["grade"] != "drop_in");
    CHECK(has_note(c, "leaded form differs: the original is radial-leaded, the substitute "
                      "axial-leaded"));
    // one side states no form and the other is not SMD: unverified and capped
    auto noform = a330;
    noform.mpn = "NOFORM";
    noform.lead_form = "";
    auto ru = kelvin::crossref::cross_reference("capacitor", cap_spec(c322),
                                                json::array({with_status(cap_spec(noform), "production")}), opt);
    CHECK(verdict_of(ru["candidates"][0], "lead_form") == "unverified");
    CHECK(ru["candidates"][0]["grade"] != "drop_in");

    // M39003/01-2751/PR: axial, case "B", no drawing — not an EIA 3528 tantalum chip.
    auto m39 = cap_row(cap_env("Vishay", "M39003/01-2751/PR",
        {{"technology", "tantalum-mno2"}, {"series", "M39003/01"}, {"case", "B"},
         {"qualifiedReliability", {{"specification", "MIL-PRF-39003"}, {"grade", "R"},
                                   {"failureRate", 2.7778e-11}, {"distribution", "exponential"}}}},
        {{"shape", {{"assembly", "THT"}, {"shapeType", "Axial"}}}},
        {{"capacitance", cband(2.2e-5, 1.98e-5, 2.42e-5)}, {"ratedVoltage", 15.0}}));
    auto t378 = cap_row(cap_env("KEMET", "T378E226K015AS", {{"technology", "tantalum-mno2"}},
        {{"shape", {{"assembly", "THT"}, {"shapeType", "Radial Molded"}}},
         {"dimensions", {{"height", {{"nominal", 0.00787}}}, {"thickness", {{"nominal", 0.0033}}}}}},
        {{"capacitance", {{"nominal", 2.2e-5}}}, {"ratedVoltage", 15.0}}));
    CHECK_FALSE(kelvin::crossref::dims_of(cap_spec(m39), "capacitor").has_value());
    CHECK_FALSE(kelvin::crossref::resolve_dimensions("B", "capacitor", true).has_value());
    CHECK(kelvin::crossref::resolve_dimensions("B", "capacitor").has_value());  // an SMD chip
    auto r2 = kelvin::crossref::cross_reference("capacitor", cap_spec(m39),
                                                json::array({with_status(cap_spec(t378), "production")}), opt);
    const json& c2 = r2["candidates"][0];
    CHECK(verdict_of(c2, "lead_form") == "fail");
    CHECK(c2.value("footprint", "") != "one_size_larger");
}

// ── Qarlos v20 re-test (2026-11-09), magnetic ────────────────────────────────
// Every record below is the REAL TAS magnetics.ndjson line (distributorsInfo dropped), so the
// tests run the extractor on what the catalogue states, then the ranker on the spec block
// web/src/crossref.js builds from the browse row (base() + the magnetic spec).
namespace {
json real_mag(const char* text) { return json::parse(text); }
json mag_spec_xref(const kelvin::MagneticRow& r) {
    json row;
    kelvin::browse::extra_row_json(r, row);
    auto nz = [](double v) { return std::isnan(v) || !(v > 0) ? json(nullptr) : json(v); };
    auto raw = [](double v) { return std::isnan(v) ? json(nullptr) : json(v); };
    return json{{"mpn", r.mpn},
                {"length_m", nz(r.length_m)}, {"width_m", nz(r.width_m)},
                {"height_m", nz(r.height_m)}, {"case_code", r.case_code}, {"mount", r.mount},
                {"lead_pitch_m", nz(r.lead_pitch_m)}, {"is_production", r.is_production},
                {"lifecycle_status", r.status.empty() ? json(nullptr) : json(r.status)},
                {"provenance_retracted", r.provenance_retracted},
                {"provenance_inferred_only", r.provenance_inferred_only},
                {"value_si", nz(r.inductance)},
                {"saturation_current", nz(r.saturation_current)},
                {"saturation_points", row["saturation_points"]},
                {"rated_current", nz(r.rated_current)}, {"dcr", nz(r.dcr)}, {"srf", nz(r.srf)},
                {"device_type", r.device_type},
                {"temp_min_C", raw(r.temp_min_c)}, {"temp_max_C", raw(r.temp_max_c)}};
}
const char* kRec1812PS = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Coilcraft","reference":"1812PS-153KRC","status":"production","datasheetUrl":"https://www.coilcraft.com/en-us/files/datasheet/1812PS","datasheetInfo":{"part":{"description":"RF Inductors - SMD Power inductor"},"electrical":[{"subtype":"inductor","inductance":{"nominal":1.5e-05,"minimum":1.2e-05,"maximum":1.8e-05},"dcResistance":{"nominal":0.26},"inductancePoints":[{"current":0.0,"inductance":1.4999999999999999e-05,"temperature":25.0},{"current":0.005,"inductance":1.4984853584651633e-05,"temperature":25.0},{"current":0.009,"inductance":1.4984853584651633e-05,"temperature":25.0},{"current":0.018,"inductance":1.4989902389767756e-05,"temperature":25.0},{"current":0.026,"inductance":1.4984853584651633e-05,"temperature":25.0},{"current":0.036,"inductance":1.4984853584651633e-05,"temperature":25.0},{"current":0.046,"inductance":1.4984853584651633e-05,"temperature":25.0},{"current":0.054,"inductance":1.497980477953551e-05,"temperature":25.0},{"current":0.064,"inductance":1.497980477953551e-05,"temperature":25.0},{"current":0.074,"inductance":1.497980477953551e-05,"temperature":25.0},{"current":0.082,"inductance":1.4974755974419387e-05,"temperature":25.0},{"current":0.092,"inductance":1.4969707169303264e-05,"temperature":25.0},{"current":0.1,"inductance":1.4959609559071018e-05,"temperature":25.0},{"current":0.125,"inductance":1.4964658364187143e-05,"temperature":25.0},{"current":0.15,"inductance":1.4929316728374285e-05,"temperature":25.0},{"current":0.17,"inductance":1.4909121507909795e-05,"temperature":25.0},{"current":0.195,"inductance":1.4878828677213059e-05,"temperature":25.0},{"current":0.22,"inductance":1.4828340626051834e-05,"temperature":25.0},{"current":0.24,"inductance":1.4782901380006732e-05,"temperature":25.0},{"current":0.28,"inductance":1.476270615954224e-05,"temperature":25.0},{"current":0.32,"inductance":1.4767754964658363e-05,"temperature":25.0},{"current":0.37,"inductance":1.46415348367553e-05,"temperature":25.0},{"current":0.42,"inductance":1.450016829350387e-05,"temperature":25.0},{"current":0.46,"inductance":1.4363850555368563e-05,"temperature":25.0},{"current":0.52,"inductance":1.4111410299562435e-05,"temperature":25.0},{"current":0.62,"inductance":1.3530797711208349e-05,"temperature":25.0},{"current":0.7,"inductance":1.2909794681925279e-05,"temperature":25.0},{"current":0.8,"inductance":1.1874789633120162e-05,"temperature":25.0},{"current":0.88,"inductance":1.0804442948502186e-05,"temperature":25.0},{"current":0.98,"inductance":9.27364523729384e-06,"temperature":25.0}]}],"provenance":[{"source":"scrape","sourceName":"Coilcraft parametric search","sourceUrl":"https://www.coilcraft.com/en-us/files/datasheet/1812PS","retrievedDate":"2026-06-22"},{"source":"manufacturerParametric","sourceName":"Coilcraft parametric search","retrievedDate":"2026-07-21","fields":["mechanical.height","mechanical.length","mechanical.width"]},{"source":"manufacturerParametric","sourceName":"Coilcraft Power Inductor Finder (L vs DC bias)","sourceUrl":"https://www.coilcraft.com/en-us/tools/power-inductor-finder/","retrievedDate":"2026-11-03","fields":["electrical.inductancePoints"],"verification":"valuesReadFromSource","verificationDate":"2026-11-03","verificationMethod":"Typical inductance normalised to nominal vs DC bias current, 25 degC ambient; series data for the tool part 1812PS-153"}],"mechanical":{"length":{"nominal":0.00587},"width":{"nominal":0.00498},"height":{"nominal":0.00381}}}}}})KREC";
const char* kRecSRN3012 = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Bourns","reference":"SRN3012BTA-150M","status":"production","datasheetUrl":"https://www.bourns.com/docs/Product-Datasheets/SRN3012BTA.pdf","datasheetInfo":{"part":{"caseCode":"1212 (3030 Metric)","shielded":true},"electrical":[{"subtype":"inductor","inductance":{"nominal":1.4999999999999999e-05,"minimum":1.2e-05,"maximum":1.7999999999999997e-05},"dcResistance":{"maximum":0.4},"ratedCurrents":[1.2]}],"mechanical":{"mounting":"smt"},"thermal":{"operatingTemperature":{"minimum":-55.0,"maximum":125.0}},"provenance":[{"source":"manufacturerParametric","sourceName":"Bourns parametric search","sourceUrl":"https://www.bourns.com/docs/Product-Datasheets/SRN3012BTA.pdf","retrievedDate":"2026-08-01","verification":"partNamed","verificationDate":"2026-10-09"}]}}}})KREC";
const char* kRec1008PS = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Coilcraft","reference":"1008PS-103KRC","status":"production","datasheetInfo":{"part":{"description":"RF Inductors - SMD Power inductor"},"electrical":[{"subtype":"inductor","inductance":{"nominal":1e-05,"minimum":8.000000000000001e-06,"maximum":1.2e-05},"inductancePoints":[{"current":0.0,"inductance":9.999999999999999e-06,"temperature":25.0},{"current":0.1,"inductance":1.003068282399931e-05,"temperature":25.0},{"current":0.2,"inductance":1.0017526843279625e-05,"temperature":25.0},{"current":0.3,"inductance":9.940483487222473e-06,"temperature":25.0},{"current":0.4,"inductance":9.814981940112673e-06,"temperature":25.0},{"current":0.5,"inductance":9.634328825552582e-06,"temperature":25.0},{"current":0.6,"inductance":9.3835397379159e-06,"temperature":25.0},{"current":0.7,"inductance":9.0334940026381e-06,"temperature":25.0},{"current":0.8,"inductance":8.570575081053759e-06,"temperature":25.0},{"current":0.9,"inductance":8.005638136564797e-06,"temperature":25.0},{"current":1.0,"inductance":7.346214820202418e-06,"temperature":25.0},{"current":1.1,"inductance":6.751506305551103e-06,"temperature":25.0},{"current":1.2,"inductance":5.9089318162206145e-06,"temperature":25.0},{"current":1.3,"inductance":5.046679569521321e-06,"temperature":25.0},{"current":1.4,"inductance":4.05448193394889e-06,"temperature":25.0},{"current":1.5,"inductance":2.8102082126258946e-06,"temperature":25.0}]}],"provenance":[{"source":"scrape","sourceName":"Coilcraft parametric search","retrievedDate":"2026-06-22"},{"source":"manufacturerParametric","sourceName":"Coilcraft parametric search","retrievedDate":"2026-07-21","fields":["mechanical.height","mechanical.length","mechanical.width"]},{"source":"manufacturerParametric","sourceName":"Coilcraft product page (series parts table)","sourceUrl":"https://www.coilcraft.com/en-us/products/power/shielded-inductors/high-srf-power-chip/ps-fs/1008ps/","retrievedDate":"2026-10-18","fields":["electrical.inductance"],"verification":"partNamed","verificationDate":"2026-10-18"},{"source":"manufacturerParametric","sourceName":"Coilcraft Power Inductor Finder (L vs DC bias)","sourceUrl":"https://www.coilcraft.com/en-us/tools/power-inductor-finder/","retrievedDate":"2026-11-03","fields":["electrical.inductancePoints"],"verification":"valuesReadFromSource","verificationDate":"2026-11-03","verificationMethod":"Typical inductance normalised to nominal vs DC bias current, 25 degC ambient; series data for the tool part 1008PS-103"}],"mechanical":{"length":{"nominal":0.00381},"width":{"nominal":0.00378},"height":{"nominal":0.00274}}}}}})KREC";
const char* kRecPA4342 = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Pulse Electronics","reference":"PA4342.103NLT","status":"production","datasheetUrl":"https://yageogroup.com/content/datasheet/asset/file/DATASHEET_P769","family":"PIMC","datasheetInfo":{"part":{"partNumber":"PA4342.103NLT"},"electrical":[{"subtype":"inductor","inductance":{"nominal":1e-05},"dcResistance":{"nominal":0.03},"ratedCurrents":[7.5]}],"mechanical":{"length":{"nominal":0.0115},"height":{"nominal":0.004},"width":{"nominal":0.0103}},"thermal":{"operatingTemperature":{"minimum":-55.0,"maximum":125.0}},"provenance":[{"source":"scrape","sourceName":"YAGEO Group product catalogue","sourceUrl":"https://yageogroup.com/content/datasheet/asset/file/DATASHEET_P769","retrievedDate":"2026-06-22","verification":"partNamed","verificationDate":"2026-10-09"},{"source":"scrape","sourceName":"YAGEO Group product catalogue","retrievedDate":"2026-07-21","fields":["mechanical.height","mechanical.width"]}]}}}})KREC";
const char* kRec0805CS = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Coilcraft","reference":"0805CS-820XGLB","family":"0805CS","datasheetUrl":"https://www.coilcraft.com/en-us/products/rf/ceramic-core-chip-inductors/0805-(2012)/0805cs/0805cs-820/","datasheetInfo":{"part":{"partNumber":"0805CS-820XGLB","family":"0805CS"},"electrical":[{"subtype":"inductor","inductance":{"nominal":8.2e-08,"minimum":8.036e-08,"maximum":8.364e-08},"dcResistance":{"maximum":0.42},"selfResonantFrequency":1330000000.0,"ratedCurrentPoints":[{"current":0.4,"temperatureRise":15.0}]}],"provenance":[{"source":"manufacturerParametric","sourceName":"Coilcraft product page","sourceUrl":"https://www.coilcraft.com/en-us/products/rf/ceramic-core-chip-inductors/0805-(2012)/0805cs/0805cs-820/","retrievedDate":"2026-10-18","fields":["part.partNumber","electrical.0.inductance","electrical.0.dcResistance","electrical.0.selfResonantFrequency","electrical.0.ratedCurrentPoints"],"verification":"seriesConfirmed","verificationDate":"2026-10-18"}]}}}})KREC";
const char* kRecM83446 = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Vanguard Electronics","reference":"M83446/10-95FJ","status":"production","series":"33000","family":"33000","datasheetInfo":{"part":{"description":"33000 Fixed Chip Inductor (QPL)","family":"33000","caseCode":"No Tabs"},"electrical":[{"subtype":"inductor","inductance":{"nominal":5.6e-06,"minimum":5.32e-06,"maximum":5.88e-06},"dcResistance":{"maximum":1.8},"ratedCurrents":[0.16],"selfResonantFrequency":40000000.0}],"mechanical":{"assemblyType":"SMT"},"thermal":{"operatingTemperature":{"minimum":-55.0,"maximum":125.0}},"provenance":[{"source":"scrape","sourceName":"Vanguard Electronics product catalogue","retrievedDate":"2026-06-22"}]}}}})KREC";
const char* kRecB78108 = R"KREC({"magnetic":{"manufacturerInfo":{"name":"TDK","reference":"B78108S1562K000","status":"production","datasheetUrl":"https://www.tdk-electronics.tdk.com/inf/30/db/ind_2008/b78108_148s.pdf","datasheetInfo":{"part":{"caseCode":"Axial"},"electrical":[{"subtype":"inductor","inductance":{"nominal":5.6e-06,"minimum":4.48e-06,"maximum":6.719999999999999e-06},"ratedCurrents":[0.78]}],"mechanical":{"mounting":"tht"},"provenance":[{"source":"manufacturerDatabase","sourceName":"TDK product database","sourceUrl":"https://www.tdk-electronics.tdk.com/inf/30/db/ind_2008/b78108_148s.pdf","retrievedDate":"2026-08-01","verification":"partNamed","verificationDate":"2026-10-09"},{"source":"manufacturerDatabase","sourceName":"TDK product center (part search listing)","sourceUrl":"https://product.tdk.com/en/search/inductor/inductor/lead/info?part_no=B78108S1562K000","retrievedDate":"2026-10-17","fields":["electrical.ratedCurrents"],"verification":"valuesReadFromSource","verificationDate":"2026-10-17"}]}}}})KREC";
const char* kRecCWW0402 = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Vanguard Electronics","reference":"CWW0402-47RGS","status":"production","series":"CWW0402","family":"CWW0402","datasheetInfo":{"part":{"description":"CWW0402 Fixed Chip Inductor (COTS+)","family":"CWW0402","caseCode":"0402"},"electrical":[{"subtype":"inductor","inductance":{"nominal":4.700000000000001e-08,"minimum":4.6060000000000003e-08,"maximum":4.794000000000001e-08},"dcResistance":{"maximum":0.83},"ratedCurrents":[0.112],"selfResonantFrequency":2100000000.0}],"mechanical":{"length":{"nominal":0.0011988799999999998},"assemblyType":"SMT"},"thermal":{"operatingTemperature":{"minimum":-55.0,"maximum":125.0}},"provenance":[{"source":"scrape","sourceName":"Vanguard Electronics product catalogue","retrievedDate":"2026-06-22"},{"source":"manufacturerParametric","sourceName":"Vanguard Electronics product page","sourceUrl":"https://www.ve1.com/products/rf-microwave/fixed-chip-inductor/cww0402/cww0402-47rgs/","retrievedDate":"2026-10-09","verification":"partNamed","verificationDate":"2026-10-09"}]}}}})KREC";
const char* kRecLQW04 = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Murata","reference":"LQW04AN47NH20D","status":"production","datasheetUrl":"https://pim.murata.com/en-global/pim/details/?partNum=LQW04AN47NH20D","datasheetInfo":{"part":{"caseCode":"0302 (0804 Metric)","shielded":true},"electrical":[{"subtype":"inductor","inductance":{"nominal":4.7000000000000004e-08,"minimum":3.7600000000000006e-08,"maximum":5.64e-08},"ratedCurrents":[0.14]}],"mechanical":{"mounting":"smt"},"thermal":{"operatingTemperature":{"minimum":-55.0,"maximum":125.0}},"provenance":[{"source":"manufacturerParametric","sourceName":"Murata product catalogue","sourceUrl":"https://pimapi.murata.com/public/api/pim/v1/products/search/cross-categories?partNum=LQW04AN47NH20D&languageRegion=en-global","retrievedDate":"2026-07-31"},{"source":"manufacturerParametric","sourceName":"Murata product catalogue (PIM API, values also printed on the productdetail page)","sourceUrl":"https://www.murata.com/en-us/products/productdetail?partno=LQW04AN47NH20D","retrievedDate":"2026-10-17","fields":["thermal.operatingTemperature","electrical.inductance","electrical.ratedCurrents","part.partNumber"],"verification":"valuesReadFromSource","verificationDate":"2026-10-17"}]}}}})KREC";
}  // namespace

// Findings v20 #1 / #2 (seeds 21832044, 21727315): a Coilcraft record whose ONLY saturation data
// is its L-vs-DC-bias curve (MAS inductancePoints) reached the ranker with no Isat at all, so
// 1812PS-153KRC (38 % down at 0.98 A) was 'upgrade' for the 1.2 A SRN3012BTA-150M and
// 1008PS-103KRC (30 % down at 1.06 A) 'equivalent' for the 7.5 A PA4342.103NLT. The extractor
// now reads Isat at 10/20/30 % off the record's own curve, interpolating only between measured
// points.
TEST_CASE("qarlos v20: Isat is read off the record's own L-vs-bias curve; the real pairs fail",
          "[qarlos][views][crossref][isat]") {
    auto ps1812 = kelvin::extract_magnetic(real_mag(kRec1812PS));
    auto srn = kelvin::extract_magnetic(real_mag(kRecSRN3012));
    auto ps1008 = kelvin::extract_magnetic(real_mag(kRec1008PS));
    auto pa = kelvin::extract_magnetic(real_mag(kRecPA4342));
    REQUIRE(ps1812.has_value());
    REQUIRE(srn.has_value());
    REQUIRE(ps1008.has_value());
    REQUIRE(pa.has_value());

    // 1812PS-153KRC: L(0) = 15 uH. 10 % (13.5 uH) is crossed between 0.62 A (13.53) and
    // 0.70 A (12.91), 20 % (12 uH) between 0.70 and 0.80 A (11.87), 30 % (10.5 uH) between
    // 0.88 A (10.80) and 0.98 A (9.27), the last measured point.
    REQUIRE(ps1812->sat_table_current.size() == 3);
    CHECK(ps1812->sat_table_percent_drop[0] == 10.0);
    CHECK(ps1812->sat_table_percent_drop[1] == 20.0);
    CHECK(ps1812->sat_table_percent_drop[2] == 30.0);
    CHECK(ps1812->sat_table_current[0] == Approx(0.6239).margin(5e-4));
    CHECK(ps1812->sat_table_current[1] == Approx(0.7881).margin(5e-4));
    CHECK(ps1812->sat_table_current[2] == Approx(0.8995).margin(5e-4));
    CHECK(ps1812->sat_table_temperature[2] == 25.0);
    CHECK(ps1812->saturation_current == Approx(0.7881).margin(5e-4));  // the 20 % headline
    CHECK(ps1812->saturation_percent_drop == 20.0);
    // 1008PS-103KRC: L(0) = 10 uH; 30 % (7 uH) between 1.0 A (7.35) and 1.1 A (6.75).
    REQUIRE(ps1008->sat_table_current.size() == 3);
    CHECK(ps1008->sat_table_current[2] == Approx(1.0582).margin(5e-4));
    // The originals state no curve and no Isat: nothing is derived for them.
    CHECK(srn->sat_table_current.empty());
    CHECK(pa->sat_table_current.empty());

    kelvin::crossref::Options opt;  // footprint check ON, as the web runs it
    auto r1 = kelvin::crossref::cross_reference("magnetic", mag_spec_xref(*srn),
                                                json::array({mag_spec_xref(*ps1812)}), opt);
    const json& c1 = r1["candidates"][0];
    CHECK(verdict_of(c1, "saturation_current") == "fail");
    CHECK(c1["direction"] != "upgrade");
    CHECK(c1["direction"] != "equivalent");
    CHECK(c1["grade"] != "drop_in");
    CHECK(has_note(c1, "saturates below the original's rated current"));

    auto r2 = kelvin::crossref::cross_reference("magnetic", mag_spec_xref(*pa),
                                                json::array({mag_spec_xref(*ps1008)}), opt);
    const json& c2 = r2["candidates"][0];
    CHECK(verdict_of(c2, "saturation_current") == "fail");
    CHECK(c2["direction"] != "upgrade");
    CHECK(c2["direction"] != "equivalent");
    CHECK(has_note(c2, "saturates below the original's rated current"));
}

TEST_CASE("qarlos v20: a bias curve is never extrapolated and needs its zero-bias point",
          "[qarlos][views][isat]") {
    auto curve = [](json pts) {
        return kelvin::extract_magnetic(mag_env("Coilcraft", "X",
            {{"subtype", "inductor"}, {"inductance", {{"nominal", 1e-05}}},
             {"inductancePoints", pts}}));
    };
    // Reaches 10 % and 20 % but stops at 25 % down: no 30 % point is invented.
    auto shallow = curve(json::array({{{"current", 0.0}, {"inductance", 1e-05}},
                                      {{"current", 1.0}, {"inductance", 9e-06}},
                                      {{"current", 2.0}, {"inductance", 7.5e-06}}}));
    REQUIRE(shallow.has_value());
    REQUIRE(shallow->sat_table_current.size() == 2);
    CHECK(shallow->sat_table_current[0] == Approx(1.0));
    CHECK(shallow->sat_table_current[1] == Approx(1.0 + 1.0 / 1.5));
    CHECK(std::isnan(shallow->sat_table_temperature[0]));
    // No point at 0 A: the small-signal reference is not on record, nothing is derived.
    auto noref = curve(json::array({{{"current", 0.1}, {"inductance", 1e-05}},
                                    {{"current", 2.0}, {"inductance", 5e-06}}}));
    REQUIRE(noref.has_value());
    CHECK(noref->sat_table_current.empty());
    CHECK(std::isnan(noref->saturation_current));
    // Several temperatures: the one nearest 25 degC is read, never a blend.
    auto multi = curve(json::array({{{"current", 0.0}, {"inductance", 1e-05}, {"temperature", 20}},
                                    {{"current", 1.0}, {"inductance", 8e-06}, {"temperature", 20}},
                                    {{"current", 0.0}, {"inductance", 1e-05}, {"temperature", 85}},
                                    {{"current", 1.0}, {"inductance", 6e-06}, {"temperature", 85}}}));
    REQUIRE(multi.has_value());
    REQUIRE(multi->sat_table_current.size() == 2);  // 10 % and 20 % on the 20 degC curve
    CHECK(multi->sat_table_temperature[0] == 20.0);
    CHECK(multi->sat_table_current[1] == Approx(1.0));
    // A stated Isat wins: the curve is not read when the record states saturationCurrents.
    auto stated = kelvin::extract_magnetic(mag_env("Coilcraft", "Y",
        {{"subtype", "inductor"}, {"inductance", {{"nominal", 1e-05}}},
         {"saturationCurrents", json::array({{{"percentInductanceDrop", 30.0}, {"current", 3.0}}})},
         {"inductancePoints", json::array({{{"current", 0.0}, {"inductance", 1e-05}},
                                           {{"current", 1.0}, {"inductance", 5e-06}}})}}));
    REQUIRE(stated.has_value());
    REQUIRE(stated->sat_table_current.size() == 1);
    CHECK(stated->sat_table_current[0] == 3.0);
}

// Finding v20 #3 (seed 22041502): 0805CS-820XGLB states its rating only as MAS
// ratedCurrentPoints (0.4 A at a 15 K rise), the schema's preferred form, and the extractor read
// only ratedCurrents: the rating was dropped and every candidate's came back unweighed.
TEST_CASE("qarlos v20: a rated current stated as ratedCurrentPoints is extracted and weighed",
          "[qarlos][views][crossref]") {
    auto cs = kelvin::extract_magnetic(real_mag(kRec0805CS));
    REQUIRE(cs.has_value());
    CHECK(cs->rated_current == 0.4);
    json lower = mag_spec_xref(*cs);
    lower["mpn"] = "LOWER";
    lower["lifecycle_status"] = "production";
    lower["rated_current"] = 0.25;
    kelvin::crossref::Options opt;
    opt.check_footprint = false;
    auto r = kelvin::crossref::cross_reference("magnetic", mag_spec_xref(*cs),
                                               json::array({lower}), opt);
    CHECK(verdict_of(r["candidates"][0], "rated_current") == "fail");
}

// Finding v20 #4 (seed 22146231): the TDK B78108S1562K000 record states mechanical.mounting
// 'tht' (MAS), the M83446/10-95FJ original assemblyType 'SMT'. The extractor never read MAS
// `mounting`, and the ranker skipped the mount gate for magnetics outright: minor_review, no note.
TEST_CASE("qarlos v20: a magnetic's stated mount is extracted and an SMT/THT swap rejects",
          "[qarlos][views][crossref]") {
    auto m83 = kelvin::extract_magnetic(real_mag(kRecM83446));
    auto tdk = kelvin::extract_magnetic(real_mag(kRecB78108));
    REQUIRE(m83.has_value());
    REQUIRE(tdk.has_value());
    CHECK(m83->mount == "SMT");
    CHECK(tdk->mount == "tht");
    kelvin::crossref::Options opt;
    auto r = kelvin::crossref::cross_reference("magnetic", mag_spec_xref(*m83),
                                               json::array({mag_spec_xref(*tdk)}), opt);
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "mounting") == "fail");
    CHECK(c["status"] == "no_substitute");
    CHECK(has_note(c, "mount type incompatible: SMT -> tht"));
    // The case strings ("No Tabs", "Axial") are still never classified for a magnetic: with no
    // stated mount on either side the axis stays silent.
    json o = mag_spec_xref(*m83), s = mag_spec_xref(*tdk);
    o["mount"] = "";
    s["mount"] = "";
    auto r2 = kelvin::crossref::cross_reference("magnetic", o, json::array({s}), opt);
    CHECK(verdict_of(r2["candidates"][0], "mounting") == "");
}

// Finding v20 #5 (seed 20784754): LQW04AN47NH20D ("0302 (0804 Metric)") graded 'upgrade' for
// CWW0402-47RGS ("0402"): the case gate skipped magnetics, and the direction came from the rated
// current alone with the original's DCR and SRF unanswered by the substitute's record.
TEST_CASE("qarlos v20: magnetic chip case codes that differ in every reading are a different case",
          "[qarlos][crossref][dimensions]") {
    using kelvin::crossref::magnetic_case_codes_differ;
    CHECK(magnetic_case_codes_differ("0402", "0302 (0804 Metric)"));
    CHECK(magnetic_case_codes_differ("0603", "0805"));
    CHECK(magnetic_case_codes_differ("1212 (3030 Metric)", "1616 (4040 Metric)"));
    // A reading in common, or nothing decodable, establishes nothing.
    CHECK_FALSE(magnetic_case_codes_differ("0402", "1005"));  // metric 1005 is imperial 0402
    CHECK_FALSE(magnetic_case_codes_differ("1210", "1210 (3225 Metric)"));
    CHECK_FALSE(magnetic_case_codes_differ("No Tabs", "0402"));
    CHECK_FALSE(magnetic_case_codes_differ("1008", "0805"));  // 1008 is in no table: not decoded
    CHECK_FALSE(magnetic_case_codes_differ("0402", "0805A"));
    CHECK_FALSE(magnetic_case_codes_differ("0805 (1608 Metric)", "0805"));  // inconsistent pair
}

TEST_CASE("qarlos v20: the real LQW04 / CWW0402 pair is a different case and never an upgrade",
          "[qarlos][views][crossref]") {
    auto cww = kelvin::extract_magnetic(real_mag(kRecCWW0402));
    auto lqw = kelvin::extract_magnetic(real_mag(kRecLQW04));
    REQUIRE(cww.has_value());
    REQUIRE(lqw.has_value());
    kelvin::crossref::Options opt;
    auto r = kelvin::crossref::cross_reference("magnetic", mag_spec_xref(*cww),
                                               json::array({mag_spec_xref(*lqw)}), opt);
    const json& c = r["candidates"][0];
    CHECK(c["footprint"] == "different_case");
    CHECK(verdict_of(c, "footprint") == "warn");
    CHECK(has_note(c, "different package/case (0402 -> 0302 (0804 Metric))"));
    CHECK(c["grade"] != "drop_in");
    CHECK(c["direction"] == "unknown");
    CHECK(has_note(c, "the original states its dcr, srf; the substitute's record does not"));
    // The direction rule on its own (footprint off, so the case gate cannot be what decides):
    // the rated current alone is ahead, the DCR and SRF are unanswered -> not an upgrade.
    kelvin::crossref::Options nofp;
    nofp.check_footprint = false;
    auto r2 = kelvin::crossref::cross_reference("magnetic", mag_spec_xref(*cww),
                                                json::array({mag_spec_xref(*lqw)}), nofp);
    CHECK(r2["candidates"][0]["direction"] == "unknown");
    // ... and once the substitute answers both, the DCR/SRF blindness is gone. Owner,
    // 2026-11-13 (approved assertion change): neither record states Isat, so the higher rated
    // current no longer reads as an 'upgrade' — the saturation axis was never compared.
    json answered = mag_spec_xref(*lqw);
    answered["dcr"] = 0.5;
    answered["srf"] = 2.5e9;
    auto r3 = kelvin::crossref::cross_reference("magnetic", mag_spec_xref(*cww),
                                                json::array({answered}), nofp);
    CHECK(r3["candidates"][0]["direction"] == "unknown");
    CHECK(has_note(r3["candidates"][0], "saturation current stated by neither record"));
}


// The same direction rule on the impedance model: the signal CMC ACM-21-161M-T (now ranked on
// its |Z|, seed 20889483) took ACM2012-201-2P as 'upgrade' with its 0.33 A rating unanswered.
TEST_CASE("qarlos v20: a bead/CMC rating the substitute does not state blocks 'upgrade'",
          "[qarlos][crossref]") {
    json o = {{"mpn", "ACM-21-161M-T"}, {"impedance_100mhz", 160.0}, {"impedance_peak", 160.0},
              {"impedance_peak_freq", 1e8}, {"dcr", 0.35}, {"rated_current", 0.33}};
    json s = {{"mpn", "ACM2012-201-2P"}, {"lifecycle_status", "production"}, {"impedance_100mhz", 200.0}, {"impedance_peak", 200.0},
              {"impedance_peak_freq", 1e8}, {"dcr", 0.3}, {"rated_current", nullptr}};
    kelvin::crossref::Options opt;
    opt.check_footprint = false;
    auto r = kelvin::crossref::cross_reference("chipBead", o, json::array({s}), opt);
    CHECK(r["candidates"][0]["direction"] == "unknown");
    CHECK(has_note(r["candidates"][0], "the original states its rated current"));
    s["rated_current"] = 0.4;
    auto r2 = kelvin::crossref::cross_reference("chipBead", o, json::array({s}), opt);
    CHECK(r2["candidates"][0]["direction"] == "upgrade");
}

// ── Qarlos 2026-11-09 re-test (v20), MOSFET + diode ──────────────────────────
// Every case below runs on the REAL TAS records (verbatim lines of mosfets.ndjson /
// diodes.ndjson in tests/fixtures/qarlos_2026-11-09_*.ndjson), indexed by the real shard
// builder, read back through browse_rows (the row the web receives) and turned into the
// spec exactly as web/src/crossref.js builds it.
namespace {
json nz_(const json& v) {
    return v.is_number() && v.get<double>() > 0 ? v : json(nullptr);
}
json raw_(const json& v) { return v.is_null() ? json(nullptr) : v; }
json base_spec(const json& r) {
    return json{{"mpn", r["mpn"]},
                {"length_m", nz_(r["lengthM"])},
                {"width_m", nz_(r["widthM"])},
                {"height_m", nz_(r["heightM"])},
                {"case_code", r.value("caseCode", "")},
                {"mount", r.value("mount", "")},
                {"lead_pitch_m", r.contains("leadPitchM") ? nz_(r["leadPitchM"]) : json(nullptr)},
                {"is_production", r["is_production"]},
                {"lifecycle_status", r.at("lifecycleStatus")},
                {"provenance_retracted", r.value("provenanceRetracted", false)},
                {"provenance_inferred_only", r.value("provenanceInferredOnly", false)}};
}
// XREF mosfet spec (web/src/crossref.js).
json mosfet_spec(const json& r) {
    json s = base_spec(r);
    s["vds"] = nz_(r["vds_rated"]);
    s["id"] = nz_(r["id_continuous"]);
    s["rds_on"] = nz_(r["rds_on"]);
    s["qg"] = nz_(r["qg_total"]);
    s["coss"] = nz_(r["coss"]);
    s["vgs_threshold_max"] = nz_(r["vgs_threshold_max"]);
    s["vgs_threshold_typ"] = nz_(r["vgs_threshold_typ"]);
    s["rds_on_vgs"] = nz_(r["rds_on_vgs"]);
    s["vgs_max"] = nz_(r["vgs_max"]);
    s["technology"] = r.value("technology", "");
    s["qualification"] = r.value("qualification", "");
    const std::string ch = r.value("channel", "");
    s["channel"] = ch.empty() ? json(nullptr) : json(ch);
    const std::string dc = r.value("die_configuration", "");
    s["die_configuration"] = dc.empty() ? json(nullptr) : json(dc);
    const std::string ic = r.value("internal_connection", "");
    s["internal_connection"] = ic.empty() ? json(nullptr) : json(ic);
    // v22 (owner curve rule 2026-11-14): the measured curves and ambient ratings, as
    // crossref.js passes them (`r.ciss_curve ?? null`, ...). Owner-approved 2026-11-14.
    for (const char* k : {"ciss_curve", "coss_curve", "crss_curve", "rds_on_id_curve",
                          "rds_on_tj_curve", "qg_curve", "id_ambient_curves"})
        s[k] = r.contains(k) ? r[k] : json(nullptr);
    return s;
}
// XREF diode spec (web/src/crossref.js).
json diode_spec(const json& r) {
    json s = base_spec(r);
    s["vrrm"] = nz_(r["vrrm_rated"]);
    s["if_avg"] = nz_(r["if_avg_rated"]);
    s["vf"] = nz_(r["vf_typ"]);
    s["power_dissipation"] = nz_(r["power_dissipation"]);
    s["qrr"] = raw_(r["qrr"]);
    s["trr"] = raw_(r["trr"]);
    s["technology"] = r.value("technology", "");
    const std::string dc = r.value("die_configuration", ""), ic = r.value("internal_connection", "");
    s["die_configuration"] = dc.empty() ? json(nullptr) : json(dc);
    s["internal_connection"] = ic.empty() ? json(nullptr) : json(ic);
    s["number_of_elements"] = nz_(r["number_of_elements"]);
    s["vz_min_V"] = nz_(r["vz_min"]);
    s["vz_max_V"] = nz_(r["vz_max"]);
    s["vz_tolerance_pct"] =
        r["vz_tolerance"].is_number() ? json(r["vz_tolerance"].get<double>() * 100) : json(nullptr);
    for (const char* k : {"clamping_voltage", "clamping_current", "peak_pulse_power",
                          "peak_pulse_current", "junction_capacitance"})
        s[k] = nz_(r[k]);
    for (const char* k : {"clamping_waveform", "peak_pulse_power_waveform",
                          "peak_pulse_current_waveform", "qualification"})
        s[k] = r.value(k, "");
    s["tj_max"] = raw_(r["tj_max"]);
    s["junction_capacitance_vr"] = raw_(r["junction_capacitance_vr"]);
    s["vf_test_current"] = nz_(r["vf_test_current"]);
    s["surge_current"] = nz_(r["surge_current"]);  // v26 (ABT #2609), as crossref.js passes it
    return s;
}
std::string fixture_(const char* f) {
    return std::string(KELVIN_TEST_DIR) + "/fixtures/qarlos_2026-11-09_" + f;
}
// mpn -> browse row, over the real records.
const json& md_row(const std::string& family, const std::string& mpn) {
    static const json mos = [] {
        auto sh = kelvin::build_mosfet_shard(fixture_("mosfets.ndjson"));
        return kelvin::browse::browse_rows(sh, json{{"limit", 1000}, {"curves", true}})["rows"];
    }();
    static const json dio = [] {
        auto sh = kelvin::build_diode_shard(fixture_("diodes.ndjson"));
        return kelvin::browse::browse_rows(sh, json{{"limit", 1000}, {"curves", true}})["rows"];
    }();
    for (const auto& r : family == "mosfet" ? mos : dio)
        if (r.value("mpn", "") == mpn) return r;
    throw std::runtime_error("fixture has no " + family + " record " + mpn);
}
json md_spec(const std::string& family, const std::string& mpn) {
    const json& r = md_row(family, mpn);
    return family == "mosfet" ? mosfet_spec(r) : diode_spec(r);
}
// Rank `cands` for `orig` exactly as the site does (footprint check on).
json md_rank(const std::string& family, const std::string& orig,
             const std::vector<std::string>& cands) {
    json c = json::array();
    for (const auto& m : cands) c.push_back(md_spec(family, m));
    return kelvin::crossref::cross_reference(family, md_spec(family, orig), c);
}
}  // namespace

// Item 1 (seeds 20300704, 21203670): one JEDEC outline under two names is one land.
TEST_CASE("qarlos 2026-11-09 md1: TO-252 (D-PAK) is DPAK, TO-220 FullPAK is TO-220FP",
          "[qarlos][crossref][dims]") {
    using kelvin::crossref::case_identity;
    CHECK(case_identity("mosfet", "TO-252 (D-PAK)") == case_identity("mosfet", "DPAK"));
    CHECK(case_identity("mosfet", "TO-220 FullPAK") == case_identity("mosfet", "TO-220FP"));
    // ... and different outlines stay different.
    CHECK(case_identity("mosfet", "TO-220 FullPAK") != case_identity("mosfet", "TO-220"));
    CHECK(case_identity("mosfet", "Q-DPAK") != case_identity("mosfet", "DPAK"));
    for (auto [o, c] : {std::pair{"CSD20065D", "IPD600N25N3 G"},
                        std::pair{"IPA90R500S7", "STF8N90K5"}}) {
        INFO(o << " -> " << c);
        auto r = md_rank("mosfet", o, {c});
        const json& cand = r["candidates"][0];
        CHECK(cand["footprint"] != "different_case");
        CHECK(verdict_of(cand, "footprint") != "warn");
        CHECK_FALSE(has_note(cand, "different package/case"));
    }
}

// Item 2 (seed 20994212): Q-DPAK is not DPAK; its footprint note may not quote DPAK's box.
TEST_CASE("qarlos 2026-11-09 md2: a Q-DPAK resolves no DPAK outline",
          "[qarlos][crossref][dims]") {
    using kelvin::crossref::resolve_dimensions;
    CHECK_FALSE(resolve_dimensions("Q-DPAK", "mosfet").has_value());
    CHECK(resolve_dimensions("DPAK", "mosfet").has_value());
    CHECK(md_row("mosfet", "IPDQ65R040CFD7A")["lengthM"].is_null());
    auto r = md_rank("mosfet", "SiHG055N65E", {"IPDQ65R040CFD7A"});
    const json& c = r["candidates"][0];
    CHECK_FALSE(has_note(c, "6.6"));
    CHECK_FALSE(has_note(c, "6.1 mm"));
}

// Item 3 (seed 22041502): same stated TO-220 on both, the candidate's only "box" a package-table
// outline -> the land is kept, footprint fits.
TEST_CASE("qarlos 2026-11-09 md3: same case code with a table outline keeps the land",
          "[qarlos][crossref][dims]") {
    auto r = md_rank("mosfet", "NTP18G120", {"IPP200N15N3"});
    const json& c = r["candidates"][0];
    CHECK(c["footprint"] == "fits");
    CHECK(verdict_of(c, "footprint") == "pass");
    CHECK_FALSE(has_note(c, "smaller body"));
}

// Item 4 (seed 20470567): a bare "Automotive" original engages the automotive gate.
TEST_CASE("qarlos 2026-11-09 md4: an 'Automotive' original holds the substitute to it",
          "[qarlos][crossref]") {
    // IPW65R048CFDA "Automotive"; SiHG61N65EF states nothing, IPDQ65R040CFD7A the same
    // "Automotive" label. The non-automotive case is SiHG61N65EF's real record with the
    // label Infineon's IPD600N25N3 G states ("Industrial"): that part itself is a 250 V
    // one and is rejected on Vds before the grade gate is reached.
    json industrial = md_spec("mosfet", "SiHG61N65EF");
    industrial["mpn"] = "SiHG61N65EF-INDUSTRIAL";
    industrial["lifecycle_status"] = "production";
    industrial["qualification"] = md_row("mosfet", "IPD600N25N3 G")["qualification"];
    REQUIRE(industrial["qualification"] == "Industrial");
    auto r = kelvin::crossref::cross_reference(
        "mosfet", md_spec("mosfet", "IPW65R048CFDA"),
        json::array({md_spec("mosfet", "SiHG61N65EF"), industrial,
                     md_spec("mosfet", "IPDQ65R040CFD7A")}));
    const json* none = cand_by_mpn(r, "SiHG61N65EF");
    const json* ind = cand_by_mpn(r, "SiHG61N65EF-INDUSTRIAL");
    const json* same = cand_by_mpn(r, "IPDQ65R040CFD7A");
    REQUIRE(none);
    REQUIRE(ind);
    REQUIRE(same);
    CHECK(verdict_of(*none, "automotive_grade") == "unverified");
    CHECK((*none)["status"] != "recommended");
    CHECK(has_note(*none, "states no qualification"));
    CHECK(verdict_of(*ind, "automotive_grade") == "fail");
    CHECK((*same)["status"] != "no_substitute");  // scored through the grade gate
    CHECK(verdict_of(*same, "automotive_grade") == "");
    CHECK_FALSE(has_note(*same, "automotive"));
}

// Item 5 (seed 21098941): logic-level original (Vth max 2 V), substitute states only a 3.5 V
// typical -> its maximum is above 2 V: WARN with the note, not a silent 'unverified'.
TEST_CASE("qarlos 2026-11-09 md5: a typical Vth above the original's maximum warns",
          "[qarlos][crossref][views]") {
    CHECK(md_row("mosfet", "BSC060N10NS6")["vgs_threshold_max"].is_null());
    CHECK(md_row("mosfet", "BSC060N10NS6")["vgs_threshold_typ"] == 3.5);
    auto r = md_rank("mosfet", "NVMFS5C670NLET1G", {"BSC060N10NS6"});
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "vgs_threshold_max") == "warn");
    CHECK(has_note(c, "TYPICAL Vgs(th) is 3.5 V"));
    CHECK(c["status"] != "recommended");
}

// Item 6 (seed 21936773): a P-channel record whose only bound is a negative MAXIMUM (onsemi's
// "Max" column, FDMA86265P -4 V) keeps its |Vth| worst case.
TEST_CASE("qarlos 2026-11-09 md6: a lone negative P-channel maximum is the |Vth| worst case",
          "[qarlos][crossref][views]") {
    CHECK(md_row("mosfet", "FDMA86265P")["vgs_threshold_max"] == 4.0);
    CHECK(md_row("mosfet", "ISP14EP15LM")["vgs_threshold_max"] == 2.0);
    auto r = md_rank("mosfet", "ISP14EP15LM", {"FDMA86265P"});
    CHECK(verdict_of(r["candidates"][0], "vgs_threshold_max") == "warn");
}

// Item 7 (seeds 20575296, 20889483): a lower diode Tj max is a FAIL with both temperatures;
// one the substitute does not state is unverified and noted.
TEST_CASE("qarlos 2026-11-09 md7: a diode's lower Tj max fails, an unstated one is unverified",
          "[qarlos][crossref]") {
    for (auto [o, c, ot, st] : {std::tuple{"VSSAF3M6-M3/H", "CD214A-B360R", "175", "125"},
                                std::tuple{"SS16FSH", "CD-HD006", "150", "125"}}) {
        INFO(o << " -> " << c);
        auto r = md_rank("diode", o, {c});
        const json& cand = r["candidates"][0];
        CHECK(verdict_of(cand, "tj_max") == "fail");
        CHECK(cand["direction"] != "upgrade");
        CHECK(cand["direction"] != "equivalent");
        CHECK(cand["grade"] == "major_review");
        CHECK(has_note(cand, std::string("rated to +") + st + " degC against the original's +" +
                                 ot + " degC"));
    }
    // BAS70JW's record states no Tj max.
    auto r = md_rank("diode", "VSSAF3M6-M3/H", {"BAS70JW"});
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "tj_max") == "unverified");
    CHECK(has_note(c, "maximum junction temperature is +175 degC; the substitute's record states none"));
}

// Item 8 (seed 20784754): Vc 27.7 V at 54.2 A against 28.4 V at 527.8 A is two points of
// two V-I curves, not a comparison.
TEST_CASE("qarlos 2026-11-09 md8: clamping voltages at different test currents are unverified",
          "[qarlos][crossref]") {
    auto r = md_rank("diode", "TPC20AHM3_A/H", {"15KPA018-SD-Q"});
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "clamping_voltage") == "unverified");
    CHECK(has_note(c, "27.7 V at 54.2 A on the original, 28.4 V at 527.8 A on the substitute"));
    CHECK_FALSE(has_note(c, "higher voltage during a surge"));
}

// Item 9 (seed 21517857): "SOD323" and "SOD-323" are one package-table key.
TEST_CASE("qarlos 2026-11-09 md9: SOD323 resolves the SOD-323 outline",
          "[qarlos][crossref][dims]") {
    using kelvin::crossref::resolve_dimensions;
    auto a = resolve_dimensions("SOD323", "diode"), b = resolve_dimensions("SOD-323", "diode");
    REQUIRE(a.has_value());
    REQUIRE(b.has_value());
    CHECK(*a->length == *b->length);
    CHECK(*a->width == *b->width);
    // A digit-digit hyphen is part of the name: SOT-23-5 is not SOT-235.
    CHECK(kelvin::crossref::dims_detail::pkg_key("SOT-23-5") == "SOT23-5");
    auto r = md_rank("diode", "GDZ20B-G", {"BZX384-A20"});
    CHECK(r["candidates"][0]["footprint"] == "fits");
}

// Item 10 (seed 21203670): a 2 pF small-signal Schottky original holds every diode substitute
// to its junction capacitance; one the substitute does not state caps at major_review (the
// owner kept this cap on 2026-11-12 when other secondary axes became note-only).
TEST_CASE("qarlos 2026-11-09 md10: an unstated junction capacitance caps at major_review",
          "[qarlos][crossref]") {
    auto r = md_rank("diode", "BAS70JW", {"SB3100", "SBL10100A"});
    REQUIRE(r["candidates"].size() == 2);
    for (const auto& c : r["candidates"]) {
        INFO(c["mpn"]);
        CHECK(verdict_of(c, "junction_capacitance") == "unverified");
        CHECK(c["grade"] == "major_review");
        CHECK(has_note(c, "no junction capacitance — the original states 2 pF"));
    }
    // Both stated: CD214A-B360R (135 pF) against BAS70JW (2 pF) is far beyond 2x.
    auto r2 = md_rank("diode", "BAS70JW", {"CD214A-B360R"});
    CHECK(verdict_of(r2["candidates"][0], "junction_capacitance") == "fail");
}

// Item 11 (seed 21308399): the diode row carries part.qualification, and an AEC-Q101 original
// holds the substitute to it.
TEST_CASE("qarlos 2026-11-09 md11: a diode's AEC-Q101 qualification engages the gate",
          "[qarlos][crossref][views]") {
    CHECK(md_row("diode", "RB168VYM150FHTR")["qualification"] == "Automotive (AEC-Q101)");
    CHECK(md_row("diode", "SS1H15LS")["qualification"] == "");
    auto r = md_rank("diode", "RB168VYM150FHTR", {"SS1H15LS"});
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "automotive_grade") == "unverified");
    CHECK(c["status"] != "recommended");
}

// Side fixes: a placeholder case string is not a case code; Infineon's D-DPAK is not D2PAK.
TEST_CASE("qarlos 2026-11-09 md-side: 'Unknown' is no case, D-DPAK is no D2PAK",
          "[qarlos][views][dims]") {
    CHECK_FALSE(md_row("mosfet", "BSC160N15NS5ATMA1").contains("caseCode"));
    using kelvin::crossref::case_identity;
    using kelvin::crossref::resolve_dimensions;
    CHECK_FALSE(resolve_dimensions("D-DPAK", "mosfet").has_value());
    CHECK_FALSE(resolve_dimensions("DDPAK", "mosfet").has_value());
    CHECK(case_identity("mosfet", "D-DPAK") != case_identity("mosfet", "D2PAK"));
}

// Retest seed 20276947: for RNC55K1472FSB14 (Vishay RNC55, 14.7 kOhm 1 %), ERJB2AF153V (15 kOhm,
// +2.04 %, inside the +/-5 % pool window) ranked FIRST, ahead of the exact-value ERJS parts: its
// penalty (2.66) was below theirs (3.0). Owner's rule: a different nominal resistance stays on
// offer as an alternative, but WARN on value, capped at major_review, never upgrade/equivalent,
// and ranked after every exact-value candidate. Records verbatim from TAS resistors.ndjson.
namespace {
const char* kRNC55K1472FSB14 = R"J({"resistor": {"manufacturerInfo": {"name": "Vishay", "reference": "RNC55K1472FSB14", "datasheetUrl": "https://www.vishay.com/docs/31025/erc.pdf", "datasheetInfo": {"part": {"partNumber": "RNC55K1472FSB14", "technology": "metalFilm", "series": "RNC55"}, "electrical": {"resistance": {"nominal": 14700.0}, "tolerance": 0.01, "powerRating": 0.125, "temperatureCoefficient": 100, "powerRatingTemperature": 70, "maxVoltage": 200}, "thermal": {"operatingTemperature": {"minimum": -65, "maximum": 175}}, "provenance": [{"source": "manufacturerDatasheet", "sourceName": "Vishay Dale ERC datasheet", "sourceUrl": "https://www.vishay.com/docs/31025/erc.pdf", "retrievedDate": "2026-10-09", "fields": ["electrical.resistance", "electrical.tolerance", "electrical.temperatureCoefficient", "electrical.powerRating", "electrical.maxVoltage", "thermal.operatingTemperature"], "verification": "seriesConfirmed", "verificationDate": "2026-10-09"}, {"source": "manufacturerDatabase", "sourceName": "Vishay product part list", "sourceUrl": "https://www.vishay.com/en/product/31025/tab/designtools-ppg/", "retrievedDate": "2026-10-18", "fields": ["part.partNumber"], "verification": "partNamed", "verificationDate": "2026-10-18"}, {"source": "manufacturerDatasheet", "sourceName": "Vishay ERC (Military RNC/RNR) datasheet, document 31025, revision 04-Sep-2025", "sourceUrl": "https://www.vishay.com/docs/31025/erc.pdf", "retrievedDate": "2026-10-23", "fields": ["factors.powerDerating"], "verification": "seriesConfirmed", "verificationDate": "2026-10-23"}, {"source": "manufacturerDatasheet", "sourceName": "Vishay ERC datasheet", "sourceUrl": "https://www.vishay.com/docs/31025/erc.pdf", "retrievedDate": "2026-10-23", "verification": "seriesConfirmed", "verificationDate": "2026-10-23", "fields": ["mechanical.length", "mechanical.diameter"]}], "factors": {"powerDerating": {"temperature": [-65, 70, 125, 175], "amplitude": [1, 1, 0.8, 0]}}, "mechanical": {"length": {"nominal": 0.00635, "minimum": 0.00518, "maximum": 0.00714}, "diameter": {"nominal": 0.00239, "minimum": 0.00209, "maximum": 0.00269}}}}}})J";
const char* kERJB2AF153V = R"J({"resistor":{"manufacturerInfo":{"name":"Panasonic","reference":"ERJB2AF153V","status":"production","datasheetUrl":"https://industrial.panasonic.com/cdbs/www-data/pdf/RDN0000/AOA0000C325.pdf","family":"High Power Current Sensing Resistors, Wide Terminal Type","datasheetInfo":{"part":{"partNumber":"ERJB2AF153V","technology":"currentSenseShunt","series":"High Power Current Sensing Resistors, Wide Terminal Type","case":"0612"},"electrical":{"resistance":{"nominal":15000.0},"tolerance":0.01,"powerRating":0.75,"temperatureCoefficient":100.0},"mechanical":{"length":{"nominal":0.0016},"width":{"nominal":0.0032},"landPattern":{"pattern":"singleRow","originDatum":"padCentroid","pads":[{"id":"1","x":-0.00075,"y":0.0,"shape":"rectangle","width":0.001,"height":0.0034},{"id":"2","x":0.00075,"y":0.0,"shape":"rectangle","width":0.001,"height":0.0034}]}},"provenance":[{"source":"scrape","sourceName":"Panasonic Industrial parametric search","sourceUrl":"https://industrial.panasonic.com/cdbs/www-data/pdf/RDN0000/AOA0000C325.pdf","retrievedDate":"2026-08-01","verification":"seriesConfirmed","verificationDate":"2026-10-10"},{"source":"derived","sourceName":"IPC-7351B","retrievedDate":"2026-08-02","fields":["mechanical.landPattern"],"derivation":"IPC-7351B nominal land pattern for the case code"},{"source":"manufacturerParametric","sourceName":"Panasonic Industry model listing","sourceUrl":"https://industrial.panasonic.com/ww/products/pt/current-sensing-chip-resistors/models/ERJB2AF153V","retrievedDate":"2026-10-09","fields":["electrical.resistance","electrical.tolerance","electrical.powerRating","electrical.temperatureCoefficient","part.case"],"verification":"valuesReadFromSource","verificationDate":"2026-10-18"}]}}}})J";
const char* kERJS06F1472V = R"J({"resistor":{"manufacturerInfo":{"name":"Panasonic","reference":"ERJS06F1472V","status":"production","datasheetUrl":"https://industrial.panasonic.com/cdbs/www-data/pdf/RDP0000/AOA0000C334.pdf","family":"Anti-Sulfurated Thick Film Chip Resistors","datasheetInfo":{"part":{"partNumber":"ERJS06F1472V","technology":"thickFilm","series":"Anti-Sulfurated Thick Film Chip Resistors","case":"0805"},"electrical":{"resistance":{"nominal":14700.0},"tolerance":0.01,"powerRating":0.125,"temperatureCoefficient":100.0},"mechanical":{"length":{"nominal":0.002},"width":{"nominal":0.00125},"landPattern":{"pattern":"singleRow","originDatum":"padCentroid","pads":[{"id":"1","x":-0.00095,"y":0.0,"shape":"rectangle","width":0.001,"height":0.00145},{"id":"2","x":0.00095,"y":0.0,"shape":"rectangle","width":0.001,"height":0.00145}]}},"provenance":[{"source":"scrape","sourceName":"Panasonic Industrial parametric search","sourceUrl":"https://industrial.panasonic.com/cdbs/www-data/pdf/RDP0000/AOA0000C334.pdf","retrievedDate":"2026-08-01","verification":"seriesConfirmed","verificationDate":"2026-10-10"},{"source":"derived","sourceName":"IPC-7351B","retrievedDate":"2026-08-02","fields":["mechanical.landPattern"],"derivation":"IPC-7351B nominal land pattern for the case code"},{"source":"manufacturerParametric","sourceName":"Panasonic Industry model listing","sourceUrl":"https://industrial.panasonic.com/ww/products/pt/anti-sulfurated-chip-resistors/models/ERJS06F1472V","retrievedDate":"2026-10-09","fields":["electrical.resistance","electrical.tolerance","electrical.powerRating","electrical.temperatureCoefficient","part.case"],"verification":"valuesReadFromSource","verificationDate":"2026-10-18"}]}}}})J";
}  // namespace

TEST_CASE("qarlos 2026-11-09 retest: a different resistor value ranks after every exact-value part",
          "[qarlos][crossref][rank]") {
    kelvin::crossref::Options opt;
    opt.max_results = 10;
    // The near value is listed first so the order is the ranker's, not the input's.
    auto r = kelvin::crossref::cross_reference(
        "resistor", res_record_spec(kRNC55K1472FSB14),
        json::array({res_record_spec(kERJB2AF153V), res_record_spec(kERJS06F1472V)}), opt);
    REQUIRE(r["candidates"].size() == 2);
    CHECK(r["candidates"][0]["mpn"] == "ERJS06F1472V");
    CHECK(r["candidates"][1]["mpn"] == "ERJB2AF153V");

    const json exact = res_find(r, "ERJS06F1472V");
    const json near = res_find(r, "ERJB2AF153V");
    REQUIRE(!exact.is_null());
    REQUIRE(!near.is_null());
    CHECK(verdict_of(exact, "value") == "pass");
    CHECK_FALSE(has_note(exact, "nominal resistance differs"));

    CHECK(near["status"] != "no_substitute");  // still offered, as an alternative
    CHECK(verdict_of(near, "value") == "warn");
    CHECK(near["grade"] == "major_review");
    CHECK(near["direction"] != "upgrade");
    CHECK(near["direction"] != "equivalent");
    CHECK(has_note(near, "nominal resistance differs: 14.7 kΩ -> 15 kΩ (+2.04 %) — a different "
                         "value, an alternative only"));
}


// ── Owner's primary/secondary rule (2026-11-09) ─────────────────────────────
// A benchmark showed drop-ins falling from 28 % to 12 %, mostly because a substitute that does
// not state a SECONDARY axis was capped at minor_review. Owner's decision: a one-sided UNVERIFIED
// on a secondary axis keeps its verdict and note but no longer caps the grade; primary axes
// (value, voltage/current/power ratings, pinout/identity, footprint/land/mount, safety class,
// qualification) keep their caps. The three records below are REAL TAS records
// (resistors.ndjson, verbatim).
namespace {
// YAGEO 10 kohm 1 % 0.4 W thin-film MELF/axial: operating range -55..155 degC stated.
const char* kMF0204FTE52_10K = R"J({"resistor":{"manufacturerInfo":{"name":"YAGEO","reference":"MF0204FTE52-10K","status":"production","datasheetUrl":"https://yageogroup.com/content/datasheet/asset/file/YAGEO-MF0_DATASHEET","family":"MF0","datasheetInfo":{"part":{"partNumber":"MF0204FTE52-10K","technology":"thinFilm"},"electrical":{"resistance":{"nominal":10000.0},"tolerance":0.01,"powerRating":0.4},"thermal":{"operatingTemperature":{"minimum":-55.0,"maximum":155.0}},"provenance":[{"source":"scrape","sourceName":"YAGEO Group product catalogue","sourceUrl":"https://yageogroup.com/content/datasheet/asset/file/YAGEO-MF0_DATASHEET","retrievedDate":"2026-08-01","verification":"seriesConfirmed","verificationDate":"2026-10-10"},{"source":"manufacturerParametric","sourceName":"YAGEO Group parametric catalogue","sourceUrl":"https://yageogroup.com/search/unique-parts/MF0204FTE52-10K","retrievedDate":"2026-10-18","fields":["electrical.resistance","electrical.tolerance","electrical.powerRating","thermal.operatingTemperature"],"verification":"valuesReadFromSource","verificationDate":"2026-10-18"},{"source":"manufacturerDatasheet","sourceName":"YAGEO MF0 series datasheet, V.4, Jan. 13, 2026","sourceUrl":"https://yageogroup.com/content/datasheet/asset/file/YAGEO-MF0_DATASHEET","retrievedDate":"2026-10-23","fields":["factors.powerDerating"],"verification":"seriesConfirmed","verificationDate":"2026-10-23"}],"factors":{"powerDerating":{"temperature":[-55,70,155],"amplitude":[1,1,0]}}}}}})J";
// YAGEO 10 kohm 1 % 0.4 W thin-film, the same derating curve: no operating range on record.
const char* kMMF204FRE10K = R"J({"resistor":{"manufacturerInfo":{"name":"YAGEO","reference":"MMF204FRE10K","status":"production","datasheetUrl":"https://yageogroup.com/content/datasheet/asset/file/YAGEO-MMF_DATASHEET","family":"MMF","datasheetInfo":{"part":{"partNumber":"MMF204FRE10K","technology":"thinFilm"},"electrical":{"resistance":{"nominal":10000.0},"tolerance":0.01,"powerRating":0.4},"provenance":[{"source":"scrape","sourceName":"YAGEO Group product catalogue","sourceUrl":"https://yageogroup.com/content/datasheet/asset/file/YAGEO-MMF_DATASHEET","retrievedDate":"2026-08-01","verification":"seriesConfirmed","verificationDate":"2026-10-10"},{"source":"manufacturerParametric","sourceName":"YAGEO Group parametric catalogue","sourceUrl":"https://yageogroup.com/search/unique-parts/MMF204FRE10K","retrievedDate":"2026-10-18","fields":["electrical.resistance","electrical.tolerance","electrical.powerRating"],"verification":"valuesReadFromSource","verificationDate":"2026-10-18"},{"source":"manufacturerDatasheet","sourceName":"YAGEO MMF series datasheet, V.5, Nov. 13, 2024","sourceUrl":"https://yageogroup.com/content/datasheet/asset/file/YAGEO-MMF_DATASHEET","retrievedDate":"2026-11-04","fields":["factors.powerDerating"],"verification":"seriesConfirmed","verificationMethod":"Maximum dissipation in percent of rated power versus ambient temperature, series datasheet figure: 100 % from -55 C to the 70 C rated-power temperature, falling linearly to 0 % at 155 C.","verificationDate":"2026-11-04"}],"factors":{"powerDerating":{"temperature":[-55,70,155],"amplitude":[1,1,0]}}}}}})J";
// Panasonic 30 ohm 5 % 0.125 W 0805: no rating temperature or derating on record, against
// CRCW080530R0JNTA's 0.125 W at 70 degC.
const char* kERJS06J300V = R"J({"resistor":{"manufacturerInfo":{"name":"Panasonic","reference":"ERJS06J300V","status":"production","datasheetUrl":"https://industrial.panasonic.com/cdbs/www-data/pdf/RDP0000/AOA0000C334.pdf","family":"Anti-Sulfurated Thick Film Chip Resistors","datasheetInfo":{"part":{"partNumber":"ERJS06J300V","technology":"thickFilm","series":"Anti-Sulfurated Thick Film Chip Resistors","case":"0805"},"electrical":{"resistance":{"nominal":30.0},"tolerance":0.05,"powerRating":0.125,"temperatureCoefficient":200.0},"mechanical":{"length":{"nominal":0.002},"width":{"nominal":0.00125},"landPattern":{"pattern":"singleRow","originDatum":"padCentroid","pads":[{"id":"1","x":-0.00095,"y":0.0,"shape":"rectangle","width":0.001,"height":0.00145},{"id":"2","x":0.00095,"y":0.0,"shape":"rectangle","width":0.001,"height":0.00145}]}},"provenance":[{"source":"scrape","sourceName":"Panasonic Industrial parametric search","sourceUrl":"https://industrial.panasonic.com/cdbs/www-data/pdf/RDP0000/AOA0000C334.pdf","retrievedDate":"2026-08-01","verification":"seriesConfirmed","verificationDate":"2026-10-10"},{"source":"derived","sourceName":"IPC-7351B","retrievedDate":"2026-08-02","fields":["mechanical.landPattern"],"derivation":"IPC-7351B nominal land pattern for the case code"},{"source":"manufacturerParametric","sourceName":"Panasonic Industry model listing","sourceUrl":"https://industrial.panasonic.com/ww/products/pt/anti-sulfurated-chip-resistors/models/ERJS06J300V","retrievedDate":"2026-10-09","fields":["electrical.resistance","electrical.tolerance","electrical.powerRating","electrical.temperatureCoefficient","part.case"],"verification":"valuesReadFromSource","verificationDate":"2026-10-18"}]}}}})J";
}  // namespace

TEST_CASE("owner 2026-11-09: a substitute missing only a secondary axis can be a drop_in",
          "[qarlos][crossref][grade]") {
    auto r = kelvin::crossref::cross_reference("resistor", res_record_spec(kMF0204FTE52_10K),
                                               json::array({res_record_spec(kMMF204FRE10K)}),
                                               res_opt());
    const json c = res_find(r, "MMF204FRE10K");
    REQUIRE(!c.is_null());
    // The secondary axis is still reported as unknown, with its notes ...
    CHECK(verdict_of(c, "temp_min_C") == "unverified");
    CHECK(verdict_of(c, "temp_max_C") == "pass");
    CHECK(has_note(c, "states no minimum operating temperature"));
    CHECK(has_note(c, "states no maximum operating temperature"));
    // ... the primary ratings are established (power along both derating curves) ...
    CHECK(verdict_of(c, "power_rating") == "pass");
    // ... and the unknown no longer caps the grade or demotes the row.
    CHECK(c["grade"] == "drop_in");
    CHECK(c["status"] == "recommended");
}

TEST_CASE("owner 2026-11-09: a substitute missing a primary axis is still capped",
          "[qarlos][crossref][grade]") {
    // Power at the original's rating temperature (a power rating) not on the substitute's
    // record: capped at minor_review, with its note.
    auto r = kelvin::crossref::cross_reference("resistor", res_record_spec(kCRCW080530R0JNTA),
                                               json::array({res_record_spec(kERJS06J300V)}),
                                               res_opt());
    const json c = res_find(r, "ERJS06J300V");
    REQUIRE(!c.is_null());
    CHECK(verdict_of(c, "power_rating") == "unverified");
    CHECK(has_note(c, "power rating not comparable at the original's rating temperature"));
    CHECK(c["grade"] == "minor_review");
    CHECK(c["status"] == "partial");

    // Connector contact pitch (the land pattern) stated by the original only.
    json orig = {{"mpn", "O"}, {"family", "boardToBoard"}, {"positions", 10.0},
                 {"pitch_mm", 2.54}, {"rated_current_A", 3.0}};
    json cand = {{"mpn", "NO_PITCH"}, {"lifecycle_status", "production"}, {"family", "boardToBoard"}, {"positions", 10.0},
                 {"rated_current_A", 3.0}};
    auto rc = kelvin::crossref::cross_reference("connector", orig, json::array({cand}));
    const json& cc = rc["candidates"][0];
    CHECK(verdict_of(cc, "pitch_mm") == "unverified");
    CHECK(has_note(cc, "contact pitch not established"));
    CHECK(cc["grade"] == "minor_review");
}

// ── Qarlos r8-r10, group B (ranking / notes) ─────────────────────────────────────────────
// Specs below carry the real catalogue values of each reported pair (frozen TAS 2d91b9c).

TEST_CASE("qarlos r9 23088792: two 5 % TVS grades that print the same are not 'looser'",
          "[qarlos][crossref][diode]") {
    // P6KE43CA-B (Littelfuse) and P6KE47CA-E3/54 (Vishay): both 5 % grades, derived from 0.1 V
    // window figures as 4.99419 % and 4.99469 %.
    auto tvs = [](const char* mpn, double lo, double hi, double vrrm, double vc, double ic,
                  double ipp) {
        return json{{"mpn", mpn}, {"technology", "tvs"}, {"vrrm", vrrm},
                    {"vz_min_V", lo}, {"vz_max_V", hi},
                    {"vz_tolerance_pct", 100.0 * (hi - lo) / (hi + lo)},
                    {"clamping_voltage", vc}, {"clamping_current", ic},
                    {"clamping_waveform", "10/1000"}, {"peak_pulse_power", 600.0},
                    {"peak_pulse_power_waveform", "10/1000"}, {"peak_pulse_current", ipp},
                    {"peak_pulse_current_waveform", "10/1000"}, {"tj_max", 175.0},
                    {"case_code", "DO-15"}, {"is_production", true}};
    };
    const json orig = tvs("P6KE43CA-B", 40.9, 45.2, 36.8, 59.3, 10.3, 10.3);
    const json same_grade = with_status(tvs("P6KE47CA-E3/54", 44.7, 49.4, 40.2, 64.8, 9.3, 9.3), "production");
    // A genuine 10 % grade of the same class still reads looser.
    const json wider = with_status(tvs("P6KE43C", 38.7, 47.3, 34.8, 61.9, 9.7, 9.7), "production");
    auto r = kelvin::crossref::cross_reference("diode", orig, json::array({same_grade, wider}));
    json same, loose;
    for (const auto& c : r["candidates"]) {
        if (c["mpn"] == "P6KE47CA-E3/54") same = c;
        if (c["mpn"] == "P6KE43C") loose = c;
    }
    REQUIRE(!same.is_null());
    REQUIRE(!loose.is_null());
    CHECK(verdict_of(same, "vz_tolerance_pct") == "pass");
    CHECK_FALSE(has_note(same, "looser breakdown grade"));
    CHECK(verdict_of(loose, "vz_tolerance_pct") != "pass");
    CHECK(has_note(loose, "looser breakdown grade"));
}

TEST_CASE("qarlos bench 20470567: an SRF a fraction lower is stated as a percentage",
          "[qarlos][crossref][magnetic]") {
    // IHLP8787MZER101M5A (SRF 2.01 MHz) -> SRP2313AA-101M (2 MHz).
    const json orig = {{"mpn", "IHLP8787MZER101M5A"}, {"value_si", 1e-4}, {"dcr", 0.0394},
                       {"rated_current", 9.1}, {"srf", 2.01e6}};
    json near = {{"mpn", "SRP2313AA-101M"}, {"lifecycle_status", "production"}, {"value_si", 1e-4}, {"dcr", 0.004},
                 {"rated_current", 11.0}, {"srf", 2.0e6}};
    json far = near;
    far["mpn"] = "FAR";
    far["lifecycle_status"] = "production";
    far["srf"] = 2.01e6 / 4.5;
    // Owner, 2026-11-12: down to 0.95x of the original's SRF passes, so the real 0.5 % pair
    // above no longer warns. The percentage wording is exercised by a candidate inside the
    // warn band (0.9x, owner-approved addition to this test).
    json mid = near;
    mid["mpn"] = "MID";
    mid["lifecycle_status"] = "production";
    mid["srf"] = 1.809e6;
    auto r = kelvin::crossref::cross_reference("magnetic", orig, json::array({near, far, mid}));
    json n, f, m;
    for (const auto& c : r["candidates"]) {
        if (c["mpn"] == "SRP2313AA-101M") n = c;
        if (c["mpn"] == "FAR") f = c;
        if (c["mpn"] == "MID") m = c;
    }
    REQUIRE(!n.is_null());
    REQUIRE(!f.is_null());
    REQUIRE(!m.is_null());
    CHECK(verdict_of(n, "srf") == "pass");
    CHECK_FALSE(has_note(n, "self-resonant frequency"));
    CHECK(verdict_of(m, "srf") == "warn");
    CHECK(has_note(m, "self-resonant frequency 1.809 MHz vs the original's 2.01 MHz (-10 %)"));
    CHECK_FALSE(has_note(m, "1x lower"));
    CHECK(has_note(f, "(4.5x lower)"));
}

TEST_CASE("qarlos r10 23717166: the Rds(on) basis note keeps a 4.5 V drive",
          "[qarlos][crossref][mosfet]") {
    // CSD17304Q3 (8.8 mOhm at 4.5 V) -> BSC059N04LS6 (at 10 V).
    const json orig = {{"mpn", "CSD17304Q3"}, {"vds", 30.0}, {"id", 16.0}, {"rds_on", 0.0088},
                       {"rds_on_vgs", 4.5}, {"channel", "nChannel"}};
    const json cand = {{"mpn", "BSC059N04LS6"}, {"lifecycle_status", "production"}, {"vds", 40.0}, {"id", 50.0}, {"rds_on", 0.0059},
                       {"rds_on_vgs", 10.0}, {"channel", "nChannel"}};
    auto r = kelvin::crossref::cross_reference("mosfet", orig, json::array({cand}));
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "rds_on_basis") == "warn");
    CHECK(has_note(c, "Rds(on) is specified at a higher Vgs (10 V vs 4.5 V)"));
}

TEST_CASE("qarlos r10 23507708: a crystal CL note states 8.5 pF, not a rounded 9 pF",
          "[qarlos][crossref][timing]") {
    // 7V-25.000MAAB-T (CL 8.5 pF) -> 830051068 (CL 9 pF).
    const json orig = {{"mpn", "7V-25.000MAAB-T"}, {"subtype", "oscillator"},
                       {"technology", "quartzCrystal"}, {"device_type", "oscillator"},
                       {"frequency", 25e6}, {"load_capacitance", 8.5e-12},
                       {"load_capacitance_pF", 8.5}, {"mode", "fundamental"}};
    json cand = orig;
    cand["mpn"] = "830051068";
    cand["load_capacitance"] = 9e-12;
    cand["load_capacitance_pF"] = 9.0;
    auto r = kelvin::crossref::cross_reference("timeBase", orig, json::array({cand}));
    const json& c = r["candidates"][0];
    CHECK(c["status"] == "no_substitute");
    CHECK(has_note(c, "specified for a different load capacitance (9 pF vs 8.5 pF)"));
}

TEST_CASE("qarlos r9 23088792: a chip bead's operating range is compared",
          "[qarlos][crossref][magnetic]") {
    // MFBA3V1608K-471-R (-55..150 degC) -> MMZ1608Y471BTA00 (-55..125 degC).
    const json orig = {{"mpn", "MFBA3V1608K-471-R"}, {"impedance_100mhz", 470.0},
                       {"impedance_peak", 470.0}, {"impedance_peak_freq", 1e8}, {"dcr", 0.4},
                       {"rated_current", 0.35}, {"temp_min_C", -55.0}, {"temp_max_C", 150.0}};
    json cooler = {{"mpn", "MMZ1608Y471BTA00"}, {"lifecycle_status", "production"}, {"impedance_100mhz", 470.0},
                   {"impedance_peak", 470.0}, {"impedance_peak_freq", 1e8}, {"dcr", 0.35},
                   {"rated_current", 0.5}, {"temp_min_C", -55.0}, {"temp_max_C", 125.0}};
    json silent = cooler;
    silent["mpn"] = "NO_RANGE";
    silent["lifecycle_status"] = "production";
    silent.erase("temp_min_C");
    silent.erase("temp_max_C");
    auto r = kelvin::crossref::cross_reference("chipBead", orig, json::array({cooler, silent}));
    json c, s;
    for (const auto& x : r["candidates"]) {
        if (x["mpn"] == "MMZ1608Y471BTA00") c = x;
        if (x["mpn"] == "NO_RANGE") s = x;
    }
    REQUIRE(!c.is_null());
    REQUIRE(!s.is_null());
    CHECK(verdict_of(c, "temp_max_C") == "fail");
    CHECK(has_note(c, "rated only to +125 degC vs the original's +150 degC"));
    CHECK(c["direction"] != "upgrade");
    CHECK(c["grade"] == "major_review");
    // Unstated on the substitute: UNVERIFIED and noted, no cap (secondary axis).
    CHECK(verdict_of(s, "temp_max_C") == "unverified");
    CHECK(has_note(s, "states no maximum operating temperature"));
}

// ── Qarlos r8-r10, group A: fields the originals lost on the way to the ranker ──────────────
// REAL TAS records (verbatim lines of the frozen bench resistors.ndjson / diodes.ndjson, TAS
// 2d91b9c) in tests/fixtures/qarlos_r8r10_*.ndjson.
namespace {
std::string r8r10_line(const char* file, const std::string& mpn) {
    std::ifstream in(std::string(KELVIN_TEST_DIR) + "/fixtures/qarlos_r8r10_" + file);
    std::string line;
    while (std::getline(in, line))
        if (line.find("\"reference\": \"" + mpn + "\"") != std::string::npos ||
            line.find("\"reference\":\"" + mpn + "\"") != std::string::npos)
            return line;
    throw std::runtime_error(std::string("fixture has no record ") + mpn);
}
json r8r10_res(const std::string& mpn) {
    return res_record_spec(r8r10_line("resistors.ndjson", mpn).c_str());
}
const json& r8r10_diode_row(const std::string& mpn) {
    static const json rows = [] {
        auto sh = kelvin::build_diode_shard(std::string(KELVIN_TEST_DIR) +
                                            "/fixtures/qarlos_r8r10_diodes.ndjson");
        return kelvin::browse::browse_rows(sh, json{{"limit", 100}, {"curves", true}})["rows"];
    }();
    for (const auto& r : rows)
        if (r.value("mpn", "") == mpn) return r;
    throw std::runtime_error("fixture has no diode " + mpn);
}
json r8r10_diode_rank(const std::string& orig, const std::vector<std::string>& cands) {
    json c = json::array();
    for (const auto& m : cands) c.push_back(diode_spec(r8r10_diode_row(m)));
    return kelvin::crossref::cross_reference("diode", diode_spec(r8r10_diode_row(orig)), c);
}
}  // namespace

// A2 (r10 seed 23612437) / A3 (r8 seed 22565147): RAS electrical.maxVoltage never reached the
// resistor row, so an 800 V KOA HV73V high-voltage chip took substitutes with no voltage verdict.
TEST_CASE("qarlos r8r10 A2/A3: a resistor's maximum working voltage is carried and compared",
          "[qarlos][crossref][views]") {
    CHECK(r8r10_res("HV73V2BTTD3483F")["max_voltage_V"] == 800.0);
    CHECK(r8r10_res("CMF604M7000JLEA")["max_voltage_V"] == 500.0);
    CHECK(r8r10_res("ERJUP8F3483V")["max_voltage_V"].is_null());

    auto r = kelvin::crossref::cross_reference(
        "resistor", r8r10_res("HV73V2BTTD3483F"),
        json::array({r8r10_res("RK73H2BTTD3483F"), r8r10_res("ERJUP8F3483V")}), res_opt());
    // 200 V against 800 V: a FAIL, counted against the part, with both voltages named.
    const json lower = res_find(r, "RK73H2BTTD3483F");
    REQUIRE(!lower.is_null());
    CHECK(verdict_of(lower, "max_voltage_V") == "fail");
    CHECK(has_note(lower, "lower maximum working voltage: the substitute is rated 200 V against "
                          "the original's 800 V"));
    CHECK(lower["grade"] != "drop_in");
    CHECK(lower["direction"] != "upgrade");
    // Not stated by the substitute: UNVERIFIED and noted.
    const json unknown = res_find(r, "ERJUP8F3483V");
    REQUIRE(!unknown.is_null());
    CHECK(verdict_of(unknown, "max_voltage_V") == "unverified");
    CHECK(has_note(unknown, "the original's maximum working voltage is 800 V; the substitute's "
                            "record states none"));
}

// A4 (r8 seed 22774605): PMEG6020EPAF states 250 pF at 1 V, MBRS2560T3G 170 pF at 48 V; the
// junction capacitance was graded 'pass' on those two numbers. Cj falls with reverse bias, so
// they compare only on a common bias (the ESR/ripple frequency-basis rule).
TEST_CASE("qarlos r8r10 A4: junction capacitances on different reverse biases are not compared",
          "[qarlos][crossref][views]") {
    CHECK(r8r10_diode_row("PMEG6020EPAF")["junction_capacitance_vr"] == 1.0);
    CHECK(r8r10_diode_row("MBRS2560T3G")["junction_capacitance_vr"] == 48.0);
    CHECK(r8r10_diode_row("CD214A-B360R")["junction_capacitance_vr"].is_null());

    auto r = r8r10_diode_rank("PMEG6020EPAF", {"MBRS2560T3G", "PMEG6020ELRX", "CD214A-B360R"});
    auto find = [&](const std::string& m) {
        for (const auto& c : r["candidates"])
            if (c["mpn"] == m) return c;
        return json(nullptr);
    };
    const json other_bias = find("MBRS2560T3G");
    REQUIRE(!other_bias.is_null());
    CHECK(verdict_of(other_bias, "junction_capacitance") == "unverified");
    CHECK(verdict_of(other_bias, "junction_capacitance_basis") == "unverified");
    CHECK(has_note(other_bias, "junction capacitance quoted at different reverse voltages "
                               "(original 250 pF at 1 V, substitute 170 pF at 48 V)"));
    // Same 1 V basis: compared as stated (110 pF <= 250 pF).
    const json same_bias = find("PMEG6020ELRX");
    REQUIRE(!same_bias.is_null());
    CHECK(verdict_of(same_bias, "junction_capacitance") == "pass");
    // A Cj at no stated bias against an original that states one: not comparable either.
    const json no_bias = find("CD214A-B360R");
    REQUIRE(!no_bias.is_null());
    CHECK(verdict_of(no_bias, "junction_capacitance") == "unverified");
    CHECK(has_note(no_bias, "the original's junction capacitance is 250 pF at 1 V; the "
                            "substitute's record states 135 pF at no reverse voltage"));
}


// ── Connector family-variant identities from real records (owner 2026-11-12) ──────────────
// "Identity when stated": familyFpcFfc.actuatorType and familyCircular.shellSize / .coding /
// .couplingType are read from the structured CONAS fields only (never descriptions or MPNs)
// and judged like interface_standard: both stated and different -> reject; one side only ->
// UNVERIFIED with a note naming the field and the stated value (no cap: interface_standard's
// one-sided treatment); neither -> no verdict row, no note. Every record below is a verbatim
// line of tools/qarlos/bench/data-0d5241d/connectors.ndjson (TAS 0d5241d), run through the
// real extractor and the spec web/src/crossref.js builds from the shard row.
namespace variant_ids {
// connectors.ndjson line 403646: 512810894
const char* k512810894 = R"KREC({"connector": {"manufacturerInfo": {"name": "Molex", "reference": "512810894", "status": "obsolete", "description": "0.50mm Pitch Easy-On FFC/FPC Connector, Surface Mount, Right-Angle, Non-ZIF, Dual Contact Style, 1.20mm Mated Height, 8 Circuits, Gold (Au) Plating", "family": "Easy-On", "datasheetInfo": {"part": {"partNumber": "512810894", "description": "0.50mm Pitch Easy-On FFC/FPC Connector, Surface Mount, Right-Angle, Non-ZIF, Dual Contact Style, 1.20mm Mated Height, 8 Circuits, Gold (Au) Plating", "series": "Easy-On"}, "electrical": {"ratedCurrentPerContact": 0.5, "ratedVoltage": 50.0}, "mechanical": {"positions": 8, "pitch": 0.0005, "orientation": "rightAngle", "matingCycles": 20}, "familyDetails": {"family": "fpcFfc", "actuatorType": "nonZif"}, "environmental": {"operatingTemperature": {"minimum": -20.0, "maximum": 85.0}}, "provenance": [{"source": "manufacturerParametric", "sourceName": "Molex product catalogue", "sourceUrl": "https://www.molex.com/en-us/products/part-detail/512810894", "retrievedDate": "2026-10-17", "fields": ["part.description", "part.series", "electrical.ratedCurrentPerContact", "electrical.ratedVoltage", "mechanical.positions", "mechanical.pitch", "mechanical.orientation", "mechanical.matingCycles", "familyDetails.family", "familyDetails.actuatorType", "environmental.operatingTemperature"], "verification": "valuesReadFromSource", "verificationDate": "2026-10-17"}]}}}})KREC";
// connectors.ndjson line 403516: 545500833
const char* k545500833 = R"KREC({"connector": {"manufacturerInfo": {"name": "Molex", "reference": "545500833", "status": "obsolete", "description": "0.50mm Pitch Easy-On FFC/FPC Connector, 1.20mm Height, Right-Angle, Surface Mount, ZIF, Top Contact Style, 8 Circuits", "family": "Easy-On", "datasheetInfo": {"part": {"partNumber": "545500833", "description": "0.50mm Pitch Easy-On FFC/FPC Connector, 1.20mm Height, Right-Angle, Surface Mount, ZIF, Top Contact Style, 8 Circuits", "series": "Easy-On"}, "electrical": {"ratedCurrentPerContact": 0.5, "ratedVoltage": 50.0}, "mechanical": {"positions": 8, "pitch": 0.0005, "orientation": "rightAngle", "matingCycles": 20}, "familyDetails": {"family": "fpcFfc", "actuatorType": "slide"}, "environmental": {"operatingTemperature": {"minimum": -40.0, "maximum": 85.0}}, "provenance": [{"source": "manufacturerParametric", "sourceName": "Molex product catalogue", "sourceUrl": "https://www.molex.com/en-us/products/part-detail/545500833", "retrievedDate": "2026-10-17", "fields": ["part.description", "part.series", "electrical.ratedCurrentPerContact", "electrical.ratedVoltage", "mechanical.positions", "mechanical.pitch", "mechanical.orientation", "mechanical.matingCycles", "familyDetails.family", "familyDetails.actuatorType", "environmental.operatingTemperature"], "verification": "valuesReadFromSource", "verificationDate": "2026-10-17"}]}}}})KREC";
// connectors.ndjson line 412054: 512960833
const char* k512960833 = R"KREC({"connector": {"manufacturerInfo": {"name": "Molex", "reference": "512960833", "status": "obsolete", "description": "0.50mm Pitch Easy-On FFC/FPC Connector, 1.30mm Height, Right-Angle, Surface Mount, ZIF, Bottom Contact Style, 8 Circuits", "family": "Easy-On", "datasheetInfo": {"part": {"partNumber": "512960833", "description": "0.50mm Pitch Easy-On FFC/FPC Connector, 1.30mm Height, Right-Angle, Surface Mount, ZIF, Bottom Contact Style, 8 Circuits", "series": "Easy-On"}, "electrical": {"ratedCurrentPerContact": 0.5, "ratedVoltage": 50.0}, "mechanical": {"positions": 8, "pitch": 0.0005, "orientation": "rightAngle", "matingCycles": 20}, "familyDetails": {"family": "fpcFfc"}, "environmental": {"operatingTemperature": {"minimum": -40.0, "maximum": 85.0}}, "provenance": [{"source": "manufacturerParametric", "sourceName": "Molex product catalogue", "sourceUrl": "https://www.molex.com/en-us/products/part-detail/512960833", "retrievedDate": "2026-10-17", "fields": ["part.description", "part.series", "electrical.ratedCurrentPerContact", "electrical.ratedVoltage", "mechanical.positions", "mechanical.pitch", "mechanical.orientation", "mechanical.matingCycles", "familyDetails.family", "environmental.operatingTemperature"], "verification": "valuesReadFromSource", "verificationDate": "2026-10-17"}]}}}})KREC";
// connectors.ndjson line 96908: CAT-M5833-M2934
const char* kCAT_M5833_M2934 = R"KREC({"connector":{"manufacturerInfo":{"name":"TE Connectivity","reference":"CAT-M5833-M2934","status":"production","datasheetInfo":{"part":{"partNumber":"CAT-M5833-M2934","series":null},"electrical":{"ratedCurrentPerContact":1.0},"mechanical":{"positions":4,"pitch":0.00127},"familyDetails":{"family":"fpcFfc"},"environmental":{"operatingTemperature":{"minimum":-40.0,"maximum":105.0}},"provenance":[{"source":"manufacturerParametric","sourceName":"TE Connectivity product catalogue","verification":"valuesReadFromSource","verificationDate":"2026-09-07","retrievedDate":"2026-06-24"}]}}}})KREC";
// connectors.ndjson line 108113: CAT-M5833-C8684
const char* kCAT_M5833_C8684 = R"KREC({"connector":{"manufacturerInfo":{"name":"TE Connectivity","reference":"CAT-M5833-C8684","status":"production","datasheetInfo":{"part":{"partNumber":"CAT-M5833-C8684","series":null},"electrical":{"ratedCurrentPerContact":1.5},"mechanical":{"positions":4,"pitch":0.00127},"familyDetails":{"family":"fpcFfc"},"environmental":{"operatingTemperature":{"minimum":-40.0,"maximum":105.0}},"provenance":[{"source":"manufacturerParametric","sourceName":"TE Connectivity product catalogue","verification":"valuesReadFromSource","verificationDate":"2026-09-07","retrievedDate":"2026-06-24"}]}}}})KREC";
// connectors.ndjson line 380265: 1924950000
const char* k1924950000 = R"KREC({"connector": {"manufacturerInfo": {"name": "Weidmüller", "reference": "1924950000", "status": "production", "orderCode": "1924950000", "datasheetUrl": "https://eshop.weidmueller.com/en/p/1924950000", "datasheetInfo": {"part": {"partNumber": "1924950000", "description": "Field attachable connector, M12"}, "electrical": {"ratedCurrentPerContact": 1.5, "ratedVoltage": 30.0}, "mechanical": {"positions": 12, "weight": 0.019, "matingCycles": 100}, "environmental": {"ipRating": "IP67", "rohsCompliant": true}, "familyDetails": {"family": "circular", "shellSize": "M12"}, "provenance": [{"source": "manufacturerParametric", "sourceName": "Weidmüller product catalogue", "sourceUrl": "https://eshop.weidmueller.com/en/p/1924950000", "retrievedDate": "2026-07-31", "verification": "partNamed", "verificationDate": "2026-10-10"}, {"source": "manufacturerParametric", "sourceName": "Weidmüller product catalogue", "sourceUrl": "https://eshop.weidmueller.com/en/p/1924950000", "retrievedDate": "2026-09-24", "fields": ["manufacturerInfo.reference"], "verification": "partNamed", "verificationDate": "2026-10-10"}, {"source": "manufacturerParametric", "sourceName": "Weidmüller eShop product catalogue listing", "sourceUrl": "https://eshop.weidmueller.com/en/p/1924950000", "retrievedDate": "2026-10-22", "fields": ["part.partNumber", "part.description"], "verification": "partNamed", "verificationDate": "2026-10-22"}]}, "family": "Circular Connectors"}}})KREC";
// connectors.ndjson line 380338: 1224150000
const char* k1224150000 = R"KREC({"connector": {"manufacturerInfo": {"name": "Weidmüller", "reference": "1224150000", "status": "production", "orderCode": "1224150000", "datasheetUrl": "https://eshop.weidmueller.com/en/p/1224150000", "datasheetInfo": {"part": {"partNumber": "1224150000", "description": "Sensor/Actuator plug-in connector"}, "electrical": {"ratedCurrentPerContact": 8.0, "ratedVoltage": 200.0}, "mechanical": {"positions": 12, "weight": 0.01, "matingCycles": 1000}, "environmental": {"rohsCompliant": true}, "familyDetails": {"family": "circular", "shellSize": "M23"}, "provenance": [{"source": "manufacturerParametric", "sourceName": "Weidmüller product catalogue", "sourceUrl": "https://eshop.weidmueller.com/en/p/1224150000", "retrievedDate": "2026-07-31", "verification": "partNamed", "verificationDate": "2026-10-10"}, {"source": "manufacturerParametric", "sourceName": "Weidmüller product catalogue", "sourceUrl": "https://eshop.weidmueller.com/en/p/1224150000", "retrievedDate": "2026-09-24", "fields": ["manufacturerInfo.reference"], "verification": "partNamed", "verificationDate": "2026-10-10"}]}, "family": "Circular Connectors"}}})KREC";
// connectors.ndjson line 380333: 1224000000
const char* k1224000000 = R"KREC({"connector": {"manufacturerInfo": {"name": "Weidmüller", "reference": "1224000000", "status": "production", "orderCode": "1224000000", "datasheetUrl": "https://eshop.weidmueller.com/en/p/1224000000", "datasheetInfo": {"part": {"partNumber": "1224000000", "description": "Sensor/Actuator plug-in connector"}, "electrical": {"ratedCurrentPerContact": 20.0, "ratedVoltage": 300.0}, "mechanical": {"positions": 6, "weight": 0.00704, "matingCycles": 1000}, "environmental": {"rohsCompliant": true}, "familyDetails": {"family": "circular", "shellSize": "M23"}, "provenance": [{"source": "manufacturerParametric", "sourceName": "Weidmüller product catalogue", "sourceUrl": "https://eshop.weidmueller.com/en/p/1224000000", "retrievedDate": "2026-07-31", "verification": "partNamed", "verificationDate": "2026-10-10"}, {"source": "manufacturerParametric", "sourceName": "Weidmüller product catalogue", "sourceUrl": "https://eshop.weidmueller.com/en/p/1224000000", "retrievedDate": "2026-09-24", "fields": ["manufacturerInfo.reference"], "verification": "partNamed", "verificationDate": "2026-10-10"}]}, "family": "Circular Connectors"}}})KREC";
// connectors.ndjson line 136453: DIV40E1706PA-023
const char* kDIV40E1706PA_023 = R"KREC({"connector":{"manufacturerInfo":{"name":"TE Connectivity","reference":"DIV40E1706PA-023","status":"production","datasheetInfo":{"part":{"partNumber":"DIV40E1706PA-023","description":"Wire-to-Panel, Circular Connector Receptacle, 6 Position, Shell Size D (15), .06 mm [.1 in] Centerline, Sealable, Wire & Cable, Power & Signal","series":null},"electrical":{"ratedCurrentPerContact":23.0},"mechanical":{"positions":6},"familyDetails":{"family":"circular"},"environmental":{"operatingTemperature":{"minimum":-65.0,"maximum":200.0}},"provenance":[{"source":"manufacturerParametric","sourceName":"TE Connectivity product catalogue","verification":"valuesReadFromSource","verificationDate":"2026-09-07","retrievedDate":"2026-06-24"}]},"description":"Wire-to-Panel, Circular Connector Receptacle, 6 Position, Shell Size D (15), .06 mm [.1 in] Centerline, Sealable, Wire & Cable, Power & Signal"}}})KREC";
// connectors.ndjson line 223386: CDM520-04A-01FRA-3M-67
const char* kCDM520_04A = R"KREC({"connector": {"manufacturerInfo": {"name": "CUI Devices", "reference": "CDM520-04A-01FRA-3M-67", "status": "production", "datasheetInfo": {"part": {"partNumber": "CDM520-04A-01FRA-3M-67", "description": "Round"}, "electrical": {"ratedCurrentPerContact": 1.0, "ratedVoltage": 60.0}, "mechanical": {"positions": 4, "mountingStyle": "cable"}, "provenance": [{"source": "manufacturerParametric", "verification": "inferredNotVerified", "verificationDate": "2026-09-06", "sourceName": "Same Sky product catalogue", "sourceUrl": "https://www.sameskydevices.com/catalog/interconnect", "retrievedDate": "2026-07-31"}, {"source": "manufacturerParametric", "sourceName": "Same Sky interconnect catalogue", "sourceUrl": "https://www.sameskydevices.com/product/interconnect/cable-assemblies/circular-cable-assemblies/cdm520-04a-01fra-3m-67", "retrievedDate": "2026-10-18", "fields": ["part.partNumber", "electrical.ratedCurrentPerContact", "electrical.ratedVoltage"], "verification": "partNamed", "verificationDate": "2026-10-18"}], "environmental": {"operatingTemperature": {"minimum": -25.0, "maximum": 80.0}}, "familyDetails": {"family": "circular", "coding": "A", "shielded": false}}, "description": "Round", "datasheetUrl": "https://www.sameskydevices.com/product/resource/cdm520.pdf"}}})KREC";
// connectors.ndjson line 223388: CDM519-04A-01FRA-2M-67
const char* kCDM519_04A = R"KREC({"connector": {"manufacturerInfo": {"name": "CUI Devices", "reference": "CDM519-04A-01FRA-2M-67", "status": "production", "datasheetInfo": {"part": {"partNumber": "CDM519-04A-01FRA-2M-67", "description": "Round", "series": "CDM519"}, "electrical": {"ratedCurrentPerContact": 1.0, "ratedVoltage": 60.0}, "mechanical": {"positions": 4, "mountingStyle": "cable"}, "provenance": [{"source": "manufacturerParametric", "verification": "inferredNotVerified", "verificationDate": "2026-09-06", "sourceName": "Same Sky product catalogue", "sourceUrl": "https://www.sameskydevices.com/catalog/interconnect", "retrievedDate": "2026-07-31"}, {"source": "manufacturerParametric", "sourceName": "Same Sky interconnect catalogue", "sourceUrl": "https://www.sameskydevices.com/product/interconnect/cable-assemblies/circular-cable-assemblies/cdm519-04a-01fra-2m-67", "retrievedDate": "2026-10-18", "fields": ["part.partNumber", "electrical.ratedCurrentPerContact", "electrical.ratedVoltage"], "verification": "partNamed", "verificationDate": "2026-10-18"}], "environmental": {"operatingTemperature": {"minimum": -25.0, "maximum": 80.0}}, "familyDetails": {"family": "circular", "coding": "A", "shielded": false}}, "description": "Round", "datasheetUrl": "https://www.sameskydevices.com/product/resource/cdm519.pdf"}}})KREC";
// connectors.ndjson line 223437: CDM818-05B-01FRA-2M-67
const char* kCDM818_05B = R"KREC({"connector": {"manufacturerInfo": {"name": "CUI Devices", "reference": "CDM818-05B-01FRA-2M-67", "status": "production", "datasheetInfo": {"part": {"partNumber": "CDM818-05B-01FRA-2M-67", "description": "Round", "series": "CDM818"}, "electrical": {"ratedCurrentPerContact": 3.0, "ratedVoltage": 30.0}, "mechanical": {"positions": 5, "mountingStyle": "cable"}, "provenance": [{"source": "manufacturerParametric", "verification": "inferredNotVerified", "verificationDate": "2026-09-06", "sourceName": "Same Sky product catalogue", "sourceUrl": "https://www.sameskydevices.com/catalog/interconnect", "retrievedDate": "2026-07-31"}, {"source": "manufacturerParametric", "sourceName": "Same Sky interconnect catalogue", "sourceUrl": "https://www.sameskydevices.com/product/interconnect/cable-assemblies/circular-cable-assemblies/cdm818-05b-01fra-2m-67", "retrievedDate": "2026-10-18", "fields": ["part.partNumber", "electrical.ratedCurrentPerContact", "electrical.ratedVoltage"], "verification": "partNamed", "verificationDate": "2026-10-18"}], "environmental": {"operatingTemperature": {"minimum": -25.0, "maximum": 80.0}}, "familyDetails": {"family": "circular", "coding": "B", "shielded": false}}, "description": "Round", "datasheetUrl": "https://www.sameskydevices.com/product/resource/cdm818.pdf"}}})KREC";
// connectors.ndjson line 223499: CDM1237-05A-01FRA-3M-67
const char* kCDM1237_05A = R"KREC({"connector": {"manufacturerInfo": {"name": "CUI Devices", "reference": "CDM1237-05A-01FRA-3M-67", "status": "production", "datasheetInfo": {"part": {"partNumber": "CDM1237-05A-01FRA-3M-67", "description": "Round", "series": "CDM1237"}, "electrical": {"ratedCurrentPerContact": 4.0, "ratedVoltage": 60.0}, "mechanical": {"positions": 5, "mountingStyle": "cable"}, "provenance": [{"source": "manufacturerParametric", "verification": "inferredNotVerified", "verificationDate": "2026-09-06", "sourceName": "Same Sky product catalogue", "sourceUrl": "https://www.sameskydevices.com/catalog/interconnect", "retrievedDate": "2026-07-31"}, {"source": "manufacturerParametric", "sourceName": "Same Sky interconnect catalogue", "sourceUrl": "https://www.sameskydevices.com/product/interconnect/cable-assemblies/circular-cable-assemblies/cdm1237-05a-01fra-3m-67", "retrievedDate": "2026-10-18", "fields": ["part.partNumber", "electrical.ratedCurrentPerContact", "electrical.ratedVoltage"], "verification": "partNamed", "verificationDate": "2026-10-18"}], "environmental": {"operatingTemperature": {"minimum": -25.0, "maximum": 80.0}}, "familyDetails": {"family": "circular", "coding": "A", "shielded": false}}, "description": "Round", "datasheetUrl": "https://www.sameskydevices.com/product/resource/cdm1237.pdf"}}})KREC";
// connectors.ndjson line 224473: CDM802-08A-FP-F010-67
const char* kCDM802_08A = R"KREC({"connector": {"manufacturerInfo": {"name": "CUI Devices", "reference": "CDM802-08A-FP-F010-67", "status": "production", "datasheetInfo": {"part": {"partNumber": "CDM802-08A-FP-F010-67", "description": "Jack, Female", "series": "CDM802", "matingPolarity": "female"}, "electrical": {"ratedCurrentPerContact": 3.0, "ratedVoltage": 60.0}, "mechanical": {"positions": 3, "mountingStyle": "panel"}, "provenance": [{"source": "manufacturerParametric", "verification": "inferredNotVerified", "verificationDate": "2026-09-06", "sourceName": "Same Sky product catalogue", "sourceUrl": "https://www.sameskydevices.com/catalog/interconnect", "retrievedDate": "2026-07-31"}, {"source": "manufacturerParametric", "sourceName": "Same Sky interconnect catalogue", "sourceUrl": "https://www.sameskydevices.com/product/interconnect/connectors/circular-connectors/cdm802-08a-fp-f010-67", "retrievedDate": "2026-10-18", "fields": ["part.partNumber", "electrical.ratedCurrentPerContact", "electrical.ratedVoltage", "mechanical.positions"], "verification": "partNamed", "verificationDate": "2026-10-18"}], "environmental": {"operatingTemperature": {"minimum": -25.0, "maximum": 80.0}}, "familyDetails": {"family": "circular", "coding": "A", "shielded": false}}, "description": "Jack, Female", "datasheetUrl": "https://www.sameskydevices.com/product/resource/cdm802.pdf"}}})KREC";
// connectors.ndjson line 106571: ZPF000000000005657
const char* kZPF5657 = R"KREC({"connector": {"manufacturerInfo": {"name": "TE Connectivity", "reference": "ZPF000000000005657", "status": "production", "datasheetInfo": {"part": {"partNumber": "ZPF000000000005657", "matingPolarity": "female", "description": "Circular Connector Plug, Shell Size 12, Sealable, Signal, Panel Mount, Bronze, Code N, 3 Signal Positions, 14 – 12 AWG, 1.91 – 3.18 mm² Wire", "series": "DEUTSCH"}, "electrical": {"ratedCurrentPerContact": 23.0}, "mechanical": {"positions": 3, "mountingStyle": "panel"}, "familyDetails": {"family": "circular"}, "environmental": {"operatingTemperature": {"minimum": -40.0, "maximum": 100.0}}, "provenance": [{"source": "manufacturerParametric", "sourceName": "TE Connectivity product catalogue", "sourceUrl": "https://www.te.com/en/product-ZPF000000000005657.html", "retrievedDate": "2026-09-07", "verification": "valuesReadFromSource", "verificationDate": "2026-09-07", "fields": ["mechanical.positions", "mechanical.mountingStyle"]}, {"source": "manufacturerParametric", "sourceName": "TE Connectivity product catalogue", "verification": "valuesReadFromSource", "verificationDate": "2026-09-07", "retrievedDate": "2026-06-24"}]}, "family": "DEUTSCH", "description": "Circular Connector Plug, Shell Size 12, Sealable, Signal, Panel Mount, Bronze, Code N, 3 Signal Positions, 14 – 12 AWG, 1.91 – 3.18 mm² Wire"}}})KREC";
// connectors.ndjson line 380347: 1224570000
const char* k1224570000 = R"KREC({"connector": {"manufacturerInfo": {"name": "Weidmüller", "reference": "1224570000", "status": "production", "orderCode": "1224570000", "datasheetUrl": "https://eshop.weidmueller.com/en/p/1224570000", "datasheetInfo": {"part": {"partNumber": "1224570000", "description": "Sensor/Actuator plug-in connector"}, "electrical": {"ratedCurrentPerContact": 8.0, "ratedVoltage": 200.0}, "mechanical": {"positions": 12, "weight": 0.01, "matingCycles": 1000}, "environmental": {"rohsCompliant": true}, "familyDetails": {"family": "circular", "shellSize": "M23"}, "provenance": [{"source": "manufacturerParametric", "sourceName": "Weidmüller product catalogue", "sourceUrl": "https://eshop.weidmueller.com/en/p/1224570000", "retrievedDate": "2026-07-31", "verification": "partNamed", "verificationDate": "2026-10-10"}, {"source": "manufacturerParametric", "sourceName": "Weidmüller product catalogue", "sourceUrl": "https://eshop.weidmueller.com/en/p/1224570000", "retrievedDate": "2026-09-24", "fields": ["manufacturerInfo.reference"], "verification": "partNamed", "verificationDate": "2026-10-10"}]}, "family": "Circular Connectors"}}})KREC";
// connectors.ndjson line 395327: D38999/24FA98AN
const char* kD38999_24FA98AN = R"KREC({"connector": {"manufacturerInfo": {"name": "Amphenol Aerospace", "reference": "D38999/24FA98AN", "family": "MIL-DTL-38999 Series III", "description": "MIL-DTL-38999 Series III jam nut receptacle, shell size 9, insert arrangement 9-98, 3 contacts, pin insert, supplied less contacts", "datasheetUrl": "https://www.amphenol-aerospace.com/resources/literature/view/38999-catalog", "datasheetInfo": {"part": {"partNumber": "D38999/24FA98AN", "series": "MIL-DTL-38999 Series III", "matingPolarity": "male", "description": "MIL-DTL-38999 Series III jam nut receptacle, shell size 9, insert arrangement 9-98, 3 contacts, pin insert, supplied less contacts"}, "electrical": {"ratedVoltage": 600.0, "dielectricWithstandingVoltage": 1800.0, "ratedCurrentPerContact": 7.5}, "mechanical": {"positions": 3, "mountingStyle": "panel"}, "familyDetails": {"family": "circular", "shellSize": "9", "coding": "N", "couplingType": "threaded"}, "provenance": [{"source": "manufacturerDatasheet", "sourceName": "Amphenol Aerospace MIL-DTL-38999 catalogue", "sourceUrl": "https://www.amphenol-aerospace.com/resources/literature/view/38999-catalog", "retrievedDate": "2026-10-10", "fields": ["part.matingPolarity", "mechanical.positions", "mechanical.mountingStyle", "familyDetails.shellSize", "familyDetails.coding"], "verification": "seriesConfirmed", "verificationDate": "2026-10-10", "verificationMethod": "Insert Availability chart and How to Order (Military) key decoded for this order code"}, {"source": "manufacturerDatasheet", "sourceName": "Amphenol Aerospace MIL-DTL-38999 catalogue", "sourceUrl": "https://www.amphenol-aerospace.com/resources/literature/view/38999-catalog", "retrievedDate": "2026-10-10", "fields": ["electrical.ratedVoltage", "electrical.dielectricWithstandingVoltage"], "verification": "seriesConfirmed", "verificationDate": "2026-10-10", "verificationMethod": "Service rating I: suggested operating voltage 600 VAC rms, test voltage 1800 VRMS at sea level"}, {"source": "manufacturerDatasheet", "sourceName": "Amphenol Aerospace MIL-DTL-38999 catalogue", "sourceUrl": "https://www.amphenol-aerospace.com/resources/literature/view/38999-catalog", "retrievedDate": "2026-10-10", "fields": ["electrical.ratedCurrentPerContact"], "verification": "seriesConfirmed", "verificationDate": "2026-10-10", "verificationMethod": "Contact rating test current for contact sizes 20"}, {"source": "manufacturerDatasheet", "sourceName": "Amphenol Aerospace MIL-DTL-38999 catalogue", "sourceUrl": "https://www.amphenol-aerospace.com/resources/literature/view/38999-catalog", "retrievedDate": "2026-10-10", "fields": ["familyDetails.couplingType"], "verification": "seriesConfirmed", "verificationDate": "2026-10-10", "verificationMethod": "Triple Start Threads"}]}}}})KREC";
// connectors.ndjson line 400553: SJT07RT-8-98P
const char* kSJT07RT_8_98P = R"KREC({"connector": {"manufacturerInfo": {"name": "Amphenol Aerospace", "reference": "SJT07RT-8-98P", "family": "Amphenol SJT", "description": "Amphenol SJT jam nut receptacle, shell size 8, insert arrangement 8-98, 3 contacts, pin insert", "datasheetUrl": "https://www.amphenol-aerospace.com/resources/literature/view/38999-catalog", "datasheetInfo": {"part": {"partNumber": "SJT07RT-8-98P", "series": "Amphenol SJT", "matingPolarity": "male", "description": "Amphenol SJT jam nut receptacle, shell size 8, insert arrangement 8-98, 3 contacts, pin insert"}, "electrical": {"ratedVoltage": 600.0, "dielectricWithstandingVoltage": 1800.0, "ratedCurrentPerContact": 7.5}, "mechanical": {"positions": 3, "mountingStyle": "panel"}, "familyDetails": {"family": "circular", "shellSize": "8", "coding": "N", "couplingType": "bayonet"}, "provenance": [{"source": "manufacturerDatasheet", "sourceName": "Amphenol Aerospace MIL-DTL-38999 catalogue", "sourceUrl": "https://www.amphenol-aerospace.com/resources/literature/view/38999-catalog", "retrievedDate": "2026-10-10", "fields": ["part.matingPolarity", "mechanical.positions", "mechanical.mountingStyle", "familyDetails.shellSize", "familyDetails.coding"], "verification": "seriesConfirmed", "verificationDate": "2026-10-10", "verificationMethod": "Insert Availability chart and How to Order (Military) key decoded for this order code"}, {"source": "manufacturerDatasheet", "sourceName": "Amphenol Aerospace MIL-DTL-38999 catalogue", "sourceUrl": "https://www.amphenol-aerospace.com/resources/literature/view/38999-catalog", "retrievedDate": "2026-10-10", "fields": ["electrical.ratedVoltage", "electrical.dielectricWithstandingVoltage"], "verification": "seriesConfirmed", "verificationDate": "2026-10-10", "verificationMethod": "Service rating I: suggested operating voltage 600 VAC rms, test voltage 1800 VRMS at sea level"}, {"source": "manufacturerDatasheet", "sourceName": "Amphenol Aerospace MIL-DTL-38999 catalogue", "sourceUrl": "https://www.amphenol-aerospace.com/resources/literature/view/38999-catalog", "retrievedDate": "2026-10-10", "fields": ["electrical.ratedCurrentPerContact"], "verification": "seriesConfirmed", "verificationDate": "2026-10-10", "verificationMethod": "Contact rating test current for contact sizes 20"}, {"source": "manufacturerDatasheet", "sourceName": "Amphenol Aerospace MIL-DTL-38999 catalogue", "sourceUrl": "https://www.amphenol-aerospace.com/resources/literature/view/38999-catalog", "retrievedDate": "2026-10-10", "fields": ["familyDetails.couplingType"], "verification": "seriesConfirmed", "verificationDate": "2026-10-10", "verificationMethod": "bayonet-lock coupling"}]}}}})KREC";
// connectors.ndjson line 400178: SJT06RT-12-22S
const char* kSJT06RT_12_22S = R"KREC({"connector": {"manufacturerInfo": {"name": "Amphenol Aerospace", "reference": "SJT06RT-12-22S", "family": "Amphenol SJT", "description": "Amphenol SJT straight plug, shell size 12, insert arrangement 12-22, 22 contacts, socket insert", "datasheetUrl": "https://www.amphenol-aerospace.com/resources/literature/view/38999-catalog", "datasheetInfo": {"part": {"partNumber": "SJT06RT-12-22S", "series": "Amphenol SJT", "matingPolarity": "female", "description": "Amphenol SJT straight plug, shell size 12, insert arrangement 12-22, 22 contacts, socket insert"}, "electrical": {"ratedVoltage": 400.0, "dielectricWithstandingVoltage": 1300.0, "ratedCurrentPerContact": 3.0}, "mechanical": {"positions": 22, "mountingStyle": "cable"}, "familyDetails": {"family": "circular", "shellSize": "12", "coding": "N", "couplingType": "bayonet"}, "provenance": [{"source": "manufacturerDatasheet", "sourceName": "Amphenol Aerospace MIL-DTL-38999 catalogue", "sourceUrl": "https://www.amphenol-aerospace.com/resources/literature/view/38999-catalog", "retrievedDate": "2026-10-10", "fields": ["part.matingPolarity", "mechanical.positions", "mechanical.mountingStyle", "familyDetails.shellSize", "familyDetails.coding"], "verification": "seriesConfirmed", "verificationDate": "2026-10-10", "verificationMethod": "Insert Availability chart and How to Order (Military) key decoded for this order code"}, {"source": "manufacturerDatasheet", "sourceName": "Amphenol Aerospace MIL-DTL-38999 catalogue", "sourceUrl": "https://www.amphenol-aerospace.com/resources/literature/view/38999-catalog", "retrievedDate": "2026-10-10", "fields": ["electrical.ratedVoltage", "electrical.dielectricWithstandingVoltage"], "verification": "seriesConfirmed", "verificationDate": "2026-10-10", "verificationMethod": "Service rating M: suggested operating voltage 400 VAC rms, test voltage 1300 VRMS at sea level"}, {"source": "manufacturerDatasheet", "sourceName": "Amphenol Aerospace MIL-DTL-38999 catalogue", "sourceUrl": "https://www.amphenol-aerospace.com/resources/literature/view/38999-catalog", "retrievedDate": "2026-10-10", "fields": ["electrical.ratedCurrentPerContact"], "verification": "seriesConfirmed", "verificationDate": "2026-10-10", "verificationMethod": "Contact rating test current for contact sizes 22M"}, {"source": "manufacturerDatasheet", "sourceName": "Amphenol Aerospace MIL-DTL-38999 catalogue", "sourceUrl": "https://www.amphenol-aerospace.com/resources/literature/view/38999-catalog", "retrievedDate": "2026-10-10", "fields": ["familyDetails.couplingType"], "verification": "seriesConfirmed", "verificationDate": "2026-10-10", "verificationMethod": "bayonet-lock coupling"}]}}}})KREC";
// connectors.ndjson line 399671: MS27484T12B22B
const char* kMS27484T12B22B = R"KREC({"connector": {"manufacturerInfo": {"name": "Amphenol Aerospace", "reference": "MS27484T12B22B", "family": "MIL-DTL-38999 Series II", "description": "MIL-DTL-38999 Series II crimp straight plug with grounding fingers, shell size 12, insert arrangement 12-22, 22 contacts, socket insert, supplied less contacts", "datasheetUrl": "https://www.amphenol-aerospace.com/resources/literature/view/38999-catalog", "datasheetInfo": {"part": {"partNumber": "MS27484T12B22B", "series": "MIL-DTL-38999 Series II", "matingPolarity": "female", "description": "MIL-DTL-38999 Series II crimp straight plug with grounding fingers, shell size 12, insert arrangement 12-22, 22 contacts, socket insert, supplied less contacts"}, "electrical": {"ratedVoltage": 400.0, "dielectricWithstandingVoltage": 1300.0, "ratedCurrentPerContact": 3.0}, "mechanical": {"positions": 22, "mountingStyle": "cable"}, "familyDetails": {"family": "circular", "shellSize": "12", "coding": "N"}, "provenance": [{"source": "manufacturerDatasheet", "sourceName": "Amphenol Aerospace MIL-DTL-38999 catalogue", "sourceUrl": "https://www.amphenol-aerospace.com/resources/literature/view/38999-catalog", "retrievedDate": "2026-10-10", "fields": ["part.matingPolarity", "mechanical.positions", "mechanical.mountingStyle", "familyDetails.shellSize", "familyDetails.coding"], "verification": "seriesConfirmed", "verificationDate": "2026-10-10", "verificationMethod": "Insert Availability chart and How to Order (Military) key decoded for this order code"}, {"source": "manufacturerDatasheet", "sourceName": "Amphenol Aerospace MIL-DTL-38999 catalogue", "sourceUrl": "https://www.amphenol-aerospace.com/resources/literature/view/38999-catalog", "retrievedDate": "2026-10-10", "fields": ["electrical.ratedVoltage", "electrical.dielectricWithstandingVoltage"], "verification": "seriesConfirmed", "verificationDate": "2026-10-10", "verificationMethod": "Service rating M: suggested operating voltage 400 VAC rms, test voltage 1300 VRMS at sea level"}, {"source": "manufacturerDatasheet", "sourceName": "Amphenol Aerospace MIL-DTL-38999 catalogue", "sourceUrl": "https://www.amphenol-aerospace.com/resources/literature/view/38999-catalog", "retrievedDate": "2026-10-10", "fields": ["electrical.ratedCurrentPerContact"], "verification": "seriesConfirmed", "verificationDate": "2026-10-10", "verificationMethod": "Contact rating test current for contact sizes 22M"}]}}}})KREC";

// The connector spec exactly as web/src/crossref.js builds it from a shard row: every
// unstated optional string is null, never "".
json nul_or(const std::string& s) { return s.empty() ? json(nullptr) : json(s); }
json nz(double v) { return std::isfinite(v) && v > 0 ? json(v) : json(nullptr); }
json fin(double v) { return std::isfinite(v) ? json(v) : json(nullptr); }
json spec_of(const char* line) {
    auto row = kelvin::extract_connector(json::parse(line));
    REQUIRE(row.has_value());
    const kelvin::ConnectorRow& r = *row;
    return json{{"mpn", r.mpn},
                {"length_m", nz(r.length_m)},
                {"width_m", nz(r.width_m)},
                {"height_m", nz(r.height_m)},
                {"case_code", r.case_code},
                {"mount", r.mount},
                {"lead_pitch_m", nz(r.lead_pitch_m)},
                {"is_production", r.is_production},
                {"lifecycle_status", r.status.empty() ? json(nullptr) : json(r.status)},
                {"provenance_retracted", r.provenance_retracted},
                {"provenance_inferred_only", r.provenance_inferred_only},
                {"box_axes_ambiguous", r.box_axes_ambiguous},
                {"family", r.family},
                {"positions", nz(r.positions)},
                {"polarity", nul_or(r.polarity)},
                {"interface_standard", nul_or(r.interface_standard)},
                {"pitch_mm", std::isfinite(r.pitch) && r.pitch > 0 ? json(r.pitch * 1e3)
                                                                   : json(nullptr)},
                {"rows", nz(r.rows)},
                {"rated_current_A", nz(r.rated_current)},
                {"rated_voltage_V", nz(r.rated_voltage)},
                {"temp_min_C", fin(r.temp_min_c)},
                {"temp_max_C", fin(r.temp_max_c)},
                {"contact_plating", nul_or(r.contact_plating)},
                {"termination", nul_or(r.termination)},
                {"mounting", nul_or(r.mount)},
                {"orientation", nul_or(r.orientation)},
                {"pluggable", r.pluggable == "true"    ? json(true)
                              : r.pluggable == "false" ? json(false)
                                                       : json(nullptr)},
                {"actuator_type", nul_or(r.actuator_type)},
                {"shell_size", nul_or(r.shell_size)},
                {"coding", nul_or(r.coding)},
                {"coupling_type", nul_or(r.coupling_type)},
                {"mating_cycles", nz(r.mating_cycles)}};
}
json rank_one(const char* orig, const char* cand) {
    kelvin::crossref::Options opt;
    opt.max_results = 10;
    auto r = kelvin::crossref::cross_reference("connector", spec_of(orig),
                                               json::array({spec_of(cand)}), opt);
    REQUIRE(r["candidates"].size() == 1);
    return r["candidates"][0];
}
size_t notes_with(const json& c, const std::string& needle) {
    size_t n = 0;
    if (c.contains("notes"))
        for (const auto& s : c["notes"])
            if (s.get<std::string>().find(needle) != std::string::npos) ++n;
    return n;
}
}  // namespace variant_ids

TEST_CASE("connector identity 2026-11-12: the extractor reads the variant fields as stated",
          "[qarlos][views][connector-identity]") {
    using namespace variant_ids;
    auto a = kelvin::extract_connector(json::parse(k545500833));
    auto b = kelvin::extract_connector(json::parse(k512960833));
    auto c = kelvin::extract_connector(json::parse(kD38999_24FA98AN));
    auto d = kelvin::extract_connector(json::parse(k1224150000));
    REQUIRE((a && b && c && d));
    CHECK(a->actuator_type == "slide");
    CHECK(b->actuator_type.empty());
    CHECK(c->shell_size == "9");
    CHECK(c->coding == "N");
    CHECK(c->coupling_type == "threaded");
    CHECK(d->shell_size == "M23");
    CHECK(d->coding.empty());
    CHECK(d->coupling_type.empty());
}

TEST_CASE("connector identity 2026-11-12: FPC actuator type (familyFpcFfc.actuatorType)",
          "[qarlos][crossref][connector-identity]") {
    using namespace variant_ids;
    // 512810894 (Molex Easy-On, nonZif) -> 545500833 (Molex, slide): both stated, different.
    const json diff = rank_one(k512810894, k545500833);
    CHECK(verdict_of(diff, "actuator_type") == "fail");
    CHECK(diff["status"] == "no_substitute");
    CHECK(has_note(diff, "FPC actuator type (familyFpcFfc.actuatorType) differs: nonZif -> slide"));
    // 545500833 (slide) -> 512960833 (no actuatorType on record): one side only.
    const json one = rank_one(k545500833, k512960833);
    CHECK(verdict_of(one, "actuator_type") == "unverified");
    CHECK(one["status"] != "no_substitute");
    // Partial only because the substitute's record states it obsolete (lifecycle), not for
    // this axis: a one-sided variant identity does not cap (interface_standard's treatment).
    // Owner 2026-11-29 (ABT #2616): a stated obsolete is a lifecycle FAIL, named in the note.
    CHECK(verdict_of(one, "lifecycle") == "fail");
    CHECK(has_note(one, "obsolete"));
    CHECK(has_note(one, "FPC actuator type (familyFpcFfc.actuatorType) not established "
                        "(original: slide, substitute: not stated)"));
    // CAT-M5833-M2934 -> CAT-M5833-C8684 (TE): neither states it.
    const json none = rank_one(kCAT_M5833_M2934, kCAT_M5833_C8684);
    CHECK(verdict_of(none, "actuator_type") == "");
    CHECK(notes_with(none, "actuatorType") == 0);
}

TEST_CASE("connector identity 2026-11-12: circular shell size (familyCircular.shellSize)",
          "[qarlos][crossref][connector-identity]") {
    using namespace variant_ids;
    // 1924950000 (Weidmüller, M12) -> 1224150000 (Weidmüller, M23), both 12-way.
    const json diff = rank_one(k1924950000, k1224150000);
    CHECK(verdict_of(diff, "shell_size") == "fail");
    CHECK(diff["status"] == "no_substitute");
    CHECK(has_note(diff, "circular shell size (familyCircular.shellSize) differs: M12 -> M23"));
    // 1224000000 (Weidmüller, M23) -> DIV40E1706PA-023 (TE, no shellSize): one side only.
    const json one = rank_one(k1224000000, kDIV40E1706PA_023);
    CHECK(verdict_of(one, "shell_size") == "unverified");
    CHECK(one["status"] != "no_substitute");
    // No cap: the one-sided variant identity leaves drop_in reachable, exactly as a
    // one-sided interface_standard does (below).
    CHECK(one["grade"] == "drop_in");
    CHECK(has_note(one, "circular shell size (familyCircular.shellSize) not established "
                        "(original: M23, substitute: not stated)"));
    // The treatment mirrored: the same pair with interface_standard stated on the original
    // only (the field added to the spec here, not taken from the record) is also UNVERIFIED,
    // carries no note and keeps drop_in.
    {
        json o = spec_of(k1224000000), c = spec_of(kDIV40E1706PA_023);
        o["shell_size"] = nullptr;
        o["interface_standard"] = "M23";
        kelvin::crossref::Options opt;
        auto r = kelvin::crossref::cross_reference("connector", o, json::array({c}), opt);
        const json& m = r["candidates"][0];
        CHECK(verdict_of(m, "interface_standard") == "unverified");
        CHECK(m["grade"] == "drop_in");
        CHECK(notes_with(m, "M23") == 0);
    }
    // CDM520-04A-01FRA-3M-67 -> CDM519-04A-01FRA-2M-67 (CUI, coding A, no shell size on
    // either record).
    const json none = rank_one(kCDM520_04A, kCDM519_04A);
    CHECK(verdict_of(none, "shell_size") == "");
    CHECK(notes_with(none, "shellSize") == 0);
}

TEST_CASE("connector identity 2026-11-12: circular coding (familyCircular.coding)",
          "[qarlos][crossref][connector-identity]") {
    using namespace variant_ids;
    // CDM818-05B-01FRA-2M-67 (CUI, B-coded) -> CDM1237-05A-01FRA-3M-67 (CUI, A-coded).
    const json diff = rank_one(kCDM818_05B, kCDM1237_05A);
    CHECK(verdict_of(diff, "coding") == "fail");
    CHECK(diff["status"] == "no_substitute");
    CHECK(has_note(diff, "circular coding (familyCircular.coding) differs: B -> A"));
    // CDM802-08A-FP-F010-67 (CUI, A) -> ZPF000000000005657 (TE, no coding): one side only.
    const json one = rank_one(kCDM802_08A, kZPF5657);
    CHECK(verdict_of(one, "coding") == "unverified");
    CHECK(one["status"] != "no_substitute");
    // No cap: the one-sided variant identity leaves drop_in reachable, exactly as a
    // one-sided interface_standard does (below).
    CHECK(one["grade"] == "drop_in");
    CHECK(has_note(one, "circular coding (familyCircular.coding) not established "
                        "(original: A, substitute: not stated)"));
    // 1224150000 -> 1224570000 (Weidmüller M23, no coding on either).
    const json none = rank_one(k1224150000, k1224570000);
    CHECK(verdict_of(none, "coding") == "");
    CHECK(notes_with(none, "coding)") == 0);
}

TEST_CASE("connector identity 2026-11-12: circular coupling (familyCircular.couplingType)",
          "[qarlos][crossref][connector-identity]") {
    using namespace variant_ids;
    // D38999/24FA98AN (threaded, shell 9) -> SJT07RT-8-98P (bayonet, shell 8). No catalogue
    // pair differs in coupling alone (a threaded and a bayonet part never share a shell
    // code), so the shell differs too; coupling is checked first and is the reason named.
    const json diff = rank_one(kD38999_24FA98AN, kSJT07RT_8_98P);
    CHECK(verdict_of(diff, "coupling_type") == "fail");
    CHECK(diff["status"] == "no_substitute");
    CHECK(has_note(diff, "circular coupling type (familyCircular.couplingType) differs: "
                         "threaded -> bayonet"));
    // SJT06RT-12-22S (bayonet, 12, N) -> MS27484T12B22B (12, N, no couplingType).
    const json one = rank_one(kSJT06RT_12_22S, kMS27484T12B22B);
    CHECK(verdict_of(one, "coupling_type") == "unverified");
    CHECK(verdict_of(one, "shell_size") == "pass");
    CHECK(verdict_of(one, "coding") == "pass");
    CHECK(one["status"] != "no_substitute");
    // MS27484T12B22B's record states no lifecycle status: UNVERIFIED 'status not stated', not
    // a WARN (ABT #2432, owner 2026-11-20). A one-sided variant identity does not cap
    // (interface_standard's treatment).
    CHECK(verdict_of(one, "lifecycle") == "unverified");
    CHECK(has_note(one, "status not stated"));
    CHECK(has_note(one, "circular coupling type (familyCircular.couplingType) not established "
                        "(original: bayonet, substitute: not stated)"));
    // 1224150000 -> 1224570000: neither states a coupling.
    const json none = rank_one(k1224150000, k1224570000);
    CHECK(verdict_of(none, "coupling_type") == "");
    CHECK(notes_with(none, "couplingType") == 0);
}

// ── Several one-sided connector identities: major_review (owner 2026-11-12) ────────────────
// One identity stated by one record only keeps its single-gap treatment (minor_review for
// gender / termination / pitch / rows / board mount, note only for a family-variant identity).
// THREE OR MORE such axes on one candidate cap the grade at major_review, with a note naming
// them. Verbatim lines of tools/qarlos/bench/data-0d5241d/connectors.ndjson (TAS 0d5241d).
namespace identity_gaps {
// connectors.ndjson line 394489: D38999/20MG11BN
const char* kD38999_20MG11BN = R"KREC({"connector": {"manufacturerInfo": {"name": "Amphenol Aerospace", "reference": "D38999/20MG11BN", "family": "MIL-DTL-38999 Series III", "description": "MIL-DTL-38999 Series III wall mounting receptacle, shell size 21, insert arrangement 21-11, 11 contacts, socket insert, supplied less contacts", "datasheetUrl": "https://www.amphenol-aerospace.com/resources/literature/view/38999-catalog", "datasheetInfo": {"part": {"partNumber": "D38999/20MG11BN", "series": "MIL-DTL-38999 Series III", "matingPolarity": "female", "description": "MIL-DTL-38999 Series III wall mounting receptacle, shell size 21, insert arrangement 21-11, 11 contacts, socket insert, supplied less contacts"}, "electrical": {"ratedVoltage": 600.0, "dielectricWithstandingVoltage": 1800.0, "ratedCurrentPerContact": 23.0}, "mechanical": {"positions": 11, "mountingStyle": "panel"}, "familyDetails": {"family": "circular", "shellSize": "21", "coding": "N", "couplingType": "threaded"}, "provenance": [{"source": "manufacturerDatasheet", "sourceName": "Amphenol Aerospace MIL-DTL-38999 catalogue", "sourceUrl": "https://www.amphenol-aerospace.com/resources/literature/view/38999-catalog", "retrievedDate": "2026-10-10", "fields": ["part.matingPolarity", "mechanical.positions", "mechanical.mountingStyle", "familyDetails.shellSize", "familyDetails.coding"], "verification": "seriesConfirmed", "verificationDate": "2026-10-10", "verificationMethod": "Insert Availability chart and How to Order (Military) key decoded for this order code"}, {"source": "manufacturerDatasheet", "sourceName": "Amphenol Aerospace MIL-DTL-38999 catalogue", "sourceUrl": "https://www.amphenol-aerospace.com/resources/literature/view/38999-catalog", "retrievedDate": "2026-10-10", "fields": ["electrical.ratedVoltage", "electrical.dielectricWithstandingVoltage"], "verification": "seriesConfirmed", "verificationDate": "2026-10-10", "verificationMethod": "Service rating I: suggested operating voltage 600 VAC rms, test voltage 1800 VRMS at sea level"}, {"source": "manufacturerDatasheet", "sourceName": "Amphenol Aerospace MIL-DTL-38999 catalogue", "sourceUrl": "https://www.amphenol-aerospace.com/resources/literature/view/38999-catalog", "retrievedDate": "2026-10-10", "fields": ["electrical.ratedCurrentPerContact"], "verification": "seriesConfirmed", "verificationDate": "2026-10-10", "verificationMethod": "Contact rating test current for contact sizes 12"}, {"source": "manufacturerDatasheet", "sourceName": "Amphenol Aerospace MIL-DTL-38999 catalogue", "sourceUrl": "https://www.amphenol-aerospace.com/resources/literature/view/38999-catalog", "retrievedDate": "2026-10-10", "fields": ["familyDetails.couplingType"], "verification": "seriesConfirmed", "verificationDate": "2026-10-10", "verificationMethod": "Triple Start Threads"}]}}}})KREC";
// connectors.ndjson line 136513: YDIV46E21-11PNC009
const char* kYDIV46E21_11PNC009 = R"KREC({"connector":{"manufacturerInfo":{"name":"TE Connectivity","reference":"YDIV46E21-11PNC009","status":"production","datasheetInfo":{"part":{"partNumber":"YDIV46E21-11PNC009","description":"Wire-to-Wire, Circular Connector Plug, 11 Position, Shell Size G (21), .06 mm [.1 in] Centerline, Sealable, Wire & Cable, DEUTSCH 38999 Series IV","series":"DEUTSCH"},"electrical":{"ratedCurrentPerContact":23.0},"mechanical":{"positions":11},"familyDetails":{"family":"circular"},"environmental":{"operatingTemperature":{"minimum":-65.0,"maximum":200.0}},"provenance":[{"source":"manufacturerParametric","sourceName":"TE Connectivity product catalogue","verification":"valuesReadFromSource","verificationDate":"2026-09-07","retrievedDate":"2026-06-24"}]},"family":"DEUTSCH","description":"Wire-to-Wire, Circular Connector Plug, 11 Position, Shell Size G (21), .06 mm [.1 in] Centerline, Sealable, Wire & Cable, DEUTSCH 38999 Series IV"}}})KREC";
// connectors.ndjson line 224128: CPM1203-05A-02-FRA-M9-67
const char* kCPM1203_05A = R"KREC({"connector": {"manufacturerInfo": {"name": "CUI Devices", "reference": "CPM1203-05A-02-FRA-M9-67", "status": "production", "datasheetInfo": {"part": {"partNumber": "CPM1203-05A-02-FRA-M9-67", "description": "Plug, Female", "series": "CPM1203", "matingPolarity": "male"}, "electrical": {"ratedCurrentPerContact": 4.0, "ratedVoltage": 60.0}, "mechanical": {"positions": 5, "mountingStyle": "cable"}, "provenance": [{"source": "manufacturerParametric", "verification": "inferredNotVerified", "verificationDate": "2026-09-06", "sourceName": "Same Sky product catalogue", "sourceUrl": "https://www.sameskydevices.com/catalog/interconnect", "retrievedDate": "2026-07-31"}, {"source": "manufacturerParametric", "sourceName": "Same Sky interconnect catalogue", "sourceUrl": "https://www.sameskydevices.com/product/interconnect/connectors/circular-connectors/cpm1203-05a-02-fra-m9-67", "retrievedDate": "2026-10-18", "fields": ["part.partNumber", "electrical.ratedCurrentPerContact", "electrical.ratedVoltage", "mechanical.positions"], "verification": "partNamed", "verificationDate": "2026-10-18"}], "environmental": {"operatingTemperature": {"minimum": -20.0, "maximum": 80.0}}, "familyDetails": {"family": "circular", "shellSize": "M12", "coding": "A", "shielded": true}}, "description": "Plug, Female", "datasheetUrl": "https://www.sameskydevices.com/product/resource/cpm1203.pdf"}}})KREC";
}  // namespace identity_gaps

// Qarlos bench 20365838: D38999/20MG11BN (female, panel, shell 21, coding N, threaded) took
// YDIV46E21-11PNC009 (a wire-to-wire plug whose record states none of the five) as
// minor_review.
TEST_CASE("connector identity 2026-11-12: three or more one-sided identities cap major_review",
          "[qarlos][crossref][connector-identity][identity-gaps]") {
    using namespace variant_ids;
    using namespace identity_gaps;
    const json c = rank_one(kD38999_20MG11BN, kYDIV46E21_11PNC009);
    CHECK(c["status"] != "no_substitute");
    CHECK(verdict_of(c, "polarity") == "unverified");
    CHECK(verdict_of(c, "mounting") == "unverified");
    CHECK(verdict_of(c, "shell_size") == "unverified");
    CHECK(verdict_of(c, "coding") == "unverified");
    CHECK(verdict_of(c, "coupling_type") == "unverified");
    CHECK(c["grade"] == "major_review");
    CHECK(has_note(c, "5 connector identity axes are unverified (stated on one side only: "
                      "mating gender, circular coupling type (familyCircular.couplingType), "
                      "circular coding (familyCircular.coding), circular shell size "
                      "(familyCircular.shellSize), board mount)"));
    // Each single-axis note is still there.
    CHECK(has_note(c, "mating gender not established (original: female, substitute: not "
                      "stated)"));
    CHECK(has_note(c, "the original is panel-mounted"));
}

// Boundary: two one-sided identities keep the single-gap grade. CPM1203-05A-02-FRA-M9-67 (CUI,
// male, cable, M12, A-coded) -> CDM1237-05A-01FRA-3M-67 (CUI, cable, A-coded, no gender and no
// shell size on record): gender (capped) + shell size (a variant identity) = 2.
TEST_CASE("connector identity 2026-11-12: two one-sided identities stay minor_review",
          "[qarlos][crossref][connector-identity][identity-gaps]") {
    using namespace variant_ids;
    using namespace identity_gaps;
    const json c = rank_one(kCPM1203_05A, kCDM1237_05A);
    CHECK(c["status"] != "no_substitute");
    CHECK(verdict_of(c, "polarity") == "unverified");
    CHECK(verdict_of(c, "shell_size") == "unverified");
    CHECK(verdict_of(c, "coding") == "pass");
    CHECK(verdict_of(c, "mounting") == "pass");
    CHECK(c["grade"] == "minor_review");
    CHECK(notes_with(c, "connector identity axes are unverified") == 0);
}

// ── Qarlos r11-r13, group D (diode + MOSFET) ─────────────────────────────────────────────
// REAL TAS records: every line of tests/fixtures/qarlos_r11r13_d_{diodes,mosfets}.ndjson is a
// verbatim line of tools/qarlos/bench/data-0d5241d (TAS 0d5241d), run through the real
// extractor and browse row, then into the spec web/src/crossref.js builds from that row.
namespace r11r13_d {
const json& row(const std::string& family, const std::string& mpn) {
    static const json mos = [] {
        auto sh = kelvin::build_mosfet_shard(std::string(KELVIN_TEST_DIR) +
                                             "/fixtures/qarlos_r11r13_d_mosfets.ndjson");
        return kelvin::browse::browse_rows(sh, json{{"limit", 100}, {"curves", true}})["rows"];
    }();
    static const json dio = [] {
        auto sh = kelvin::build_diode_shard(std::string(KELVIN_TEST_DIR) +
                                            "/fixtures/qarlos_r11r13_d_diodes.ndjson");
        return kelvin::browse::browse_rows(sh, json{{"limit", 100}, {"curves", true}})["rows"];
    }();
    for (const auto& r : family == "mosfet" ? mos : dio)
        if (r.value("mpn", "") == mpn) return r;
    throw std::runtime_error("fixture has no " + family + " record " + mpn);
}
// web/src/crossref.js's MOSFET spec, including coss_vds (v21).
json spec(const std::string& family, const std::string& mpn) {
    const json& r = row(family, mpn);
    if (family != "mosfet") return diode_spec(r);
    json s = mosfet_spec(r);
    s["coss_vds"] = nz_(r["coss_vds"]);
    return s;
}
json rank(const std::string& family, const std::string& orig,
          const std::vector<std::string>& cands) {
    json c = json::array();
    for (const auto& m : cands) c.push_back(spec(family, m));
    kelvin::crossref::Options opt;
    opt.max_results = 20;
    return kelvin::crossref::cross_reference(family, spec(family, orig), c, opt);
}
json find(const json& r, const std::string& mpn) {
    for (const auto& c : r["candidates"])
        if (c["mpn"] == mpn) return c;
    return json(nullptr);
}
}  // namespace r11r13_d

// D1 (r13 seeds 25078643 / 25183372): SMB10J30CAH and SMCG75CA-HRA are bidirectional, but
// neither series is decoded, so SMBJ30A came back with a bare 'unverified' polarity and no
// note, and SMCG78A-M3/57T with no polarity row at all. Every protection pair now reports the
// polarity, and an unknown side is UNVERIFIED with a note naming which side could not be read.
TEST_CASE("qarlos r11r13 D1: an unknown TVS polarity is always reported, with a note",
          "[qarlos][crossref][r11r13-d]") {
    using namespace r11r13_d;
    // Original undecodable, substitute decoded.
    const json r = rank("diode", "SMB10J30CAH", {"SMBJ30A", "SMBJ30CA"});
    const json uni = find(r, "SMBJ30A"), bi = find(r, "SMBJ30CA");
    REQUIRE(!uni.is_null());
    REQUIRE(!bi.is_null());
    CHECK(verdict_of(uni, "polarity") == "unverified");
    CHECK(has_note(uni, "the substitute is unidirectional (decoded from its part number); the "
                        "original's polarity cannot be read from its record or part number"));
    CHECK(verdict_of(bi, "polarity") == "unverified");
    CHECK(has_note(bi, "the substitute is bidirectional (decoded from its part number)"));
    // Neither side decodable: a row and a note, where there was nothing.
    const json r2 = rank("diode", "SMCG75CA-HRA", {"SMCG78A-M3/57T"});
    const json both = find(r2, "SMCG78A-M3/57T");
    REQUIRE(!both.is_null());
    CHECK(verdict_of(both, "polarity") == "unverified");
    CHECK(has_note(both, "TVS polarity (unidirectional / bidirectional) is stated by neither "
                         "record and decodes from neither part number"));
    // No cap: the grade stays what the other axes make it (lifecycle + surge warns).
    CHECK(both["grade"] == "minor_review");
    // Original decoded unidirectional, substitute undecodable.
    const json r3 = rank("diode", "SMBJ30A", {"SMB10J30CAH"});
    const json u = find(r3, "SMB10J30CAH");
    REQUIRE(!u.is_null());
    CHECK(verdict_of(u, "polarity") == "unverified");
    CHECK(has_note(u, "the original is unidirectional (decoded from its part number)"));
    // Decoded on both sides: unchanged — a uni part for a bi original FAILS.
    const json r4 = rank("diode", "SMBJ30CA", {"SMBJ30A"});
    const json f = find(r4, "SMBJ30A");
    REQUIRE(!f.is_null());
    CHECK(verdict_of(f, "polarity") == "fail");
}

// D2 (r12 seed 24659727): TS10P06G-K is a 10 A single-phase bridge in Taiwan Semiconductor's
// TS-6P outline. TS-6P was not a known bridge outline, so single diodes (10A07 in R-6, S10CK
// in SMC) came back minor_review upgrades with only a package note.
TEST_CASE("qarlos r11r13 D2: TS-6P and the other catalogue bridge outlines declare a module",
          "[qarlos][crossref][r11r13-d]") {
    using namespace r11r13_d;
    using kelvin::crossref::bridge_outline;
    for (const char* c : {"TS-6P", "TS-6PL", "TS4K", "D3K", "DBL", "DBLS", "KBU", "KBL", "KBJL",
                          "KBPF", "GBL", "ABS", "TBS", "YBS", "GBPC-M", "GBPC-W", "GBPC40-M",
                          "GBPC4 28.75x28.75x11.10", "GBU", "MBS"})
        CHECK(bridge_outline(c));
    for (const char* c : {"R-6", "SMC (DO-214AB)", "DO-214AA (SMB)", "DO-201AD", "TO-220AC 2L",
                          "SOD-123", "TS", ""})
        CHECK_FALSE(bridge_outline(c));

    const json r = rank("diode", "TS10P06G-K", {"10A07", "S10CK"});
    for (const char* m : {"10A07", "S10CK"}) {
        const json c = find(r, m);
        REQUIRE(!c.is_null());
        CHECK(verdict_of(c, "configuration") == "fail");
        CHECK(c["footprint"] == "different_land_pattern");
        CHECK(c["grade"] == "major_review");
        CHECK(has_note(c, "the original is a single-phase BRIDGE RECTIFIER module"));
    }
    // Bridge for bridge (same TS-6P outline): no configuration conflict.
    const json same = find(rank("diode", "TS10P05G-K", {"TS10P06G-K"}), "TS10P06G-K");
    REQUIRE(!same.is_null());
    CHECK(verdict_of(same, "configuration") == "");
}

// D3 (r11 seed 24240811): AOD4N60 states Coss 53 pF at 25 V (capacitanceMeasurementVds);
// IPD95R2K0P7 states 5 pF at no Vds (its own curve gives that near 400 V), and Coss was graded
// 'pass'. The diode Cj bias rule, applied to Vds: no common basis -> UNVERIFIED + note, no cap.
TEST_CASE("qarlos r11r13 D3: MOSFET Coss on different drain-source voltages is not compared",
          "[qarlos][crossref][views][r11r13-d]") {
    using namespace r11r13_d;
    CHECK(row("mosfet", "AOD4N60")["coss_vds"] == 25.0);
    CHECK(row("mosfet", "XP60CM600EH")["coss_vds"] == 100.0);
    CHECK(row("mosfet", "IPD95R2K0P7")["coss_vds"].is_null());

    const json r = rank("mosfet", "AOD4N60", {"IPD95R2K0P7", "AOD7N60", "XP60CM600EH"});
    const json none = find(r, "IPD95R2K0P7");
    REQUIRE(!none.is_null());
    // Owner 2026-11-14 (curve rule): the substitute's Coss(Vds) curve settles the basis — read
    // at the original's 25 V it gives 72.65 pF against 53 pF (1.37x: warn), no coss_basis row.
    CHECK(verdict_of(none, "coss") == "warn");
    CHECK(verdict_of(none, "coss_basis") == "");
    CHECK(has_note(none, "output capacitance compared at the original's 25 V: the substitute's "
                         "Coss(Vds) curve reads 72.65 pF there (its record states 5 pF at no "
                         "stated Vds) against the original's 53 pF"));
    // A Coss warn demotes, as AOD7N60's below (owner 2026-11-14).
    CHECK(none["grade"] == "minor_review");
    const json other = find(r, "XP60CM600EH");
    REQUIRE(!other.is_null());
    CHECK(verdict_of(other, "coss") == "unverified");
    CHECK(has_note(other, "output capacitance quoted at different drain-source voltages "
                          "(original 53 pF at 25 V, substitute 20 pF at 100 V)"));
    // Same 25 V basis: compared as stated (88 pF against 53 pF, inside 2x).
    const json same = find(r, "AOD7N60");
    REQUIRE(!same.is_null());
    CHECK(verdict_of(same, "coss") == "warn");
    CHECK(verdict_of(same, "coss_basis") == "");
}

// D4 (r13 seed 25078643): FCH023N65S3L4 'TO-247-4' against IPZ65R019C7 'TO247 4-pin'
// (package PG-TO247-4) — the same four-lead TO-247 — was called a different package.
TEST_CASE("qarlos r11r13 D4: TO-247-4 / TO247 4-pin / PG-TO247-4 are one MOSFET outline",
          "[qarlos][crossref][r11r13-d]") {
    using namespace r11r13_d;
    using kelvin::crossref::case_identity;
    const std::string four = case_identity("mosfet", "TO-247-4");
    for (const char* c : {"TO247 4-pin", "PG-TO247-4", "TO247-4", "TO-247-4L", "TO247-4L"})
        CHECK(case_identity("mosfet", c) == four);
    for (const char* c : {"TO-247", "TO247", "PG-TO247-3", "TO247 4-pin (asymmetric leads)",
                          "TO-247-4L(X)", "HiP247-4", "TO-247-4 HC 8.8mm"})
        CHECK(case_identity("mosfet", c) != four);

    const json r = rank("mosfet", "FCH023N65S3L4", {"IPZ65R019C7", "IPW65R019C7"});
    const json z = find(r, "IPZ65R019C7"), w = find(r, "IPW65R019C7");
    REQUIRE(!z.is_null());
    REQUIRE(!w.is_null());
    CHECK(z["footprint"] == "fits");
    CHECK(verdict_of(z, "footprint") == "pass");
    // The 3-lead TO-247 stays a different package.
    CHECK(w["footprint"] == "different_case");
}

// D5 (r13 seed 25078643): the 600 V SiHL033N60SF for the 650 V FCH023N65S3L4 carried a 'warn'
// Vds row and no note. A critical-rating shortfall that is not a rejection now says so.
TEST_CASE("qarlos r11r13 D5: a critical-rating shortfall carries a note",
          "[qarlos][crossref][r11r13-d]") {
    using namespace r11r13_d;
    const json c = find(rank("mosfet", "FCH023N65S3L4", {"SiHL033N60SF"}), "SiHL033N60SF");
    REQUIRE(!c.is_null());
    CHECK(verdict_of(c, "vds") == "warn");
    CHECK(has_note(c, "drain-source voltage rating 600 V against the original's 650 V (-7.69 %) "
                      "— below the original's rating"));
    // Verdict and grade unchanged by the note.
    CHECK(c["grade"] == "minor_review");
    // A protection diode's standoff is noted by the standoff-band rule, not twice.
    const json t = find(rank("diode", "SMBJ30CA", {"SMBJ30A"}), "SMBJ30A");
    REQUIRE(!t.is_null());
    CHECK(!has_note(t, "reverse voltage rating"));
}
// ── Qarlos r11-r13 group E (timing + capacitor) ─────────────────────────────

namespace group_e {
// The flat spec web/src/crossref.js builds for a timing row (base() + the timing spec).
json timing_spec(const std::string& mpn, const std::string& technology, double frequency,
                 const std::string& case_code) {
    return {{"mpn", mpn},           {"subtype", "oscillator"}, {"device_type", "oscillator"},
            {"technology", technology}, {"frequency", frequency}, {"case_code", case_code},
            {"mount", ""},          {"is_production", true}};
}
}  // namespace group_e

TEST_CASE("qarlos r12/r13 group E: a generic package string names no land",
          "[qarlos][crossref][timing][footprint]") {
    using kelvin::crossref::generic_package_names_no_land;
    // The style descriptors the TDAS catalogue states with no size (survey of TAS 0d5241d).
    CHECK(generic_package_names_no_land("4-SMD, No Lead"));
    CHECK(generic_package_names_no_land("2-SMD, No Lead"));
    CHECK(generic_package_names_no_land("SMD"));
    CHECK(generic_package_names_no_land("3-SMD, Non-Standard"));
    CHECK(generic_package_names_no_land("4-SMD, Flat Leads"));
    CHECK(generic_package_names_no_land("Cylindrical Can, Radial"));
    CHECK(generic_package_names_no_land("2 Lead Plastic"));
    // A size, a registered outline or a vendor package code makes the string specific.
    CHECK_FALSE(generic_package_names_no_land("3225 4-SMD"));
    CHECK_FALSE(generic_package_names_no_land("14x9 4-SMD"));
    CHECK_FALSE(generic_package_names_no_land("HC-49/US"));
    CHECK_FALSE(generic_package_names_no_land("IQXC-42"));
    CHECK_FALSE(generic_package_names_no_land("14-DIP, 4 Leads (Full Size, Metal Can)"));
    CHECK_FALSE(generic_package_names_no_land("0603"));
    CHECK_FALSE(generic_package_names_no_land(""));
}

TEST_CASE("qarlos r12 24659727: '4-SMD, No Lead' on both records is not a footprint fit",
          "[qarlos][crossref][timing][footprint]") {
    using group_e::timing_spec;
    // 7M-26.000MAHE-T (TXC) -> FA-20H 26.0000MF10Z-W (EPSON): both TDAS records state the
    // package "4-SMD, No Lead" and no mechanical block (TAS 0d5241d timing_devices.ndjson).
    json orig = timing_spec("7M-26.000MAHE-T", "quartzCrystal", 26e6, "4-SMD, No Lead");
    orig["load_capacitance"] = 12e-12;
    orig["load_capacitance_pF"] = 12.0;
    orig["esr"] = 60.0;
    orig["mode"] = "fundamental";
    orig["tolerance_ppm"] = 30.0;
    orig["stability_ppm"] = 30.0;
    json cand = orig;
    cand["mpn"] = "FA-20H 26.0000MF10Z-W";
    cand["lifecycle_status"] = "production";
    cand["tolerance_ppm"] = 10.0;
    cand["stability_ppm"] = 10.0;
    auto r = kelvin::crossref::cross_reference("timeBase", orig, json::array({cand}));
    const json& c = r["candidates"][0];
    CHECK(c["footprint"] == "unknown");
    CHECK(verdict_of(c, "footprint") == "unverified");
    CHECK(has_note(c, "both records state only the generic package '4-SMD, No Lead'"));
    // Neither record states the datum: noted, not capped (owner 2026-11-12).
    CHECK(c["grade"] == "drop_in");

    // A size-bearing code still names the land: "3225 4-SMD" on both is a fit.
    json o2 = orig, c2 = cand;
    o2["case_code"] = "3225 4-SMD";
    c2["case_code"] = "3225 4-SMD";
    auto r2 = kelvin::crossref::cross_reference("timeBase", o2, json::array({c2}));
    CHECK(r2["candidates"][0]["footprint"] == "fits");
    CHECK(verdict_of(r2["candidates"][0], "footprint") == "pass");

    // The substitute states a land while the original names only the generic string: the
    // one-sided rung, which keeps its cap.
    json c3 = cand;
    c3["length_m"] = 2.0e-3;
    c3["width_m"] = 1.6e-3;
    auto r3 = kelvin::crossref::cross_reference("timeBase", orig, json::array({c3}));
    CHECK(r3["candidates"][0]["footprint"] == "unknown");
    // Owner 2026-11-21, C14 / T1: a generic package with no size counts as "no land stated",
    // so this rung no longer caps (expectation rewritten from minor_review to drop_in).
    CHECK(r3["candidates"][0]["grade"] == "drop_in");
}

TEST_CASE("qarlos bench 20284866: a crystal's higher ESR carries a note",
          "[qarlos][crossref][timing]") {
    using group_e::timing_spec;
    // ABMM-14.7456MHZ-D2X-T (50 ohm) -> ECS-147.4-18-23A-JGN-TR (80 ohm), same CL 18 pF.
    json orig = timing_spec("ABMM-14.7456MHZ-D2X-T", "quartzCrystal", 14745600.0, "");
    orig["load_capacitance"] = 18e-12;
    orig["load_capacitance_pF"] = 18.0;
    orig["esr"] = 50.0;
    orig["mode"] = "fundamental";
    json cand = orig;
    cand["mpn"] = "ECS-147.4-18-23A-JGN-TR";
    cand["lifecycle_status"] = "production";
    cand["esr"] = 80.0;
    auto r = kelvin::crossref::cross_reference("timeBase", orig, json::array({cand}));
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "esr") == "fail");
    CHECK(has_note(c, "higher ESR: the substitute's maximum is 80 ohm against the original's "
                      "50 ohm"));
    // A lower ESR passes with no ESR note.
    json better = orig;
    better["mpn"] = "LOW-ESR";
    better["lifecycle_status"] = "production";
    better["esr"] = 40.0;
    auto rb = kelvin::crossref::cross_reference("timeBase", orig, json::array({better}));
    CHECK(verdict_of(rb["candidates"][0], "esr") == "pass");
    CHECK_FALSE(has_note(rb["candidates"][0], "higher ESR"));
}

TEST_CASE("qarlos r11/r13 group E: a ceramic resonator's built-in capacitance is extracted",
          "[qarlos][views][timing]") {
    // Verbatim electrical block of CSTNE16M0VH3C000R0 (TAS 0d5241d timing_devices.ndjson).
    const json env = {{"timeBase", {{"oscillator", {{"manufacturerInfo",
        {{"name", "Murata"}, {"reference", "CSTNE16M0VH3C000R0"},
         {"datasheetInfo",
          {{"part", {{"partNumber", "CSTNE16M0VH3C000R0"}, {"series", "CSTNE16M0VH3C000R0"},
                     {"case", "SMD"}}},
           {"electrical", {{"technology", "ceramicResonator"}, {"outputType", "none"},
                           {"frequency", 16000000.0}, {"frequencyTolerance", 0.0007},
                           {"frequencyStability", 0.0013}, {"resonantImpedance", 40.0},
                           {"builtInCapacitance", 1.5e-11}}}}}}}}}}}};
    auto row = kelvin::extract_timing(env);
    REQUIRE(row.has_value());
    CHECK(row->built_in_capacitance == Approx(1.5e-11));
    // Still not a crystal CL: the two are different quantities.
    CHECK(std::isnan(row->load_capacitance));
}

TEST_CASE("qarlos r11/r13 group E: ceramic resonator built-in capacitors are compared",
          "[qarlos][crossref][timing]") {
    using group_e::timing_spec;
    // CSTNE16M0VH3C000R0 (15 pF built in) against AWSCR-16.00CV-T (22 pF built in) and
    // AWSZT-16.00CV-T (no builtInCapacitance on record), TAS 0d5241d.
    json orig = timing_spec("CSTNE16M0VH3C000R0", "ceramicResonator", 16e6, "SMD");
    orig["built_in_capacitance"] = 15e-12;
    json c22 = timing_spec("AWSCR-16.00CV-T", "ceramicResonator", 16e6, "");
    c22["built_in_capacitance"] = 22e-12;
    json none = with_status(timing_spec("AWSZT-16.00CV-T", "ceramicResonator", 16e6, ""), "production");
    json same = with_status(timing_spec("CSTNE16M0V53C000R0", "ceramicResonator", 16e6, ""), "production");
    same["built_in_capacitance"] = 15e-12;
    auto r = kelvin::crossref::cross_reference("timeBase", orig, json::array({c22, none, same}));
    json a, b, s;
    for (const auto& c : r["candidates"]) {
        if (c["mpn"] == "AWSCR-16.00CV-T") a = c;
        if (c["mpn"] == "AWSZT-16.00CV-T") b = c;
        if (c["mpn"] == "CSTNE16M0V53C000R0") s = c;
    }
    REQUIRE(!a.is_null());
    REQUIRE(!b.is_null());
    REQUIRE(!s.is_null());
    CHECK(a["status"] == "no_substitute");
    CHECK(verdict_of(a, "built_in_capacitance") == "fail");
    CHECK(has_note(a, "different built-in load capacitors (22 pF vs 15 pF)"));
    CHECK_FALSE(has_note(a, "ppm off frequency"));
    CHECK(b["status"] != "no_substitute");
    CHECK(verdict_of(b, "built_in_capacitance") == "unverified");
    CHECK(has_note(b, "the original has 15 pF built-in load capacitors; the substitute's "
                      "record states none"));
    CHECK(verdict_of(s, "built_in_capacitance") == "pass");
    CHECK_FALSE(has_note(s, "built-in"));
}

TEST_CASE("an unknown footprint costs the ladder's UNVERIFIED rung when the original has no land",
          "[qarlos][crossref][footprint]") {
    // Owner, 2026-11-12 (Qarlos bench 20284866, P4SMA120CA-Q -> 1KSMBJ160A; r11 24136082,
    // TSM120N06LCS -> BSC160N15NS5ATMA1): with no land on the original, a substitute stating
    // NO package paid nothing for its unknown fit, while one whose package was KNOWN to
    // differ paid unknown + a warn — so knowing less ranked better. Unknown now costs
    // kUnknownDimPenalty here as it does in every other unknown-footprint branch.
    const json orig = {{"mpn", "ORIG"}, {"vds", 60.0}, {"id", 10.0}, {"rds_on", 0.012},
                       {"channel", "nChannel"}};  // no package, no land
    json unknown = {{"mpn", "NOCASE"}, {"lifecycle_status", "production"}, {"vds", 60.0}, {"id", 10.0}, {"rds_on", 0.012},
                    {"channel", "nChannel"}};
    auto r = kelvin::crossref::cross_reference("mosfet", orig, json::array({unknown}));
    REQUIRE(r["candidates"].size() == 1);
    const json& c = r["candidates"][0];
    CHECK(c["footprint"] == "unknown");
    CHECK(verdict_of(c, "footprint") == "unverified");
    CHECK(c["penalty"].get<double>() >= kelvin::crossref::kUnknownDimPenalty - 1e-9);
}

// ── Footprint stated by NEITHER record: UNVERIFIED, penalised, not capped (owner 2026-11-12) ──
// Missing data on BOTH sides is not capped. With no land dimension and no package / case code on
// either record, the footprint verdict stays UNVERIFIED and pays kUnknownDimPenalty, but the
// grade is not held below drop_in for it (the generic-package case already worked this way). A
// record on ONE side stating a land or a package keeps the cap. Verbatim lines of
// tools/qarlos/bench/data-0d5241d/magnetics.ndjson (TAS 0d5241d), through the real extractor.
namespace footprint_both_unstated {
// magnetics.ndjson line 78585: ELC09D331DFN
const char* kELC09D331DFN = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Panasonic","reference":"ELC09D331DFN","status":"obsolete","datasheetUrl":"https://industrial.panasonic.com/cdbs/www-data/pdf/AGB0000/AGB0000C1.pdf","family":"General type 09D, 11D, 12D, 16B, 18B(Ferrite core type)","datasheetInfo":{"part":{"partNumber":"ELC09D331DFN","description":"General type 09D, 11D, 12D, 16B, 18B(Ferrite core type)"},"electrical":[{"subtype":"inductor","inductance":{"nominal":0.00033},"dcResistance":{"nominal":0.65},"ratedCurrents":[0.49]}],"provenance":[{"source":"scrape","sourceName":"Panasonic Industrial parametric search","sourceUrl":"https://industrial.panasonic.com/cdbs/www-data/pdf/AGB0000/AGB0000C1.pdf","retrievedDate":"2026-08-01","verification":"seriesConfirmed","verificationDate":"2026-10-09"}]}}}})KREC";
// magnetics.ndjson line 5253: SRN6045TA-331K
const char* kSRN6045TA_331K = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Bourns","reference":"SRN6045TA-331K","status":"production","datasheetUrl":"https://www.mouser.com/datasheet/3/40/1/srn6045ta.pdf","datasheetInfo":{"part":{"description":"Power Inductors - SMD 330uH, 20% Semi-Shielded Power Inductor","shielded":true},"electrical":[{"subtype":"inductor","inductance":{"nominal":0.00033},"dcResistance":{"maximum":0.6},"saturationCurrentPeak":0.6}],"provenance":[{"source":"distributor","sourceName":"datasheet via Mouser listing","sourceUrl":"https://www.mouser.com/datasheet/3/40/1/srn6045ta.pdf"}]}},"distributorsInfo":[{"name":"Mouser","reference":"652-SRN6045TA-331K","link":"https://www.mouser.es/ProductDetail/Bourns/SRN6045TA-331K?qs=5aG0NVq1C4wpF%2F6FOZjLGg%3D%3D","cost":{"value":0.45,"currency":"USD"},"quantity":3546,"updatedAt":"2026-04-08"},{"name":"Digi-Key","link":"https://www.digikey.com/en/products/detail/bourns-inc/SRN6045TA-331K/16360230","reference":null}]}})KREC";
// magnetics.ndjson line 4666: DO5022P-334MLD
const char* kDO5022P_334MLD = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Coilcraft","reference":"DO5022P-334MLD","status":"production","datasheetUrl":"https://www.mouser.com/datasheet/3/995/1/do5022p.pdf","datasheetInfo":{"part":{"description":"Power Inductors - SMD 330uH Unshld 20% 1A 560mOhms"},"electrical":[{"subtype":"inductor","inductance":{"nominal":0.00033},"dcResistance":{"nominal":0.56},"saturationCurrentPeak":1.0,"inductancePoints":[{"current":0.0,"inductance":0.00033,"temperature":25.0},{"current":0.1,"inductance":0.000329973800808441,"temperature":25.0},{"current":0.2,"inductance":0.0003297581870362143,"temperature":25.0},{"current":0.3,"inductance":0.0003295097964030583,"temperature":25.0},{"current":0.4,"inductance":0.0003294336515186573,"temperature":25.0},{"current":0.5,"inductance":0.0003290044307207895,"temperature":25.0},{"current":0.6,"inductance":0.00032846751452272985,"temperature":25.0},{"current":0.7,"inductance":0.00032781465296628564,"temperature":25.0},{"current":0.8,"inductance":0.00032703625826220454,"temperature":25.0},{"current":0.9,"inductance":0.0003260975468029716,"temperature":25.0},{"current":1.0,"inductance":0.0003249489073535091,"temperature":25.0},{"current":1.1,"inductance":0.00032378287610028926,"temperature":25.0},{"current":1.2,"inductance":0.0003219814865803041,"temperature":25.0},{"current":1.3,"inductance":0.0003197413999591209,"temperature":25.0},{"current":1.4,"inductance":0.0003166384123053427,"temperature":25.0},{"current":1.5,"inductance":0.00031224452916623713,"temperature":25.0},{"current":1.6,"inductance":0.00030562683635049074,"temperature":25.0},{"current":1.7,"inductance":0.00029569756572179454,"temperature":25.0},{"current":1.8,"inductance":0.000281053221014082,"temperature":25.0},{"current":1.9,"inductance":0.0002611161936679368,"temperature":25.0},{"current":2.0,"inductance":0.0002331693488039749,"temperature":25.0},{"current":2.1,"inductance":0.00019378170718729418,"temperature":25.0},{"current":2.2,"inductance":0.00014585413249595022,"temperature":25.0},{"current":2.3,"inductance":0.00011077965821119112,"temperature":25.0},{"current":2.4,"inductance":9.254152022878252e-05,"temperature":25.0},{"current":2.5,"inductance":8.320320302430892e-05,"temperature":25.0}]}],"provenance":[{"source":"distributor","sourceName":"datasheet via Mouser listing","sourceUrl":"https://www.mouser.com/datasheet/3/995/1/do5022p.pdf"},{"source":"manufacturerParametric","sourceName":"Coilcraft parametric search","retrievedDate":"2026-07-21","fields":["mechanical.height","mechanical.length","mechanical.width"]},{"source":"manufacturerParametric","sourceName":"Coilcraft Power Inductor Finder (L vs DC bias)","sourceUrl":"https://www.coilcraft.com/en-us/products/power/unshielded-inductors/ferrite-drum-surface-mount/do/do5022p/do5022p-334/","retrievedDate":"2026-11-03","fields":["electrical.inductancePoints"],"verification":"valuesReadFromSource","verificationDate":"2026-11-03","verificationMethod":"Typical inductance normalised to nominal vs DC bias current, 25 degC ambient; series data for the tool part DO5022P-334"}],"mechanical":{"length":{"nominal":0.01854},"width":{"nominal":0.01524},"height":{"nominal":0.00711}}}},"distributorsInfo":[{"name":"Mouser","reference":"994-DO5022P-334MLD","link":"https://www.mouser.es/ProductDetail/Coilcraft/DO5022P-334MLD?qs=zCSbvcPd3pb4sas6YUSpOQ%3D%3D","cost":{"value":2.8,"currency":"USD"},"quantity":937,"updatedAt":"2026-04-08"}]}})KREC";
json spec(const char* line) {
    auto r = kelvin::extract_magnetic(real_mag(line));
    REQUIRE(r.has_value());
    return mag_spec_xref(*r);
}
json one(const json& orig, const json& cand) {
    kelvin::crossref::Options opt;
    auto r = kelvin::crossref::cross_reference("magnetic", orig, json::array({cand}), opt);
    REQUIRE(r["candidates"].size() == 1);
    return r["candidates"][0];
}
}  // namespace footprint_both_unstated

// Qarlos bench 20575296: ELC09D331DFN (Panasonic) -> SRN6045TA-331K (Bourns). Neither record
// states a land or a package; the substitute was capped at minor_review for a gap that is the
// catalogue's, identical for every candidate.
TEST_CASE("footprint stated by neither record: UNVERIFIED and penalised, not capped",
          "[qarlos][crossref][footprint][footprint-both-unstated]") {
    using namespace footprint_both_unstated;
    const json o = spec(kELC09D331DFN), s = spec(kSRN6045TA_331K);
    REQUIRE(o["case_code"] == "");
    REQUIRE(s["case_code"] == "");
    REQUIRE(o["length_m"].is_null());
    REQUIRE(s["length_m"].is_null());
    const json c = one(o, s);
    CHECK(c["footprint"] == "unknown");
    CHECK(verdict_of(c, "footprint") == "unverified");
    CHECK(c["penalty"].get<double>() >= kelvin::crossref::kUnknownDimPenalty - 1e-9);
    // owner 2026-11-13 (Y2): the original states no saturation current, so every candidate is
    // capped at minor_review by that rule. The cap comes from it and from nothing else: its note
    // is the only note naming a cap, and no footprint note is emitted (neither record states a
    // land or a package, so the footprint gap stays uncapped as before).
    CHECK(c["grade"] == "minor_review");
    CHECK(has_note(c, std::string("the original's record states no saturation current") +
                          kY2CapNote));
    CHECK(count_notes(c, "capped") == 1);
    CHECK(count_notes(c, "footprint") == 0);
}

// Boundary: ONE record states the land or the package, so the gap is one-sided and keeps its
// minor_review cap.
TEST_CASE("footprint stated by one record only keeps its cap",
          "[qarlos][crossref][footprint][footprint-both-unstated]") {
    using namespace footprint_both_unstated;
    const json o = spec(kELC09D331DFN);
    // DO5022P-334MLD (Coilcraft) states an 18.54 x 15.24 mm body; the original states nothing.
    const json d = spec(kDO5022P_334MLD);
    REQUIRE(d["length_m"].is_number());
    const json c = one(o, d);
    CHECK(c["footprint"] == "unknown");
    CHECK(verdict_of(c, "footprint") == "unverified");
    // Owner decision 2026-11-13 (N1b): the original states no land, so no candidate is capped.
    // owner 2026-11-13 (Y2): the original states no saturation current, so the candidate is
    // capped at minor_review by that rule — not by its footprint: the Y2 note is the only note
    // naming a cap, and the footprint note is the uncapped N1b one ("footprint fit is
    // UNVERIFIED, confirm the pads"), which names no cap.
    CHECK(c["grade"] == "minor_review");
    CHECK(has_note(c, std::string("the original's record states no saturation current") +
                          kY2CapNote));
    CHECK(count_notes(c, "capped") == 1);
    CHECK(has_note(c, "the original's record states no land dimensions"));
    // The pair above with a package stated on the original only (the field set here, not
    // taken from the record): one-sided again, capped.
    json oc = o;
    oc["case_code"] = "1210";
    const json p = one(oc, spec(kSRN6045TA_331K));
    CHECK(p["footprint"] == "unknown");
    CHECK(p["grade"] == "minor_review");
}

// ── Owner decisions 2026-11-13: timing technology crossings ──────────────────
// Every record below is the REAL TAS timing_devices.ndjson line (TAS 9cb6cf8, distributorsInfo
// dropped), run through the extractor, then projected to the spec web/src/crossref.js builds
// for a timing row (base() + the timing spec).
namespace timing_tech {
// timing_devices.ndjson line 7619: ASDM1-10.000MHZ-LC-T
const char* kASDM1_10_000MHZ_LC_T = R"KREC({"timeBase":{"oscillator":{"manufacturerInfo":{"name":"Abracon","reference":"ASDM1-10.000MHZ-LC-T","status":"production","series":"ASDM","datasheetInfo":{"part":{"partNumber":"ASDM1-10.000MHZ-LC-T","series":"ASDM","package":"2520 4-SMD","case":"2520 4-SMD"},"electrical":{"technology":"mems","frequency":10000000.0,"frequencyStability":4.9999999999999996e-05,"outputType":"cmos","supply":{"minimumSupplyVoltage":3.3,"maximumSupplyVoltage":3.3,"currentConsumption":0.015},"enableFunction":"standby"},"provenance":[{"source":"manufacturerParametric","sourceName":"Abracon parametric search","sourceUrl":"https://abracon.com/Oscillators/ASDM.pdf","retrievedDate":"2026-07-03","fields":["electrical.technology","electrical.frequency","electrical.frequencyStability","electrical.outputType","electrical.supply","electrical.enableFunction"],"verification":"seriesConfirmed","verificationDate":"2026-10-09"}],"thermal":{"operatingTemperature":{"minimum":-40.0,"maximum":85.0}}},"datasheetUrl":"https://abracon.com/Oscillators/ASDM.pdf"}}}})KREC";
// timing_devices.ndjson line 10892: ISM95-3251AH-10.000MHZ
const char* kISM95_3251AH_10_000MHZ = R"KREC({"timeBase":{"oscillator":{"manufacturerInfo":{"name":"ILSI","reference":"ISM95-3251AH-10.000MHZ","status":"production","series":"ISM95","datasheetInfo":{"part":{"partNumber":"ISM95-3251AH-10.000MHZ","series":"ISM95","package":"2520 4-SMD","case":"2520 4-SMD"},"electrical":{"technology":"crystalOscillator","frequency":10000000.0,"frequencyStability":2.4999999999999998e-05,"outputType":"cmos","supply":{"minimumSupplyVoltage":3.3,"maximumSupplyVoltage":3.3,"currentConsumption":0.02},"enableFunction":"standby"},"provenance":[{"source":"manufacturerParametric","sourceName":"Abracon parametric search","sourceUrl":"https://abracon.com/datasheets/ILSI/ISM95.pdf","retrievedDate":"2026-07-03","fields":["electrical.technology","electrical.frequency","electrical.frequencyStability","electrical.outputType","electrical.supply","electrical.enableFunction"],"verification":"seriesConfirmed","verificationDate":"2026-10-09"}],"thermal":{"operatingTemperature":{"minimum":-40.0,"maximum":85.0}}},"datasheetUrl":"https://abracon.com/datasheets/ILSI/ISM95.pdf"}}}})KREC";
// timing_devices.ndjson line 10528: EB13E2C2H-48.000M TR
const char* kEB13E2C2H_48_000M_TR = R"KREC({"timeBase":{"oscillator":{"manufacturerInfo":{"name":"Ecliptek","reference":"EB13E2C2H-48.000M TR","status":"production","series":"EB13E2","datasheetInfo":{"part":{"partNumber":"EB13E2C2H-48.000M TR","series":"EB13E2","package":"5032 4-SMD","case":"5032 4-SMD"},"electrical":{"technology":"crystalOscillator","frequency":48000000.0,"frequencyStability":9.999999999999999e-05,"outputType":"cmos","supply":{"minimumSupplyVoltage":3.3,"maximumSupplyVoltage":3.3,"currentConsumption":0.006},"enableFunction":"standby"},"provenance":[{"source":"manufacturerParametric","sourceName":"Abracon parametric search","sourceUrl":"https://abracon.com/datasheets/Ecliptek/EB13E2.pdf","retrievedDate":"2026-07-03","fields":["electrical.technology","electrical.frequency","electrical.frequencyStability","electrical.outputType","electrical.supply","electrical.enableFunction"],"verification":"seriesConfirmed","verificationDate":"2026-10-09"}],"thermal":{"operatingTemperature":{"minimum":-20.0,"maximum":70.0}}},"datasheetUrl":"https://abracon.com/datasheets/Ecliptek/EB13E2.pdf"}}}})KREC";
// timing_devices.ndjson line 8692: ASFLMB-48.000MHZ-LC-T
const char* kASFLMB_48_000MHZ_LC_T = R"KREC({"timeBase":{"oscillator":{"manufacturerInfo":{"name":"Abracon","reference":"ASFLMB-48.000MHZ-LC-T","status":"production","series":"ASFLMB","datasheetInfo":{"part":{"partNumber":"ASFLMB-48.000MHZ-LC-T","series":"ASFLMB","package":"5032 4-SMD","case":"5032 4-SMD"},"electrical":{"technology":"mems","frequency":48000000.0,"frequencyStability":4.9999999999999996e-05,"outputType":"cmos","supply":{"minimumSupplyVoltage":1.8,"maximumSupplyVoltage":3.3,"currentConsumption":0.015},"enableFunction":"standby"},"provenance":[{"source":"manufacturerParametric","sourceName":"Abracon parametric search","sourceUrl":"https://abracon.com/Oscillators/ASFLMB.pdf","retrievedDate":"2026-07-03","fields":["electrical.technology","electrical.frequency","electrical.frequencyStability","electrical.outputType","electrical.supply","electrical.enableFunction"],"verification":"seriesConfirmed","verificationDate":"2026-10-09"}],"thermal":{"operatingTemperature":{"minimum":-40.0,"maximum":85.0}}},"datasheetUrl":"https://abracon.com/Oscillators/ASFLMB.pdf"}}}})KREC";
// timing_devices.ndjson line 10952: MSH302548AH-50.000MHZ-T3
const char* kMSH302548AH_50_000MHZ_T3 = R"KREC({"timeBase":{"oscillator":{"manufacturerInfo":{"name":"MMD","reference":"MSH302548AH-50.000MHZ-T3","status":"production","series":"MSH","datasheetInfo":{"part":{"partNumber":"MSH302548AH-50.000MHZ-T3","series":"MSH","package":"3225 4-SMD","case":"3225 4-SMD"},"electrical":{"technology":"crystalOscillator","frequency":50000000.0,"frequencyStability":2.4999999999999998e-05,"outputType":"cmos","supply":{"minimumSupplyVoltage":3.3,"maximumSupplyVoltage":3.3,"currentConsumption":0.035},"enableFunction":"outputEnable"},"provenance":[{"source":"manufacturerParametric","sourceName":"Abracon parametric search","sourceUrl":"https://abracon.com/datasheets/MMD/MSH.pdf","retrievedDate":"2026-07-03","fields":["electrical.technology","electrical.frequency","electrical.frequencyStability","electrical.outputType","electrical.supply","electrical.enableFunction"],"verification":"seriesConfirmed","verificationDate":"2026-10-09"}],"thermal":{"operatingTemperature":{"minimum":-40.0,"maximum":85.0}}},"datasheetUrl":"https://abracon.com/datasheets/MMD/MSH.pdf"}}}})KREC";
// timing_devices.ndjson line 9592: ATX-H11-E-50.000MHZ-F25
const char* kATX_H11_E_50_000MHZ_F25 = R"KREC({"timeBase":{"oscillator":{"manufacturerInfo":{"name":"Abracon","reference":"ATX-H11-E-50.000MHZ-F25","status":"production","series":"ATX-H11","datasheetInfo":{"part":{"partNumber":"ATX-H11-E-50.000MHZ-F25","series":"ATX-H11","package":"3225 4-SMD","case":"3225 4-SMD"},"electrical":{"technology":"tcxo","frequency":50000000.0,"frequencyStability":2.4999999999999998e-06,"outputType":"cmos","supply":{"minimumSupplyVoltage":3.3,"maximumSupplyVoltage":3.3,"currentConsumption":0.007},"enableFunction":"outputEnable"},"provenance":[{"source":"manufacturerParametric","sourceName":"Abracon parametric search","sourceUrl":"https://abracon.com/datasheets/ATX-H11.pdf","retrievedDate":"2026-07-03","fields":["electrical.technology","electrical.frequency","electrical.frequencyStability","electrical.outputType","electrical.supply","electrical.enableFunction"],"verification":"seriesConfirmed","verificationDate":"2026-10-09"}],"thermal":{"operatingTemperature":{"minimum":-40.0,"maximum":85.0}}},"datasheetUrl":"https://abracon.com/datasheets/ATX-H11.pdf"}}}})KREC";
// timing_devices.ndjson line 6081: ABLNO-V-155.520MHZ-T2
const char* kABLNO_V_155_520MHZ_T2 = R"KREC({"timeBase":{"oscillator":{"manufacturerInfo":{"name":"Abracon","reference":"ABLNO-V-155.520MHZ-T2","status":"production","series":"ABLNO-V","datasheetInfo":{"part":{"partNumber":"ABLNO-V-155.520MHZ-T2","series":"ABLNO-V","package":"14x9 4-SMD","case":"14x9 4-SMD"},"electrical":{"technology":"vcxo","frequency":155520000.0,"frequencyStability":1.8e-05,"outputType":"cmos","supply":{"minimumSupplyVoltage":3.3,"maximumSupplyVoltage":3.3,"currentConsumption":0.04},"pullRange":9.999999999999999e-06,"rmsPhaseJitter":1e-13,"enableFunction":"none"},"provenance":[{"source":"manufacturerParametric","sourceName":"Abracon parametric search","sourceUrl":"https://abracon.com/Precisiontiming/ABLNO.pdf","retrievedDate":"2026-07-03","fields":["electrical.technology","electrical.frequency","electrical.frequencyStability","electrical.outputType","electrical.supply","electrical.pullRange","electrical.rmsPhaseJitter","electrical.enableFunction"],"verification":"citationOnly","verificationDate":"2026-10-09"}],"thermal":{"operatingTemperature":{"minimum":-40.0,"maximum":85.0}}},"datasheetUrl":"https://abracon.com/Precisiontiming/ABLNO.pdf"}}}})KREC";
// timing_devices.ndjson line 6046: ABLNO-155.520MHZ
const char* kABLNO_155_520MHZ = R"KREC({"timeBase":{"oscillator":{"manufacturerInfo":{"name":"Abracon","reference":"ABLNO-155.520MHZ","status":"production","series":"ABLNO","datasheetInfo":{"part":{"partNumber":"ABLNO-155.520MHZ","series":"ABLNO","package":"14x9 4-SMD","case":"14x9 4-SMD"},"electrical":{"technology":"crystalOscillator","frequency":155520000.0,"frequencyStability":1.8e-05,"outputType":"cmos","supply":{"minimumSupplyVoltage":3.3,"maximumSupplyVoltage":3.3,"currentConsumption":0.04},"enableFunction":"none"},"provenance":[{"source":"manufacturerParametric","sourceName":"Abracon parametric search","sourceUrl":"https://abracon.com/Precisiontiming/ABLNO.pdf","retrievedDate":"2026-07-03","fields":["electrical.technology","electrical.frequency","electrical.frequencyStability","electrical.outputType","electrical.supply","electrical.enableFunction"],"verification":"seriesConfirmed","verificationDate":"2026-10-09"}],"thermal":{"operatingTemperature":{"minimum":-40.0,"maximum":85.0}}},"datasheetUrl":"https://abracon.com/Precisiontiming/ABLNO.pdf"}}}})KREC";
// timing_devices.ndjson line 9054: AST3TQ-10.000MHZ-1-T2
const char* kAST3TQ_10_000MHZ_1_T2 = R"KREC({"timeBase":{"oscillator":{"manufacturerInfo":{"name":"Abracon","reference":"AST3TQ-10.000MHZ-1-T2","status":"production","series":"AST3TQ","datasheetInfo":{"part":{"partNumber":"AST3TQ-10.000MHZ-1-T2","series":"AST3TQ","package":"7050 4-SMD","case":"7050 4-SMD"},"electrical":{"technology":"tcxo","frequency":10000000.0,"frequencyStability":1e-07,"outputType":"cmos","supply":{"minimumSupplyVoltage":3.3,"maximumSupplyVoltage":3.3,"currentConsumption":0.0085},"rmsPhaseJitter":1.3000000000000001e-12,"enableFunction":"none"},"provenance":[{"source":"manufacturerParametric","sourceName":"Abracon parametric search","sourceUrl":"https://abracon.com/Oscillators/AST3TQ.pdf","retrievedDate":"2026-07-03","fields":["electrical.technology","electrical.frequency","electrical.frequencyStability","electrical.outputType","electrical.supply","electrical.rmsPhaseJitter","electrical.enableFunction"],"verification":"seriesConfirmed","verificationDate":"2026-10-09"}],"thermal":{"operatingTemperature":{"minimum":-40.0,"maximum":85.0}}},"datasheetUrl":"https://abracon.com/Oscillators/AST3TQ.pdf"}}}})KREC";
// timing_devices.ndjson line 587: NE555
const char* kNE555 = R"KREC({"timeBase":{"timer":{"manufacturerInfo":{"name":"Texas Instruments","reference":"NE555","status":"production","datasheetUrl":"https://www.ti.com/lit/gpn/NE555","datasheetInfo":{"part":{"partNumber":"NE555","package":"PDIP"},"electrical":{"technology":"bipolar555","numberOfChannels":1,"supply":{"minimumSupplyVoltage":4.5,"maximumSupplyVoltage":16.0,"currentConsumption":0.002}},"provenance":[{"source":"manufacturerParametric","sourceName":"Texas Instruments parametric search","sourceUrl":"https://www.ti.com/product/NE555","retrievedDate":"2026-07-03","fields":["part.partNumber","electrical.technology","electrical.numberOfChannels","electrical.supply"],"verification":"partNamed","verificationDate":"2026-10-09"}],"thermal":{"operatingTemperature":{"minimum":0.0,"maximum":70.0}}}}}}})KREC";
// timing_devices.ndjson line 588: SA555
const char* kSA555 = R"KREC({"timeBase":{"timer":{"manufacturerInfo":{"name":"Texas Instruments","reference":"SA555","status":"production","datasheetUrl":"https://www.ti.com/lit/gpn/SA555","datasheetInfo":{"part":{"partNumber":"SA555","package":"PDIP"},"electrical":{"technology":"bipolar555","numberOfChannels":1,"supply":{"minimumSupplyVoltage":4.5,"maximumSupplyVoltage":16.0,"currentConsumption":0.002}},"provenance":[{"source":"manufacturerParametric","sourceName":"Texas Instruments parametric search","sourceUrl":"https://www.ti.com/product/SA555","retrievedDate":"2026-07-03","fields":["part.partNumber","electrical.technology","electrical.numberOfChannels","electrical.supply"],"verification":"partNamed","verificationDate":"2026-10-09"}],"thermal":{"operatingTemperature":{"minimum":-40.0,"maximum":85.0}}}}}}})KREC";
// timing_devices.ndjson line 590: TLC555
const char* kTLC555 = R"KREC({"timeBase":{"timer":{"manufacturerInfo":{"name":"Texas Instruments","reference":"TLC555","status":"production","datasheetUrl":"https://www.ti.com/lit/gpn/TLC555","datasheetInfo":{"part":{"partNumber":"TLC555","package":"PDIP"},"electrical":{"technology":"cmos555","numberOfChannels":1,"supply":{"minimumSupplyVoltage":2.0,"maximumSupplyVoltage":15.0,"currentConsumption":0.00018}},"provenance":[{"source":"manufacturerParametric","sourceName":"Texas Instruments parametric search","sourceUrl":"https://www.ti.com/product/TLC555","retrievedDate":"2026-07-03","fields":["part.partNumber","electrical.technology","electrical.numberOfChannels","electrical.supply"],"verification":"partNamed","verificationDate":"2026-10-09"}],"thermal":{"operatingTemperature":{"minimum":-40.0,"maximum":125.0}}}}}}})KREC";

json spec(const char* line) {
    auto r = kelvin::extract_timing(json::parse(line));
    REQUIRE(r.has_value());
    auto nz = [](double v) { return std::isnan(v) || !(v > 0) ? json(nullptr) : json(v); };
    auto raw = [](double v) { return std::isnan(v) ? json(nullptr) : json(v); };
    auto str_or_null = [](const std::string& s) { return s.empty() ? json(nullptr) : json(s); };
    const json cl = nz(r->load_capacitance);
    return json{{"mpn", r->mpn},
                {"length_m", nz(r->length_m)}, {"width_m", nz(r->width_m)},
                {"height_m", nz(r->height_m)}, {"case_code", r->case_code}, {"mount", r->mount},
                {"lead_pitch_m", nz(r->lead_pitch_m)}, {"is_production", r->is_production},
                {"lifecycle_status", r->status.empty() ? json(nullptr) : json(r->status)},
                {"provenance_retracted", r->provenance_retracted},
                {"provenance_inferred_only", r->provenance_inferred_only},
                {"box_axes_ambiguous", r->box_axes_ambiguous},
                {"subtype", r->device_type}, {"technology", r->technology},
                {"device_type", r->device_type}, {"frequency", nz(r->frequency)},
                {"load_capacitance", cl},
                {"load_capacitance_pF", cl.is_null() ? json(nullptr) : json(r->load_capacitance * 1e12)},
                {"built_in_capacitance", nz(r->built_in_capacitance)}, {"esr", nz(r->esr)},
                {"output_type", str_or_null(r->output_type)}, {"mode", str_or_null(r->mode)},
                {"enable_function", str_or_null(r->enable_function)},
                {"supply_min_V", nz(r->vsupply_min)}, {"supply_max_V", nz(r->vsupply_max)},
                {"tolerance_ppm", std::isnan(r->frequency_tolerance) ? json(nullptr)
                                                                    : json(r->frequency_tolerance * 1e6)},
                {"stability_ppm", std::isnan(r->frequency_stability) ? json(nullptr)
                                                                    : json(r->frequency_stability * 1e6)},
                {"temp_min_C", raw(r->temp_min_c)}, {"temp_max_C", raw(r->temp_max_c)}};
}
json one(const char* orig, const char* cand) {
    auto r = kelvin::crossref::cross_reference("timeBase", spec(orig), json::array({spec(cand)}));
    REQUIRE(r["candidates"].size() == 1);
    return r["candidates"][0];
}
}  // namespace timing_tech

TEST_CASE("timing technology: MEMS and quartz XO cross at major_review, both directions",
          "[qarlos][crossref][timing][timing-tech]") {
    using namespace timing_tech;
    // ASDM1-10.000MHZ-LC-T (Abracon, MEMS, 10 MHz, CMOS, standby, 2520) -> ISM95-3251AH-10.000MHZ
    // (ILSI, quartz XO, 10 MHz, CMOS, standby, 2520). It was rejected as "an identity parameter
    // differs"; every other axis of the pair passes.
    const json c = one(kASDM1_10_000MHZ_LC_T, kISM95_3251AH_10_000MHZ);
    CHECK(c["status"] != "no_substitute");
    CHECK(verdict_of(c, "technology") == "warn");
    CHECK(c["grade"] == "major_review");
    CHECK(has_note(c, "technology differs: the original is a MEMS oscillator, the substitute a "
                      "quartz crystal oscillator (XO)"));
    CHECK(has_note(c, "jitter / phase noise, shock and vibration tolerance, aging and start-up "
                      "behaviour differ"));
    for (const auto& p : c["params"])
        if (p["name"] != "technology") CHECK(p["verdict"] != "fail");
    // The reverse direction: EB13E2C2H-48.000M TR (Ecliptek, quartz XO, 48 MHz, 5032) ->
    // ASFLMB-48.000MHZ-LC-T (Abracon, MEMS, 48 MHz, 5032).
    const json r = one(kEB13E2C2H_48_000M_TR, kASFLMB_48_000MHZ_LC_T);
    CHECK(r["status"] != "no_substitute");
    CHECK(verdict_of(r, "technology") == "warn");
    CHECK(r["grade"] == "major_review");
    CHECK(has_note(r, "technology differs: the original is a quartz crystal oscillator (XO), the "
                      "substitute a MEMS oscillator"));
}

TEST_CASE("timing technology: a TCXO is a minor_review upgrade for a quartz XO, one way only",
          "[qarlos][crossref][timing][timing-tech]") {
    using namespace timing_tech;
    // MSH302548AH-50.000MHZ-T3 (MMD, quartz XO, 50 MHz, +/-25 ppm, 3225) ->
    // ATX-H11-E-50.000MHZ-F25 (Abracon, TCXO, 50 MHz, +/-2.5 ppm, 3225).
    const json c = one(kMSH302548AH_50_000MHZ_T3, kATX_H11_E_50_000MHZ_F25);
    CHECK(c["status"] != "no_substitute");
    CHECK(verdict_of(c, "technology") == "warn");
    CHECK(c["grade"] == "minor_review");
    CHECK(c["direction"] == "upgrade");
    CHECK(verdict_of(c, "stability_ppm") == "pass");  // stability keeps its own comparison
    CHECK(has_note(c, "technology differs: a TCXO offered for a quartz crystal oscillator (XO)"));
    CHECK(has_note(c, "its supply current is not compared here"));
    // The other way round stays excluded: the XO for the TCXO original.
    const json x = one(kATX_H11_E_50_000MHZ_F25, kMSH302548AH_50_000MHZ_T3);
    CHECK(x["status"] == "no_substitute");
    CHECK(verdict_of(x, "technology") == "fail");
    // A TCXO for a MEMS original is not covered by either decision: strict identity.
    // ASDM1-10.000MHZ-LC-T (MEMS, 10 MHz) -> AST3TQ-10.000MHZ-1-T2 (Abracon, TCXO, 10 MHz).
    const json m = one(kASDM1_10_000MHZ_LC_T, kAST3TQ_10_000MHZ_1_T2);
    CHECK(m["status"] == "no_substitute");
    CHECK(verdict_of(m, "technology") == "fail");
}

// Qarlos r22 seed 30000906: ASDAIG-48.000MHZ-X-K-T (Abracon XO, 13 mA) -> 7N48071001 (TXC TCXO,
// 10 mA). The TCXO note said "at a higher supply current" although the records state a LOWER
// one; the row carries no supply current, so the note must not claim a direction at all.
namespace timing_tech {
const char* kASDAIG_48_000MHZ_X_K_T = R"KREC({"timeBase":{"oscillator":{"manufacturerInfo":{"name":"Abracon","reference":"ASDAIG-48.000MHZ-X-K-T","status":"production","series":"ASDAIG","datasheetInfo":{"part":{"partNumber":"ASDAIG-48.000MHZ-X-K-T","series":"ASDAIG","package":"2520 4-SMD","case":"2520 4-SMD"},"electrical":{"technology":"crystalOscillator","frequency":48000000.0,"frequencyStability":2.9999999999999997e-05,"outputType":"cmos","supply":{"minimumSupplyVoltage":3.3,"maximumSupplyVoltage":3.3,"currentConsumption":0.013000000000000001},"rmsPhaseJitter":5e-13,"enableFunction":"standby"},"provenance":[{"source":"manufacturerParametric","sourceName":"Abracon parametric search","sourceUrl":"https://abracon.com/AIGOscillators/ASDAIG.pdf","retrievedDate":"2026-07-03","fields":["electrical.technology","electrical.frequency","electrical.frequencyStability","electrical.outputType","electrical.supply","electrical.rmsPhaseJitter","electrical.enableFunction"],"verification":"seriesConfirmed","verificationDate":"2026-10-09"}],"thermal":{"operatingTemperature":{"minimum":-40.0,"maximum":105.0}}},"datasheetUrl":"https://abracon.com/AIGOscillators/ASDAIG.pdf"}}}})KREC";
const char* k7N48071001 = R"KREC({"timeBase":{"oscillator":{"manufacturerInfo":{"name":"TXC CORPORATION","reference":"7N48071001","datasheetInfo":{"part":{"partNumber":"7N48071001","package":"10-SMD, No Lead"},"electrical":{"technology":"tcxo","frequency":48000000.0,"outputType":"cmos","supply":{"minimumSupplyVoltage":3.3,"maximumSupplyVoltage":3.3,"currentConsumption":0.01}},"provenance":[{"source":"distributor","sourceName":"Digi-Key Product Search v3","retrievedDate":"2026-07-03","verification":"partNamed","verificationDate":"2026-10-09"}],"thermal":{"operatingTemperature":{"minimum":-40.0,"maximum":105.0}}},"datasheetUrl":"https://mm.digikey.com/Volume0/opasdata/d220001/medias/docus/5064/7N48071001.pdf","series":"7N"}}}})KREC";
}  // namespace timing_tech

TEST_CASE("qarlos r22: the TCXO-for-XO note claims no supply-current direction",
          "[qarlos][crossref][timing][timing-tech]") {
    using namespace timing_tech;
    const json c = one(kASDAIG_48_000MHZ_X_K_T, k7N48071001);
    CHECK(has_note(c, "technology differs: a TCXO offered for a quartz crystal oscillator (XO)"));
    CHECK(has_note(c, "its supply current is not compared here, so confirm the rail's current "
                      "budget"));
    CHECK_FALSE(has_note(c, "higher supply current"));
}

// Qarlos r20 seed 28744158: AVTX-13-E-40.000MHZ-E05 (Abracon TCXO, +/-0.5 ppm) ->
// ECS-TXO-25CSMV-400-AN-TR (ECS TCXO, no stability on record) read 'upgrade' on its wider
// supply and temperature ranges alone. Stability unstated stays a secondary axis (no cap), but
// the direction is 'unknown': the accuracy the TCXO exists for was never compared.
namespace timing_tech {
const char* kAVTX_13_E_40_000MHZ_E05 = R"KREC({"timeBase":{"oscillator":{"manufacturerInfo":{"name":"Abracon","reference":"AVTX-13-E-40.000MHZ-E05","status":"production","series":"AVTX-13","datasheetInfo":{"part":{"partNumber":"AVTX-13-E-40.000MHZ-E05","series":"AVTX-13","package":"2016 4-SMD","case":"2016 4-SMD"},"electrical":{"technology":"tcxo","frequency":40000000.0,"frequencyStability":5e-07,"outputType":"clippedSine","supply":{"minimumSupplyVoltage":3.3,"maximumSupplyVoltage":3.3,"currentConsumption":0.0025},"enableFunction":"none"},"provenance":[{"source":"manufacturerParametric","sourceName":"Abracon parametric search","sourceUrl":"https://abracon.com/datasheets/AVTX-13.pdf","retrievedDate":"2026-07-03","fields":["electrical.technology","electrical.frequency","electrical.frequencyStability","electrical.outputType","electrical.supply","electrical.enableFunction"],"verification":"seriesConfirmed","verificationDate":"2026-10-09"}],"thermal":{"operatingTemperature":{"minimum":-30.0,"maximum":85.0}}},"datasheetUrl":"https://abracon.com/datasheets/AVTX-13.pdf"}}}})KREC";
const char* kECS_TXO_25CSMV_400_AN_TR = R"KREC({"timeBase":{"oscillator":{"manufacturerInfo":{"name":"ECS Inc.","reference":"ECS-TXO-25CSMV-400-AN-TR","datasheetInfo":{"part":{"partNumber":"ECS-TXO-25CSMV-400-AN-TR","package":"4-SMD, No Lead"},"electrical":{"technology":"tcxo","frequency":40000000.0,"outputType":"clippedSine","supply":{"minimumSupplyVoltage":1.7,"maximumSupplyVoltage":3.465,"currentConsumption":0.0025}},"provenance":[{"source":"distributor","sourceName":"Digi-Key Product Search v3","retrievedDate":"2026-07-02","verification":"citationOnly","verificationDate":"2026-10-09"}],"thermal":{"operatingTemperature":{"minimum":-40.0,"maximum":85.0}}},"datasheetUrl":"https://ecsxtal.com/store/pdf/ECS-TXO-25CSMV.pdf","series":"ECS-TXO-25CSMV MultiVolt\u2122"}}}})KREC";
}  // namespace timing_tech

TEST_CASE("qarlos r20: a TCXO with no stated stability is not an 'upgrade'",
          "[qarlos][crossref][timing][timing-tech]") {
    using namespace timing_tech;
    const json c = one(kAVTX_13_E_40_000MHZ_E05, kECS_TXO_25CSMV_400_AN_TR);
    CHECK(c["status"] != "no_substitute");
    CHECK(verdict_of(c, "stability_ppm") == "unverified");
    CHECK(has_note(c, "the original's frequency stability is +/-0.5 ppm; the substitute's record "
                      "states none"));
    CHECK(c["direction"] == "unknown");
    // Owner 2026-11-13 (S2) replaced the secondary-axis grade this line pinned (minor_review):
    // for a TCXO original that states its stability, stability is a PRIMARY axis.
    CHECK(c["grade"] == "major_review");
}

// Owner 2026-11-13 (S2): TCXO stability is a primary axis. The same real pair as above, read
// for the grade: a TCXO substitute that states no stability for a TCXO original that states
// one is capped at major_review (it was note-only, minor_review). Plain XOs are unchanged.
namespace timing_tech {
// timing_devices.ndjson line 7323: ASAK-32.768KHZ-LRS-T (Abracon XO, 32.768 kHz, stability stated)
const char* kASAK_32_768KHZ_LRS_T = R"KREC({"timeBase":{"oscillator":{"manufacturerInfo":{"name":"Abracon","reference":"ASAK-32.768KHZ-LRS-T","status":"production","series":"ASAK","datasheetInfo":{"part":{"partNumber":"ASAK-32.768KHZ-LRS-T","series":"ASAK","package":"2016 4-SMD","case":"2016 4-SMD"},"electrical":{"technology":"crystalOscillator","frequency":32768.0,"frequencyStability":2.4999999999999998e-05,"outputType":"cmos","supply":{"minimumSupplyVoltage":3.3,"maximumSupplyVoltage":3.3,"currentConsumption":0.00024},"enableFunction":"standby"},"provenance":[{"source":"manufacturerParametric","sourceName":"Abracon parametric search","sourceUrl":"https://abracon.com/Oscillators/ASAK.pdf","retrievedDate":"2026-07-03","fields":["electrical.technology","electrical.frequency","electrical.frequencyStability","electrical.outputType","electrical.supply","electrical.enableFunction"],"verification":"seriesConfirmed","verificationDate":"2026-10-09"}],"thermal":{"operatingTemperature":{"minimum":-40.0,"maximum":85.0}}},"datasheetUrl":"https://abracon.com/Oscillators/ASAK.pdf"}}}})KREC";
// timing_devices.ndjson line 8937: ASH5KW-32.768KHZ-L-T (Abracon XO, 32.768 kHz, no stability)
const char* kASH5KW_32_768KHZ_L_T = R"KREC({"timeBase":{"oscillator":{"manufacturerInfo":{"name":"Abracon","reference":"ASH5KW-32.768KHZ-L-T","status":"production","series":"ASH5KW","datasheetInfo":{"part":{"partNumber":"ASH5KW-32.768KHZ-L-T","series":"ASH5KW","package":"1610 4-SMD","case":"1610 4-SMD"},"electrical":{"technology":"crystalOscillator","frequency":32768.0,"outputType":"cmos","supply":{"minimumSupplyVoltage":1.6,"maximumSupplyVoltage":5.5,"currentConsumption":0.0018000000000000002},"enableFunction":"standby"},"provenance":[{"source":"manufacturerParametric","sourceName":"Abracon parametric search","sourceUrl":"https://abracon.com/datasheets/ASH5KW.pdf","retrievedDate":"2026-07-03","fields":["electrical.technology","electrical.frequency","electrical.outputType","electrical.supply","electrical.enableFunction"],"verification":"seriesConfirmed","verificationDate":"2026-10-09"},{"source":"manufacturerDatasheet","sourceName":"Abracon ASH5KW datasheet","sourceUrl":"https://abracon.com/datasheets/ASH5KW.pdf","retrievedDate":"2026-11-09","fields":["electrical.supply"],"verification":"seriesConfirmed","verificationDate":"2026-11-09","verificationMethod":"Electrical characteristics table of the ASH5KW datasheet prints Supply Voltage (Vdd) 1.6 to 5.5 V as one continuous range for the series; compared with the stored zero-width supply 1.6 V = 1.6 V (the stored value equals the printed minimum)"}],"thermal":{"operatingTemperature":{"minimum":-40.0,"maximum":85.0}}},"datasheetUrl":"https://abracon.com/datasheets/ASH5KW.pdf"}}}})KREC";
}  // namespace timing_tech

TEST_CASE("owner 2026-11-13 S2: TCXO stability unstated on a TCXO substitute caps major_review",
          "[qarlos][crossref][timing][timing-tech][dec-s2]") {
    using namespace timing_tech;
    const json c = one(kAVTX_13_E_40_000MHZ_E05, kECS_TXO_25CSMV_400_AN_TR);
    CHECK(c["status"] == "partial");
    CHECK(verdict_of(c, "stability_ppm") == "unverified");
    CHECK(c["grade"] == "major_review");
    // A plain XO original stating stability, an XO substitute stating none: still note-only.
    const json x = one(kASAK_32_768KHZ_LRS_T, kASH5KW_32_768KHZ_L_T);
    CHECK(x["status"] != "no_substitute");
    CHECK(verdict_of(x, "stability_ppm") == "unverified");
    CHECK(has_note(x, "the original's frequency stability is"));
    CHECK(x["grade"] != "major_review");
}

TEST_CASE("timing technology: every other pair stays a strict identity",
          "[qarlos][crossref][timing][timing-tech]") {
    using namespace timing_tech;
    // ABLNO-V-155.520MHZ-T2 (VCXO) -> ABLNO-155.520MHZ (fixed quartz XO), both Abracon,
    // 155.52 MHz, CMOS, 14x9: a VCXO's control voltage pin has no counterpart on a fixed XO.
    const json v = one(kABLNO_V_155_520MHZ_T2, kABLNO_155_520MHZ);
    CHECK(v["status"] == "no_substitute");
    CHECK(verdict_of(v, "technology") == "fail");
    CHECK_FALSE(has_note(v, "technology differs"));
    const json v2 = one(kABLNO_155_520MHZ, kABLNO_V_155_520MHZ_T2);
    CHECK(v2["status"] == "no_substitute");
}

TEST_CASE("timing technology: 555 timers are unchanged", "[qarlos][crossref][timing][timing-tech]") {
    using namespace timing_tech;
    // NE555 -> SA555 (both bipolar555, Texas Instruments): same technology, no frequency on
    // either record, compared as before; NE555 -> TLC555 (cmos555) stays rejected.
    const json n = spec(kNE555);
    REQUIRE(n["frequency"].is_null());
    REQUIRE(n["device_type"] == "timer");
    const json s = one(kNE555, kSA555);
    CHECK(s["status"] != "no_substitute");
    CHECK(verdict_of(s, "technology") == "pass");
    CHECK_FALSE(has_note(s, "technology differs"));
    const json c = one(kNE555, kTLC555);
    CHECK(c["status"] == "no_substitute");
    CHECK(verdict_of(c, "technology") == "fail");
}

// ── Qarlos r14-r16, group G (diode, MOSFET package aliases and gate rating) ──────────────
// r14 seed 25707017: onsemi's 'SMA-2' (1SMA5940BT3G) against 'DO-214AC (SMA)' (1SMA5940H) and
// r15 seed 26544849: onsemi's 'SOT-23 (TO-236) 2.90x1.30x1.00, 1.90P' (SZMMBZ5228BLT1G) against
// 'SOT-23' (BZX84-A3V9) were graded different_case. The onsemi datasheets of the SMA-2 / SMB-2
// parts print "SMA CASE 403D" / "SMB CASE 403A".
TEST_CASE("qarlos r14-r16: onsemi SMA-2 / SMB-2 and the body-suffixed SOT-23 name their outline",
          "[qarlos][crossref][dims][g-r14r16]") {
    using kelvin::crossref::canonical_diode_case;
    CHECK(canonical_diode_case("SMA-2") == canonical_diode_case("DO-214AC (SMA)"));
    CHECK(canonical_diode_case("SMB-2") == canonical_diode_case("SMB (DO-214AA)"));
    CHECK(canonical_diode_case("SOT-23 (TO-236) 2.90x1.30x1.00, 1.90P") ==
          canonical_diode_case("SOT-23"));
    CHECK(canonical_diode_case("SOT23") == canonical_diode_case("TO-236AB"));
    // Not folded in: onsemi's SMC-2 (no datasheet read), a suffix whose body is not the
    // registered outline's, a name outside every group, and the flat-lead SMA.
    CHECK(canonical_diode_case("SMC-2") != canonical_diode_case("SMC"));
    CHECK(canonical_diode_case("SOT-23 (TO-236) 2.90x1.60x1.00, 1.90P") !=
          canonical_diode_case("SOT-23"));
    CHECK(canonical_diode_case("SC-59-3 2.90x1.50x1.15, 1.90P") != canonical_diode_case("SOT-23"));
    CHECK(canonical_diode_case("SMA-FL") != canonical_diode_case("SMA"));

    // The two reported pairs, as their shard rows state them.
    json sma = zener("1SMA5940H", 43.0, 40.85, 45.15, 1.5);
    sma["case_code"] = "DO-214AC (SMA)";
    json sma2 = with_status(zener("1SMA5940BT3G", 43.0, std::nullopt, std::nullopt, 1.5), "production");
    sma2["case_code"] = "SMA-2";
    const json a =
        kelvin::crossref::cross_reference("diode", sma, json::array({sma2}))["candidates"][0];
    CHECK(a["footprint"] == "fits");
    CHECK_FALSE(has_note(a, "different package/case"));

    json sot = zener("SZMMBZ5228BLT1G", 3.9, std::nullopt, std::nullopt, 0.225);
    sot["case_code"] = "SOT-23 (TO-236) 2.90x1.30x1.00, 1.90P";
    json bzx = with_status(zener("BZX84-A3V9", 3.9, 3.86, 3.94, 0.25), "production");
    bzx["case_code"] = "SOT-23";
    const json b =
        kelvin::crossref::cross_reference("diode", sot, json::array({bzx}))["candidates"][0];
    CHECK(b["footprint"] == "fits");
    CHECK_FALSE(has_note(b, "different package/case"));
}

// Bench 20680025: BZV55-C5V6 (5.6 V, 5.2-6.0 V) -> 1N5233B (6.0 V, no band) was graded like the
// 5.6 V parts with its 7 % offset unmentioned. The note names it; the verdict is unchanged.
TEST_CASE("qarlos r14-r16: a zener inside the window but off the nominal is noted",
          "[qarlos][crossref][g-r14r16]") {
    json orig = zener("BZV55-C5V6", 5.6, 5.2, 6.0, 0.5);
    auto r = kelvin::crossref::cross_reference(
        "diode", orig,
        json::array({with_status(zener("1N5233B", 6.0, std::nullopt, std::nullopt, 0.5), "production"),
                     with_status(zener("1N5232B", 5.6, std::nullopt, std::nullopt, 0.5), "production")}));
    const json off = find_mpn(r, "1N5233B");
    CHECK(verdict_of(off, "zener_voltage") == "unverified");
    CHECK(has_note(off, "the substitute's Vz 6 V is +7.14 % from the original's 5.6 V"));
    const json same = find_mpn(r, "1N5232B");
    CHECK_FALSE(has_note(same, "the substitute's Vz"));
    CHECK(off["grade"] == same["grade"]);
}

// Bench 20276947: SiSS60DN (Vgs max 16 V) was 'upgrade' for IRFR8314 (20 V) beside a vgs_max
// WARN; bench 20575296: IPD60R280P7S (no Vgs max on record) had no verdict for TK290P60Y's 30 V.
TEST_CASE("qarlos r14-r16: MOSFET Vgs(max) lower is a regression, unstated is UNVERIFIED",
          "[qarlos][crossref][g-r14r16]") {
    json irfr = {{"mpn", "IRFR8314"}, {"vds", 30.0}, {"id", 179.0}, {"rds_on", 0.0022},
                 {"rds_on_vgs", 10.0}, {"qg", 3.6e-8}, {"vgs_max", 20.0},
                 {"channel", "nChannel"}, {"technology", "Si"}};
    json siss = {{"mpn", "SiSS60DN"}, {"lifecycle_status", "production"}, {"vds", 30.0}, {"id", 181.8}, {"rds_on", 0.00131},
                 {"qg", 2.59e-8}, {"coss", 1.785e-9}, {"vgs_threshold_max", 2.5},
                 {"vgs_max", 16.0}, {"channel", "nChannel"}, {"technology", "Si"}};
    const json c =
        kelvin::crossref::cross_reference("mosfet", irfr, json::array({siss}))["candidates"][0];
    CHECK(verdict_of(c, "vgs_max") == "warn");
    CHECK(c["direction"] != "upgrade");
    CHECK(has_note(c, "(16 V vs 20 V)"));

    json tk = {{"mpn", "TK290P60Y"}, {"vds", 600.0}, {"id", 11.5}, {"rds_on", 0.29},
               {"rds_on_vgs", 10.0}, {"qg", 2.5e-8}, {"vgs_threshold_max", 4.0},
               {"vgs_max", 30.0}, {"channel", "nChannel"}, {"technology", "Si"},
               {"case_code", "DPAK"}};
    json ipd = {{"mpn", "IPD60R280P7S"}, {"lifecycle_status", "production"}, {"vds", 600.0}, {"id", 12.0}, {"rds_on", 0.28},
                {"rds_on_vgs", 10.0}, {"qg", 1.8e-8}, {"vgs_threshold_max", 4.0},
                {"channel", "nChannel"}, {"technology", "Si"}, {"case_code", "DPAK"}};
    const json u =
        kelvin::crossref::cross_reference("mosfet", tk, json::array({ipd}))["candidates"][0];
    CHECK(verdict_of(u, "vgs_max") == "unverified");
    CHECK(has_note(u, "maximum gate-source voltage is 30 V; the substitute's record states none"));
    // A secondary axis stated on one side: noted, never capped (owner, 2026-11-09).
    CHECK(u["grade"] == "drop_in");
}


// ── Qarlos r14-r16 group H (2026-11-13) ──────────────────────────────────────
// Records are the REAL lines of tools/qarlos/bench/data-9cb6cf8 (TAS 9cb6cf8), distributorsInfo
// dropped, run through the real extractor and the spec block web/src/crossref.js builds.
namespace isat_both_unstated {
// magnetics.ndjson line 81403: IHSM5832ER151L
const char* kIHSM5832ER151L = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Vishay","reference":"IHSM5832ER151L","status":"production","family":"IHSM-5832","datasheetUrl":"https://www.vishay.com/docs/34020/ihsm-5832.pdf","datasheetInfo":{"part":{"partNumber":"IHSM5832ER151L","family":"IHSM-5832","description":"Power Inductors"},"electrical":[{"subtype":"inductor","inductance":{"nominal":0.00015},"dcResistance":{"maximum":0.609},"ratedCurrents":[0.82]}],"thermal":{"operatingTemperature":{"minimum":-55.0,"maximum":125.0}},"mechanical":{"mounting":"smt"},"provenance":[{"source":"manufacturerDatasheet","sourceName":"Vishay datasheet","sourceUrl":"https://www.vishay.com/docs/34020/ihsm-5832.pdf","retrievedDate":"2026-09-11","verification":"valuesReadFromSource","verificationDate":"2026-09-11","fields":["manufacturerInfo.reference","datasheetInfo.part.partNumber","datasheetInfo.electrical.0.inductance","datasheetInfo.electrical.0.dcResistance","datasheetInfo.electrical.0.ratedCurrents"]}]}}}})KREC";
// magnetics.ndjson line 21860: B82477G2154M000
const char* kB82477G2154M000 = R"KREC({"magnetic":{"manufacturerInfo":{"name":"TDK","reference":"B82477G2154M000","status":"production","family":"B82477G2","datasheetUrl":"https://www.tdk.com/en/search/compass/part_no/B82477G2154M000","datasheetInfo":{"part":{"description":"B82477G2 B82477G2154M000 150.0μH","caseCode":"","windingStyle":"wireWound"},"electrical":[{"subtype":"inductor","inductance":{"nominal":0.00015,"minimum":0.00011999999999999999,"maximum":0.00017999999999999998},"dcResistance":{"maximum":0.23},"ratedCurrents":[1.0]}],"mechanical":{"weight":{"nominal":0.0036},"height":{"nominal":0.006},"length":{"nominal":0.0123},"width":{"nominal":0.0123}},"thermal":{"operatingTemperature":{"minimum":-55.0,"maximum":125.0}},"provenance":[{"source":"manufacturerDatabase","sourceName":"TDK product database","sourceUrl":"https://www.tdk.com/en/search/compass/part_no/B82477G2154M000","retrievedDate":"2026-06-22"},{"source":"manufacturerDatabase","sourceName":"TDK product database","retrievedDate":"2026-07-21","fields":["mechanical.height","mechanical.length","mechanical.width"]},{"source":"manufacturerDatabase","sourceName":"TDK Meister database","retrievedDate":"2026-09-24","verification":"valuesReadFromSource","verificationDate":"2026-09-24","fields":["part.windingStyle"],"verificationMethod":"TDK Meister classifies this part's product class as wire-wound construction."},{"source":"manufacturerDatabase","sourceName":"TDK product center (part search listing)","sourceUrl":"https://product.tdk.com/en/search/inductor/inductor/smd/info?part_no=B82477G2154M000","retrievedDate":"2026-10-17","fields":["electrical.inductance","electrical.dcResistance","electrical.ratedCurrents","thermal.operatingTemperature","mechanical.length","mechanical.width"],"verification":"valuesReadFromSource","verificationDate":"2026-10-17"}]}}}})KREC";
// magnetics.ndjson line 31936: LSQCA201616T680M
const char* kLSQCA201616T680M = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Taiyo Yuden","reference":"LSQCA201616T680M","status":"production","family":"Wire-wound Ferrite Inductors LSQB/LSQC/LSQE series for General Purpose","datasheetUrl":"https://ds.yuden.co.jp/TYCOMPAS/or/detail?pn=LSQCA201616T680M","datasheetInfo":{"part":{"description":"Wire-wound Ferrite Inductors LSQB/LSQC/LSQE series for General Purpose LSQCA201616T680M 68.0μH","caseCode":"0806","material":"Ferrite","windingStyle":"wireWound","shielded":false},"electrical":[{"subtype":"inductor","inductance":{"nominal":6.8e-05,"minimum":5.44e-05,"maximum":8.159999999999999e-05},"dcResistance":{"maximum":9.1,"nominal":7.0},"ratedCurrents":[0.095]}],"mechanical":{"length":{"nominal":0.002},"width":{"nominal":0.0016},"height":{"nominal":0.0018}},"thermal":{"operatingTemperature":{"minimum":-40.0,"maximum":105.0}},"provenance":[{"source":"manufacturerParametric","sourceName":"Taiyo Yuden TY-COMPAS","sourceUrl":"https://ds.yuden.co.jp/TYCOMPAS/or/detail?pn=LSQCA201616T680M","retrievedDate":"2026-07-31","verification":"partNamed","verificationDate":"2026-10-09"}]}}}})KREC";
// magnetics.ndjson line 23081: LQH2MCN680K02
const char* kLQH2MCN680K02 = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Murata","reference":"LQH2MCN680K02","status":"production","datasheetUrl":"https://pim.murata.com/en-global/pim/details/?partNum=LQH2MCN680K02","family":"LQH2MCN","description":"General","datasheetInfo":{"part":{"partNumber":"LQH2MCN680K02","family":"LQH2MCN","description":"General"},"electrical":[{"subtype":"inductor","inductance":{"nominal":6.8e-05},"dcResistance":{"maximum":6.6,"nominal":6.6},"ratedCurrents":[0.1],"inductancePoints":[{"current":0.0,"inductance":6.44452e-05,"temperature":-40.0},{"current":0.01,"inductance":6.58003e-05,"temperature":-40.0},{"current":0.02,"inductance":6.61596e-05,"temperature":-40.0},{"current":0.03,"inductance":6.61472e-05,"temperature":-40.0},{"current":0.04,"inductance":6.60037e-05,"temperature":-40.0},{"current":0.05,"inductance":6.5789e-05,"temperature":-40.0},{"current":0.06,"inductance":6.54503e-05,"temperature":-40.0},{"current":0.07,"inductance":6.50437e-05,"temperature":-40.0},{"current":0.08,"inductance":6.45555e-05,"temperature":-40.0},{"current":0.09,"inductance":6.40031e-05,"temperature":-40.0},{"current":0.1,"inductance":6.33262e-05,"temperature":-40.0},{"current":0.0,"inductance":6.78896e-05,"temperature":20.0},{"current":0.01,"inductance":6.79949e-05,"temperature":20.0},{"current":0.02,"inductance":6.80107e-05,"temperature":20.0},{"current":0.03,"inductance":6.79553e-05,"temperature":20.0},{"current":0.04,"inductance":6.78525e-05,"temperature":20.0},{"current":0.05,"inductance":6.77309e-05,"temperature":20.0},{"current":0.06,"inductance":6.74924e-05,"temperature":20.0},{"current":0.07,"inductance":6.71718e-05,"temperature":20.0},{"current":0.08,"inductance":6.66966e-05,"temperature":20.0},{"current":0.09,"inductance":6.6031e-05,"temperature":20.0},{"current":0.1,"inductance":6.49599e-05,"temperature":20.0},{"current":0.0,"inductance":7.16968e-05,"temperature":85.0},{"current":0.01,"inductance":7.17586e-05,"temperature":85.0},{"current":0.02,"inductance":7.17701e-05,"temperature":85.0},{"current":0.03,"inductance":7.17209e-05,"temperature":85.0},{"current":0.04,"inductance":7.14592e-05,"temperature":85.0},{"current":0.05,"inductance":7.10108e-05,"temperature":85.0},{"current":0.06,"inductance":7.02835e-05,"temperature":85.0},{"current":0.07,"inductance":6.92204e-05,"temperature":85.0},{"current":0.08,"inductance":6.73426e-05,"temperature":85.0},{"current":0.09,"inductance":6.43549e-05,"temperature":85.0},{"current":0.1,"inductance":5.81183e-05,"temperature":85.0}]}],"thermal":{"operatingTemperature":{"minimum":-40,"maximum":125}},"mechanical":{"length":{"nominal":0.002},"width":{"nominal":0.0016},"height":{"nominal":0.00095}},"provenance":[{"source":"manufacturerParametric","sourceName":"Murata product catalogue","sourceUrl":"https://pimapi.murata.com/public/api/pim/v1/products/search/cross-categories?partNum=LQH2MCN680K02&languageRegion=en-global","retrievedDate":"2026-07-31"},{"source":"manufacturerParametric","sourceName":"Murata product catalogue (PIM)","sourceUrl":"https://www.murata.com/en-us/products/productdetail?partno=LQH2MCN680K02","retrievedDate":"2026-10-09","fields":["electrical.inductance","electrical.dcResistance","electrical.ratedCurrents","mechanical.length","mechanical.width","mechanical.height","thermal.operatingTemperature"],"verification":"partNamed","verificationDate":"2026-10-31"}]}}}})KREC";
json spec(const char* line) {
    auto r = kelvin::extract_magnetic(real_mag(line));
    REQUIRE(r.has_value());
    return mag_spec_xref(*r);
}
json one(const json& orig, const json& cand) {
    kelvin::crossref::Options opt;
    auto r = kelvin::crossref::cross_reference("magnetic", orig, json::array({cand}), opt);
    REQUIRE(r["candidates"].size() == 1);
    return r["candidates"][0];
}
int rows_named(const json& c, const std::string& name) {
    int n = 0;
    for (const auto& p : c.at("params"))
        if (p.value("name", "") == name) ++n;
    return n;
}
}  // namespace isat_both_unstated

// Qarlos bench 20269028 (IHSM5832ER151L -> B82477G2154M000) and r16 26859036
// (LSQCA201616T680M -> LQH2MCN680K02): neither record states a saturation current, and the
// verdict table carried no Isat row at all, so the candidate read drop_in / 'upgrade' with
// nothing showing that Isat was never compared. The axis is reported UNVERIFIED; since the
// owner's 2026-11-14 decision an inductor's Isat stated by neither record also caps the grade
// at minor_review (both_unknown_cap_applies; before that both-missing was uncapped, owner
// 2026-11-12).
TEST_CASE("qarlos r14-r16 H2: Isat stated on neither record is an UNVERIFIED row",
          "[qarlos][crossref][isat][isat-both-unstated]") {
    using namespace isat_both_unstated;
    struct Pair { const char* o; const char* s; const char* grade; };
    // owner 2026-11-14 (both-unknown primary cap): LSQCA201616T680M -> LQH2MCN680K02 was
    // "drop_in".
    for (const Pair& p : {Pair{kIHSM5832ER151L, kB82477G2154M000, "minor_review"},
                          Pair{kLSQCA201616T680M, kLQH2MCN680K02, "minor_review"}}) {
        const json o = spec(p.o), s = spec(p.s);
        // The premise: no Isat in any form on either side.
        REQUIRE(o["saturation_current"].is_null());
        REQUIRE(s["saturation_current"].is_null());
        REQUIRE(o["saturation_points"].is_null());
        REQUIRE(s["saturation_points"].is_null());
        const json c = one(o, s);
        CHECK(verdict_of(c, "saturation_current") == "unverified");
        CHECK(rows_named(c, "saturation_current") == 1);
        // Capped at minor_review by the unstated Isat (owner 2026-11-14); B82477G2154M000's
        // footprint, unverified against an original with no land, caps it too.
        CHECK(c["grade"] == p.grade);
    }
    // Boundary: Isat stated on one side goes through the normal compare, one row only.
    json o = spec(kLSQCA201616T680M);
    o["saturation_current"] = 0.2;
    json s = spec(kLQH2MCN680K02);
    s["saturation_current"] = 0.25;
    const json c = one(o, s);
    CHECK(verdict_of(c, "saturation_current") == "pass");
    CHECK(rows_named(c, "saturation_current") == 1);
}

// Qarlos r15 26440120: 05FHJ-SM1-TB (JST FHJ FPC; its record states no position count) took
// the 20-position Molex 2250190200 as a clean drop_in, 'equivalent', penalty 0, positions
// 'unverified' and no note. Positions is a connector identity; stated by one record only it
// takes the one-sided identity treatment (note + cap below drop_in). Spec blocks exactly as
// web/src/crossref.js builds them from the shard rows.
TEST_CASE("qarlos r14-r16 H3: connector positions stated by the substitute only caps drop_in",
          "[qarlos][crossref][connector][positions-one-sided]") {
    const json orig = conn_spec("05FHJ-SM1-TB",
                                {{"family", "fpcFfc"}, {"pitch_mm", 0.5}, {"rated_current_A", 0.5},
                                 {"rated_voltage_V", 50.0}, {"temp_min_C", -25.0},
                                 {"temp_max_C", 85.0}, {"mounting", "smt"},
                                 {"orientation", "rightAngle"}});
    const json cand = with_status(conn_spec("2250190200",
                                {{"family", "fpcFfc"}, {"positions", 20.0}, {"pitch_mm", 0.5},
                                 {"rated_current_A", 0.5}, {"rated_voltage_V", 50.0},
                                 {"temp_min_C", -40.0}, {"temp_max_C", 85.0},
                                 {"contact_plating", "au-gold"}, {"mounting", "smt"},
                                 {"orientation", "rightAngle"}, {"mating_cycles", 20.0}}), "production");
    REQUIRE(orig["positions"].is_null());
    const json c = conn_one(orig, cand);
    CHECK(verdict_of(c, "positions") == "unverified");
    CHECK(c["grade"] == "minor_review");
    CHECK(has_note(c, "contact positions not established (original: not stated, substitute: 20)"));
    // Boundary: the same pair with the position count on both sides and equal is a drop_in.
    json o20 = orig;
    o20["positions"] = 20.0;
    const json same = conn_one(o20, cand);
    CHECK(verdict_of(same, "positions") == "pass");
    CHECK(same["grade"] == "drop_in");
    CHECK_FALSE(has_note(same, "contact positions not established"));
    // Stated on both sides and different still rejects (unchanged).
    json o5 = orig;
    o5["positions"] = 5.0;
    CHECK(conn_one(o5, cand)["status"] == "no_substitute");
}

// ── Qarlos r14-r16 owner decisions 2026-11-13, agent J (diode, timing, capacitor) ──
// Ranker specs exactly as web/src/crossref.js builds them from the shard rows of the frozen
// bench data (TAS 9cb6cf8; <file>.ndjson line N), captured with famFor(...).spec(row).
namespace dec_1113_j {
// diodes.ndjson line 8468: BZV55-C5V6
const char* kBZV55_C5V6 = R"KSPEC({"mpn":"BZV55-C5V6","length_m":null,"width_m":null,"height_m":null,"case_code":"LLDS; MiniMelf","mount":"","lead_pitch_m":null,"is_production":true,"provenance_retracted":false,"box_axes_ambiguous":false,"vrrm":5.6,"if_avg":0.25,"vf":null,"power_dissipation":0.5,"qrr":null,"trr":null,"technology":"zener","die_configuration":null,"internal_connection":null,"vz_min_V":5.2,"vz_max_V":6,"vz_tolerance_pct":7.1428571428571415,"clamping_voltage":null,"clamping_current":null,"peak_pulse_power":null,"peak_pulse_current":null,"junction_capacitance":null,"junction_capacitance_vr":null,"clamping_waveform":"","peak_pulse_power_waveform":"","peak_pulse_current_waveform":"","tj_max":null,"qualification":""})KSPEC";
// diodes.ndjson line 5958: 1N5233B
const char* k1N5233B = R"KSPEC({"mpn":"1N5233B","lifecycle_status":"production","length_m":null,"width_m":null,"height_m":null,"case_code":"Axial Lead","mount":"","lead_pitch_m":0.01016,"is_production":true,"provenance_retracted":false,"box_axes_ambiguous":false,"vrrm":6,"if_avg":null,"vf":null,"power_dissipation":0.5,"qrr":null,"trr":null,"technology":"zener","die_configuration":null,"internal_connection":null,"vz_min_V":null,"vz_max_V":null,"vz_tolerance_pct":null,"clamping_voltage":null,"clamping_current":null,"peak_pulse_power":null,"peak_pulse_current":null,"junction_capacitance":null,"junction_capacitance_vr":null,"clamping_waveform":"","peak_pulse_power_waveform":"","peak_pulse_current_waveform":"","tj_max":null,"qualification":""})KSPEC";
// diodes.ndjson line 5953: 1N5232B
const char* k1N5232B = R"KSPEC({"mpn":"1N5232B","lifecycle_status":"production","length_m":null,"width_m":null,"height_m":null,"case_code":"Axial Lead","mount":"","lead_pitch_m":0.01016,"is_production":true,"provenance_retracted":false,"box_axes_ambiguous":false,"vrrm":5.6,"if_avg":null,"vf":null,"power_dissipation":0.5,"qrr":null,"trr":null,"technology":"zener","die_configuration":null,"internal_connection":null,"vz_min_V":null,"vz_max_V":null,"vz_tolerance_pct":null,"clamping_voltage":null,"clamping_current":null,"peak_pulse_power":null,"peak_pulse_current":null,"junction_capacitance":null,"junction_capacitance_vr":null,"clamping_waveform":"","peak_pulse_power_waveform":"","peak_pulse_current_waveform":"","tj_max":null,"qualification":""})KSPEC";
// diodes.ndjson line 28299: SA6.5CA
const char* kSA6_5CA = R"KSPEC({"mpn":"SA6.5CA","length_m":null,"width_m":null,"height_m":null,"case_code":"DO-15","mount":"","lead_pitch_m":null,"is_production":true,"provenance_retracted":false,"box_axes_ambiguous":false,"vrrm":6.5,"if_avg":null,"vf":null,"power_dissipation":null,"qrr":null,"trr":null,"technology":"tvs","die_configuration":null,"internal_connection":null,"vz_min_V":7.22,"vz_max_V":7.98,"vz_tolerance_pct":5.000000000000004,"clamping_voltage":11.2,"clamping_current":45.5,"peak_pulse_power":500,"peak_pulse_current":45.5,"junction_capacitance":null,"junction_capacitance_vr":null,"clamping_waveform":"10/1000","peak_pulse_power_waveform":"10/1000","peak_pulse_current_waveform":"10/1000","tj_max":175,"qualification":""})KSPEC";
// diodes.ndjson line 16850: 1.5KE16CA-E3/54
const char* k1_5KE16CA_E3_54 = R"KSPEC({"mpn":"1.5KE16CA-E3/54","lifecycle_status":null,"length_m":null,"width_m":null,"height_m":null,"case_code":"1.5KE","mount":"","lead_pitch_m":null,"is_production":false,"provenance_retracted":false,"box_axes_ambiguous":false,"vrrm":13.6,"if_avg":null,"vf":null,"power_dissipation":null,"qrr":null,"trr":null,"technology":"tvs","die_configuration":null,"internal_connection":null,"vz_min_V":15.2,"vz_max_V":16.8,"vz_tolerance_pct":5.000000000000004,"clamping_voltage":22.5,"clamping_current":66.7,"peak_pulse_power":1500,"peak_pulse_current":66.7,"junction_capacitance":null,"junction_capacitance_vr":null,"clamping_waveform":"10/1000","peak_pulse_power_waveform":"10/1000","peak_pulse_current_waveform":"10/1000","tj_max":175,"qualification":""})KSPEC";
// diodes.ndjson line 16838: 1.5KE10CA-E3/54
const char* k1_5KE10CA_E3_54 = R"KSPEC({"mpn":"1.5KE10CA-E3/54","lifecycle_status":null,"length_m":null,"width_m":null,"height_m":null,"case_code":"1.5KE","mount":"","lead_pitch_m":null,"is_production":false,"provenance_retracted":false,"box_axes_ambiguous":false,"vrrm":8.55,"if_avg":null,"vf":null,"power_dissipation":null,"qrr":null,"trr":null,"technology":"tvs","die_configuration":null,"internal_connection":null,"vz_min_V":9.5,"vz_max_V":10.5,"vz_tolerance_pct":5,"clamping_voltage":14.5,"clamping_current":103,"peak_pulse_power":1500,"peak_pulse_current":103,"junction_capacitance":null,"junction_capacitance_vr":null,"clamping_waveform":"10/1000","peak_pulse_power_waveform":"10/1000","peak_pulse_current_waveform":"10/1000","tj_max":175,"qualification":""})KSPEC";
// timing_devices.ndjson line 6507: AK2F3PBQ1-312.5000
const char* kAK2F3PBQ1_312_5000 = R"KSPEC({"mpn":"AK2F3PBQ1-312.5000","length_m":null,"width_m":null,"height_m":null,"case_code":"2520 6-SMD","mount":"","lead_pitch_m":null,"is_production":true,"provenance_retracted":false,"box_axes_ambiguous":false,"subtype":"oscillator","technology":"crystalOscillator","device_type":"oscillator","frequency":312500000,"load_capacitance":null,"load_capacitance_pF":null,"built_in_capacitance":null,"esr":null,"output_type":"lvpecl","mode":null,"enable_function":"standby","supply_min_V":2.5,"supply_max_V":2.5,"tolerance_ppm":null,"stability_ppm":20,"temp_min_C":-40,"temp_max_C":85})KSPEC";
// timing_devices.ndjson line 12579: ECX-P35BN-312.500
const char* kECX_P35BN_312_500 = R"KSPEC({"mpn":"ECX-P35BN-312.500","length_m":null,"width_m":null,"height_m":null,"case_code":"6-SMD, No Lead","mount":"","lead_pitch_m":null,"is_production":false,"provenance_retracted":false,"box_axes_ambiguous":false,"subtype":"oscillator","technology":"crystalOscillator","device_type":"oscillator","frequency":312500000,"load_capacitance":null,"load_capacitance_pF":null,"built_in_capacitance":null,"esr":null,"output_type":"lvpecl","mode":null,"enable_function":null,"supply_min_V":3.3,"supply_max_V":3.3,"tolerance_ppm":null,"stability_ppm":49.99999999999999,"temp_min_C":-40,"temp_max_C":85})KSPEC";
// timing_devices.ndjson line 12553: ECX-P27BN-312.500
const char* kECX_P27BN_312_500 = R"KSPEC({"mpn":"ECX-P27BN-312.500","lifecycle_status":null,"length_m":null,"width_m":null,"height_m":null,"case_code":"6-SMD, No Lead","mount":"","lead_pitch_m":null,"is_production":false,"provenance_retracted":false,"box_axes_ambiguous":false,"subtype":"oscillator","technology":"crystalOscillator","device_type":"oscillator","frequency":312500000,"load_capacitance":null,"load_capacitance_pF":null,"built_in_capacitance":null,"esr":null,"output_type":"lvpecl","mode":null,"enable_function":null,"supply_min_V":2.5,"supply_max_V":2.5,"tolerance_ppm":null,"stability_ppm":49.99999999999999,"temp_min_C":-40,"temp_max_C":85})KSPEC";
// capacitors.ndjson line 476527: CWR06DC155JCA
const char* kCWR06DC155JCA = R"KSPEC({"mpn":"CWR06DC155JCA","length_m":null,"width_m":null,"height_m":null,"case_code":"A","mount":"SMT","lead_pitch_m":null,"is_production":false,"provenance_retracted":false,"box_axes_ambiguous":false,"value_si":1.5e-06,"voltage":6,"esr":8,"ripple_current":null,"technology":"tantalum-mno2","dielectric_code":"","family":"CWR06","voltage_ac":null,"esr_frequency":100000,"temp_min_C":-55,"temp_max_C":125,"ripple_current_frequency":null,"safety_class":null,"capacitance_min":1.425e-06,"capacitance_max":1.575e-06,"lead_form":null,"qualified_spec":null,"qualified_grade":null,"qualified_failure_rate":null})KSPEC";
// capacitors.ndjson line 8327: T499A225K010ATE8K0
const char* kT499A225K010ATE8K0 = R"KSPEC({"mpn":"T499A225K010ATE8K0","lifecycle_status":"production","length_m":null,"width_m":null,"height_m":null,"case_code":"1206","mount":"SMT","lead_pitch_m":null,"is_production":true,"provenance_retracted":false,"box_axes_ambiguous":false,"value_si":2.2e-06,"voltage":10,"esr":4.738103,"ripple_current":null,"technology":"tantalum-mno2","dielectric_code":"","family":"","voltage_ac":null,"esr_frequency":100000,"temp_min_C":-55,"temp_max_C":125,"ripple_current_frequency":null,"safety_class":null,"capacitance_min":null,"capacitance_max":null,"lead_form":null,"qualified_spec":null,"qualified_grade":null,"qualified_failure_rate":null})KSPEC";
// capacitors.ndjson line 431833: 293D105X9016A2TE3
const char* k293D105X9016A2TE3 = R"KSPEC({"mpn":"293D105X9016A2TE3","length_m":null,"width_m":null,"height_m":null,"case_code":"A","mount":"SMT","lead_pitch_m":null,"is_production":false,"provenance_retracted":false,"box_axes_ambiguous":false,"value_si":1e-06,"voltage":16,"esr":9.3,"ripple_current":0.09,"technology":"tantalum-mno2","dielectric_code":"","family":"293D","voltage_ac":null,"esr_frequency":100000,"temp_min_C":-55,"temp_max_C":125,"ripple_current_frequency":100000,"safety_class":null,"capacitance_min":9e-07,"capacitance_max":1.1e-06,"lead_form":null,"qualified_spec":null,"qualified_grade":null,"qualified_failure_rate":null})KSPEC";
// capacitors.ndjson line 439622: T95A685M016EBBL
const char* kT95A685M016EBBL = R"KSPEC({"mpn":"T95A685M016EBBL","lifecycle_status":null,"length_m":null,"width_m":null,"height_m":null,"case_code":"A","mount":"SMT","lead_pitch_m":null,"is_production":false,"provenance_retracted":false,"box_axes_ambiguous":false,"value_si":6.8e-06,"voltage":16,"esr":1.4,"ripple_current":null,"technology":"tantalum-mno2","dielectric_code":"","family":"T95","voltage_ac":null,"esr_frequency":100000,"temp_min_C":-55,"temp_max_C":125,"ripple_current_frequency":null,"safety_class":null,"capacitance_min":5.44e-06,"capacitance_max":8.16e-06,"lead_form":null,"qualified_spec":null,"qualified_grade":null,"qualified_failure_rate":null})KSPEC";
// capacitors.ndjson line 433729: 293D685X9016A2TE3
const char* k293D685X9016A2TE3 = R"KSPEC({"mpn":"293D685X9016A2TE3","length_m":null,"width_m":null,"height_m":null,"case_code":"A","mount":"SMT","lead_pitch_m":null,"is_production":false,"provenance_retracted":false,"box_axes_ambiguous":false,"value_si":6.8e-06,"voltage":16,"esr":4.2,"ripple_current":0.13,"technology":"tantalum-mno2","dielectric_code":"","family":"293D","voltage_ac":null,"esr_frequency":100000,"temp_min_C":-55,"temp_max_C":125,"ripple_current_frequency":100000,"safety_class":null,"capacitance_min":6.12e-06,"capacitance_max":7.48e-06,"lead_form":null,"qualified_spec":null,"qualified_grade":null,"qualified_failure_rate":null})KSPEC";
json sp(const char* s) { return json::parse(s); }
json rank(const char* cat, const json& orig, const json& cands) {
    return kelvin::crossref::cross_reference(cat, orig, cands);
}
json by_mpn(const json& r, const std::string& mpn) {
    for (const auto& c : r.at("candidates"))
        if (c.value("mpn", "") == mpn) return c;
    FAIL("candidate " << mpn << " not in the ranking");
    return json();
}
int rank_of(const json& r, const std::string& mpn) {
    int i = 0;
    for (const auto& c : r.at("candidates")) {
        if (c.value("mpn", "") == mpn) return i;
        ++i;
    }
    return -1;
}
}  // namespace dec_1113_j

// J1 — Qarlos bench 20680025: 1N5233B (Vz 6.0 V) sat inside BZV55-C5V6's 5.2-6.0 V window, 7 %
// above its 5.6 V nominal, and ranked level with the exact 5.6 V 1N5232B. Owner 2026-11-13: a
// zener more than 1 % off the original's nominal sorts after every exact-nominal zener (the
// resistor near-value tier, value_differs); its grade is unchanged.
TEST_CASE("qarlos r14-r16 J1: an off-nominal zener ranks after every exact-nominal one",
          "[qarlos][crossref][zener][dec-1113-j]") {
    using namespace dec_1113_j;
    const json orig = sp(kBZV55_C5V6);
    // The off-nominal part FIRST in the pool: only the tier can put it behind.
    const json r = rank("diode", orig, json::array({sp(k1N5233B), sp(k1N5232B)}));
    const json off = by_mpn(r, "1N5233B"), exact = by_mpn(r, "1N5232B");
    CHECK(rank_of(r, "1N5232B") < rank_of(r, "1N5233B"));
    CHECK(off.value("value_differs", false));
    CHECK_FALSE(exact.value("value_differs", false));
    // Grade and direction unchanged: the same as the exact part's (both minor_review /
    // equivalent on this pair, the footprint WARN), not the resistor cap.
    CHECK(off["grade"] == "minor_review");
    CHECK(off["direction"] == exact["direction"]);
    CHECK(off["grade"] == exact["grade"]);
    CHECK(has_note(off, "a different nominal"));

    // Boundary: 1 % off the nominal is the same marking (no tier); 1.1 % is not.
    json at1 = sp(k1N5232B), past1 = sp(k1N5232B);
    at1["mpn"] = "VZ+1.0%";
    at1["lifecycle_status"] = "production";
    at1["vrrm"] = 5.6 * 1.0099;
    past1["mpn"] = "VZ+1.1%";
    past1["lifecycle_status"] = "production";
    past1["vrrm"] = 5.6 * 1.011;
    const json rb = rank("diode", orig, json::array({past1, at1}));
    CHECK_FALSE(by_mpn(rb, "VZ+1.0%").value("value_differs", false));
    CHECK(by_mpn(rb, "VZ+1.1%").value("value_differs", false));
    CHECK(rank_of(rb, "VZ+1.0%") < rank_of(rb, "VZ+1.1%"));
    CHECK(by_mpn(rb, "VZ+1.1%")["grade"] == by_mpn(rb, "VZ+1.0%")["grade"]);
}

// J2 — Qarlos bench 20575296: 1.5KE16CA-E3/54 (13.6 V standoff) for SA6.5CA (6.5 V, 2.09x)
// came back a WARN / minor_review like a 1.2x part. Owner 2026-11-13: a TVS standoff more than
// 1.5x the original's is a FAIL (major_review) with a note; 1.1x-1.5x stays WARN.
TEST_CASE("qarlos r14-r16 J2: a TVS standoff above 1.5x the original's is a FAIL",
          "[qarlos][crossref][tvs][dec-1113-j]") {
    using namespace dec_1113_j;
    const json orig = sp(kSA6_5CA);
    const json r = rank("diode", orig, json::array({sp(k1_5KE16CA_E3_54), sp(k1_5KE10CA_E3_54)}));
    const json far = by_mpn(r, "1.5KE16CA-E3/54"), near = by_mpn(r, "1.5KE10CA-E3/54");
    CHECK(verdict_of(far, "standoff_band") == "fail");
    CHECK(far["grade"] == "major_review");
    CHECK(far["status"] != "no_substitute");
    CHECK(has_note(far, "standoff 13.6 V against the original's 6.5 V"));
    CHECK(has_note(far, "more than 1.5x the original's standoff"));
    // 8.55 V is 1.32x: still the WARN.
    CHECK(verdict_of(near, "standoff_band") == "warn");
    CHECK_FALSE(has_note(near, "more than 1.5x"));
    CHECK(rank_of(r, "1.5KE10CA-E3/54") < rank_of(r, "1.5KE16CA-E3/54"));

    // Boundary at 1.4x / 1.6x on the same real candidate.
    json x14 = sp(k1_5KE10CA_E3_54), x16 = sp(k1_5KE10CA_E3_54);
    // Status obsolete -> nrnd (owner 2026-11-29, ABT #2616): an obsolete substitute is now a
    // lifecycle FAIL, which would force major_review and hide the standoff boundary this guards.
    x14["mpn"] = "SO-1.4x";
    x14["lifecycle_status"] = "nrnd";
    x14["vrrm"] = 6.5 * 1.4;
    x16["mpn"] = "SO-1.6x";
    x16["lifecycle_status"] = "nrnd";
    x16["vrrm"] = 6.5 * 1.6;
    const json rb = rank("diode", orig, json::array({x14, x16}));
    CHECK(verdict_of(by_mpn(rb, "SO-1.4x"), "standoff_band") == "warn");
    CHECK(verdict_of(by_mpn(rb, "SO-1.6x"), "standoff_band") == "fail");
    CHECK(by_mpn(rb, "SO-1.6x")["grade"] == "major_review");
    CHECK(by_mpn(rb, "SO-1.4x")["grade"] != "major_review");
}

// J3 — Qarlos r16 26859036: ECX-P35BN-312.500 (3.3 V only) for AK2F3PBQ1-312.5000 (2.5 V)
// was major_review. Owner 2026-11-13: a supply range that does not cover the original's is
// REJECTED, a hard key like output_type, with the reason visible.
TEST_CASE("qarlos r14-r16 J3: an oscillator whose supply does not cover the original's is rejected",
          "[qarlos][crossref][timing][dec-1113-j]") {
    using namespace dec_1113_j;
    const json orig = sp(kAK2F3PBQ1_312_5000);
    const json r = rank("timeBase", orig,
                        json::array({sp(kECX_P35BN_312_500), sp(kECX_P27BN_312_500)}));
    const json p35 = by_mpn(r, "ECX-P35BN-312.500"), p27 = by_mpn(r, "ECX-P27BN-312.500");
    CHECK(p35["status"] == "no_substitute");
    CHECK(p35["reason"] == "supply range does not cover the original's rail");
    CHECK(verdict_of(p35, "supply_min_V") == "fail");
    CHECK(has_note(p35, "the original runs from 2.5 V, the substitute from 3.3 V"));
    // The covering part is still ranked.
    CHECK(p27["status"] != "no_substitute");
    CHECK(verdict_of(p27, "supply_min_V") == "pass");
    CHECK(verdict_of(p27, "supply_max_V") == "pass");

    // Boundary: the same candidate with its supply unstated is UNVERIFIED, not rejected.
    json unstated = sp(kECX_P35BN_312_500);
    unstated["mpn"] = "NO-SUPPLY";
    unstated["lifecycle_status"] = "obsolete";
    unstated["supply_min_V"] = nullptr;
    unstated["supply_max_V"] = nullptr;
    // A range that covers 2.5 V on both ends passes.
    json wide = sp(kECX_P35BN_312_500);
    wide["mpn"] = "WIDE";
    wide["lifecycle_status"] = "obsolete";
    wide["supply_min_V"] = 1.71;
    wide["supply_max_V"] = 3.63;
    // MEMS crossing: covering -> still the crossing's major_review; not covering -> rejected.
    json mems_ok = wide, mems_short = sp(kECX_P35BN_312_500);
    mems_ok["mpn"] = "MEMS-WIDE";
    mems_ok["lifecycle_status"] = "obsolete";
    mems_ok["technology"] = "mems";
    mems_short["mpn"] = "MEMS-3V3";
    mems_short["technology"] = "mems";
    const json rb = rank("timeBase", orig, json::array({unstated, wide, mems_ok, mems_short}));
    const json u = by_mpn(rb, "NO-SUPPLY");
    CHECK(u["status"] != "no_substitute");
    CHECK(verdict_of(u, "supply_min_V") == "unverified");
    CHECK(has_note(u, "states no supply range"));
    CHECK(by_mpn(rb, "WIDE")["status"] != "no_substitute");
    CHECK(verdict_of(by_mpn(rb, "WIDE"), "supply_min_V") == "pass");
    CHECK(by_mpn(rb, "MEMS-WIDE")["status"] != "no_substitute");
    CHECK(by_mpn(rb, "MEMS-WIDE")["grade"] == "major_review");
    CHECK(by_mpn(rb, "MEMS-3V3")["status"] == "no_substitute");
    CHECK(by_mpn(rb, "MEMS-3V3")["reason"] == "supply range does not cover the original's rail");
}

// J4 — Qarlos r16 26859036: CWR06DC155JCA (case "A") was sized as the EIA 3216 tantalum and
// came out different_case against T499A225K010ATE8K0 ("1206" = 3216) only because the two
// strings differ. CWR06 (MIL-PRF-55365/4) draws its own case table: its A is 2.54 x 1.27 mm.
// Owner 2026-11-13: the letter -> EIA mapping applies only to series known to use EIA letters;
// other series use stated dimensions, or are UNVERIFIED. The CWR06 / 194D table and the EIA
// series list come from the Vishay datasheets (CrossRefDimensions.hpp).
TEST_CASE("qarlos r14-r16 J4: a tantalum case letter is sized by its series, never EIA by default",
          "[qarlos][crossref][tantalum][dec-1113-j]") {
    using namespace dec_1113_j;
    using kelvin::crossref::resolve_tantalum_letter;
    // The series tables.
    auto a_eia = resolve_tantalum_letter("A", "293D");
    REQUIRE(a_eia);
    CHECK(*a_eia->length == Approx(3.2e-3));
    CHECK(*a_eia->width == Approx(1.6e-3));
    auto a_cwr = resolve_tantalum_letter("A", "CWR06");
    REQUIRE(a_cwr);
    CHECK(*a_cwr->length == Approx(2.54e-3));
    CHECK(*a_cwr->width == Approx(1.27e-3));
    auto e_cwr = resolve_tantalum_letter("E", "194D");
    REQUIRE(e_cwr);
    CHECK(*e_cwr->length == Approx(5.08e-3));
    CHECK(*e_cwr->width == Approx(2.54e-3));
    CHECK_FALSE(resolve_tantalum_letter("A", "T95").has_value());  // its own A: 3.7 x 1.8
    CHECK_FALSE(resolve_tantalum_letter("A", "").has_value());     // no series named
    // Owner 2026-11-13: E (7343-43) shares D's 7343 land; the height is compared separately.
    auto e_293d = resolve_tantalum_letter("E", "293D");
    REQUIRE(e_293d);
    CHECK(*e_293d->length == Approx(7.3e-3));
    CHECK(*e_293d->width == Approx(4.3e-3));

    // The real pair: still different_case, now for the bodies.
    const json cwr = sp(kCWR06DC155JCA);
    const json r = rank("capacitor", cwr, json::array({sp(kT499A225K010ATE8K0)}));
    const json t499 = by_mpn(r, "T499A225K010ATE8K0");
    CHECK(t499["footprint"] == "different_case");
    CHECK(has_note(t499, "different package/case (A -> 1206) — 2.54 x 1.27 mm against 3.2 x 1.6 mm"));

    // Same letter string, different series: CWR06 "A" against 293D "A" is not the same land.
    const json r2 = rank("capacitor", cwr, json::array({sp(k293D105X9016A2TE3)}));
    CHECK(by_mpn(r2, "293D105X9016A2TE3")["footprint"] != "fits");

    // Boundary: a series outside the checked list (T95, whose A is 3.7 x 1.8 mm) with no drawing
    // is UNVERIFIED against a 293D "A" of the same 6.8 uF / 16 V — not 'fits' on the shared
    // letter.
    const json eia = sp(k293D685X9016A2TE3);
    const json r3 = rank("capacitor", eia, json::array({sp(kT95A685M016EBBL)}));
    const json t95 = by_mpn(r3, "T95A685M016EBBL");
    CHECK(verdict_of(t95, "footprint") == "unverified");
    CHECK(t95["footprint"] != "fits");
    // And an EIA-series letter still resolves as before: 293D "A" against itself fits.
    json twin = eia;
    twin["mpn"] = "293D-TWIN";
    twin["lifecycle_status"] = "obsolete";
    CHECK(by_mpn(rank("capacitor", eia, json::array({twin})), "293D-TWIN")["footprint"] == "fits");
}


// ── Owner decisions 2026-11-13, agent I (magnetic + connector) ───────────────
// Records are the REAL lines of tools/qarlos/bench/data-9cb6cf8 (TAS 9cb6cf8), distributorsInfo
// dropped, run through the real extractor and the spec block web/src/crossref.js builds.
namespace dec1113_i {
// magnetics.ndjson line 2174: 744766115
const char* k744766115 = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Würth Elektronik","reference":"744766115","status":"production","family":"WE-GF","datasheetUrl":"https://www.we-online.com/components/products/datasheet/744766115.pdf","datasheetInfo":{"part":{"caseCode":"4532"},"electrical":[{"subtype":"inductor","inductance":{"nominal":1.4999999999999999e-05,"minimum":1.2e-05,"maximum":1.8e-05},"dcResistance":{"maximum":2.5,"nominal":1.28},"ratedCurrents":[0.6]}],"provenance":[{"source":"manufacturerDatabase","sourceName":"Würth Elektronik database","sourceUrl":"https://www.we-online.com/components/products/datasheet/744766115.pdf","retrievedDate":"2026-06-24","verification":"partNamed","verificationDate":"2026-10-09"},{"source":"manufacturerDatabase","sourceName":"Würth Elektronik database","retrievedDate":"2026-07-21","fields":["mechanical.length","mechanical.width","mechanical.height"]}],"mechanical":{"length":{"nominal":0.0045},"width":{"nominal":0.0032},"height":{"nominal":0.0032}}}}}})KREC";
// magnetics.ndjson line 2844: 744071220
const char* k744071220 = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Würth Elektronik","reference":"744071220","status":"production","family":"WE-TPC","datasheetUrl":"https://www.we-online.com/components/products/datasheet/744071220.pdf","datasheetInfo":{"part":{"caseCode":"8043"},"electrical":[{"subtype":"inductor","inductance":{"nominal":2.2e-05,"minimum":1.76e-05,"maximum":2.64e-05},"dcResistance":{"maximum":0.08,"nominal":0.065},"saturationCurrentPeak":1.9,"ratedCurrents":[2.3]}],"provenance":[{"source":"manufacturerDatabase","sourceName":"Würth Elektronik database","sourceUrl":"https://www.we-online.com/components/products/datasheet/744071220.pdf","retrievedDate":"2026-06-24","verification":"partNamed","verificationDate":"2026-10-09"},{"source":"manufacturerDatabase","sourceName":"Würth Elektronik database","retrievedDate":"2026-07-21","fields":["mechanical.length","mechanical.width","mechanical.height"]}],"mechanical":{"length":{"nominal":0.008},"width":{"nominal":0.008},"height":{"nominal":0.0043}}}}}})KREC";
// magnetics.ndjson line 5812: AGP4233-223ME
const char* kAGP4233223ME = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Coilcraft","reference":"AGP4233-223ME","status":"production","datasheetUrl":"https://www.mouser.com/datasheet/3/995/1/agp4233.pdf","datasheetInfo":{"part":{"description":"Power Inductors - Leaded 22uH Shld 20% 24A 2.95mOhms"},"electrical":[{"subtype":"inductor","inductance":{"nominal":2.2e-05},"dcResistance":{"nominal":0.00295},"saturationCurrents":[{"percentInductanceDrop":10.0,"current":32.8},{"percentInductanceDrop":20.0,"current":35.4},{"percentInductanceDrop":30.0,"current":36.6}],"inductancePoints":[{"current":0.0,"inductance":2.2e-05,"temperature":25.0},{"current":0.8,"inductance":2.2013719677524315e-05,"temperature":25.0},{"current":1.6,"inductance":2.2024456816456385e-05,"temperature":25.0},{"current":2.4,"inductance":2.2031018401359317e-05,"temperature":25.0},{"current":3.1,"inductance":2.2034199775857708e-05,"temperature":25.0},{"current":3.9,"inductance":2.2034597447670004e-05,"temperature":25.0},{"current":4.7,"inductance":2.2034995119482306e-05,"temperature":25.0},{"current":5.5,"inductance":2.2034199775857708e-05,"temperature":25.0},{"current":6.3,"inductance":2.203280792451466e-05,"temperature":25.0},{"current":7.1,"inductance":2.203161490907776e-05,"temperature":25.0},{"current":7.9,"inductance":2.2028234698673222e-05,"temperature":25.0},{"current":8.6,"inductance":2.202664401142403e-05,"temperature":25.0},{"current":9.4,"inductance":2.2023064965113342e-05,"temperature":25.0},{"current":10.2,"inductance":2.2019485918802646e-05,"temperature":25.0},{"current":11.0,"inductance":2.2015310364773512e-05,"temperature":25.0},{"current":11.8,"inductance":2.201053830302592e-05,"temperature":25.0},{"current":12.6,"inductance":2.2005965077184485e-05,"temperature":25.0},{"current":13.4,"inductance":2.2000795343624598e-05,"temperature":25.0},{"current":14.2,"inductance":2.1993836086909366e-05,"temperature":25.0},{"current":14.9,"inductance":2.198806984563104e-05,"temperature":25.0},{"current":15.7,"inductance":2.197951990166661e-05,"temperature":25.0},{"current":16.5,"inductance":2.1970771121796033e-05,"temperature":25.0},{"current":17.3,"inductance":2.1960630490582414e-05,"temperature":25.0},{"current":18.1,"inductance":2.1948501500307296e-05,"temperature":25.0},{"current":18.9,"inductance":2.1935974838219878e-05,"temperature":25.0},{"current":19.7,"inductance":2.191947145800947e-05,"temperature":25.0},{"current":22.0,"inductance":2.186379740428763e-05,"temperature":25.0},{"current":26.0,"inductance":2.168484508875312e-05,"temperature":25.0},{"current":30.0,"inductance":2.128995697914031e-05,"temperature":25.0},{"current":38.0,"inductance":1.4802935541014425e-05,"temperature":25.0}]}],"provenance":[{"source":"distributor","sourceName":"datasheet via Mouser listing","sourceUrl":"https://www.mouser.com/datasheet/3/995/1/agp4233.pdf","verification":"partNamed","verificationDate":"2026-10-10"},{"source":"manufacturerParametric","sourceName":"Coilcraft parametric search","retrievedDate":"2026-07-21","fields":["mechanical.height","mechanical.length","mechanical.width"]},{"source":"manufacturerParametric","sourceName":"Coilcraft product page (series parts table)","sourceUrl":"https://www.coilcraft.com/en-us/products/power/shielded-inductors/high-current-flat-wire/agp-ver/agp4233/","retrievedDate":"2026-10-10","fields":["electrical.saturationCurrents"],"verification":"valuesReadFromSource","verificationDate":"2026-10-18"},{"source":"manufacturerParametric","sourceName":"Coilcraft product page (series parts table)","sourceUrl":"https://www.coilcraft.com/en-us/products/power/shielded-inductors/high-current-flat-wire/agp-ver/agp4233/","retrievedDate":"2026-10-18","fields":["electrical.inductance","electrical.dcResistance"],"verification":"partNamed","verificationDate":"2026-10-31"},{"source":"manufacturerParametric","sourceName":"Coilcraft Power Inductor Finder (L vs DC bias)","sourceUrl":"https://www.coilcraft.com/en-us/tools/power-inductor-finder/","retrievedDate":"2026-11-03","fields":["electrical.inductancePoints"],"verification":"valuesReadFromSource","verificationDate":"2026-11-03","verificationMethod":"Typical inductance normalised to nominal vs DC bias current, 25 degC ambient; series data for the tool part AGP4233-223"}],"mechanical":{"length":{"nominal":0.0403},"width":{"nominal":0.0368},"height":{"nominal":0.028}}}}}})KREC";
// magnetics.ndjson line 10096: LQH88PN220M38L
const char* kLQH88PN220M38L = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Murata","reference":"LQH88PN220M38L","status":"production","datasheetUrl":"https://mm.digikey.com/Volume0/opasdata/d220001/medias/docus/4313/LQH88P.pdf","datasheetInfo":{"part":{"caseCode":"3131 (8080 Metric)","shielded":true},"electrical":[{"subtype":"inductor","inductance":{"nominal":2.2e-05,"minimum":1.76e-05,"maximum":2.6399999999999998e-05},"dcResistance":{"maximum":0.006},"ratedCurrents":[2.25]}],"mechanical":{"mounting":"smt"},"thermal":{"operatingTemperature":{"minimum":-40.0,"maximum":85.0}},"provenance":[{"source":"distributor","sourceName":"datasheet via Digi-Key listing","sourceUrl":"https://mm.digikey.com/Volume0/opasdata/d220001/medias/docus/4313/LQH88P.pdf","verification":"seriesConfirmed","verificationDate":"2026-10-09"}]}}}})KREC";
// magnetics.ndjson line 11009: LQP02HV18NJ02L
const char* kLQP02HV18NJ02L = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Murata","reference":"LQP02HV18NJ02L","status":"production","datasheetUrl":"https://search.murata.co.jp/Ceramy/image/img/P02/JELF243C-0034.pdf","datasheetInfo":{"part":{"caseCode":"01005 (0402 Metric)","shielded":true},"electrical":[{"subtype":"inductor","inductance":{"nominal":1.8000000000000002e-08,"minimum":1.4400000000000003e-08,"maximum":2.16e-08},"dcResistance":{"maximum":1.08},"ratedCurrents":[0.17]}],"mechanical":{"mounting":"smt"},"thermal":{"operatingTemperature":{"minimum":-55.0,"maximum":125.0}},"provenance":[{"source":"manufacturerParametric","sourceName":"Murata SimSurfing","sourceUrl":"https://search.murata.co.jp/Ceramy/image/img/P02/JELF243C-0034.pdf","retrievedDate":"2026-08-01"},{"source":"manufacturerParametric","sourceName":"Murata product catalogue (PIM API, values also printed on the productdetail page)","sourceUrl":"https://www.murata.com/en-us/products/productdetail?partno=LQP02HV18NJ02L","retrievedDate":"2026-10-17","fields":["thermal.operatingTemperature","electrical.inductance","electrical.dcResistance","electrical.ratedCurrents","part.partNumber"],"verification":"valuesReadFromSource","verificationDate":"2026-10-17"}]}}}})KREC";
// magnetics.ndjson line 16563: MHQ1005P18NGT000
const char* kMHQ1005P18NGT000 = R"KREC({"magnetic":{"manufacturerInfo":{"name":"TDK","reference":"MHQ1005P18NGT000","status":"production","family":"MHQ-P","datasheetUrl":"https://www.tdk.com/en/search/compass/part_no/MHQ1005P18NGT000","datasheetInfo":{"part":{"description":"MHQ-P MHQ1005P18NGT000 18.0nH","caseCode":"0402","windingStyle":"multilayer"},"electrical":[{"subtype":"inductor","inductance":{"nominal":1.8e-08,"minimum":1.7639999999999998e-08,"maximum":1.836e-08},"dcResistance":{"maximum":0.8,"nominal":0.48},"selfResonantFrequency":3400000000.0,"ratedCurrents":[0.26]}],"mechanical":{"length":{"nominal":0.001},"width":{"nominal":0.0005},"height":{"nominal":0.0005},"weight":{"nominal":1e-06}},"thermal":{"operatingTemperature":{"minimum":-55.0,"maximum":125.0}},"provenance":[{"source":"manufacturerDatabase","sourceName":"TDK product database","retrievedDate":"2026-07-31"},{"source":"manufacturerDatabase","sourceName":"TDK Meister database","retrievedDate":"2026-09-24","verification":"valuesReadFromSource","verificationDate":"2026-09-24","fields":["part.windingStyle"],"verificationMethod":"TDK Meister classifies this part's product class as multilayer construction."},{"source":"manufacturerDatabase","sourceName":"TDK product center (part search listing)","sourceUrl":"https://product.tdk.com/en/search/inductor/inductor/smd/info?part_no=MHQ1005P18NGT000","retrievedDate":"2026-10-17","fields":["electrical.inductance","electrical.dcResistance","electrical.ratedCurrents","thermal.operatingTemperature","mechanical.length","mechanical.width"],"verification":"valuesReadFromSource","verificationDate":"2026-10-17"}]}}}})KREC";
// magnetics.ndjson line 21407: B82432T1153K000
const char* kB82432T1153K000 = R"KREC({"magnetic":{"manufacturerInfo":{"name":"TDK","reference":"B82432T1153K000","status":"production","family":"SIMID","datasheetUrl":"https://www.tdk.com/en/search/compass/part_no/B82432T1153K000","datasheetInfo":{"part":{"description":"SIMID B82432T1153K000 15.0μH","caseCode":"1812","windingStyle":"wireWound"},"electrical":[{"subtype":"inductor","inductance":{"nominal":1.5e-05,"minimum":1.3500000000000001e-05,"maximum":1.65e-05},"dcResistance":{"maximum":0.5},"saturationCurrentPeak":0.9,"selfResonantFrequency":20000000.0,"ratedCurrents":[0.902],"inductancePoints":[{"inductance":1.462e-05,"current":0,"temperature":-55},{"inductance":1.481e-05,"current":0.07328,"temperature":-55},{"inductance":1.488e-05,"current":0.1479,"temperature":-55},{"inductance":1.49e-05,"current":0.2227,"temperature":-55},{"inductance":1.485e-05,"current":0.2975,"temperature":-55},{"inductance":1.482e-05,"current":0.3724,"temperature":-55},{"inductance":1.479e-05,"current":0.4472,"temperature":-55},{"inductance":1.472e-05,"current":0.5218,"temperature":-55},{"inductance":1.465e-05,"current":0.5964,"temperature":-55},{"inductance":1.457e-05,"current":0.6709,"temperature":-55},{"inductance":1.443e-05,"current":0.7448,"temperature":-55},{"inductance":1.426e-05,"current":0.8183,"temperature":-55},{"inductance":1.411e-05,"current":0.8919,"temperature":-55},{"inductance":1.385e-05,"current":0.9617,"temperature":-55},{"inductance":1.341e-05,"current":1.027,"temperature":-55},{"inductance":1.288e-05,"current":1.087,"temperature":-55},{"inductance":1.247e-05,"current":1.151,"temperature":-55},{"inductance":1.172e-05,"current":1.191,"temperature":-55},{"inductance":1.098e-05,"current":1.23,"temperature":-55},{"inductance":1.024e-05,"current":1.268,"temperature":-55},{"inductance":1.469e-05,"current":0,"temperature":-40},{"inductance":1.485e-05,"current":0.07154,"temperature":-40},{"inductance":1.491e-05,"current":0.1441,"temperature":-40},{"inductance":1.493e-05,"current":0.2169,"temperature":-40},{"inductance":1.488e-05,"current":0.2897,"temperature":-40},{"inductance":1.485e-05,"current":0.3624,"temperature":-40},{"inductance":1.482e-05,"current":0.4352,"temperature":-40},{"inductance":1.475e-05,"current":0.5078,"temperature":-40},{"inductance":1.468e-05,"current":0.5804,"temperature":-40},{"inductance":1.461e-05,"current":0.6528,"temperature":-40},{"inductance":1.447e-05,"current":0.7247,"temperature":-40},{"inductance":1.431e-05,"current":0.7963,"temperature":-40},{"inductance":1.417e-05,"current":0.8679,"temperature":-40},{"inductance":1.389e-05,"current":0.9356,"temperature":-40},{"inductance":1.345e-05,"current":0.9989,"temperature":-40},{"inductance":1.294e-05,"current":1.058,"temperature":-40},{"inductance":1.251e-05,"current":1.121,"temperature":-40},{"inductance":1.177e-05,"current":1.159,"temperature":-40},{"inductance":1.103e-05,"current":1.197,"temperature":-40},{"inductance":1.029e-05,"current":1.234,"temperature":-40},{"inductance":1.479e-05,"current":0,"temperature":-20},{"inductance":1.489e-05,"current":0.06921,"temperature":-20},{"inductance":1.494e-05,"current":0.1391,"temperature":-20},{"inductance":1.495e-05,"current":0.2092,"temperature":-20},{"inductance":1.492e-05,"current":0.2792,"temperature":-20},{"inductance":1.489e-05,"current":0.3492,"temperature":-20},{"inductance":1.486e-05,"current":0.4192,"temperature":-20},{"inductance":1.48e-05,"current":0.4891,"temperature":-20},{"inductance":1.473e-05,"current":0.559,"temperature":-20},{"inductance":1.466e-05,"current":0.6287,"temperature":-20},{"inductance":1.453e-05,"current":0.698,"temperature":-20},{"inductance":1.438e-05,"current":0.7669,"temperature":-20},{"inductance":1.423e-05,"current":0.836,"temperature":-20},{"inductance":1.395e-05,"current":0.9008,"temperature":-20},{"inductance":1.35e-05,"current":0.9615,"temperature":-20},{"inductance":1.301e-05,"current":1.02,"temperature":-20},{"inductance":1.258e-05,"current":1.08,"temperature":-20},{"inductance":1.184e-05,"current":1.117,"temperature":-20},{"inductance":1.11e-05,"current":1.154,"temperature":-20},{"inductance":1.035e-05,"current":1.19,"temperature":-20},{"inductance":1.488e-05,"current":0,"temperature":0},{"inductance":1.494e-05,"current":0.06689,"temperature":0},{"inductance":1.497e-05,"current":0.1341,"temperature":0},{"inductance":1.498e-05,"current":0.2014,"temperature":0},{"inductance":1.495e-05,"current":0.2687,"temperature":0},{"inductance":1.492e-05,"current":0.336,"temperature":0},{"inductance":1.49e-05,"current":0.4033,"temperature":0},{"inductance":1.484e-05,"current":0.4704,"temperature":0},{"inductance":1.478e-05,"current":0.5376,"temperature":0},{"inductance":1.471e-05,"current":0.6047,"temperature":0},{"inductance":1.459e-05,"current":0.6713,"temperature":0},{"inductance":1.444e-05,"current":0.7376,"temperature":0},{"inductance":1.43e-05,"current":0.804,"temperature":0},{"inductance":1.4e-05,"current":0.866,"temperature":0},{"inductance":1.356e-05,"current":0.9241,"temperature":0},{"inductance":1.309e-05,"current":0.9808,"temperature":0},{"inductance":1.265e-05,"current":1.039,"temperature":0},{"inductance":1.191e-05,"current":1.075,"temperature":0},{"inductance":1.116e-05,"current":1.11,"temperature":0},{"inductance":1.042e-05,"current":1.145,"temperature":0},{"inductance":1.498e-05,"current":0,"temperature":20},{"inductance":1.499e-05,"current":0.06456,"temperature":20},{"inductance":1.5e-05,"current":0.1291,"temperature":20},{"inductance":1.501e-05,"current":0.1937,"temperature":20},{"inductance":1.499e-05,"current":0.2582,"temperature":20},{"inductance":1.496e-05,"current":0.3228,"temperature":20},{"inductance":1.494e-05,"current":0.3873,"temperature":20},{"inductance":1.488e-05,"current":0.4517,"temperature":20},{"inductance":1.482e-05,"current":0.5161,"temperature":20},{"inductance":1.476e-05,"current":0.5806,"temperature":20},{"inductance":1.465e-05,"current":0.6445,"temperature":20},{"inductance":1.451e-05,"current":0.7083,"temperature":20},{"inductance":1.437e-05,"current":0.7721,"temperature":20},{"inductance":1.406e-05,"current":0.8312,"temperature":20},{"inductance":1.361e-05,"current":0.8867,"temperature":20},{"inductance":1.316e-05,"current":0.9421,"temperature":20},{"inductance":1.271e-05,"current":0.9976,"temperature":20},{"inductance":1.198e-05,"current":1.033,"temperature":20},{"inductance":1.123e-05,"current":1.067,"temperature":20},{"inductance":1.049e-05,"current":1.101,"temperature":20},{"inductance":1.537e-05,"current":0,"temperature":45},{"inductance":1.538e-05,"current":0.06237,"temperature":45},{"inductance":1.54e-05,"current":0.1248,"temperature":45},{"inductance":1.542e-05,"current":0.1871,"temperature":45},{"inductance":1.539e-05,"current":0.2495,"temperature":45},{"inductance":1.536e-05,"current":0.3118,"temperature":45},{"inductance":1.534e-05,"current":0.3742,"temperature":45},{"inductance":1.529e-05,"current":0.4365,"temperature":45},{"inductance":1.524e-05,"current":0.4987,"temperature":45},{"inductance":1.519e-05,"current":0.561,"temperature":45},{"inductance":1.507e-05,"current":0.6229,"temperature":45},{"inductance":1.494e-05,"current":0.6846,"temperature":45},{"inductance":1.482e-05,"current":0.7464,"temperature":45},{"inductance":1.451e-05,"current":0.8036,"temperature":45},{"inductance":1.403e-05,"current":0.8562,"temperature":45},{"inductance":1.352e-05,"current":0.9081,"temperature":45},{"inductance":1.305e-05,"current":0.962,"temperature":45},{"inductance":1.229e-05,"current":0.9951,"temperature":45},{"inductance":1.153e-05,"current":1.029,"temperature":45},{"inductance":1.076e-05,"current":1.061,"temperature":45},{"inductance":1.568e-05,"current":0,"temperature":65},{"inductance":1.57e-05,"current":0.06062,"temperature":65},{"inductance":1.573e-05,"current":0.1213,"temperature":65},{"inductance":1.575e-05,"current":0.1819,"temperature":65},{"inductance":1.571e-05,"current":0.2425,"temperature":65},{"inductance":1.568e-05,"current":0.3031,"temperature":65},{"inductance":1.567e-05,"current":0.3637,"temperature":65},{"inductance":1.562e-05,"current":0.4243,"temperature":65},{"inductance":1.557e-05,"current":0.4848,"temperature":65},{"inductance":1.553e-05,"current":0.5454,"temperature":65},{"inductance":1.542e-05,"current":0.6055,"temperature":65},{"inductance":1.529e-05,"current":0.6656,"temperature":65},{"inductance":1.517e-05,"current":0.7258,"temperature":65},{"inductance":1.486e-05,"current":0.7816,"temperature":65},{"inductance":1.436e-05,"current":0.8318,"temperature":65},{"inductance":1.381e-05,"current":0.8808,"temperature":65},{"inductance":1.332e-05,"current":0.9336,"temperature":65},{"inductance":1.254e-05,"current":0.9651,"temperature":65},{"inductance":1.178e-05,"current":0.9984,"temperature":65},{"inductance":1.098e-05,"current":1.029,"temperature":65},{"inductance":1.6e-05,"current":0,"temperature":85},{"inductance":1.602e-05,"current":0.05888,"temperature":85},{"inductance":1.605e-05,"current":0.1178,"temperature":85},{"inductance":1.607e-05,"current":0.1766,"temperature":85},{"inductance":1.603e-05,"current":0.2355,"temperature":85},{"inductance":1.6e-05,"current":0.2944,"temperature":85},{"inductance":1.599e-05,"current":0.3533,"temperature":85},{"inductance":1.595e-05,"current":0.4121,"temperature":85},{"inductance":1.59e-05,"current":0.4709,"temperature":85},{"inductance":1.587e-05,"current":0.5298,"temperature":85},{"inductance":1.576e-05,"current":0.5882,"temperature":85},{"inductance":1.563e-05,"current":0.6466,"temperature":85},{"inductance":1.553e-05,"current":0.7052,"temperature":85},{"inductance":1.522e-05,"current":0.7595,"temperature":85},{"inductance":1.469e-05,"current":0.8074,"temperature":85},{"inductance":1.41e-05,"current":0.8536,"temperature":85},{"inductance":1.36e-05,"current":0.9051,"temperature":85},{"inductance":1.279e-05,"current":0.9351,"temperature":85},{"inductance":1.202e-05,"current":0.9681,"temperature":85},{"inductance":1.12e-05,"current":0.9974,"temperature":85},{"inductance":1.626e-05,"current":0,"temperature":105},{"inductance":1.628e-05,"current":0.05634,"temperature":105},{"inductance":1.63e-05,"current":0.1127,"temperature":105},{"inductance":1.632e-05,"current":0.1691,"temperature":105},{"inductance":1.628e-05,"current":0.2254,"temperature":105},{"inductance":1.625e-05,"current":0.2817,"temperature":105},{"inductance":1.624e-05,"current":0.3381,"temperature":105},{"inductance":1.62e-05,"current":0.3943,"temperature":105},{"inductance":1.615e-05,"current":0.4506,"temperature":105},{"inductance":1.612e-05,"current":0.507,"temperature":105},{"inductance":1.601e-05,"current":0.563,"temperature":105},{"inductance":1.589e-05,"current":0.6188,"temperature":105},{"inductance":1.578e-05,"current":0.675,"temperature":105},{"inductance":1.546e-05,"current":0.7267,"temperature":105},{"inductance":1.495e-05,"current":0.7733,"temperature":105},{"inductance":1.434e-05,"current":0.8169,"temperature":105},{"inductance":1.384e-05,"current":0.8672,"temperature":105},{"inductance":1.302e-05,"current":0.8955,"temperature":105},{"inductance":1.222e-05,"current":0.9256,"temperature":105},{"inductance":1.138e-05,"current":0.9538,"temperature":105},{"inductance":1.652e-05,"current":0,"temperature":125},{"inductance":1.653e-05,"current":0.05381,"temperature":125},{"inductance":1.656e-05,"current":0.1076,"temperature":125},{"inductance":1.658e-05,"current":0.1615,"temperature":125},{"inductance":1.653e-05,"current":0.2153,"temperature":125},{"inductance":1.65e-05,"current":0.269,"temperature":125},{"inductance":1.649e-05,"current":0.3229,"temperature":125},{"inductance":1.645e-05,"current":0.3766,"temperature":125},{"inductance":1.64e-05,"current":0.4304,"temperature":125},{"inductance":1.637e-05,"current":0.4842,"temperature":125},{"inductance":1.627e-05,"current":0.5377,"temperature":125},{"inductance":1.614e-05,"current":0.591,"temperature":125},{"inductance":1.603e-05,"current":0.6447,"temperature":125},{"inductance":1.57e-05,"current":0.6939,"temperature":125},{"inductance":1.522e-05,"current":0.7392,"temperature":125},{"inductance":1.458e-05,"current":0.7802,"temperature":125},{"inductance":1.408e-05,"current":0.8293,"temperature":125},{"inductance":1.325e-05,"current":0.8559,"temperature":125},{"inductance":1.241e-05,"current":0.8832,"temperature":125},{"inductance":1.156e-05,"current":0.9101,"temperature":125},{"inductance":1.685e-05,"current":0,"temperature":150},{"inductance":1.686e-05,"current":0.05065,"temperature":150},{"inductance":1.688e-05,"current":0.1013,"temperature":150},{"inductance":1.689e-05,"current":0.152,"temperature":150},{"inductance":1.684e-05,"current":0.2026,"temperature":150},{"inductance":1.681e-05,"current":0.2532,"temperature":150},{"inductance":1.679e-05,"current":0.3039,"temperature":150},{"inductance":1.676e-05,"current":0.3545,"temperature":150},{"inductance":1.672e-05,"current":0.4051,"temperature":150},{"inductance":1.668e-05,"current":0.4558,"temperature":150},{"inductance":1.658e-05,"current":0.5061,"temperature":150},{"inductance":1.646e-05,"current":0.5563,"temperature":150},{"inductance":1.634e-05,"current":0.6069,"temperature":150},{"inductance":1.6e-05,"current":0.6529,"temperature":150},{"inductance":1.555e-05,"current":0.6966,"temperature":150},{"inductance":1.488e-05,"current":0.7343,"temperature":150},{"inductance":1.438e-05,"current":0.782,"temperature":150},{"inductance":1.354e-05,"current":0.8064,"temperature":150},{"inductance":1.266e-05,"current":0.8301,"temperature":150},{"inductance":1.179e-05,"current":0.8555,"temperature":150}]}],"mechanical":{"length":{"nominal":0.0045},"width":{"nominal":0.0032},"height":{"nominal":0.0032},"weight":{"nominal":0.00013000000000000002}},"thermal":{"operatingTemperature":{"minimum":-55.0,"maximum":150.0}},"provenance":[{"source":"manufacturerDatabase","sourceName":"TDK product database","retrievedDate":"2026-07-31"},{"source":"manufacturerDatabase","sourceName":"TDK Meister database","retrievedDate":"2026-09-24","verification":"valuesReadFromSource","verificationDate":"2026-09-24","fields":["part.windingStyle"],"verificationMethod":"TDK Meister classifies this part's product class as wire-wound construction."},{"source":"manufacturerDatabase","sourceName":"TDK product center (part search listing)","sourceUrl":"https://product.tdk.com/en/search/inductor/inductor/smd/info?part_no=B82432T1153K000","retrievedDate":"2026-10-17","fields":["electrical.inductance","electrical.dcResistance","electrical.ratedCurrents","electrical.selfResonantFrequency","thermal.operatingTemperature","mechanical.length","mechanical.width"],"verification":"valuesReadFromSource","verificationDate":"2026-10-17"},{"source":"manufacturerParametric","sourceName":"TDK Product Center","sourceUrl":"https://product.tdk.com/en/search/inductor/inductor/smd/info?part_no=B82432T1153K000","retrievedDate":"2026-11-03","fields":["electrical.inductancePoints"],"verification":"valuesReadFromSource","verificationDate":"2026-11-03","verificationMethod":"Inductance vs DC bias current at the stated temperatures; AC drive level not published."}]}}}})KREC";
// magnetics.ndjson line 22345: AMT45S-150-2P-TL000
const char* kAMT45S1502P = R"KREC({"magnetic":{"manufacturerInfo":{"name":"TDK","reference":"AMT45S-150-2P-TL000","status":"production","family":"AMT","datasheetUrl":"https://www.tdk.com/en/search/compass/part_no/AMT45S-150-2P-TL000","datasheetInfo":{"part":{"description":"AMT AMT45S-150-2P-TL000 15.0μH","caseCode":"1812"},"electrical":[{"subtype":"inductor","inductance":{"nominal":1.5e-05}}],"mechanical":{"length":{"nominal":0.0045},"width":{"nominal":0.0032},"height":{"nominal":0.0028},"weight":{"nominal":0.00014000000000000001}},"thermal":{"operatingTemperature":{"minimum":-40.0,"maximum":125.0}},"provenance":[{"source":"manufacturerDatabase","sourceName":"TDK product database","retrievedDate":"2026-07-31"}]}}}})KREC";
json spec(const char* line) {
    auto r = kelvin::extract_magnetic(real_mag(line));
    REQUIRE(r.has_value());
    return mag_spec_xref(*r);
}
json rank(const json& orig, const json& cands) {
    kelvin::crossref::Options opt;
    opt.max_results = 50;
    return kelvin::crossref::cross_reference("magnetic", orig, cands, opt);
}
json one(const json& orig, const json& cand) {
    const json r = rank(orig, json::array({cand}));
    REQUIRE(r["candidates"].size() == 1);
    return r["candidates"][0];
}
int position_of(const json& r, const std::string& mpn) {
    int i = 0;
    for (const auto& c : r["candidates"]) {
        if (c.value("mpn", "") == mpn) return i;
        ++i;
    }
    return -1;
}
}  // namespace dec1113_i

// I1 (owner 2026-11-13): a magnetic whose record states no rated current, against an original
// that states one, takes the FAIL-sized penalty and a note, and NO cap (the capacitor
// ESR-absent precedent). Qarlos r14 25916475: 744766115 (0.6 A) ranked AMT45S-150-2P-TL000
// (no rated current on record) ahead of B82432T1153K000 (0.902 A stated).
TEST_CASE("dec 2026-11-13 I1: magnetic rated current absent from the substitute is penalised, "
          "noted, capped at major_review",
          "[qarlos][crossref][magnetic][rated-current-absent]") {
    using namespace dec1113_i;
    const json o = spec(k744766115), amt = spec(kAMT45S1502P), b82 = spec(kB82432T1153K000);
    // The premise: the original states its rating, AMT45S does not, B82432T does.
    REQUIRE(o["rated_current"] == 0.6);
    REQUIRE(amt["rated_current"].is_null());
    REQUIRE(b82["rated_current"].get<double>() == Approx(0.902));
    const json r = rank(o, json::array({amt, b82}));
    const int p_amt = position_of(r, "AMT45S-150-2P-TL000"), p_b82 = position_of(r, "B82432T1153K000");
    REQUIRE(p_amt >= 0);
    REQUIRE(p_b82 >= 0);
    CHECK(p_b82 < p_amt);
    const json& c = r["candidates"][p_amt];
    CHECK(verdict_of(c, "rated_current") == "unverified");
    CHECK(has_note(c, "substitute's record carries no rated current — the original states one "
                      "(0.6 A)"));
    CHECK(c["direction"] == "unknown");

    // Boundary: the same substitute stating the original's rating carries no such note, costs
    // exactly the FAIL penalty less, and grades minor_review. The absence is capped: neither a
    // rated nor a saturation current on record is major_review at best (owner 2026-12-25, ABT
    // #4135; the expectation changed with their yes on 2026-12-26, it was "not capped").
    json amt_rated = amt;
    amt_rated["rated_current"] = 0.6;
    const json absent = one(o, amt), stated = one(o, amt_rated);
    CHECK(verdict_of(stated, "rated_current") == "pass");
    CHECK_FALSE(has_note(stated, "carries no rated current"));
    CHECK(absent["penalty"].get<double>() - stated["penalty"].get<double>() ==
          Approx(kelvin::crossref::Options{}.gate_weight * kelvin::crossref::kVerdictFailPenalty));
    CHECK(stated["grade"] == "minor_review");
    CHECK(absent["grade"] == "major_review");

    // Chip beads share the axis in the code but are not in the owner's decision: a bead's
    // missing rating keeps the unweighed treatment (no penalty, no such note).
    json bo = {{"mpn", "BEAD_O"}, {"impedance_100mhz", 600.0}, {"impedance_peak", 600.0},
               {"impedance_peak_freq", 1e8}, {"dcr", 0.3}, {"rated_current", 0.5}};
    json bs = bo;
    bs["mpn"] = "BEAD_S";
    bs["lifecycle_status"] = "production";
    bs.erase("rated_current");
    kelvin::crossref::Options opt;
    const json bead = kelvin::crossref::cross_reference("chipBead", bo, json::array({bs}),
                                                        opt)["candidates"][0];
    CHECK(verdict_of(bead, "rated_current") == "unverified");
    CHECK_FALSE(has_note(bead, "carries no rated current"));
    CHECK(has_note(bead, "the original states its rated current; the substitute's record does not"));
}

// I2 (owner 2026-11-13): a magnetic dual chip code "IIII (MMMM Metric)" is decoded from its
// metric half and set against the other side's drawn body. More than 1.5x apart on either
// sorted axis is an established size difference; inside the band the fit is UNVERIFIED.
TEST_CASE("dec 2026-11-13 I2: a magnetic dual chip code against a drawn body", 
          "[qarlos][crossref][magnetic][dual-code]") {
    using namespace dec1113_i;
    using kelvin::crossref::magnetic_dual_code_body;
    // Decoding: only the dual form, from its metric half, axes sorted.
    const auto d8080 = magnetic_dual_code_body("3131 (8080 Metric)");
    REQUIRE(d8080.has_value());
    CHECK(*d8080->length == Approx(8.0e-3));
    CHECK(*d8080->width == Approx(8.0e-3));
    CHECK_FALSE(d8080->height.has_value());
    const auto d0402 = magnetic_dual_code_body("01005 (0402 Metric)");
    REQUIRE(d0402.has_value());
    CHECK(*d0402->length == Approx(0.4e-3));
    CHECK(*d0402->width == Approx(0.2e-3));
    const auto d0510 = magnetic_dual_code_body("0204 (0510 Metric)");
    REQUIRE(d0510.has_value());
    CHECK(*d0510->length == Approx(1.0e-3));  // sorted: 0.5 x 1.0 -> 1.0 x 0.5
    CHECK(*d0510->width == Approx(0.5e-3));
    CHECK_FALSE(magnetic_dual_code_body("0402").has_value());   // bare code: never
    CHECK_FALSE(magnetic_dual_code_body("8080").has_value());
    CHECK_FALSE(magnetic_dual_code_body("0805 (1608 Metric)").has_value());  // contradicts itself
    CHECK_FALSE(magnetic_dual_code_body("No Tabs").has_value());

    // Qarlos bench 20276947: LQH88PN220M38L (8.0 x 8.0 mm by its code) -> AGP4233-223ME, drawn
    // 40.3 x 36.8 mm. Overflow, not an unverified footprint.
    {
        const json o = spec(kLQH88PN220M38L), s = spec(kAGP4233223ME);
        REQUIRE(o["length_m"].is_null());
        REQUIRE(o["case_code"] == "3131 (8080 Metric)");
        const json c = one(o, s);
        CHECK(c["footprint"] == "overflows");
        CHECK(verdict_of(c, "footprint") == "fail");
        CHECK(c["grade"] == "redesign");
        CHECK(has_note(c, "its chip code '3131 (8080 Metric)' decodes (metric half) to 8 x 8 mm"));
    }
    // Qarlos bench 20784754: LQP02HV18NJ02L (0.4 x 0.2 mm) -> MHQ1005P18NGT000, drawn 1.0 x 0.5.
    {
        const json o = spec(kLQP02HV18NJ02L), s = spec(kMHQ1005P18NGT000);
        REQUIRE(o["length_m"].is_null());
        const json c = one(o, s);
        CHECK(c["footprint"] == "overflows");
        CHECK(c["grade"] == "redesign");
        CHECK(has_note(c, "decodes (metric half) to 0.4 x 0.2 mm"));
    }
    // Inside the band: LQH88PN220M38L -> 744071220, drawn 8.0 x 8.0 mm. The code does not
    // prove the land: UNVERIFIED, never 'fits', capped like any one-sided unknown footprint.
    const json o = spec(kLQH88PN220M38L), we = spec(k744071220);
    {
        const json c = one(o, we);
        CHECK(c["footprint"] == "unknown");
        CHECK(verdict_of(c, "footprint") == "unverified");
        CHECK(c["grade"] != "drop_in");
        CHECK(has_note(c, "within 1.5x on both axes, but a decoded code is not a drawn land"));
    }
    // Boundaries at 1.5x either way (8.0 mm decoded).
    auto sized = [&](double l_mm, double w_mm) {
        json s = we;
        s["length_m"] = l_mm * 1e-3;
        s["width_m"] = w_mm * 1e-3;
        return one(o, s);
    };
    CHECK(sized(11.9, 8.0)["footprint"] == "unknown");          // 1.4875x: inside
    CHECK(sized(12.1, 8.0)["footprint"] == "one_size_larger");  // 1.5125x: established
    CHECK(sized(8.0, 5.4)["footprint"] == "unknown");           // 0.675x: inside
    CHECK(sized(8.0, 5.3)["footprint"] == "smaller");           // 0.6625x: established
    // A bare code on the original is never decoded: the original-states-no-land branch.
    json bare = spec(kLQP02HV18NJ02L);
    bare["case_code"] = "0402";
    const json cb = one(bare, spec(kMHQ1005P18NGT000));
    CHECK(cb["footprint"] == "unknown");
    CHECK_FALSE(has_note(cb, "decodes (metric half)"));
}

// I3 (owner 2026-11-13): Isat stated by neither record keeps its UNVERIFIED row and now
// carries a note.
TEST_CASE("dec 2026-11-13 I3: Isat stated by neither record carries a note",
          "[qarlos][crossref][isat][isat-both-unstated]") {
    using namespace isat_both_unstated;
    const json c = one(spec(kLSQCA201616T680M), spec(kLQH2MCN680K02));
    CHECK(verdict_of(c, "saturation_current") == "unverified");
    CHECK(has_note(c, "saturation current stated by neither record"));
    // Boundary: Isat stated on either side -> no such note.
    json o = spec(kLSQCA201616T680M);
    o["saturation_current"] = 0.2;
    json s = spec(kLQH2MCN680K02);
    s["saturation_current"] = 0.25;
    CHECK_FALSE(has_note(one(o, s), "saturation current stated by neither record"));
}

// I4 (owner 2026-11-13): a position count stated by one record only counts toward the 3+
// one-sided identity cap. 05FHJ-SM1-TB (JST FHJ, no positions, gender or rows on record)
// against TE 1-1734242-0 (10 positions, female, 1 row): three gaps -> major_review. Spec blocks
// exactly as web/src/crossref.js builds them from the shard rows.
TEST_CASE("dec 2026-11-13 I4: a one-sided positions gap counts toward the identity-gap cap",
          "[qarlos][crossref][connector][positions-one-sided]") {
    const json orig = conn_spec("05FHJ-SM1-TB",
                                {{"family", "fpcFfc"}, {"pitch_mm", 0.5}, {"rated_current_A", 0.5},
                                 {"rated_voltage_V", 50.0}, {"temp_min_C", -25.0},
                                 {"temp_max_C", 85.0}, {"mounting", "smt"},
                                 {"orientation", "rightAngle"}});
    const json cand = with_status(conn_spec("1-1734242-0",
                                {{"family", "fpcFfc"}, {"positions", 10.0}, {"polarity", "female"},
                                 {"rows", 1.0}, {"pitch_mm", 0.5}, {"rated_current_A", 0.5},
                                 {"rated_voltage_V", 50.0}, {"mounting", "smt"},
                                 {"orientation", "rightAngle"}}),
                                  // Status obsolete -> nrnd (owner 2026-11-29, ABT #2616): an
                                  // obsolete substitute is now a lifecycle FAIL (major_review),
                                  // which would hide the identity-gap cap this guards.
                                  "nrnd");
    REQUIRE(orig["positions"].is_null());
    REQUIRE(orig["polarity"].is_null());
    REQUIRE(orig["rows"].is_null());
    const json c = conn_one(orig, cand);
    // Owner 2026-11-13 (W1): only axes the ORIGINAL states count toward the 3+ gap cap. Every gap
    // here is stated by the candidate alone, so the cap no longer applies.
    CHECK(c["grade"] == "minor_review");
    CHECK_FALSE(has_note(c, "3 connector identity axes are unverified (stated on one side only: "));
    CHECK(has_note(c, "contact positions"));
    // Boundary: with the gender stated alike on both sides only two gaps remain (positions,
    // rows) — the one-sided cap below drop_in, not major_review.
    json o2 = orig;
    o2["polarity"] = "female";
    const json c2 = conn_one(o2, cand);
    CHECK(c2["grade"] == "minor_review");
    CHECK_FALSE(has_note(c2, "connector identity axes are unverified"));
}


// ── Owner decisions 2026-11-13, agent K: programmable oscillator frequency range ──
// TDAS ab9f3c4 added electrical.frequencyRange {minimum, maximum} (Hz) for a programmable
// blank. No TAS record states it yet (ABT #2381 asks TAS to fill it), so the tests take the
// REAL SiTime records (timing_devices.ndjson of the frozen bench data, TAS 9cb6cf8,
// distributorsInfo dropped) and add the range the test needs; the extractor reads it and the
// spec block is built as web/src/crossref.js builds it.
namespace dec_1113_k {
// timing_devices.ndjson line 594: SiT3901 (programmable, CMOS, 1.8-2.25 V, no frequency)
const char* kSiT3901 = R"KREC({"timeBase":{"oscillator":{"manufacturerInfo":{"name":"SiTime","reference":"SiT3901","status":"production","datasheetUrl":"https://www.sitime.com/datasheet/SiT3901","series":"SiT3901","datasheetInfo":{"part":{"partNumber":"SiT3901","series":"SiT3901","package":"1508, 4 pad","qualification":"Automotive (AEC-Q100)","description":"SiTime Digitally Controlled XO, configurable 1-26 MHz"},"electrical":{"technology":"programmable","frequencyStability":4.9999999999999996e-05,"outputType":"cmos","supply":{"minimumSupplyVoltage":1.8,"maximumSupplyVoltage":2.25,"currentConsumption":0.00011},"startupTime":0.075,"rmsPhaseJitter":8e-10,"jitterBandLow":12000.0,"jitterBandHigh":20000000.0,"pullRange":0.15},"provenance":[{"source":"manufacturerParametric","sourceName":"SiTime parametric search","fields":["electrical.technology","electrical.frequencyStability","electrical.outputType","electrical.supply","electrical.startupTime","electrical.rmsPhaseJitter","electrical.jitterBandLow","electrical.jitterBandHigh","electrical.pullRange"],"verification":"partNamed","verificationDate":"2026-10-09"}],"thermal":{"operatingTemperature":{"minimum":-40,"maximum":85}}}}}}})KREC";
// timing_devices.ndjson line 595: SiT3907 (programmable, CMOS, 1.8-3.3 V, no frequency)
const char* kSiT3907 = R"KREC({"timeBase":{"oscillator":{"manufacturerInfo":{"name":"SiTime","reference":"SiT3907","status":"production","datasheetUrl":"https://www.sitime.com/datasheet/SiT3907","series":"SiT3907","datasheetInfo":{"part":{"partNumber":"SiT3907","series":"SiT3907","package":"3225, 4 pad","description":"SiTime Digitally Controlled XO, configurable 1-220 MHz"},"electrical":{"technology":"programmable","frequencyStability":9.999999999999999e-06,"outputType":"cmos","supply":{"minimumSupplyVoltage":1.8,"maximumSupplyVoltage":3.3,"currentConsumption":0.032},"startupTime":0.01,"rmsPhaseJitter":6e-13,"jitterBandLow":12000.0,"jitterBandHigh":20000000.0,"pullRange":0.0015999999999999999},"provenance":[{"source":"manufacturerParametric","sourceName":"SiTime parametric search","fields":["electrical.technology","electrical.frequencyStability","electrical.outputType","electrical.supply","electrical.startupTime","electrical.rmsPhaseJitter","electrical.jitterBandLow","electrical.jitterBandHigh","electrical.pullRange"],"verification":"partNamed","verificationDate":"2026-10-09"}],"thermal":{"operatingTemperature":{"minimum":-40,"maximum":85}}}}}}})KREC";

// The record with frequencyRange (and optionally an ordered frequency) set, Hz.
json with_range(const char* line, std::optional<double> lo, std::optional<double> hi,
                std::optional<double> f = std::nullopt) {
    json rec = json::parse(line);
    json& e = rec["timeBase"]["oscillator"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
    if (lo && hi) e["frequencyRange"] = {{"minimum", *lo}, {"maximum", *hi}};
    if (f) e["frequency"] = *f;
    return rec;
}
json spec(const json& rec, const std::string& mpn) {
    auto r = kelvin::extract_timing(rec);
    REQUIRE(r.has_value());
    auto nz = [](double v) { return std::isnan(v) || !(v > 0) ? json(nullptr) : json(v); };
    auto raw = [](double v) { return std::isnan(v) ? json(nullptr) : json(v); };
    auto str_or_null = [](const std::string& s) { return s.empty() ? json(nullptr) : json(s); };
    return json{{"mpn", mpn},
                {"length_m", nz(r->length_m)}, {"width_m", nz(r->width_m)},
                {"height_m", nz(r->height_m)}, {"case_code", r->case_code}, {"mount", r->mount},
                {"lead_pitch_m", nz(r->lead_pitch_m)}, {"is_production", r->is_production},
                {"lifecycle_status", r->status.empty() ? json(nullptr) : json(r->status)},
                {"provenance_retracted", r->provenance_retracted},
                {"provenance_inferred_only", r->provenance_inferred_only},
                {"box_axes_ambiguous", r->box_axes_ambiguous},
                {"subtype", r->device_type}, {"technology", r->technology},
                {"device_type", r->device_type}, {"frequency", nz(r->frequency)},
                {"frequency_range_min", nz(r->frequency_min)},
                {"frequency_range_max", nz(r->frequency_max)},
                {"load_capacitance", nullptr}, {"load_capacitance_pF", nullptr},
                {"built_in_capacitance", nz(r->built_in_capacitance)}, {"esr", nz(r->esr)},
                {"output_type", str_or_null(r->output_type)}, {"mode", str_or_null(r->mode)},
                {"enable_function", str_or_null(r->enable_function)},
                {"supply_min_V", nz(r->vsupply_min)}, {"supply_max_V", nz(r->vsupply_max)},
                {"tolerance_ppm", std::isnan(r->frequency_tolerance) ? json(nullptr)
                                                                    : json(r->frequency_tolerance * 1e6)},
                {"stability_ppm", std::isnan(r->frequency_stability) ? json(nullptr)
                                                                    : json(r->frequency_stability * 1e6)},
                {"temp_min_C", raw(r->temp_min_c)}, {"temp_max_C", raw(r->temp_max_c)}};
}
json rank(const json& orig, const json& cands) {
    return kelvin::crossref::cross_reference("timeBase", orig, cands);
}
json by_mpn(const json& r, const std::string& mpn) {
    for (const auto& c : r.at("candidates"))
        if (c.value("mpn", "") == mpn) return c;
    FAIL("candidate " << mpn << " not in the ranking");
    return json();
}
}  // namespace dec_1113_k

TEST_CASE("dec-1113 K2: the extractor reads a programmable frequency range, both ends or neither",
          "[qarlos][crossref][timing][programmable][dec-1113-k]") {
    using namespace dec_1113_k;
    auto r = kelvin::extract_timing(with_range(kSiT3901, 1e6, 26e6));
    REQUIRE(r);
    CHECK(r->frequency_min == Approx(1e6));
    CHECK(r->frequency_max == Approx(26e6));
    CHECK(std::isnan(r->frequency));
    // The record as TAS has it (no range): nothing read.
    auto bare = kelvin::extract_timing(json::parse(kSiT3901));
    REQUIRE(bare);
    CHECK(std::isnan(bare->frequency_min));
    CHECK(std::isnan(bare->frequency_max));
    // A range whose minimum exceeds its maximum states no span.
    auto inverted = kelvin::extract_timing(with_range(kSiT3901, 26e6, 1e6));
    REQUIRE(inverted);
    CHECK(std::isnan(inverted->frequency_min));
    CHECK(std::isnan(inverted->frequency_max));
}

TEST_CASE("dec-1113 K2: a programmable blank is admitted only when the original's frequency is in its range",
          "[qarlos][crossref][timing][programmable][dec-1113-k]") {
    using namespace dec_1113_k;
    // SiT3901 ordered at 10 MHz (a programmable original that states its frequency) against
    // SiT3907 blanks: 1-220 MHz holds 10 MHz; 20-220 MHz does not.
    const json orig = spec(with_range(kSiT3901, 1e6, 26e6, 10e6), "SiT3901@10MHz");
    const json in_range = spec(with_range(kSiT3907, 1e6, 220e6), "SiT3907 1-220");
    const json out_range = spec(with_range(kSiT3907, 20e6, 220e6), "SiT3907 20-220");
    // Boundary: the range ends exactly on the original's frequency (inclusive).
    const json edge = spec(with_range(kSiT3907, 10e6, 220e6), "SiT3907 10-220");
    const json r = rank(orig, json::array({in_range, out_range, edge}));
    const json a = by_mpn(r, "SiT3907 1-220");
    CHECK(a["status"] != "no_substitute");
    CHECK(verdict_of(a, "frequency") == "pass");
    CHECK(has_note(a, "programmable blank: the original's 10000000 Hz lies inside the substitute's "
                      "programmable range (1000000 Hz to 220000000 Hz) — order it programmed to "
                      "10000000 Hz"));
    const json b = by_mpn(r, "SiT3907 20-220");
    CHECK(b["status"] == "no_substitute");
    CHECK(b["reason"] == "the original's frequency lies outside the substitute's programmable range");
    CHECK(has_note(b, "lies outside the substitute's programmable range"));
    CHECK(by_mpn(r, "SiT3907 10-220")["status"] != "no_substitute");
    CHECK(verdict_of(by_mpn(r, "SiT3907 10-220"), "frequency") == "pass");
    // An ORDERED programmable part still needs the exact frequency (range ignored once a
    // frequency is stated): 12 MHz inside 1-220 MHz is still a different part.
    const json ordered = spec(with_range(kSiT3907, 1e6, 220e6, 12e6), "SiT3907@12MHz");
    const json ro = rank(orig, json::array({ordered}));
    CHECK(by_mpn(ro, "SiT3907@12MHz")["status"] == "no_substitute");
    CHECK(by_mpn(ro, "SiT3907@12MHz")["reason"] == "an identity parameter differs from the original");
}

TEST_CASE("dec-1113 K2: a programmable original stating only a range takes candidates covering it",
          "[qarlos][crossref][timing][programmable][dec-1113-k]") {
    using namespace dec_1113_k;
    const json orig = spec(with_range(kSiT3901, 1e6, 26e6), "SiT3901 1-26");
    const json covers = spec(with_range(kSiT3907, 1e6, 220e6), "SiT3907 1-220");
    const json short_lo = spec(with_range(kSiT3907, 2e6, 220e6), "SiT3907 2-220");
    const json short_hi = spec(with_range(kSiT3907, 1e6, 25e6), "SiT3907 1-25");
    const json ordered = spec(with_range(kSiT3907, std::nullopt, std::nullopt, 10e6), "SiT3907@10MHz");
    const json none = spec(json::parse(kSiT3907), "SiT3907 as in TAS");
    const json r = rank(orig, json::array({covers, short_lo, short_hi, ordered, none}));
    CHECK(by_mpn(r, "SiT3907 1-220")["status"] != "no_substitute");
    CHECK(verdict_of(by_mpn(r, "SiT3907 1-220"), "frequency") == "pass");
    CHECK(has_note(by_mpn(r, "SiT3907 1-220"), "programmable range covers the original's"));
    for (const char* m : {"SiT3907 2-220", "SiT3907 1-25"}) {
        CHECK(by_mpn(r, m)["status"] == "no_substitute");
        CHECK(by_mpn(r, m)["reason"] == "the substitute's programmable range does not cover the original's");
    }
    CHECK(by_mpn(r, "SiT3907@10MHz")["status"] == "no_substitute");
    CHECK(by_mpn(r, "SiT3907@10MHz")["reason"] ==
          "a fixed-frequency part does not cover the original's programmable range");
    CHECK(by_mpn(r, "SiT3907 as in TAS")["status"] == "no_substitute");
}

TEST_CASE("dec-1113 K2: fixed-frequency oscillators are unaffected by the programmable range",
          "[qarlos][crossref][timing][programmable][dec-1113-k]") {
    using namespace dec_1113_k;
    // A quartz XO (MSH302548AH-50.000MHZ-T3, 50 MHz) against a programmable blank whose range
    // holds 50 MHz: still the technology identity's rejection, never a range admission.
    const json xo = timing_tech::spec(timing_tech::kMSH302548AH_50_000MHZ_T3);
    const json blank = spec(with_range(kSiT3907, 1e6, 220e6), "SiT3907 1-220");
    const json r = rank(xo, json::array({blank}));
    CHECK(by_mpn(r, "SiT3907 1-220")["status"] == "no_substitute");
    CHECK(by_mpn(r, "SiT3907 1-220")["reason"] == "an identity parameter differs from the original");
    CHECK_FALSE(has_note(by_mpn(r, "SiT3907 1-220"), "programmable"));
    // And a programmable original never takes a fixed XO through its range.
    json xo50 = xo;
    xo50["mpn"] = "XO-10MHz";
    xo50["frequency"] = 10e6;
    const json porig = spec(with_range(kSiT3901, 1e6, 26e6, 10e6), "SiT3901@10MHz");
    const json rp = rank(porig, json::array({xo50}));
    CHECK(by_mpn(rp, "XO-10MHz")["status"] == "no_substitute");
    CHECK_FALSE(has_note(by_mpn(rp, "XO-10MHz"), "programmable"));
}


// ── Owner decision 2026-11-13, group M0: a blank for a fixed frequency needs ordering ──
// A programmable blank admitted for an original that states one fixed frequency inside the
// blank's range must be ORDERED programmed to that frequency: it is capped at minor_review,
// never a plain drop_in, and keeps the 'order it programmed to X Hz' note. The pair below is
// the same SiT3901 record on both sides — ordered at 10 MHz against its own 1-26 MHz blank —
// so nothing but the ordering step stands between it and drop_in.
TEST_CASE("dec-1113 M0: a programmable blank for a fixed-frequency original is capped at minor_review",
          "[qarlos][crossref][timing][programmable][dec-1113-m]") {
    using namespace dec_1113_k;
    const json orig = spec(with_range(kSiT3901, 1e6, 26e6, 10e6), "SiT3901@10MHz");
    const json blank = spec(with_range(kSiT3901, 1e6, 26e6), "SiT3901 1-26");
    const json r = rank(orig, json::array({blank}));
    const json c = by_mpn(r, "SiT3901 1-26");
    CHECK(c["status"] != "no_substitute");
    CHECK(verdict_of(c, "frequency") == "pass");
    CHECK(c["grade"] == "minor_review");
    CHECK(c["status"] == "partial");
    CHECK(has_note(c, "order it programmed to 10000000 Hz"));
    // A blank whose range covers a programmable original's RANGE is not an ordering step
    // for a fixed frequency: the M0 cap does not apply (that original was a blank itself).
    const json borig = spec(with_range(kSiT3901, 1e6, 26e6), "SiT3901 blank");
    const json rb = rank(borig, json::array({blank}));
    CHECK(by_mpn(rb, "SiT3901 1-26")["grade"] == "drop_in");
}

// ── Owner decisions 2026-11-13, agent K: tantalum EIA letter = EIA size code ────
// Within an EIA-letter series (293D, 593D, T83, T55, T50, T51, TMCH) a case letter and its EIA
// size code are one case identity: A = 1206 / 3216, B = 1210 / 3528, C = 2312 / 6032,
// D = 2917 / 7343. KEMET T499 states "1206" for its A case.
namespace dec_1113_k1 {
// capacitors.ndjson line 434685: 293D225X9010A2TE3 (Vishay 293D, case "A", 2.2 uF / 10 V),
// spec as web/src/crossref.js builds it from the v22 shard row of the frozen bench data.
const char* k293D225X9010A2TE3 = R"KSPEC({"mpn":"293D225X9010A2TE3","lifecycle_status":null,"length_m":null,"width_m":null,"height_m":null,"case_code":"A","mount":"SMT","lead_pitch_m":null,"is_production":false,"provenance_retracted":false,"box_axes_ambiguous":false,"value_si":0.0000022,"voltage":10,"esr":6.3,"ripple_current":0.11,"technology":"tantalum-mno2","dielectric_code":"","family":"293D","voltage_ac":null,"esr_frequency":100000,"temp_min_C":-55,"temp_max_C":125,"ripple_current_frequency":100000,"safety_class":null,"capacitance_min":0.00000198,"capacitance_max":0.00000242,"lead_form":null,"qualified_spec":null,"qualified_grade":null,"qualified_failure_rate":null})KSPEC";
}  // namespace dec_1113_k1

TEST_CASE("dec-1113 K1: an EIA-series tantalum letter and its EIA size code are one case",
          "[qarlos][crossref][tantalum][dec-1113-k]") {
    using kelvin::crossref::capacitor_case_identities;
    auto same = [](const std::string& oc, const std::string& os, const std::string& sc,
                   const std::string& ss, bool o_ok = true, bool s_ok = true) {
        const auto ids = capacitor_case_identities(oc, os, o_ok, sc, ss, s_ok);
        return ids.first == ids.second;
    };
    // The four owner pairs, both spellings, both directions.
    CHECK(same("A", "293D", "1206", ""));
    CHECK(same("A", "293D", "3216", ""));
    CHECK(same("1206", "", "A", "T83"));
    CHECK(same("B", "593D", "1210", ""));
    CHECK(same("B", "T55", "3528", ""));
    CHECK(same("C", "T83", "2312", ""));
    CHECK(same("C", "T51", "6032", ""));
    CHECK(same("D", "TMCH", "2917", ""));
    CHECK(same("D", "T50", "7343", ""));
    // The catalogue's other spellings of the same sizes: metric-height, dual, marked metric.
    CHECK(same("A", "293D", "3216-18", ""));
    CHECK(same("B", "293D", "3528-21", ""));
    CHECK(same("D", "293D", "7343-31", ""));
    CHECK(same("D", "293D", "2917 (7343 Metric)", ""));
    CHECK(same("B", "293D", "1411 (3528 Metric)", ""));  // the metric half names 3528
    CHECK(same("A", "293D", "3216M/1206", ""));
    // Boundaries: a different size, or a dual string contradicting itself, is still different.
    CHECK_FALSE(same("A", "293D", "1210", ""));
    CHECK_FALSE(same("A", "293D", "3528-21", ""));
    CHECK_FALSE(same("D", "293D", "1206 (7343 Metric)", ""));
    // A bare 1411 of no stated technology is not read (L1 maps KEMET's 1411 / 2817 on a
    // TANTALUM record only: see the r17-L1 tantalum test).
    CHECK_FALSE(same("B", "293D", "1411", ""));
    // Only EIA-letter series: CWR06's "A" (2.54 x 1.27 mm) is not 1206, nor is a letter with no
    // series, nor an EIA-series letter on a leaded body.
    CHECK_FALSE(same("A", "CWR06", "1206", ""));
    CHECK_FALSE(same("A", "194D", "3216", ""));
    CHECK_FALSE(same("A", "", "1206", ""));
    CHECK_FALSE(same("A", "293D", "1206", "", /*o_ok=*/false));
    // E = 7343-43 shares D's land at another height. Agent K left it unmapped as the owner's
    // call; the owner decided it on 2026-11-13 (L2: land = case, height compared separately),
    // so this assertion was reversed with that decision.
    CHECK(same("E", "293D", "7343-43", ""));
    CHECK(same("V", "293D", "7343-20", ""));
    CHECK(same("E", "293D", "D", "T83"));
    // Unchanged where no EIA-series letter is involved: an unmarked metric "3216" against
    // "1206" is not guessed, and letter against letter compares as before.
    CHECK_FALSE(same("3216", "", "1206", ""));
    CHECK(same("A", "293D", "A", "T95"));
    CHECK(same("A", "CWR06", "A", "293D"));

    // The real pair: Vishay 293D225X9010A2TE3 ("A") against KEMET T499A225K010ATE8K0 ("1206"),
    // same 2.2 uF / 10 V. It came back different_case ("A -> 1206"); now the same case.
    using namespace dec_1113_j;
    const json v293 = sp(dec_1113_k1::k293D225X9010A2TE3), t499 = sp(kT499A225K010ATE8K0);
    const json c = by_mpn(rank("capacitor", v293, json::array({t499})), "T499A225K010ATE8K0");
    CHECK(c["footprint"] != "different_case");
    CHECK_FALSE(has_note(c, "different package/case"));
    CHECK(c["footprint"] == "fits");
    const json back = by_mpn(rank("capacitor", t499, json::array({v293})), "293D225X9010A2TE3");
    CHECK(back["footprint"] != "different_case");
    CHECK_FALSE(has_note(back, "different package/case"));
    // CWR06DC155JCA's sibling path stays different: its "A" is CWR06's 2.54 x 1.27 mm.
    const json cwr = by_mpn(rank("capacitor", sp(kCWR06DC155JCA), json::array({t499})),
                            "T499A225K010ATE8K0");
    CHECK(cwr["footprint"] == "different_case");
    CHECK(has_note(cwr, "different package/case (A -> 1206) — 2.54 x 1.27 mm against 3.2 x 1.6 mm"));
}


// ── Qarlos r17-r19, group M: diode Cj bound, breakdown window, reject direction ───────────
// Specs below are the cross-reference specs web/src/crossref.js builds from the shard rows of
// the real records (TAS 3d2be2e, tools/qarlos/bench/data-3d2be2e), as the probe printed them.
namespace r17m {
// diodes: CDSOD323-T12C-DSL (Bourns ESD, 3 pF at 0 V)
const char* kCDSOD323_T12C_DSL = R"KSPEC({"mpn": "CDSOD323-T12C-DSL", "length_m": null, "width_m": null, "height_m": null, "case_code": "SOD-323", "mount": "", "lead_pitch_m": null, "is_production": false, "provenance_retracted": false, "box_axes_ambiguous": false, "vrrm": 12, "if_avg": null, "vf": null, "power_dissipation": null, "qrr": null, "trr": null, "technology": "esd", "die_configuration": null, "internal_connection": null, "vz_min_V": 13.3, "vz_max_V": null, "vz_tolerance_pct": null, "clamping_voltage": null, "clamping_current": null, "peak_pulse_power": null, "peak_pulse_current": null, "junction_capacitance": 3e-12, "junction_capacitance_vr": 0, "clamping_waveform": "", "peak_pulse_power_waveform": "", "peak_pulse_current_waveform": "", "tj_max": 150, "qualification": ""})KSPEC";
// diodes: SD12T1G (onsemi ESD, 150 pF at no stated bias) and SD12CT1G (64 pF)
const char* kSD12T1G = R"KSPEC({"mpn": "SD12T1G", "lifecycle_status": "production", "length_m": null, "width_m": null, "height_m": null, "case_code": "SOD-323", "mount": "", "lead_pitch_m": null, "is_production": true, "provenance_retracted": false, "box_axes_ambiguous": false, "vrrm": 12, "if_avg": null, "vf": null, "power_dissipation": null, "qrr": null, "trr": null, "technology": "esd", "die_configuration": null, "internal_connection": null, "vz_min_V": 13.3, "vz_max_V": null, "vz_tolerance_pct": null, "clamping_voltage": null, "clamping_current": null, "peak_pulse_power": 350, "peak_pulse_current": null, "junction_capacitance": 1.5e-10, "junction_capacitance_vr": null, "clamping_waveform": "", "peak_pulse_power_waveform": "", "peak_pulse_current_waveform": "", "tj_max": null, "qualification": ""})KSPEC";
// diodes: 5.0SMDJ100A-QH (Bourns TVS, breakdown 111-123 V)
const char* k5_0SMDJ100A_QH = R"KSPEC({"mpn": "5.0SMDJ100A-QH", "length_m": null, "width_m": null, "height_m": null, "case_code": "DO-214AB", "mount": "", "lead_pitch_m": null, "is_production": false, "provenance_retracted": false, "box_axes_ambiguous": false, "vrrm": 100, "if_avg": null, "vf": null, "power_dissipation": null, "qrr": null, "trr": null, "technology": "tvs", "die_configuration": null, "internal_connection": null, "vz_min_V": 111, "vz_max_V": 123, "vz_tolerance_pct": 5.128205128205128, "clamping_voltage": 162, "clamping_current": 30.9, "peak_pulse_power": 5000, "peak_pulse_current": 30.9, "junction_capacitance": null, "junction_capacitance_vr": null, "clamping_waveform": "10/1000", "peak_pulse_power_waveform": "10/1000", "peak_pulse_current_waveform": "10/1000", "tj_max": 150, "qualification": ""})KSPEC";
// diodes: 15KP100A (Littelfuse TVS, breakdown minimum 111 V, no maximum on record)
const char* k15KP100A = R"KSPEC({"mpn": "15KP100A", "lifecycle_status": "obsolete", "length_m": null, "width_m": null, "height_m": null, "case_code": "P600", "mount": "", "lead_pitch_m": null, "is_production": false, "provenance_retracted": false, "box_axes_ambiguous": false, "vrrm": 100, "if_avg": null, "vf": null, "power_dissipation": null, "qrr": null, "trr": null, "technology": "tvs", "die_configuration": null, "internal_connection": null, "vz_min_V": 111, "vz_max_V": null, "vz_tolerance_pct": null, "clamping_voltage": 162, "clamping_current": 93, "peak_pulse_power": 15000, "peak_pulse_current": 93, "junction_capacitance": null, "junction_capacitance_vr": null, "clamping_waveform": "10/1000", "peak_pulse_power_waveform": "10/1000", "peak_pulse_current_waveform": "10/1000", "tj_max": 150, "qualification": ""})KSPEC";
// diodes: 15KPA100A (Littelfuse TVS, breakdown 111.7-122.3 V)
const char* k15KPA100A = R"KSPEC({"mpn": "15KPA100A", "lifecycle_status": "production", "length_m": null, "width_m": null, "height_m": null, "case_code": "P600", "mount": "", "lead_pitch_m": null, "is_production": true, "provenance_retracted": false, "box_axes_ambiguous": false, "vrrm": 100, "if_avg": null, "vf": null, "power_dissipation": null, "qrr": null, "trr": null, "technology": "tvs", "die_configuration": null, "internal_connection": null, "vz_min_V": 111.7, "vz_max_V": 122.3, "vz_tolerance_pct": 4.529914529914528, "clamping_voltage": 161.3, "clamping_current": 93.6, "peak_pulse_power": 15000, "peak_pulse_current": 93.6, "junction_capacitance": null, "junction_capacitance_vr": null, "clamping_waveform": "10/1000", "peak_pulse_power_waveform": "10/1000", "peak_pulse_current_waveform": "10/1000", "tj_max": 175, "qualification": ""})KSPEC";
// magnetics: AISC-0402HP-21NJ-T (Abracon, 21 nH, full land) and AC2218SQ-23NG (Bourns, 23 nH,
// no dimensions on record)
const char* kAISC_0402HP_21NJ_T = R"KSPEC({"mpn": "AISC-0402HP-21NJ-T", "length_m": 0.001, "width_m": 0.00055, "height_m": 0.0005, "case_code": "", "mount": "", "lead_pitch_m": null, "is_production": true, "provenance_retracted": false, "box_axes_ambiguous": false, "value_si": 2.1e-08, "saturation_current": 0.8, "saturation_points": [{"current": 0.8, "percent_drop": null, "temperature": null}], "rated_current": 0.8, "dcr": 0.16, "srf": 3300000000, "temp_min_C": -40, "temp_max_C": 125})KSPEC";
const char* kAC2218SQ_23NG = R"KSPEC({"mpn": "AC2218SQ-23NG", "length_m": null, "width_m": null, "height_m": null, "case_code": "", "mount": "", "lead_pitch_m": null, "is_production": true, "provenance_retracted": false, "box_axes_ambiguous": false, "value_si": 2.3e-08, "saturation_current": 4.4, "saturation_points": [{"current": 4.4, "percent_drop": null, "temperature": null}], "rated_current": null, "dcr": 0.1, "srf": null, "temp_min_C": -40, "temp_max_C": 125})KSPEC";

json one(const std::string& cat, const char* orig, const json& cand) {
    const json r = kelvin::crossref::cross_reference(cat, json::parse(orig), json::array({cand}));
    REQUIRE(r["candidates"].size() == 1);
    return r["candidates"][0];
}
}  // namespace r17m

// Finding M1 (Qarlos bench 20300704): CDSOD323-T12C-DSL states 3 pF at 0 V; SD12T1G states
// 150 pF at no bias and came back drop_in with "not directly comparable". Cj only falls as the
// reverse bias rises and every bias is >= 0 V, so at 0 V SD12T1G's Cj is at least 150 pF:
// 50x the original's, a FAIL on the both-state rule.
TEST_CASE("r17 M1: a Cj above the original's 0 V figure is worse whatever its unstated bias",
          "[qarlos][crossref][diode][r17-m]") {
    using namespace r17m;
    const json c = one("diode", kCDSOD323_T12C_DSL, json::parse(kSD12T1G));
    CHECK(verdict_of(c, "junction_capacitance") == "fail");
    CHECK(c["grade"] == "major_review");
    CHECK(c["direction"] != "equivalent");
    CHECK(has_note(c, "junction capacitance 150 pF at no stated reverse voltage against the "
                      "original's 3 pF at 0 V — Cj only falls as reverse bias rises"));
    CHECK_FALSE(has_note(c, "not directly comparable"));
    // Inside 2x the bound is only a lower bound: WARN, said so.
    json near = json::parse(kSD12T1G);
    near["mpn"] = "SD12T1G 5pF (variant)";
    near["lifecycle_status"] = "production";
    near["junction_capacitance"] = 5e-12;
    const json w = one("diode", kCDSOD323_T12C_DSL, near);
    CHECK(verdict_of(w, "junction_capacitance") == "warn");
    CHECK(has_note(w, "(a lower bound: it may be more than 2x)"));
    // At or below the original's figure with the bias unstated: still not comparable (at
    // 0 V it could be larger).
    json lower = json::parse(kSD12T1G);
    lower["mpn"] = "SD12T1G 2pF (variant)";
    lower["lifecycle_status"] = "production";
    lower["junction_capacitance"] = 2e-12;
    const json u = one("diode", kCDSOD323_T12C_DSL, lower);
    CHECK(verdict_of(u, "junction_capacitance") == "unverified");
    CHECK(has_note(u, "not directly comparable"));
    // The mirror bound: a substitute stated at a LOWER bias than the original's and already no
    // larger is no larger at the original's bias either — PASS.
    json orig5 = json::parse(kCDSOD323_T12C_DSL);
    orig5["junction_capacitance_vr"] = 5.0;
    json at0 = json::parse(kSD12T1G);
    at0["mpn"] = "SD12T1G 2pF@0V (variant)";
    at0["lifecycle_status"] = "production";
    at0["junction_capacitance"] = 2e-12;
    at0["junction_capacitance_vr"] = 0.0;
    const json r = kelvin::crossref::cross_reference("diode", orig5, json::array({at0}));
    CHECK(verdict_of(r["candidates"][0], "junction_capacitance") == "pass");
}

// Finding M2 (Qarlos bench 20575296): 5.0SMDJ100A-QH guarantees 111-123 V; 15KP100A states
// only its 111 V minimum. Equal minimums were a breakdown_window PASS although nothing says
// the substitute's window stays under 123 V.
TEST_CASE("r17 M2: breakdown window is unverified when the substitute states no upper end",
          "[qarlos][crossref][diode][r17-m]") {
    using namespace r17m;
    const json c = one("diode", k5_0SMDJ100A_QH, json::parse(k15KP100A));
    CHECK(verdict_of(c, "breakdown_window") == "unverified");
    CHECK(has_note(c, "the original's breakdown window tops out at 123 V; the substitute's "
                      "record states only its minimum (111 V)"));
    // Both upper ends stated: compared as before (122.3 V <= 123 V passes).
    const json p = one("diode", k5_0SMDJ100A_QH, json::parse(k15KPA100A));
    CHECK(verdict_of(p, "breakdown_window") == "pass");
}

// Finding M8 (Qarlos r17 27173223): AC2218SQ-23NG is rejected for having no land pattern on
// record, and read 'downgrade' although every parameter compared (23 vs 21 nH, Isat 4.4 vs
// 0.8 A, DCR 0.1 vs 0.16 ohm) is equal or better. A rejection for an absent datum measures
// no regression: direction 'unknown'.
TEST_CASE("r17 M8: a candidate rejected for missing data reads direction 'unknown'",
          "[qarlos][crossref][magnetic][r17-m]") {
    using namespace r17m;
    const json c = one("magnetic", kAISC_0402HP_21NJ_T, json::parse(kAC2218SQ_23NG));
    CHECK(c["status"] == "no_substitute");
    CHECK(c["reason"] == "no dimensional data — cannot verify footprint fit");
    CHECK(c["direction"] == "unknown");
    // A rejection for a compared mismatch keeps 'downgrade': the 12 V ESD part (breakdown
    // minimum 13.3 V) under the 100 V TVS original's working voltage.
    const json m = one("diode", k5_0SMDJ100A_QH, json::parse(kCDSOD323_T12C_DSL));
    CHECK(m["status"] == "no_substitute");
    CHECK(m["reason"] == "breakdown minimum at or below the original's working voltage");
    CHECK(m["direction"] == "downgrade");
}

// ── Qarlos r17-r19, group L (2026-11-13) ─────────────────────────────────────
// L-1: TE 3-641148-5 (6 positions, 3.96 mm pitch, no row count) against Amphenol
// 10167520-121253CLF (6 positions, 6 rows, 3.0 mm), connectors.ndjson records of data-3d2be2e.
// The candidate's 6/6 gave a per-row count of 1, an end-pin offset of 0 and pitch 'pass'.
TEST_CASE("r17-L1: a pitch difference over 0.1 mm fails even when a record reads one contact per row",
          "[qarlos][crossref][connector][r17-l]") {
    const json orig = conn_spec("3-641148-5", {{"family", "wireToBoard"}, {"positions", 6.0},
                                               {"pitch_mm", 3.96}, {"rated_current_A", 7.0},
                                               {"rated_voltage_V", 600.0}});
    const json cand = with_status(conn_spec("10167520-121253CLF",
                                {{"family", "wireToBoard"}, {"positions", 6.0}, {"rows", 6.0},
                                 {"pitch_mm", 3.0}, {"polarity", "male"},
                                 {"orientation", "vertical"}, {"rated_current_A", 12.0}}), "production");
    const json c = conn_one(orig, cand);
    CHECK(verdict_of(c, "pitch_mm") == "fail");
    CHECK(c["footprint"] == "different_land_pattern");
    CHECK(has_note(c, "pitch differs: 3.96 -> 3 mm"));
    CHECK(c["grade"] != "drop_in");
    CHECK(c["grade"] != "minor_review");
    // Inside 0.1 mm the one-contact row still reads as two contacts: 1 x 0.05 mm, a pass.
    json near = cand;
    near["pitch_mm"] = 3.91;
    CHECK(verdict_of(conn_one(orig, near), "pitch_mm") == "pass");
}

// L-8: Stackpole RAVF104DGT39R0 (case "0402x4", family "RAVF") against YAGEO RC0402FR-0739RL
// (discrete 0402), resistors.ndjson of data-3d2be2e; graded minor_review / upgrade (r19 seed
// 28429971). The case string declares four 0402 elements: a device-class conflict.
TEST_CASE("r17-L8: a resistor whose case names an element count is an array",
          "[qarlos][crossref][resistor][r17-l]") {
    using kelvin::crossref::case_declares_resistor_network;
    CHECK(case_declares_resistor_network("0402x4"));
    CHECK(case_declares_resistor_network("0603x8"));
    CHECK(case_declares_resistor_network("1206 X 4"));
    CHECK_FALSE(case_declares_resistor_network("0402"));
    CHECK_FALSE(case_declares_resistor_network("0402x1"));
    CHECK_FALSE(case_declares_resistor_network("6.3x8"));
    CHECK_FALSE(case_declares_resistor_network("3216-18"));
    json ravf = res_spec("RAVF104DGT39R0", 39.0, 0.063, 2.0,
                         {{"case_code", "0402x4"}, {"family", "RAVF"}, {"mount", "smt"},
                          {"technology", "thickFilm"}, {"tcr", 200.0}, {"temp_min_C", -55.0},
                          {"temp_max_C", 155.0}, {"max_voltage_V", 25.0}});
    json rc = with_status(res_spec("RC0402FR-0739RL", 39.0, 0.063, 1.0,
                       {{"case_code", "0402"}, {"family", "RC"}, {"technology", "thickFilm"},
                        {"length_m", 1.0e-3}, {"width_m", 0.5e-3}, {"height_m", 0.35e-3},
                        {"temp_min_C", -55.0}, {"temp_max_C", 155.0}}), "production");
    kelvin::crossref::Options opt;
    opt.max_results = 10;
    const json c = kelvin::crossref::cross_reference("resistor", ravf, json::array({rc}), opt)
                       ["candidates"][0];
    CHECK(verdict_of(c, "configuration") == "fail");
    CHECK(has_note(c, "multi-element chip resistor array/network"));
    CHECK(c["footprint"] == "different_land_pattern");
    CHECK(c["grade"] != "drop_in");
    CHECK(c["grade"] != "minor_review");
}

// L-9: Stackpole RNF12DTE249R / RNMF14DTC680R (assemblyType tht, no case) against YAGEO
// AC1225FK-07249RL / AC0612FR-07680RL (case "1225" / "0612", no assembly type), bench seed
// 20575296: the SMD chips ranked first with mount 'not stated'. A wide-terminal chip code is
// an SMD outline, so the swap is a different board process and is rejected.
TEST_CASE("r17-L9: a wide-terminal chip code classifies as SMD for the mount gate",
          "[qarlos][crossref][resistor][r17-l]") {
    using kelvin::crossref::mount_class;
    CHECK(mount_class("", "1225") == "smd");
    CHECK(mount_class("", "0612") == "smd");
    CHECK(mount_class("", "1218") == "smd");
    CHECK(mount_class("", "AC1225-ish").empty());  // whole-string match only
    json rnf = res_spec("RNF12DTE249R", 249.0, 0.5, 0.5,
                        {{"mount", "tht"}, {"family", "RNF"}, {"technology", "metalFilm"},
                         {"tcr", 25.0}, {"max_voltage_V", 350.0}});
    json ac = res_spec("AC1225FK-07249RL", 249.0, 2.0, 1.0,
                       {{"case_code", "1225"}, {"family", "AC Wide Terminal"},
                        {"technology", "thickFilm"}, {"length_m", 3.2e-3}, {"width_m", 6.4e-3},
                        {"height_m", 0.55e-3}, {"temp_min_C", -55.0}, {"temp_max_C", 155.0}});
    kelvin::crossref::Options opt;
    opt.max_results = 10;
    const json r = kelvin::crossref::cross_reference("resistor", rnf, json::array({ac}), opt);
    bool rejected = r["candidates"].empty();
    if (!rejected) rejected = r["candidates"][0]["status"] == "no_substitute";
    CHECK(rejected);
    json rnmf = res_spec("RNMF14DTC680R", 680.0, 0.25, 0.5,
                         {{"mount", "tht"}, {"family", "RNMF"}, {"technology", "metalFilm"}});
    json ac06 = res_spec("AC0612FR-07680RL", 680.0, 1.0, 1.0,
                         {{"case_code", "0612"}, {"family", "AC Wide Terminal"},
                          {"technology", "thickFilm"}, {"length_m", 1.6e-3},
                          {"width_m", 3.2e-3}, {"height_m", 0.55e-3}});
    const json r2 = kelvin::crossref::cross_reference("resistor", rnmf, json::array({ac06}), opt);
    bool rejected2 = r2["candidates"].empty();
    if (!rejected2) rejected2 = r2["candidates"][0]["status"] == "no_substitute";
    CHECK(rejected2);
}

// ── L1 / L2: tantalum case identity (owner decisions 2026-11-13) ─────────────
// Specs as web/src/crossref.js builds them from the v22 shard rows of these capacitors.ndjson
// records of data-3d2be2e (every unstated optional null).
namespace r17_l_tant {
json tant(const char* mpn, const char* code, const char* series, double c, double v, json l,
          json w, json h, double esr) {
    return json{{"mpn", mpn}, {"length_m", l}, {"width_m", w}, {"height_m", h},
                {"case_code", code}, {"mount", "SMT"}, {"lead_pitch_m", nullptr},
                {"is_production", true}, {"provenance_retracted", false},
                {"box_axes_ambiguous", false}, {"value_si", c}, {"voltage", v}, {"esr", esr},
                {"ripple_current", nullptr}, {"technology", "tantalum-mno2"},
                {"dielectric_code", ""}, {"family", series}, {"voltage_ac", nullptr},
                {"esr_frequency", 100000}, {"temp_min_C", -55}, {"temp_max_C", 125},
                {"ripple_current_frequency", nullptr}, {"safety_class", nullptr},
                {"capacitance_min", nullptr}, {"capacitance_max", nullptr},
                {"lead_form", nullptr}, {"qualified_spec", nullptr},
                {"qualified_grade", nullptr}, {"qualified_failure_rate", nullptr}};
}
json one(const json& orig, const json& cand) {
    kelvin::crossref::Options opt;
    opt.max_results = 10;
    const json r = kelvin::crossref::cross_reference("capacitor", orig, json::array({cand}), opt);
    REQUIRE(r["candidates"].size() == 1);
    return r["candidates"][0];
}
}  // namespace r17_l_tant

TEST_CASE("r17-L1: KEMET 1411 / 2817 on a tantalum record are the B / D cases; a drawn body maps too",
          "[qarlos][crossref][tantalum][r17-l]") {
    using kelvin::crossref::capacitor_case_identities;
    using kelvin::crossref::CapacitorCaseSide;
    using kelvin::crossref::Dims;
    auto drawn = [](double l_mm, double w_mm) {
        Dims d;
        d.length = l_mm * 1e-3;
        d.width = w_mm * 1e-3;
        return std::optional<Dims>(d);
    };
    auto same = [](const CapacitorCaseSide& o, const CapacitorCaseSide& s) {
        const auto ids = capacitor_case_identities(o, s);
        return ids.first == ids.second;
    };
    const CapacitorCaseSide b293{"B", "293D", "tantalum-mno2", true, std::nullopt};
    const CapacitorCaseSide d293{"D", "293D", "tantalum-mno2", true, std::nullopt};
    const CapacitorCaseSide k1411{"1411", "T492 CWR11", "tantalum-mno2", true, drawn(3.5, 2.8)};
    const CapacitorCaseSide k2817{"2817", "T491", "tantalum-polymer", true, drawn(7.3, 4.3)};
    CHECK(same(b293, k1411));
    CHECK(same(k1411, b293));
    CHECK(same(d293, k2817));
    CHECK_FALSE(same(d293, k1411));
    // KEMET's code against the other EIA spellings of the size.
    CHECK(same(k1411, {"3528-21", "", "tantalum-mno2", true, std::nullopt}));
    CHECK(same(k1411, {"1210", "", "", true, std::nullopt}));
    CHECK(same(k2817, {"7343-43", "", "tantalum-mno2", true, std::nullopt}));
    // The string alone, no drawing: still the B case on a tantalum record...
    CHECK(same(b293, {"1411", "T491", "tantalum-mno2", true, std::nullopt}));
    // ...and not on a record of another technology (KEMET A700 aluminium polymer "2817").
    CHECK_FALSE(same(d293, {"2817", "A700", "aluminum-electrolytic-polymer", true, std::nullopt}));
    // A KEMET code against a non-EIA-series letter stays the plain compare (J4).
    CHECK_FALSE(same(k1411, {"B", "CWR06", "tantalum-mno2", true, std::nullopt}));
    // Map by dimensions: a tantalum record whose string names no EIA size, drawing the 3528 body.
    const CapacitorCaseSide odd_b{"Case B (low ESR)", "", "tantalum-polymer", true, drawn(3.5, 2.8)};
    CHECK(same(b293, odd_b));
    CHECK(same({"3528-21", "", "", true, std::nullopt}, odd_b));  // against an EIA size code
    CHECK_FALSE(same(d293, odd_b));                               // the body is not D's
    // No drawing: nothing to map, the strings decide (unverified elsewhere, never guessed).
    CHECK_FALSE(same(b293, {"Case B (low ESR)", "", "tantalum-polymer", true, std::nullopt}));
    // A 1210 MLCC outline (3.2 x 2.5 mm) is not the 3528 body, and a non-tantalum drawing is not read.
    CHECK_FALSE(same(b293, {"odd", "", "tantalum-mno2", true, drawn(3.2, 2.5)}));
    CHECK_FALSE(same(b293, {"odd", "", "ceramic-class-2", true, drawn(3.5, 2.8)}));
    // A table outline is not a drawing.
    {
        auto t = drawn(3.5, 2.8);
        t->land_from_table = true;
        CHECK_FALSE(same(b293, {"odd", "", "tantalum-mno2", true, t}));
    }

    // The real pair: Vishay 293D105X9035B2TE3 ("B", 1 uF / 35 V, no drawing) against KEMET
    // CWR11MH105KB ("1411", 3.5 x 2.8 x 1.9 mm, 1 uF / 35 V). Was different_case "B -> 1411".
    using namespace r17_l_tant;
    const json v = with_status(tant("293D105X9035B2TE3", "B", "293D", 1e-6, 35.0, nullptr, nullptr, nullptr, 5.0), "production");
    const json k = with_status(tant("CWR11MH105KB", "1411", "T492 CWR11", 1e-6, 35.0, 3.5e-3, 2.8e-3, 1.9e-3, 6.5), "production");
    const json c = one(v, k);
    CHECK(c["footprint"] != "different_case");
    CHECK_FALSE(has_note(c, "different package/case"));
    CHECK(c["footprint"] == "fits");
    const json back = one(k, v);
    CHECK(back["footprint"] != "different_case");
    CHECK_FALSE(has_note(back, "different package/case"));
}

TEST_CASE("r17-L2: tantalum E / V share D's 7343 land; the height is compared on its own axis",
          "[qarlos][crossref][tantalum][r17-l]") {
    using namespace r17_l_tant;
    // Vishay T83E686M020ESSS ("E", 68 uF / 20 V, no drawing) and KEMET T491D686K020AG ("2817",
    // 7.3 x 4.3 x 2.8 mm, 68 uF / 20 V), capacitors.ndjson of data-3d2be2e.
    const json e = with_status(tant("T83E686M020ESSS", "E", "T83", 68e-6, 20.0, nullptr, nullptr, nullptr, 0.6), "production");
    const json k = with_status(tant("T491D686K020AG", "2817", "T491", 68e-6, 20.0, 7.3e-3, 4.3e-3, 2.8e-3, 0.7), "production");
    // E original (7343-43, 4.3 mm) -> the 2.8 mm KEMET D body: same land, shorter, height pass.
    const json c = one(e, k);
    CHECK(c["footprint"] != "different_case");
    CHECK_FALSE(has_note(c, "different package/case"));
    CHECK(c["footprint"] == "fits");
    CHECK(c["height_fit"] == "fits");
    CHECK(has_note(c, "the original's 7343-43 (4.3 mm)"));
    // The other way: the 2.8 mm original against the E case's 4.3 mm -> taller, a height WARN,
    // never a case mismatch.
    const json back = one(k, e);
    CHECK(back["footprint"] != "different_case");
    CHECK_FALSE(has_note(back, "different package/case"));
    CHECK(back["height_fit"] != "fits");
    CHECK(verdict_of(back, "height") != "pass");
    CHECK(has_note(back, "taller than the original"));
    // Letter against letter: 293D D (7343-31) against T83 E (7343-43).
    const json d = with_status(tant("293D686X0020D2TE3", "D", "293D", 68e-6, 20.0, nullptr, nullptr, nullptr, 0.6), "production");
    const json de = one(d, e);
    CHECK(de["footprint"] != "different_case");
    CHECK(verdict_of(de, "height") == "warn");
    CHECK(has_note(de, "7343-31 (3.1 mm)"));
    CHECK(has_note(de, "7343-43 (4.3 mm)"));
    // A metric-height string is read by land, its height separately: "7343-20" for a V.
    const json v = tant("T55V686M020C0100", "V", "T55", 68e-6, 20.0, nullptr, nullptr, nullptr, 0.1);
    const json m = with_status(tant("METRIC_7343_20", "7343-20", "", 68e-6, 20.0, nullptr, nullptr, nullptr, 0.1), "production");
    const json vm = one(v, m);
    CHECK(vm["footprint"] != "different_case");
    // Same designation height (2.0 mm both): no height difference to report.
    CHECK(vm["height_fit"] == "fits");
    // A non-EIA-series letter E (CWR06 / 194D: 5.08 x 2.54 mm) is not D's land.
    const json cwr = tant("CWR06NH105MSC", "E", "CWR06", 68e-6, 20.0, nullptr, nullptr, nullptr, 0.6);
    CHECK(one(cwr, d)["footprint"] == "different_case");
}

namespace r17_l_cap {
// A leaded capacitor spec as web/src/crossref.js builds it (unstated optionals null).
json cap(const char* mpn, const char* code, const char* tech, const char* series, double c,
         double v, json l, json w, json h, json lead_pitch, json lead_form) {
    return json{{"mpn", mpn}, {"length_m", l}, {"width_m", w}, {"height_m", h},
                {"case_code", code}, {"mount", "THT"}, {"lead_pitch_m", lead_pitch},
                {"is_production", true}, {"provenance_retracted", false},
                {"box_axes_ambiguous", false}, {"value_si", c}, {"voltage", v}, {"esr", nullptr},
                {"ripple_current", nullptr}, {"technology", tech}, {"dielectric_code", ""},
                {"family", series}, {"voltage_ac", nullptr}, {"esr_frequency", nullptr},
                {"temp_min_C", -55}, {"temp_max_C", 105}, {"ripple_current_frequency", nullptr},
                {"safety_class", nullptr}, {"capacitance_min", nullptr},
                {"capacitance_max", nullptr}, {"lead_form", lead_form},
                {"qualified_spec", nullptr}, {"qualified_grade", nullptr},
                {"qualified_failure_rate", nullptr}};
}
json one(const json& orig, const json& cand) {
    kelvin::crossref::Options opt;
    opt.max_results = 10;
    const json r = kelvin::crossref::cross_reference("capacitor", orig, json::array({cand}), opt);
    REQUIRE(r["candidates"].size() == 1);
    return r["candidates"][0];
}
}  // namespace r17_l_cap

// L-6: Nichicon RS80E471MCNASQ ("6.3x8", 6.3 mm can, 8 mm long) against KEMET
// A758EK477M0ECAE018 ("6.3x8mm", the same can, 2.5 mm pitch), r19 seed 28325242.
TEST_CASE("r17-L6: a can size written with its 'mm' unit is the same case",
          "[qarlos][crossref][capacitor][r17-l]") {
    using kelvin::crossref::case_identity;
    CHECK(case_identity("capacitor", "6.3x8mm") == case_identity("capacitor", "6.3x8"));
    CHECK(case_identity("capacitor", "7.2x6x4.5 MM") == case_identity("capacitor", "7.2x6x4.5"));
    CHECK(case_identity("capacitor", "6.3x8mm") != case_identity("capacitor", "6.3x11"));
    CHECK(case_identity("capacitor", "PCM 5mm") == "PCM5MM");  // not a size string: untouched
    using namespace r17_l_cap;
    const json rs = cap("RS80E471MCNASQ", "6.3x8", "aluminum-electrolytic-polymer", "RS8", 470e-6,
                        2.5, 6.3e-3, 6.3e-3, 8e-3, nullptr, "radial");
    const json a7 = with_status(cap("A758EK477M0ECAE018", "6.3x8mm", "aluminum-electrolytic-polymer", "A758",
                        470e-6, 2.5, 6.3e-3, 6.3e-3, 8e-3, 2.5e-3, "radial"), "production");
    const json c = one(rs, a7);
    CHECK(c["footprint"] != "different_case");
    CHECK_FALSE(has_note(c, "different package/case"));
}

// L-7: WIMA FKP2C016801D00HO00 ("PCM 5", 7.2 x 4.5 x 6 mm, 5 mm pitch, no lead form) against
// KEMET PFR5682G63J11L4Bulk ("7.2x6x4.5mm", the same box, 5 mm pitch, radial), bench seed
// 20575296: graded "different package/case — different land pattern".
TEST_CASE("r17-L7: two leaded parts stating the same lead pitch are not a case mismatch on their strings",
          "[qarlos][crossref][capacitor][r17-l]") {
    using namespace r17_l_cap;
    const json fkp = cap("FKP2C016801D00HO00", "PCM 5", "film-polypropylene", "FKP 2", 6.8e-9, 63.0,
                         7.2e-3, 4.5e-3, 6e-3, 5e-3, nullptr);
    const json pfr = with_status(cap("PFR5682G63J11L4Bulk", "7.2x6x4.5mm", "film-polypropylene", "PFR/F411",
                         6.8e-9, 63.0, 7.2e-3, 4.5e-3, 6e-3, 5e-3, "radial"), "production");
    const json c = one(fkp, pfr);
    CHECK(c["footprint"] != "different_case");
    CHECK_FALSE(has_note(c, "different package/case"));
    CHECK(c["footprint"] == "fits");
    // The radial form is stated on one side only: still unverified and capped (unchanged).
    CHECK(verdict_of(c, "lead_form") == "unverified");
    CHECK(c["grade"] != "drop_in");
    // A different lead pitch is still a different land.
    json pfr10 = pfr;
    pfr10["lead_pitch_m"] = 7.5e-3;
    const json c10 = one(fkp, pfr10);
    CHECK(c10["footprint"] == "different_land_pattern");
    CHECK(has_note(c10, "lead pitch differs"));
}

// ── Owner decisions 2026-11-13 (b), N2c: dual / complementary MOSFETs ────────────────────
// SAS mosfet.json: a part declaring dieConfiguration 'dual' / 'complementary' carries `dies`
// (one electrical block per die) INSTEAD of a package electrical block. Kelvin read neither,
// so all 264 such records (195 dual, 69 complementary) were unreadable rows. REAL TAS records:
// verbatim lines of tools/qarlos/bench/data-3d2be2e in tests/fixtures/qarlos_1113_n2c_mosfets.ndjson.
namespace n2c {
const json& rows() {
    static const json r = [] {
        auto sh = kelvin::build_mosfet_shard(std::string(KELVIN_TEST_DIR) +
                                             "/fixtures/qarlos_1113_n2c_mosfets.ndjson");
        return kelvin::browse::browse_rows(sh, json{{"limit", 100}, {"curves", true}})["rows"];
    }();
    return r;
}
json row(const std::string& mpn) {
    for (const auto& r : rows())
        if (r.value("mpn", "") == mpn) return r;
    return json(nullptr);
}
}  // namespace n2c

TEST_CASE("owner 2026-11-13 N2c: a dual MOSFET with identical dies is read per die",
          "[qarlos][views]") {
    const json dual = n2c::row("IPG20N04S4L-18A");
    REQUIRE(dual.is_object());
    CHECK(dual["die_configuration"] == "dual");
    CHECK(dual["channel"] == "nChannel");
    CHECK(dual["vds_rated"] == 40.0);
    CHECK(dual["id_continuous"] == 20.0);
    CHECK(dual["rds_on"] == 0.018);
    CHECK(dual["qg_total"] == 1.05e-08);
    CHECK(dual["vgs_threshold_max"] == 2.2);
    // A record with a package electrical block and no configuration reads as before: unstated.
    const json plain = n2c::row("IPG16N10S4L-61A");
    REQUIRE(plain.is_object());
    CHECK(plain["die_configuration"] == "");
    // A complementary pair keeps the values of both transistors (owner 2027-01-01, ABT #2453).
    const json pair = n2c::row("AO4612");
    REQUIRE(pair.is_object());
    CHECK(pair["channel"] == "nChannel");
    CHECK(pair["vds_rated"] == 60.0);
    CHECK(pair["id_continuous"] == 4.5);
    CHECK(pair["rds_on"] == 0.056);
    CHECK(pair["other_die"]["channel"] == "pChannel");
    CHECK(pair["other_die"]["vds_rated"] == 60.0);
    CHECK(pair["other_die"]["id_continuous"] == 3.2);
    CHECK(pair["other_die"]["rds_on"] == 0.105);
    // Dies of one polarity that state different values give the part no single Vds / Id /
    // Rds(on): the asymmetric dual FDMC7200 stays unread rather than take one die's numbers.
    CHECK(n2c::row("FDMC7200").is_null());
}

TEST_CASE("owner 2026-11-13 N2c: MOSFET die configuration is graded like the diode one",
          "[qarlos][crossref]") {
    const json orig = mosfet_spec(n2c::row("IPG20N04S4L-18A"));
    // The real single-die-shaped record: no configuration stated.
    auto r = kelvin::crossref::cross_reference(
        "mosfet", orig, json::array({mosfet_spec(n2c::row("IPG16N10S4L-61A"))}));
    const json plain = r["candidates"][0];
    CHECK(verdict_of(plain, "die_configuration") == "unverified");
    CHECK(plain["grade"] != "drop_in");
    CHECK(has_note(plain, "die configuration 'dual' and the substitute's states none"));

    // The same electrical record with the configuration varied isolates the rule:
    auto as = [&](const char* mpn, json dc) {
        json s = orig;
        s["mpn"] = mpn;
        s["die_configuration"] = dc;
        return s;
    };
    auto r2 = kelvin::crossref::cross_reference(
        "mosfet", orig,
        json::array({as("SAME_DUAL", "dual"), as("UNSTATED", nullptr), as("SINGLE", "single"),
                     as("COMPLEMENTARY", "complementary")}));
    const json same = find_mpn(r2, "SAME_DUAL");
    CHECK(verdict_of(same, "die_configuration") == "pass");
    CHECK(same["grade"] == "drop_in");
    const json uns = find_mpn(r2, "UNSTATED");
    CHECK(verdict_of(uns, "die_configuration") == "unverified");
    CHECK(uns["grade"] == "minor_review");
    for (const char* m : {"SINGLE", "COMPLEMENTARY"}) {
        const json c = find_mpn(r2, m);
        CHECK(c["status"] == "no_substitute");
        CHECK(verdict_of(c, "die_configuration") == "fail");
    }
}

// ── Owner decision 2026-11-13 V1: duals whose dies state no Id are read with Id unset ────
// REAL records (data-3d2be2e, verbatim in the n2c fixture): TI CSD88584Q5DC (halfBridge power
// block) and AOS AO4800 (dual SO8) state identical dies with no continuousDrainCurrent and no
// package electrical block. They were unreadable rows; now Id is NaN on the row (null in
// browse), never 0.
TEST_CASE("owner 2026-11-13 V1: a dual whose dies state no Id is read with Id unset",
          "[qarlos][views][mosfet][dec-1113v]") {
    for (const char* mpn : {"CSD88584Q5DC", "AO4800"}) {
        INFO(mpn);
        const json r = n2c::row(mpn);
        REQUIRE(r.is_object());
        CHECK(r["id_continuous"].is_null());
        CHECK(r["die_configuration"] == "dual");
    }
    const json csd = n2c::row("CSD88584Q5DC");
    CHECK(csd["vds_rated"] == 40.0);
    CHECK(csd["rds_on"] == 0.00095);

    // Browse: an Id filter excludes the unset rows (not stated), an unfiltered page keeps them.
    auto sh = kelvin::build_mosfet_shard(std::string(KELVIN_TEST_DIR) +
                                         "/fixtures/qarlos_1113_n2c_mosfets.ndjson");
    const json filt = kelvin::browse::browse_rows(
        sh, json{{"limit", 100}, {"filters", {{"id_continuous", {{"min", 0.0}}}}}})["rows"];
    for (const auto& r : filt) {
        CHECK(r["mpn"] != "CSD88584Q5DC");
        CHECK(r["mpn"] != "AO4800");
    }
    CHECK(!filt.empty());

    // Selector: an unset Id never meets an Id floor; it is counted as unstated, not as low.
    kelvin::MosfetConstraints c;
    c.vds_min = 20; c.id_min = 1; c.rds_on_max = 1; c.qg_max = 1;
    c.exclude_discontinued = false;
    c.allow_multi_die = true;  // duals are reachable only when allowed (owner 2026-11-29, ABT #2508)
    const json sel = kelvin::select_mosfet(sh, c, kelvin::MosfetTiebreaker::LowestRdsOn, 50);
    for (const auto& cd : sel["candidates"]) {
        CHECK(cd["mpn"] != "CSD88584Q5DC");
        CHECK(cd["mpn"] != "AO4800");
    }
    CHECK(sel["rejections"].value("id_continuous_unstated", 0) == 2);

    // Ranker: an unset Id is UNVERIFIED on either side, never compared as 0.
    const json csd_spec = mosfet_spec(csd);
    CHECK(csd_spec["id"].is_null());
    const json psmn = mosfet_spec(n2c::row("PSMN4R2-40VSH"));
    auto r1 = kelvin::crossref::cross_reference("mosfet", psmn, json::array({csd_spec}));
    CHECK(verdict_of(r1["candidates"][0], "id") == "unverified");
    auto r2 = kelvin::crossref::cross_reference("mosfet", csd_spec, json::array({psmn}));
    CHECK(verdict_of(r2["candidates"][0], "id") == "unverified");
}

// ── Owner decision 2026-11-13 V2: MOSFET internal connection graded like the diode one ───
// REAL records (data-3d2be2e, n2c fixture): Nexperia PSMN4R2-40VSH (dual, halfBridge),
// onsemi NTMFD5C446NLT1G (dual, independent), YAGEO XSemi XP9938GEY (dual, commonDrain),
// Infineon IPG20N04S4L-18A (dual, no internal connection stated).
TEST_CASE("owner 2026-11-13 V2: MOSFET internal connection is an identity",
          "[qarlos][crossref][mosfet][dec-1113v]") {
    const json hb = n2c::row("PSMN4R2-40VSH");
    REQUIRE(hb.is_object());
    CHECK(hb["internal_connection"] == "halfBridge");
    CHECK(n2c::row("NTMFD5C446NLT1G")["internal_connection"] == "independent");
    CHECK(n2c::row("XP9938GEY")["internal_connection"] == "commonDrain");
    CHECK(n2c::row("IPG20N04S4L-18A")["internal_connection"] == "");

    const json orig = mosfet_spec(hb);
    auto r = kelvin::crossref::cross_reference(
        "mosfet", orig,
        json::array({mosfet_spec(n2c::row("NTMFD5C446NLT1G")),
                     mosfet_spec(n2c::row("IPG20N04S4L-18A"))}));
    // Both stated and different: rejected, the note names both.
    const json ind = find_mpn(r, "NTMFD5C446NLT1G");
    CHECK(ind["status"] == "no_substitute");
    CHECK(verdict_of(ind, "internal_connection") == "fail");
    CHECK(has_note(ind, "internal connection differs: the original is 'halfBridge', the "
                        "substitute 'independent'"));
    // The 20 V commonDrain XP9938GEY as the original: the 40 V half bridge clears every
    // rating, so only the connection rejects it.
    auto rc = kelvin::crossref::cross_reference(
        "mosfet", mosfet_spec(n2c::row("XP9938GEY")), json::array({orig}));
    const json cd = rc["candidates"][0];
    CHECK(cd["status"] == "no_substitute");
    CHECK(verdict_of(cd, "internal_connection") == "fail");
    CHECK(has_note(cd, "the original is 'commonDrain', the substitute 'halfBridge'"));
    // One-sided: UNVERIFIED, noted, capped below drop_in (the die-configuration cap).
    const json uns = find_mpn(r, "IPG20N04S4L-18A");
    CHECK(verdict_of(uns, "internal_connection") == "unverified");
    CHECK(has_note(uns, "internal connection 'halfBridge' and the substitute's states none"));
    CHECK(uns["grade"] != "drop_in");

    // The same record with only the connection varied isolates the rule.
    auto as = [&](const char* mpn, json ic) {
        json s = orig;
        s["mpn"] = mpn;
        s["internal_connection"] = ic;
        return s;
    };
    auto r2 = kelvin::crossref::cross_reference(
        "mosfet", orig, json::array({as("SAME", "halfBridge"), as("UNSTATED", nullptr)}));
    const json same = find_mpn(r2, "SAME");
    CHECK(verdict_of(same, "internal_connection") == "pass");
    CHECK(same["grade"] == "drop_in");
    const json u2 = find_mpn(r2, "UNSTATED");
    CHECK(verdict_of(u2, "internal_connection") == "unverified");
    CHECK(u2["grade"] == "minor_review");
}

// ── Owner decision 2026-11-13 V3: duals stay offered, labelled with their configuration ───
TEST_CASE("owner 2026-11-13 V3: a recommended dual MOSFET carries its die configuration",
          "[qarlos][select][mosfet][dec-1113v]") {
    auto sh = kelvin::build_mosfet_shard(std::string(KELVIN_TEST_DIR) +
                                         "/fixtures/qarlos_1113_n2c_mosfets.ndjson");
    kelvin::MosfetConstraints c;
    c.vds_min = 30; c.id_min = 1; c.rds_on_max = 1; c.qg_max = 1;
    c.exclude_discontinued = false;
    c.allow_multi_die = true;  // duals are reachable only when allowed (owner 2026-11-29, ABT #2508)
    const json sel = kelvin::select_mosfet(sh, c, kelvin::MosfetTiebreaker::LowestRdsOn, 50);
    auto cand = [&](const std::string& mpn) {
        for (const auto& cd : sel["candidates"])
            if (cd["mpn"] == mpn) return cd;
        return json(nullptr);
    };
    // Offered (no exclusion), and labelled.
    const json hb = cand("PSMN4R2-40VSH");
    REQUIRE(hb.is_object());
    CHECK(hb["evidence"]["dieConfiguration"] == "dual");
    CHECK(hb["evidence"]["internalConnection"] == "halfBridge");
    const json dual = cand("IPG20N04S4L-18A");
    REQUIRE(dual.is_object());
    CHECK(dual["evidence"]["dieConfiguration"] == "dual");
    CHECK(!dual["evidence"].contains("internalConnection"));
    // A record stating no configuration carries no label.
    const json plain = cand("IPG16N10S4L-61A");
    REQUIRE(plain.is_object());
    CHECK(!plain["evidence"].contains("dieConfiguration"));
}

// ── Owner decisions 2026-11-13 (b), N1a: a numeric WARN's penalty scales with its deviation ──
// Real records (TAS 3d2be2e, as web/src/crossref.js builds the spec from the v22 shard row).
namespace dec1113b {
// mosfets: STL13NM60N (ST, Qg 30 nC), SiHH11N60EF (Vishay, Qg 31 nC: +3 %),
// SiHF12N60E (Vishay, Qg 58 nC: +93 %)
const char* kSTL13NM60N = R"KSPEC({"mpn":"STL13NM60N","length_m":null,"width_m":null,"height_m":null,"case_code":"PowerFLAT 8x8 HV","mount":"","lead_pitch_m":null,"is_production":false,"provenance_retracted":false,"box_axes_ambiguous":false,"vds":600,"id":10,"rds_on":0.385,"qg":3e-8,"coss":null,"coss_vds":null,"vgs_threshold_max":4,"vgs_threshold_typ":3,"rds_on_vgs":10,"vgs_max":null,"technology":"Si","qualification":"","channel":"nChannel"})KSPEC";
const char* kSiHH11N60EF = R"KSPEC({"mpn":"SiHH11N60EF","lifecycle_status":"production","length_m":null,"width_m":null,"height_m":null,"case_code":"","mount":"","lead_pitch_m":null,"is_production":true,"provenance_retracted":false,"box_axes_ambiguous":false,"vds":600,"id":11,"rds_on":0.357,"qg":3.1e-8,"coss":5.7e-11,"coss_vds":null,"vgs_threshold_max":4,"vgs_threshold_typ":null,"rds_on_vgs":null,"vgs_max":30,"technology":"Si","qualification":"","channel":"nChannel"})KSPEC";
const char* kSiHF12N60E = R"KSPEC({"mpn":"SiHF12N60E","lifecycle_status":"production","length_m":null,"width_m":null,"height_m":null,"case_code":"","mount":"","lead_pitch_m":null,"is_production":true,"provenance_retracted":false,"box_axes_ambiguous":false,"vds":600,"id":12,"rds_on":0.38,"qg":5.8e-8,"coss":null,"coss_vds":null,"vgs_threshold_max":4,"vgs_threshold_typ":null,"rds_on_vgs":null,"vgs_max":30,"technology":"Si","qualification":"","channel":"nChannel"})KSPEC";
// diodes: 1.5SMC100CA-M3/9AT (Vishay TVS, standoff 85.5 V), 5.0SMDJ100CA (Littelfuse, 100 V:
// +17 %), 5.0SMDJ120CA (Littelfuse, 120 V: +40 %)
const char* k1_5SMC100CA = R"KSPEC({"mpn":"1.5SMC100CA-M3/9AT","length_m":null,"width_m":null,"height_m":null,"case_code":"SMC (DO-214AB)","mount":"","lead_pitch_m":null,"is_production":false,"provenance_retracted":false,"box_axes_ambiguous":false,"vrrm":85.5,"if_avg":null,"vf":null,"power_dissipation":null,"qrr":null,"trr":null,"technology":"tvs","die_configuration":null,"internal_connection":null,"vz_min_V":95,"vz_max_V":105,"vz_tolerance_pct":5,"clamping_voltage":137,"clamping_current":10.9,"peak_pulse_power":1500,"peak_pulse_current":10.9,"junction_capacitance":null,"junction_capacitance_vr":null,"clamping_waveform":"10/1000","peak_pulse_power_waveform":"10/1000","peak_pulse_current_waveform":"10/1000","tj_max":150,"qualification":""})KSPEC";
const char* k5_0SMDJ100CA = R"KSPEC({"mpn":"5.0SMDJ100CA","lifecycle_status":null,"length_m":null,"width_m":null,"height_m":null,"case_code":"DO-214AB","mount":"","lead_pitch_m":null,"is_production":false,"provenance_retracted":false,"box_axes_ambiguous":false,"vrrm":100,"if_avg":null,"vf":null,"power_dissipation":null,"qrr":null,"trr":null,"technology":"tvs","die_configuration":null,"internal_connection":null,"vz_min_V":111,"vz_max_V":123,"vz_tolerance_pct":5.128205128205128,"clamping_voltage":162,"clamping_current":30.9,"peak_pulse_power":5000,"peak_pulse_current":30.9,"junction_capacitance":null,"junction_capacitance_vr":null,"clamping_waveform":"10/1000","peak_pulse_power_waveform":"10/1000","peak_pulse_current_waveform":"10/1000","tj_max":150,"qualification":""})KSPEC";
const char* k5_0SMDJ120CA = R"KSPEC({"mpn":"5.0SMDJ120CA","lifecycle_status":null,"length_m":null,"width_m":null,"height_m":null,"case_code":"DO-214AB","mount":"","lead_pitch_m":null,"is_production":false,"provenance_retracted":false,"box_axes_ambiguous":false,"vrrm":120,"if_avg":null,"vf":null,"power_dissipation":null,"qrr":null,"trr":null,"technology":"tvs","die_configuration":null,"internal_connection":null,"vz_min_V":133,"vz_max_V":147,"vz_tolerance_pct":5,"clamping_voltage":193,"clamping_current":26,"peak_pulse_power":5000,"peak_pulse_current":26,"junction_capacitance":null,"junction_capacitance_vr":null,"clamping_waveform":"10/1000","peak_pulse_power_waveform":"10/1000","peak_pulse_current_waveform":"10/1000","tj_max":150,"qualification":""})KSPEC";

json rank(const std::string& cat, const char* orig, std::initializer_list<const char*> cands) {
    json arr = json::array();
    for (const char* c : cands) arr.push_back(json::parse(c));
    return kelvin::crossref::cross_reference(cat, json::parse(orig), arr)["candidates"];
}
const json& by_mpn(const json& cands, const std::string& mpn) {
    for (const auto& c : cands)
        if (c.value("mpn", "") == mpn) return c;
    throw std::runtime_error("candidate not ranked: " + mpn);
}
}  // namespace dec1113b

// Both Qg values are inside the 2x WARN band; +3 % and +93 % cost the same flat 0.5 and the
// ranking fell back on input order. The near-miss must rank first and both stay WARN.
TEST_CASE("dec 1113b N1a: a MOSFET Qg WARN costs more the further past the pass limit",
          "[qarlos][crossref][mosfet][dec-1113b]") {
    using namespace dec1113b;
    // The +93 % part is passed FIRST, so input order cannot produce the expected ranking.
    const json c = rank("mosfet", kSTL13NM60N, {kSiHF12N60E, kSiHH11N60EF});
    REQUIRE(c.size() == 2);
    CHECK(c[0]["mpn"] == "SiHH11N60EF");
    CHECK(c[1]["mpn"] == "SiHF12N60E");
    CHECK(verdict_of(by_mpn(c, "SiHH11N60EF"), "qg") == "warn");
    CHECK(verdict_of(by_mpn(c, "SiHF12N60E"), "qg") == "warn");
    CHECK(by_mpn(c, "SiHH11N60EF")["grade"] == by_mpn(c, "SiHF12N60E")["grade"]);
    // The formula: W + d * 0.95 * (F - W), d = (value - pass) / (fail - pass).
    using kelvin::crossref::warn_penalty;
    CHECK(warn_penalty(std::nullopt) == Approx(0.5));
    CHECK(warn_penalty(0.0) == Approx(0.5));
    CHECK(warn_penalty(1.0) == Approx(2.875));
    CHECK(warn_penalty(1.0) < kelvin::crossref::kVerdictFailPenalty);
    const auto d = kelvin::crossref::compare_numeric(
        {"qg", kelvin::crossref::Dir::Lower, 2.0, std::nullopt, false, false, nullptr}, 30e-9, 58e-9);
    REQUIRE(d.warn_depth);
    CHECK(*d.warn_depth == Approx(28.0 / 30.0));
}

// A TVS standoff +17 % and +40 % over the original's: both inside the 1.10x-1.50x WARN band,
// both cost the flat 0.5. The closer standoff must rank first; grades unchanged (WARN).
TEST_CASE("dec 1113b N1a: a TVS standoff WARN costs more the closer it is to the FAIL limit",
          "[qarlos][crossref][diode][dec-1113b]") {
    using namespace dec1113b;
    const json c = rank("diode", k1_5SMC100CA, {k5_0SMDJ120CA, k5_0SMDJ100CA});
    REQUIRE(c.size() == 2);
    CHECK(c[0]["mpn"] == "5.0SMDJ100CA");
    CHECK(c[1]["mpn"] == "5.0SMDJ120CA");
    CHECK(verdict_of(by_mpn(c, "5.0SMDJ100CA"), "standoff_band") == "warn");
    CHECK(verdict_of(by_mpn(c, "5.0SMDJ120CA"), "standoff_band") == "warn");
    CHECK(by_mpn(c, "5.0SMDJ100CA")["grade"] == by_mpn(c, "5.0SMDJ120CA")["grade"]);
}

// ── Owner decisions 2026-11-13 (b), N1b: original states no land -> no candidate capped ──
namespace dec1113b {
// magnetics: BWLS0006040426NJ00 (Pulse, 1 uH, no dimensions, no case code),
// SRN3015C-1R0M (Bourns, 1 uH, no dimensions), XFL3012-102MEC (Coilcraft, 1 uH, 3 x 3 mm, '3012')
const char* kBWLS0006040426NJ00 = R"KSPEC({"mpn":"BWLS0006040426NJ00","length_m":null,"width_m":null,"height_m":null,"case_code":"","mount":"","lead_pitch_m":null,"is_production":true,"provenance_retracted":false,"box_axes_ambiguous":false,"value_si":0.000001,"saturation_current":null,"saturation_points":null,"rated_current":null,"dcr":0.1,"srf":null,"temp_min_C":-40,"temp_max_C":125})KSPEC";
const char* kSRN3015C_1R0M = R"KSPEC({"mpn":"SRN3015C-1R0M","lifecycle_status":"production","length_m":null,"width_m":null,"height_m":null,"case_code":"","mount":"","lead_pitch_m":null,"is_production":true,"provenance_retracted":false,"box_axes_ambiguous":false,"value_si":0.000001,"saturation_current":3,"saturation_points":[{"current":3,"percent_drop":null,"temperature":null}],"rated_current":null,"dcr":0.1,"srf":null,"temp_min_C":-40,"temp_max_C":125})KSPEC";
const char* kXFL3012_102MEC = R"KSPEC({"mpn":"XFL3012-102MEC","lifecycle_status":"production","length_m":0.003,"width_m":0.003,"height_m":0.0012,"case_code":"3012","mount":"","lead_pitch_m":null,"is_production":true,"provenance_retracted":false,"box_axes_ambiguous":false,"value_si":0.000001,"saturation_current":2.3,"saturation_points":[{"current":2.3,"percent_drop":null,"temperature":null}],"rated_current":2.6,"dcr":0.046,"srf":115000000,"temp_min_C":null,"temp_max_C":null})KSPEC";
}  // namespace dec1113b

// The candidate that states its dimensions kept a minor_review cap for an unverified footprint
// while the dimensionless one was uncapped, although neither can be checked against an original
// that states no land. Both are now uncapped; both still pay the unknown-footprint penalty.
TEST_CASE("dec 1113b N1b: no footprint cap for any candidate when the original states no land",
          "[qarlos][crossref][magnetic][dec-1113b]") {
    using namespace dec1113b;
    const json c = rank("magnetic", kBWLS0006040426NJ00, {kXFL3012_102MEC, kSRN3015C_1R0M});
    REQUIRE(c.size() == 2);
    const json& xfl = by_mpn(c, "XFL3012-102MEC");
    const json& srn = by_mpn(c, "SRN3015C-1R0M");
    INFO("XFL3012 " << xfl["grade"] << " / SRN3015C " << srn["grade"]);
    CHECK(xfl["footprint"] == "unknown");
    CHECK(srn["footprint"] == "unknown");
    CHECK(verdict_of(xfl, "footprint") == "unverified");
    CHECK(verdict_of(srn, "footprint") == "unverified");
    // The same record with its dimensions and case code removed grades the same: the stated
    // land no longer costs a cap the dimensionless twin escapes.
    json bare = json::parse(kXFL3012_102MEC);
    bare["mpn"] = "XFL3012-102MEC (no land)";
    bare["lifecycle_status"] = "production";
    bare["length_m"] = nullptr;
    bare["width_m"] = nullptr;
    bare["height_m"] = nullptr;
    bare["case_code"] = "";
    const json b = kelvin::crossref::cross_reference(
        "magnetic", json::parse(kBWLS0006040426NJ00), json::array({bare}))["candidates"][0];
    INFO("dimensionless twin " << b["grade"]);
    CHECK(xfl["grade"] == b["grade"]);
    // owner 2026-11-13 (Y2): the original states neither a saturation nor a rated current, so
    // every candidate is capped at minor_review by that rule. The footprint adds no cap of its
    // own: the twin without dimensions grades the same (above), and the Y2 note is the only
    // note naming a cap.
    CHECK(xfl["grade"] == "minor_review");
    CHECK(has_note(xfl, std::string("the original's record states no saturation current, "
                                    "rated current") + kY2CapNote));
    CHECK(count_notes(xfl, "capped") == 1);
    CHECK(count_notes(b, "capped") == 1);
    // Every candidate still pays the unknown-footprint penalty.
    CHECK(xfl.value("penalty", 0.0) >= kelvin::crossref::kUnknownDimPenalty);
    CHECK(srn.value("penalty", 0.0) >= kelvin::crossref::kUnknownDimPenalty);
}

// ── Owner decisions 2026-11-13 (b), N1c: Isat stated by neither record -> 'unknown' ──
namespace dec1113b {
// magnetics: PA4304.153NLT (Pulse, 15 uH, 12.5 x 12.5 mm) and B82477G2153M000 (TDK, 15 uH,
// 12.3 x 12.3 mm); neither states a saturation current.
const char* kPA4304_153NLT = R"KSPEC({"mpn":"PA4304.153NLT","length_m":0.0125,"width_m":0.0125,"height_m":0.006,"case_code":"","mount":"","lead_pitch_m":null,"is_production":true,"provenance_retracted":false,"box_axes_ambiguous":false,"value_si":0.000015,"saturation_current":null,"saturation_points":null,"rated_current":3.3,"dcr":0.03,"srf":null,"temp_min_C":-40,"temp_max_C":125})KSPEC";
const char* kB82477G2153M000 = R"KSPEC({"mpn":"B82477G2153M000","lifecycle_status":"production","length_m":0.0123,"width_m":0.0123,"height_m":0.006,"case_code":"","mount":"","lead_pitch_m":null,"is_production":true,"provenance_retracted":false,"box_axes_ambiguous":false,"value_si":0.000015,"saturation_current":null,"saturation_points":null,"rated_current":3.3,"dcr":0.03,"srf":null,"temp_min_C":-55,"temp_max_C":125})KSPEC";
}  // namespace dec1113b

// Every compared axis is equal (L, Ir 3.3 A, DCR 30 mOhm) and Isat is on neither record: the
// pair read 'equivalent', which asserts nothing is behind on the axis the match turns on.
TEST_CASE("dec 1113b N1c: Isat stated by neither record reads direction 'unknown', not "
          "'equivalent'",
          "[qarlos][crossref][magnetic][dec-1113b]") {
    using namespace dec1113b;
    const json c = rank("magnetic", kPA4304_153NLT, {kB82477G2153M000});
    REQUIRE(c.size() == 1);
    CHECK(verdict_of(c[0], "saturation_current") == "unverified");
    CHECK(c[0]["direction"] == "unknown");
    // With Isat stated on both (equal), the same pair is 'equivalent' again.
    json o = json::parse(kPA4304_153NLT), s = json::parse(kB82477G2153M000);
    o["saturation_current"] = 4.0;
    s["saturation_current"] = 4.0;
    const json e =
        kelvin::crossref::cross_reference("magnetic", o, json::array({s}))["candidates"][0];
    CHECK(e["direction"] == "equivalent");
}

// ── Owner decision 2026-11-13 P0 and Qarlos r20 P1 (connectors, real records) ─────────────
// Every record below is a verbatim line of tools/qarlos/bench/data-3d2be2e/connectors.ndjson
// (TAS 3d2be2e), run through the real extractor and the web spec (variant_ids::spec_of).
namespace r20p {
// connectors.ndjson line 180828: TW-03-05-F-Q-365-090 (Samtec)
const char* kTW03 = R"KREC({"connector": {"manufacturerInfo": {"name": "Samtec", "reference": "TW-03-05-F-Q-365-090", "status": "production", "datasheetInfo": {"part": {"partNumber": "TW-03-05-F-Q-365-090", "matingPolarity": "male", "series": "TW", "description": "Flexible Board Stacking Header, 2.00mm Pitch"}, "electrical": {"ratedCurrentPerContact": 3.9, "ratedVoltage": 350.0}, "mechanical": {"positions": 12, "pitch": 0.002, "mountingStyle": "tht", "orientation": "vertical"}, "familyDetails": {"family": "boardToBoard"}, "mating": {"matesWith": [{"series": "ESQT", "relation": "mates", "matedHeight": 0.02934}, {"series": "SQT", "relation": "mates", "matedHeight": 0.01562}]}, "environmental": {"operatingTemperature": {"minimum": -55.0, "maximum": 105.0}}, "provenance": [{"source": "manufacturerParametric", "sourceName": "Samtec Solutionator", "sourceUrl": "https://www.samtec.com/products/tw-03-05-f-q-365-090", "retrievedDate": "2026-07-31", "fields": ["part", "mechanical", "mating", "familyDetails"]}, {"source": "manufacturerDatasheet", "sourceName": "Samtec catalog page tw_sm.pdf", "sourceUrl": "https://suddendocs.samtec.com/catalog_english/tw_sm.pdf", "retrievedDate": "2026-07-31", "fields": ["electrical", "environmental"]}, {"source": "manufacturerParametric", "sourceName": "Samtec Solutionator parametric API", "sourceUrl": "https://www.samtec.com/products/tw-03-05-f-q-365-090", "retrievedDate": "2026-10-18", "fields": ["part.partNumber", "mechanical.positions", "mechanical.pitch", "part.matingPolarity", "part.series", "mechanical.orientation", "mechanical.mountingStyle"], "verification": "partNamed", "verificationDate": "2026-10-18"}]}, "family": "TW", "description": "Flexible Board Stacking Header, 2.00mm Pitch", "datasheetUrl": "https://www.samtec.com/products/tw-03-05-f-q-365-090"}}})KREC";
// connectors.ndjson line 51195: WT12PD9 (AirBorn)
const char* kWT12PD9 = R"KREC({"connector": {"manufacturerInfo": {"name": "Molex", "reference": "WT12PD9", "status": "production", "datasheetInfo": {"part": {"partNumber": "WT12PD9", "matingPolarity": "male", "description": "AirBorn W Series Rectangular Board Mount Plug with Pin Contacts, Vertical, Through Hole, Single Row, 0.100\"/2.54mm Pitch, 0.140\" Tail Length, Plastic Body, without Mounting Ears, 12 Circuits", "series": "AirBorn W Series"}, "electrical": {"ratedCurrentPerContact": 5.0, "ratedVoltage": 1000.0}, "mechanical": {"positions": 12}, "familyDetails": {"family": "boardToBoard"}, "environmental": {"operatingTemperature": {"minimum": -65.0, "maximum": 125.0}}, "provenance": [{"source": "manufacturerParametric", "sourceName": "Molex product catalogue", "verification": "valuesReadFromSource", "verificationDate": "2026-09-07", "retrievedDate": "2026-06-24"}, {"source": "manufacturerParametric", "sourceName": "Molex product catalogue (part detail)", "sourceUrl": "https://www.molex.com/en-us/products/part-detail/WT12PD9", "retrievedDate": "2026-11-05", "fields": ["part.partNumber", "part.series", "mechanical.positions", "electrical.ratedCurrentPerContact", "electrical.ratedVoltage", "environmental.operatingTemperature", "familyDetails.family"], "verification": "valuesReadFromSource", "verificationMethod": "Compared the stored values with the values printed in Molex's own per-part product-detail record, which names this exact part number; only the listed fields agree.", "verificationDate": "2026-11-06"}], "mating": {"matesWith": [{"series": "453", "relation": "mates"}]}}, "family": "AirBorn W Series", "description": "AirBorn W Series Rectangular Board Mount Plug with Pin Contacts, Vertical, Through Hole, Single Row, 0.100\"/2.54mm Pitch, 0.140\" Tail Length, Plastic Body, without Mounting Ears, 12 Circuits"}}})KREC";
// connectors.ndjson line 172448: TW-02-09-F-S-225-090 (Samtec)
const char* kTW02 = R"KREC({"connector": {"manufacturerInfo": {"name": "Samtec", "reference": "TW-02-09-F-S-225-090", "status": "production", "datasheetInfo": {"part": {"partNumber": "TW-02-09-F-S-225-090", "matingPolarity": "male", "series": "TW", "description": "Flexible Board Stacking Header, 2.00mm Pitch"}, "electrical": {"ratedCurrentPerContact": 3.9, "ratedVoltage": 350.0}, "mechanical": {"positions": 2, "pitch": 0.002, "mountingStyle": "tht", "orientation": "vertical"}, "familyDetails": {"family": "boardToBoard"}, "mating": {"matesWith": [{"series": "ESQT", "relation": "mates", "matedHeight": 0.02578}, {"series": "SQT", "relation": "mates", "matedHeight": 0.01207}]}, "environmental": {"operatingTemperature": {"minimum": -55.0, "maximum": 105.0}}, "provenance": [{"source": "manufacturerParametric", "sourceName": "Samtec Solutionator", "sourceUrl": "https://www.samtec.com/products/tw-02-09-f-s-225-090", "retrievedDate": "2026-07-31", "fields": ["part", "mechanical", "mating", "familyDetails"]}, {"source": "manufacturerDatasheet", "sourceName": "Samtec catalog page tw_sm.pdf", "sourceUrl": "https://suddendocs.samtec.com/catalog_english/tw_sm.pdf", "retrievedDate": "2026-07-31", "fields": ["electrical", "environmental"]}, {"source": "manufacturerParametric", "sourceName": "Samtec Solutionator parametric API", "sourceUrl": "https://www.samtec.com/products/tw-02-09-f-s-225-090", "retrievedDate": "2026-10-18", "fields": ["part.partNumber", "mechanical.positions", "mechanical.pitch", "part.matingPolarity", "part.series", "mechanical.orientation", "mechanical.mountingStyle"], "verification": "partNamed", "verificationDate": "2026-10-18"}]}, "family": "TW", "description": "Flexible Board Stacking Header, 2.00mm Pitch", "datasheetUrl": "https://www.samtec.com/products/tw-02-09-f-s-225-090"}}})KREC";
// connectors.ndjson line 349728: 67997-202HLF (Amphenol)
const char* k67997 = R"KREC({"connector": {"manufacturerInfo": {"name": "Amphenol CS", "reference": "67997-202HLF", "datasheetInfo": {"part": {"partNumber": "67997-202HLF", "matingPolarity": "male", "description": "BergStik®, Board to Board connector, Unshrouded vertical header, Through Hole, Double Row, 2 Positions, 2.54 mm (0.100in) Pitch", "series": "BergStik® 2.54mm"}, "electrical": {"contactResistance": {"maximum": 0.015}, "ratedCurrentPerContact": 5.0, "ratedVoltage": 1500.0, "insulationResistance": 5000000000.0}, "mechanical": {"positions": 2, "rows": 2, "pitch": 0.00254, "orientation": "vertical", "mountingStyle": "tht"}, "familyDetails": {"family": "boardToBoard"}, "environmental": {"operatingTemperature": {"minimum": -65.0, "maximum": 130.0}, "solderProcess": "wave", "rohsCompliant": true, "reachCompliant": true}, "mating": {"matesWith": [{"series": "87606302LF", "relation": "mates"}, {"series": "76342302LF", "relation": "mates"}, {"series": "89898302LF", "relation": "mates"}, {"series": "71609302LF", "relation": "mates"}]}, "provenance": [{"source": "manufacturerDatasheet", "verification": "valuesReadFromSource", "verificationDate": "2026-09-23", "sourceName": "Amphenol CS datasheet bwb_bergstik.pdf", "sourceUrl": "https://www.amphenol-cs.com/media/wysiwyg/files/documentation/datasheet/boardwiretoboard/bwb_bergstik.pdf", "retrievedDate": "2026-09-23", "fields": ["electrical.contactResistance"]}, {"source": "manufacturerParametric", "sourceName": "Amphenol CS product catalogue", "retrievedDate": "2026-07-30", "sourceUrl": "https://www.amphenol-cs.com/product/67997202hlf.html"}, {"source": "manufacturerParametric", "sourceName": "Amphenol Communications Solutions product catalogue", "sourceUrl": "https://www.amphenol-cs.com/product/67997202hlf.html", "retrievedDate": "2026-10-22", "fields": ["part.partNumber", "electrical.ratedCurrentPerContact", "electrical.ratedVoltage", "mechanical.positions", "mechanical.rows", "mechanical.pitch", "part.matingPolarity", "mechanical.orientation", "mechanical.mountingStyle", "part.series"], "verification": "partNamed", "verificationDate": "2026-10-22"}]}, "status": "production", "family": "BergStik® 2.54mm", "description": "BergStik®, Board to Board connector, Unshrouded vertical header, Through Hole, Double Row, 2 Positions, 2.54 mm (0.100in) Pitch", "datasheetUrl": "https://www.amphenol-cs.com/media/wysiwyg/files/documentation/datasheet/boardwiretoboard/bwb_bergstik.pdf"}}})KREC";
}  // namespace r20p

// Owner 2026-11-13 (P0): a connector orientation stated on one side only counts toward the
// 3+ one-sided identity-gap cap. TW-03-05-F-Q-365-090 (12 pos, 2.00 mm, THT, vertical) took
// WT12PD9, whose record states no pitch, no mount and no orientation, as minor_review: only
// pitch and board mount were counted (2 gaps). With orientation counted it is 3 -> major_review.
TEST_CASE("owner 2026-11-13 P0: one-sided connector orientation counts toward the 3+ gap cap",
          "[qarlos][crossref][connector-identity]") {
    using namespace variant_ids;
    const json c = rank_one(r20p::kTW03, r20p::kWT12PD9);
    REQUIRE(c["status"] != "no_substitute");
    CHECK(verdict_of(c, "orientation") == "unverified");
    CHECK(verdict_of(c, "pitch_mm") == "unverified");
    CHECK(verdict_of(c, "mounting") == "unverified");
    CHECK(notes_with(c, "3 connector identity axes are unverified (stated on one side only: "
                        "contact pitch, orientation, board mount)") == 1);
    CHECK(c["grade"] == "major_review");
}

// Qarlos r20 seed 29058345 (P1): TW-02-09-F-S-225-090 (2 pos, 2.00 mm, rows unstated) took
// 67997-202HLF (2 pos in 2 rows, 2.54 mm) with pitch 'pass': 2 / 2 rows gave a per-row count
// of 1 and an end-pin offset of 0. Fixed on main by the per-row floor of 2 in
// connector_pitch_fit (b75c9a5, group L); this pins the reported pair.
TEST_CASE("qarlos r20 P1: a 2.54 mm header is not a pitch pass against a 2.00 mm original",
          "[qarlos][crossref][connector-identity]") {
    using namespace variant_ids;
    const json c = rank_one(r20p::kTW02, r20p::k67997);
    CHECK(verdict_of(c, "pitch_mm") == "fail");
    CHECK(c["footprint"] == "different_land_pattern");
    CHECK(notes_with(c, "pitch differs: 2 -> 2.54 mm") == 1);
    CHECK(c["grade"] != "drop_in");
    CHECK(c["grade"] != "minor_review");
}

// ── Owner decisions 2026-11-13 (c): R1 inductance tolerance, R2 transformer turns ratio ──
// Every record below is the REAL TAS magnetics.ndjson line (data 3d2be2e, distributorsInfo
// dropped). The spec block is the one web/src/crossref.js builds from the browse row: the v20
// magnetic spec plus the v22 tolerance band and turns-ratio array.
namespace {
const char* kRecLQW15AN7N2G00B = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Murata","reference":"LQW15AN7N2G00B","status":"production","family":"LQW15AN_00","datasheetUrl":"https://www.murata.com/en-us/products/productdetail?partno=LQW15AN7N2G00B","datasheetInfo":{"part":{"partNumber":"LQW15AN7N2G00B","description":"Wire Wound RF Inductor","shielded":false,"family":"LQW15AN_00","caseCode":"1005/0402"},"electrical":[{"subtype":"inductor","inductance":{"nominal":7.2e-09,"minimum":7.056e-09,"maximum":7.344e-09},"dcResistance":{"maximum":0.13},"ratedCurrents":[0.57],"selfResonantFrequency":6000000000.0}],"mechanical":{"length":{"nominal":0.001,"minimum":0.0009,"maximum":0.0011},"width":{"nominal":0.0006,"minimum":0.0005,"maximum":0.0007},"height":{"nominal":0.0005,"minimum":0.0004,"maximum":0.0006},"weight":{"nominal":8e-07}},"thermal":{"operatingTemperature":{"minimum":-55.0,"maximum":125.0}},"provenance":[{"source":"manufacturerParametric","sourceName":"Murata product detail page (rendered)","sourceUrl":"https://www.murata.com/en-us/products/productdetail?partno=LQW15AN7N2G00B","retrievedDate":"2026-11-13","fields":["part.partNumber","part.description","electrical.inductance","electrical.dcResistance","electrical.ratedCurrents","electrical.selfResonantFrequency","part.shielded","part.family","part.caseCode","mechanical","thermal.operatingTemperature","manufacturerInfo.status"],"verification":"valuesReadFromSource","verificationDate":"2026-11-13","verificationMethod":"Rendered (browser) productdetail page for this exact part number read; every value is the one the page prints for the part; the page lists the part's packaging code in its packaging table."}]}}}})KREC";
const char* kRecMHQ1005P6N2 = R"KREC({"magnetic":{"manufacturerInfo":{"name":"TDK","reference":"MHQ1005P6N2BT000","status":"production","family":"MHQ-P","datasheetUrl":"https://www.tdk.com/en/search/compass/part_no/MHQ1005P6N2BT000","datasheetInfo":{"part":{"description":"MHQ-P MHQ1005P6N2BT000 6.2nH","caseCode":"0402","windingStyle":"multilayer"},"electrical":[{"subtype":"inductor","inductance":{"nominal":6.2e-09},"dcResistance":{"maximum":0.13,"nominal":0.08947},"selfResonantFrequency":5858000000.0,"ratedCurrents":[0.7]}],"mechanical":{"length":{"nominal":0.001},"width":{"nominal":0.0005},"height":{"nominal":0.0005},"weight":{"nominal":1e-06}},"thermal":{"operatingTemperature":{"minimum":-55.0,"maximum":125.0}},"provenance":[{"source":"manufacturerDatabase","sourceName":"TDK product database","retrievedDate":"2026-07-31"},{"source":"manufacturerDatabase","sourceName":"TDK Meister database","retrievedDate":"2026-09-24","verification":"valuesReadFromSource","verificationDate":"2026-09-24","fields":["part.windingStyle"],"verificationMethod":"TDK Meister classifies this part's product class as multilayer construction."},{"source":"manufacturerDatabase","sourceName":"TDK product center (part search listing)","sourceUrl":"https://product.tdk.com/en/search/inductor/inductor/smd/info?part_no=MHQ1005P6N2BT000","retrievedDate":"2026-10-17","fields":["electrical.inductance","electrical.dcResistance","electrical.ratedCurrents","thermal.operatingTemperature","mechanical.length","mechanical.width"],"verification":"valuesReadFromSource","verificationDate":"2026-10-17"}]}}}})KREC";
const char* kRecLQW15AN7N1G80D = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Murata","reference":"LQW15AN7N1G80D","status":"production","datasheetUrl":"https://search.murata.co.jp/Ceramy/image/img/P02/JELF243A-0100.pdf","datasheetInfo":{"part":{"caseCode":"0402 (1005 Metric)","shielded":true},"electrical":[{"subtype":"inductor","inductance":{"nominal":7.1e-09,"minimum":6.958e-09,"maximum":7.242e-09},"dcResistance":{"maximum":0.069},"ratedCurrents":[1.42]}],"mechanical":{"mounting":"smt","length":{"nominal":0.001},"width":{"nominal":0.0006}},"thermal":{"operatingTemperature":{"minimum":-55.0,"maximum":125.0}},"provenance":[{"source":"manufacturerParametric","sourceName":"Murata SimSurfing","sourceUrl":"https://search.murata.co.jp/Ceramy/image/img/P02/JELF243A-0100.pdf","retrievedDate":"2026-06-20"},{"source":"manufacturerParametric","sourceName":"Murata parametric search","retrievedDate":"2026-07-21","fields":["mechanical.length","mechanical.width"]},{"source":"manufacturerParametric","sourceName":"Murata product catalogue (PIM API, values also printed on the productdetail page)","sourceUrl":"https://www.murata.com/en-us/products/productdetail?partno=LQW15AN7N1G80D","retrievedDate":"2026-10-17","fields":["mechanical.length","thermal.operatingTemperature","electrical.inductance","electrical.dcResistance","electrical.ratedCurrents","part.partNumber","mechanical.width"],"verification":"valuesReadFromSource","verificationDate":"2026-10-17"},{"source":"manufacturerParametric","sourceName":"Murata productdetail page","sourceUrl":"https://www.murata.com/en-us/products/productdetail?partno=LQW15AN7N1G80D","retrievedDate":"2026-11-13","fields":["electrical.0.inductance.maximum","electrical.0.inductance.minimum"],"verification":"valuesReadFromSource","verificationDate":"2026-11-13","verificationMethod":"Product page prints Inductance 7.1nH ±2%; minimum and maximum set from that nominal and tolerance; stored values used a different tolerance than the one printed"}]}},"distributorsInfo":[{"name":"Digi-Key","reference":"490-7671-2-ND","link":"https://www.digikey.com/en/products/detail/murata-electronics/LQW15AN7N1G80D/4292384","cost":{"value":0.0,"currency":"USD"},"quantity":20000,"updatedAt":"2026-04-12"}]}})KREC";
const char* kRecIT213TH = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Vanguard Electronics","reference":"IT213TH","status":"production","series":"IT200","family":"IT200","datasheetInfo":{"part":{"description":"IT200 Isolation Transformers (Hi-Reliability)","family":"IT200"},"electrical":[{"subtype":"transformer","inductance":{"nominal":0.0008100000000000001},"dcResistances":[{"maximum":0.27},{"maximum":0.32}],"turnsRatios":[{"nominal":0.8333333333333334}],"insulationTestVoltageAC":300.0}],"mechanical":{"assemblyType":"THT"},"thermal":{"operatingTemperature":{"minimum":-55.0,"maximum":125.0}},"provenance":[{"source":"scrape","sourceName":"Vanguard Electronics product catalogue","retrievedDate":"2026-06-22"},{"source":"manufacturerParametric","sourceName":"Vanguard Electronics product page","sourceUrl":"https://www.ve1.com/products/transformers/isolation-transformers/it200/it213th/","retrievedDate":"2026-10-09","verification":"partNamed","verificationDate":"2026-10-09"}]}}}})KREC";
const char* kRecIT212TH = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Vanguard Electronics","reference":"IT212TH","status":"production","series":"IT200","family":"IT200","datasheetInfo":{"part":{"description":"IT200 Isolation Transformers (Hi-Reliability)","family":"IT200"},"electrical":[{"subtype":"transformer","inductance":{"nominal":0.0008100000000000001},"dcResistances":[{"maximum":0.27},{"maximum":0.3}],"turnsRatios":[{"nominal":0.9090909090909091}],"insulationTestVoltageAC":300.0}],"mechanical":{"assemblyType":"THT"},"thermal":{"operatingTemperature":{"minimum":-55.0,"maximum":125.0}},"provenance":[{"source":"scrape","sourceName":"Vanguard Electronics product catalogue","retrievedDate":"2026-06-22"},{"source":"manufacturerParametric","sourceName":"Vanguard Electronics product page","sourceUrl":"https://www.ve1.com/products/transformers/isolation-transformers/it200/it212th/","retrievedDate":"2026-10-09","verification":"partNamed","verificationDate":"2026-10-09"}]}}}})KREC";
const char* kRecIT211TH = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Vanguard Electronics","reference":"IT211TH","status":"production","series":"IT200","family":"IT200","datasheetInfo":{"part":{"description":"IT200 Isolation Transformers (Hi-Reliability)","family":"IT200"},"electrical":[{"subtype":"transformer","inductance":{"nominal":0.0008100000000000001},"dcResistances":[{"maximum":0.27},{"maximum":0.27}],"turnsRatios":[{"nominal":1.0}],"insulationTestVoltageAC":300.0}],"mechanical":{"assemblyType":"THT"},"thermal":{"operatingTemperature":{"minimum":-55.0,"maximum":125.0}},"provenance":[{"source":"scrape","sourceName":"Vanguard Electronics product catalogue","retrievedDate":"2026-06-22"},{"source":"manufacturerParametric","sourceName":"Vanguard Electronics product page","sourceUrl":"https://www.ve1.com/products/transformers/isolation-transformers/it200/it211th/","retrievedDate":"2026-10-09","verification":"partNamed","verificationDate":"2026-10-09"}]}}}})KREC";
const char* kRec749252100 = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Würth Elektronik","reference":"749252100","status":"production","family":"WE-CST","datasheetInfo":{"part":{"description":"WE-CST Current Sense Transformer, SMT, EE4.4, 820uH, 1:100, 80V","caseCode":"EE4.4"},"electrical":[{"subtype":"transformer","inductance":{"nominal":0.00082},"dcResistances":[{"nominal":0.003,"maximum":9.5}],"ratedCurrents":[7.0]}],"mechanical":{"length":{"nominal":0.0047},"width":{"nominal":0.0046500000000000005},"height":{"nominal":0.0035499999999999998}},"thermal":{"operatingTemperature":{"minimum":-40.0,"maximum":125.0}},"provenance":[{"source":"manufacturerDatabase","sourceName":"Würth Elektronik database","sourceUrl":"https://www.we-online.com/redexpert/spec/749252100?ad","retrievedDate":"2026-08-01","verification":"partNamed","verificationDate":"2026-09-07"}]},"datasheetUrl":"https://www.we-online.com/redexpert/spec/749252100?ad"},"distributorsInfo":[{"name":"Würth Elektronik","packaging":"Tape and Reel"}]}})KREC";
const char* kRec750310849 = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Würth Elektronik","reference":"750310849","status":"production","datasheetUrl":"https://www.we-online.com/components/products/datasheet/750310849.pdf","family":"MID-OLPI","datasheetInfo":{"part":{"insulationGrade":"reinforced","numberOfWindings":3},"electrical":[{"subtype":"transformer","name":"all windings","inductance":{"nominal":0.0009},"turnsRatios":[{"nominal":8.0},{"nominal":4.0}],"dcResistances":[{"nominal":0.62},{"nominal":0.021},{"nominal":0.37}],"leakageInductance":{"maximum":1.2e-05},"saturationCurrentPeak":0.9,"saturationCurrents":[{"percentInductanceDrop":20.0,"current":0.9}],"insulationTestVoltageAC":4000,"ratedVoltageAC":282},{"subtype":"transformer","name":"auxiliary windings open","inductance":{"nominal":0.0009},"turnsRatios":[{"nominal":8.0}],"dcResistances":[{"nominal":0.62},{"nominal":0.021}],"leakageInductance":{"maximum":1.2e-05},"saturationCurrentPeak":0.9,"saturationCurrents":[{"percentInductanceDrop":20.0,"current":0.9}],"insulationTestVoltageAC":4000,"ratedVoltageAC":282}],"mechanical":{"mounting":"tht","length":{"nominal":0.021},"width":{"nominal":0.025},"height":{"nominal":0.016}},"provenance":[{"source":"manufacturerDatabase","sourceName":"Würth Elektronik Midcom Smart Transformer Selector","retrievedDate":"2026-09-13","verification":"valuesReadFromSource","verificationDate":"2026-09-13","fields":["electrical.inductance","electrical.leakageInductance","electrical.dcResistances","electrical.insulationTestVoltageAC","electrical.ratedVoltageAC","part.insulationGrade","mechanical"]},{"source":"derived","retrievedDate":"2026-09-13","fields":["electrical.turnsRatios","electrical.dcResistances","electrical.name","part.numberOfWindings"],"derivation":"windings from the transformer selector winding sections"},{"source":"manufacturerDatasheet","sourceUrl":"https://www.we-online.com/components/products/datasheet/750310849.pdf","retrievedDate":"2026-09-13","verification":"valuesReadFromSource","verificationDate":"2026-09-13","verificationMethod":"ISAT at |dL/L| < 20 %","fields":["electrical.saturationCurrentPeak","electrical.saturationCurrents"]},{"source":"manufacturerDatasheet","sourceUrl":"https://www.we-online.com/components/products/datasheet/750310849.pdf","retrievedDate":"2026-09-13","verification":"valuesReadFromSource","verificationDate":"2026-09-13","fields":["electrical.inductance","electrical.leakageInductance","electrical.dcResistances"]},{"source":"manufacturerDatabase","sourceName":"Würth Elektronik database","sourceUrl":"https://www.we-online.com/components/products/datasheet/750310849.pdf","retrievedDate":"2026-08-01","retracted":true,"retractionReason":"superseded by Würth Elektronik Midcom Smart Transformer Selector"}]}}}})KREC";
json mag_spec_r(const kelvin::MagneticRow& r) {
    json s = mag_spec_xref(r);
    json row;
    kelvin::browse::extra_row_json(r, row);
    auto raw = [](double v) { return std::isnan(v) ? json(nullptr) : json(v); };
    s["tolerance_minus_pct"] = raw(r.inductance_tol_minus_pct);
    s["tolerance_plus_pct"] = raw(r.inductance_tol_plus_pct);
    s["turns_ratios"] = row["turns_ratios"];
    s["turns_ratio_configs"] = row["turns_ratio_configs"];  // v22 (W4), as web/src/crossref.js
    return s;
}
kelvin::MagneticRow real_row(const char* text) {
    auto r = kelvin::extract_magnetic(real_mag(text));
    REQUIRE(r.has_value());
    return *r;
}
}  // namespace

// R1: LQW15AN7N2G00B states 7.2 nH with minimum 7.056 / maximum 7.344 nH (+/-2 %). The 6.2 nH
// MHQ1005P6N2BT000 (-13.9 %) sat inside the flat +/-15 % window and PASSED on value. It now
// WARNs with a note and ranks after the in-band LQW15AN7N1G80D (7.1 nH, -1.4 %), which stays
// PASS. An original that states no band keeps the +/-15 % window.
TEST_CASE("owner 2026-11-13 R1: an inductance outside the original's stated tolerance warns "
          "and ranks after the in-band candidates",
          "[qarlos][views][crossref][magnetic][tolerance]") {
    const auto lqw = real_row(kRecLQW15AN7N2G00B);
    const auto mhq = real_row(kRecMHQ1005P6N2);
    const auto lqw71 = real_row(kRecLQW15AN7N1G80D);
    CHECK(lqw.inductance_tol_minus_pct == Approx(2.0));
    CHECK(lqw.inductance_tol_plus_pct == Approx(2.0));
    CHECK(std::isnan(mhq.inductance_tol_minus_pct));  // nominal only: no band on record
    CHECK(std::isnan(mhq.inductance_tol_plus_pct));

    auto r = kelvin::crossref::cross_reference(
        "magnetic", mag_spec_r(lqw), json::array({mag_spec_r(mhq), mag_spec_r(lqw71)}));
    const json* m = cand_by_mpn(r, "MHQ1005P6N2BT000");
    const json* in = cand_by_mpn(r, "LQW15AN7N1G80D");
    REQUIRE(m);
    REQUIRE(in);
    CHECK(verdict_of(*m, "value") == "warn");
    CHECK(m->value("value_differs", false));
    CHECK(has_note(*m, "outside the original's stated +/-2 % tolerance"));
    CHECK(verdict_of(*in, "value") == "pass");
    CHECK_FALSE(in->value("value_differs", false));
    REQUIRE(r["candidates"].size() == 2);
    CHECK(r["candidates"][0].value("mpn", "") == "LQW15AN7N1G80D");

    // No band stated on the original: the +/-15 % window stands (7.1 vs 6.2 nH = +14.5 %).
    auto r2 = kelvin::crossref::cross_reference("magnetic", mag_spec_r(mhq),
                                                json::array({mag_spec_r(lqw71)}));
    const json* c2 = cand_by_mpn(r2, "LQW15AN7N1G80D");
    REQUIRE(c2);
    CHECK(verdict_of(*c2, "value") == "pass");
    CHECK_FALSE(c2->value("value_differs", false));
}

// R2: IT213TH (Vanguard IT200, 0.833 primary:secondary) against real transformers of the same
// family and inductance: IT213 (0.833, the non-TH sibling) passes, IT212TH (0.909, +9.1 %) warns
// with a note, IT211TH (1.0, +20 %) fails, Würth 750310849 (two secondaries, 8 and 4) is a
// different winding structure (fail), and Würth 749252100 (no turnsRatios on record) is
// unverified with a note.
TEST_CASE("owner 2026-11-13 R2: the transformer turns ratio is compared",
          "[qarlos][views][crossref][magnetic][turns_ratio]") {
    const auto it213th = real_row(kRecIT213TH);
    const auto it212th = real_row(kRecIT212TH);
    const auto it211th = real_row(kRecIT211TH);
    const auto we_none = real_row(kRec749252100);
    const auto we_two = real_row(kRec750310849);
    REQUIRE(it213th.turns_ratios.size() == 1);
    CHECK(it213th.turns_ratios[0] == Approx(0.8333333333));
    CHECK(we_none.turns_ratios.empty());
    REQUIRE(we_two.turns_ratios.size() == 2);
    CHECK(we_two.turns_ratios[1] == 4.0);

    json same = mag_spec_r(it213th);  // the identical record: an exact ratio
    same["mpn"] = "SELF";
    same["lifecycle_status"] = "production";
    auto r = kelvin::crossref::cross_reference(
        "magnetic", mag_spec_r(it213th),
        json::array({same, mag_spec_r(it212th), mag_spec_r(it211th), mag_spec_r(we_none),
                     mag_spec_r(we_two)}));
    const json* self = cand_by_mpn(r, "SELF");
    const json* warn = cand_by_mpn(r, "IT212TH");
    const json* fail = cand_by_mpn(r, "IT211TH");
    const json* none = cand_by_mpn(r, "749252100");
    const json* two = cand_by_mpn(r, "750310849");
    REQUIRE(self);
    REQUIRE(warn);
    REQUIRE(fail);
    REQUIRE(none);
    REQUIRE(two);
    CHECK(verdict_of(*self, "turns_ratio") == "pass");
    CHECK(verdict_of(*warn, "turns_ratio") == "warn");
    CHECK(has_note(*warn, "turns ratio 0.9091 vs the original's 0.8333 (+9.09 %) — check the "
                          "circuit tolerates it"));
    CHECK(warn->value("grade", "") != "drop_in");
    CHECK(verdict_of(*fail, "turns_ratio") == "fail");
    CHECK(has_note(*fail, "turns ratio 1 vs the original's 0.8333 (+20 %)"));
    // Owner 2026-11-13 (W4a): beyond 15 % is a rejection, not a listed FAIL.
    CHECK(fail->value("grade", "") == "no_substitute");
    CHECK(verdict_of(*none, "turns_ratio") == "unverified");
    CHECK(has_note(*none, "the substitute's turns ratio is") == false);
    CHECK(has_note(*none, "the original's turns ratio is 0.8333; the substitute's record states "
                          "none"));
    CHECK(verdict_of(*two, "turns_ratio") == "fail");
    // Owner 2026-11-13 (W4b): every listed configuration is compared, so 750310849's one-ratio
    // configuration [8] is paired with 0.833 and the ratio itself rejects it.
    CHECK(has_note(*two, "turns ratio 8 vs the original's 0.8333"));
}

// ── Owner decisions 2026-11-13, agent S ──────────────────────────────────────

// S3: the timing table's current_consumption spec (lower is better, 3x warn band) had no row
// field behind it, so it never ran. The row now carries TDAS electrical.supply.currentConsumption
// and web/src/crossref.js passes it as current_consumption. Real pair (Qarlos r22 30000906):
// ASDAIG-48.000MHZ-X-K-T (Abracon XO, 13 mA) -> 7N48071001 (TXC TCXO, 10 mA).
namespace dec_1113_s {
// timing_tech::spec plus the supply current, exactly as web/src/crossref.js builds it
// (current_consumption: nz(r.current_consumption)).
json timing_spec(const char* line) {
    json s = timing_tech::spec(line);
    auto r = kelvin::extract_timing(json::parse(line));
    REQUIRE(r.has_value());
    s["current_consumption"] =
        std::isnan(r->current_consumption) || !(r->current_consumption > 0)
            ? json(nullptr) : json(r->current_consumption);
    return s;
}
json timing_one(const char* orig, const char* cand) {
    auto r = kelvin::crossref::cross_reference("timeBase", timing_spec(orig),
                                               json::array({timing_spec(cand)}));
    REQUIRE(r["candidates"].size() == 1);
    return r["candidates"][0];
}
}  // namespace dec_1113_s

TEST_CASE("owner 2026-11-13 S3: the timing supply current reaches the row and is compared",
          "[qarlos][crossref][timing][dec-s3]") {
    using namespace dec_1113_s;
    auto o = kelvin::extract_timing(json::parse(timing_tech::kASDAIG_48_000MHZ_X_K_T));
    auto s = kelvin::extract_timing(json::parse(timing_tech::k7N48071001));
    REQUIRE(o.has_value());
    REQUIRE(s.has_value());
    CHECK(o->current_consumption == Catch::Approx(0.013));
    CHECK(s->current_consumption == Catch::Approx(0.010));
    const json c = timing_one(timing_tech::kASDAIG_48_000MHZ_X_K_T, timing_tech::k7N48071001);
    CHECK(verdict_of(c, "current_consumption") == "pass");  // 10 mA <= 13 mA
    // The TCXO note no longer says the current is not compared when both records state it.
    CHECK(has_note(c, "technology differs: a TCXO offered for a quartz crystal oscillator (XO)"));
    CHECK_FALSE(has_note(c, "its supply current is not compared here"));
    // The other way round the substitute draws more (13 mA vs 10 mA, inside the 3x band): WARN.
    // (An XO for a TCXO original is refused on technology, so judge the pair as XO -> XO by
    // reading the TCXO record's current against the XO's through the spec table directly.)
    const json orig = timing_spec(timing_tech::k7N48071001);
    const json cand = timing_spec(timing_tech::kASDAIG_48_000MHZ_X_K_T);
    const auto reports = kelvin::crossref::evaluate_params("timeBase", orig, cand);
    bool seen = false;
    for (const auto& rp : reports)
        if (rp.key == "current_consumption") {
            seen = true;
            CHECK(rp.verdict == "warn");
        }
    CHECK(seen);
}

// S1: retracted provenance, per field. A record with an unscoped retracted entry and live
// entries scoped to some fields: the other fields rest only on the withdrawn source and read
// UNVERIFIED in the cross-reference. Real records (diodes.ndjson of the frozen bench data,
// TAS 3d2be2e, distributorsInfo dropped).
namespace dec_1113_s {
// diodes.ndjson line 13484: VS-6CWH02FN-M3 (unscoped retracted entry + live entry scoped to
// electrical.forwardCurrent)
const char* kVS_6CWH02FN_M3 = R"KREC({"semiconductor":{"diode":{"manufacturerInfo":{"name":"Vishay","reference":"VS-6CWH02FN-M3","status":"production","datasheetInfo":{"part":{"partNumber":"VS-6CWH02FN-M3","subType":"ultrafast","technology":"Si"},"electrical":{"reverseVoltage":200.0,"forwardCurrent":3.0,"surgeCurrent":50.0,"forwardVoltage":0.9},"provenance":[{"source":"manufacturerParametric","verification":"inferredNotVerified","verificationDate":"2026-09-07","sourceName":"Vishay parametric search","sourceUrl":"https://www.vishay.com/en/diodes/ultrafast-recovery/","retrievedDate":"2026-07-03","retracted":true,"retractionReason":"category browse page cited no exact order code; no part-specific document found"},{"source":"manufacturerParametric","sourceName":"Vishay product page","sourceUrl":"https://www.vishay.com/en/product/93498/","retrievedDate":"2026-11-13","fields":["electrical.forwardCurrent"],"verification":"seriesConfirmed","verificationDate":"2026-11-13","verificationMethod":"Vishay parametric table row for the part prints IF(AV) as '2 x 3' (two diodes of 3 A, per-diode convention as on dual parts already stored); stored 2 A is the leading multiplier, not a current"}],"thermal":{"junctionTemperatureMax":175.0},"mechanical":{"case":"DPAK (TO-252AA)"}}}}}})KREC";
// diodes.ndjson line 43752: PU1DFSH (live scoped entry + live unscoped datasheet entry)
const char* kPU1DFSH = R"KREC({"semiconductor":{"diode":{"manufacturerInfo":{"name":"Taiwan Semiconductor","reference":"PU1DFSH","status":"production","description":"25ns, 1A, 200V, Ultra Fast Recovery Rectifier","datasheetUrl":"https://services.taiwansemi.com/storage/resources/datasheet/PU1BFSH%20SERIES_A2109.pdf","family":"Ultra Fast Recovery","datasheetInfo":{"part":{"partNumber":"PU1DFSH","technology":"Si","case":"SOD-128","package":"SOD-128","description":"25ns, 1A, 200V, Ultra Fast Recovery Rectifier","qualification":"Automotive (AEC-Q)","subType":"ultrafast"},"electrical":{"reverseVoltage":200.0,"forwardCurrent":1.0,"surgeCurrent":45.0,"forwardVoltage":0.93,"reverseLeakageCurrent":2e-06,"reverseRecoveryTime":2.5e-08},"thermal":{"junctionTemperatureMax":175.0},"mechanical":{"weight":2.7e-05,"case":"SOD-128"},"provenance":[{"source":"manufacturerParametric","sourceName":"Taiwan Semiconductor product table","sourceUrl":"https://services.taiwansemi.com/api/products_v2?is_with_datasheet=true&category=ultra-fast-recovery-16","retrievedDate":"2026-11-08","fields":["part.partNumber","part.case","part.package","part.description","part.qualification","part.subType","electrical.reverseVoltage","electrical.forwardCurrent","electrical.surgeCurrent","electrical.forwardVoltage","electrical.reverseLeakageCurrent","electrical.reverseRecoveryTime","thermal.junctionTemperatureMax","mechanical.weight","mechanical.case","manufacturerInfo.status"],"verification":"valuesReadFromSource","verificationDate":"2026-11-08","verificationMethod":"Values taken from this part's row of the vendor's own product table, which the vendor's product-filter page loads for its category; converted to SI units only, none derived or added."},{"source":"manufacturerDatasheet","sourceName":"Taiwan Semiconductor datasheet","sourceUrl":"https://services.taiwansemi.com/storage/resources/datasheet/PU1BFSH%20SERIES_A2109.pdf","retrievedDate":"2026-11-08","verification":"partNamed","verificationDate":"2026-11-08","verificationMethod":"Datasheet retrieved and its text prints this part number."}]}}}}})KREC";
}  // namespace dec_1113_s

TEST_CASE("owner 2026-11-13 S1: fields resting only on a retracted source are listed per record",
          "[qarlos][views][dec-s1]") {
    using namespace dec_1113_s;
    const auto vs = kelvin::retracted_only_fields(json::parse(kVS_6CWH02FN_M3));
    auto has = [&](const std::string& f) {
        return std::find(vs.fields.begin(), vs.fields.end(), f) != vs.fields.end();
    };
    CHECK(has("electrical.reverseVoltage"));
    CHECK(has("electrical.surgeCurrent"));
    CHECK(has("electrical.forwardVoltage"));
    CHECK(has("mechanical.case"));
    CHECK(has("thermal.junctionTemperatureMax"));
    CHECK_FALSE(has("electrical.forwardCurrent"));  // the live product page covers it
    CHECK(vs.reason.find("category browse page cited no exact order code") != std::string::npos);
    // A live entry for the whole record covers every field.
    CHECK(kelvin::retracted_only_fields(json::parse(kPU1DFSH)).fields.empty());
    // Scoping forms: datasheetInfo. prefix, a parent scope, an array index.
    json rec = json::parse(kVS_6CWH02FN_M3);
    json& pv = rec["semiconductor"]["diode"]["manufacturerInfo"]["datasheetInfo"]["provenance"];
    pv[1]["fields"] = json::array({"datasheetInfo.electrical", "mechanical.0.case"});
    const auto scoped = kelvin::retracted_only_fields(rec);
    CHECK(std::find(scoped.fields.begin(), scoped.fields.end(), "electrical.reverseVoltage") ==
          scoped.fields.end());
    CHECK(std::find(scoped.fields.begin(), scoped.fields.end(), "mechanical.case") ==
          scoped.fields.end());
    CHECK(std::find(scoped.fields.begin(), scoped.fields.end(),
                    "thermal.junctionTemperatureMax") != scoped.fields.end());
    // A retracted entry scoped to one field leaves the unscoped-by-anyone fields alone.
    pv[0]["fields"] = json::array({"thermal.junctionTemperatureMax"});
    pv[1]["fields"] = json::array({"electrical.forwardCurrent"});
    const auto one_field = kelvin::retracted_only_fields(rec);
    CHECK(one_field.fields == std::vector<std::string>{"thermal.junctionTemperatureMax"});
    // Every entry retracted: the whole-record flag covers it, the per-field list stays empty.
    pv.erase(1);
    CHECK(kelvin::retracted_only_fields(rec).fields.empty());
    CHECK(kelvin::all_provenance_retracted(rec));
}

// The same pair as ranker input: specs in the shape of web/src/crossref.js's diode spec of the
// v22 shard rows built from the frozen data (kelvin-index -> browse -> famFor().spec), so they
// carry the row's retracted_fields. Since owner 2026-11-13 Z1 the real pipeline no longer
// produces kSpecVS_6CWH02FN_M3 as written: a retracted-only reverseVoltage is not stated, so the
// real row's vrrm is null (and the diode pool's hard floor leaves the part out; see the Z1 test
// below). The hand-written spec keeps vrrm 200, so this is a unit test of the ranker's
// retracted-field rule, not a pipeline test. PU1DFSH -> VS-6CWH02FN-M3: Vr, Vf and Tj max rest on the
// retracted source alone and read UNVERIFIED; If(AV) has the live product page and grades
// normally. (The record's surgeCurrent is retracted-only too, but no rectifier comparison reads
// a surge rating, so there is no verdict for it to change.)
namespace dec_1113_s {
const char* kSpecPU1DFSH = R"KSPEC({"mpn":"PU1DFSH","lifecycle_status":"production","length_m":null,"width_m":null,"height_m":null,"case_code":"SOD-128","mount":"","lead_pitch_m":null,"is_production":true,"provenance_retracted":false,"retracted_fields":[],"retraction_reason":"","box_axes_ambiguous":false,"vrrm":200,"if_avg":1,"vf":0.93,"power_dissipation":null,"qrr":null,"trr":2.5e-8,"technology":"ultrafast","die_configuration":null,"internal_connection":null,"vz_min_V":null,"vz_max_V":null,"vz_tolerance_pct":null,"clamping_voltage":null,"clamping_current":null,"peak_pulse_power":null,"peak_pulse_current":null,"junction_capacitance":null,"junction_capacitance_vr":null,"clamping_waveform":"","peak_pulse_power_waveform":"","peak_pulse_current_waveform":"","tj_max":175,"qualification":"Automotive (AEC-Q)"})KSPEC";
const char* kSpecVS_6CWH02FN_M3 = R"KSPEC({"mpn":"VS-6CWH02FN-M3","lifecycle_status":"production","length_m":null,"width_m":null,"height_m":null,"case_code":"DPAK (TO-252AA)","mount":"","lead_pitch_m":null,"is_production":true,"provenance_retracted":false,"retracted_fields":["electrical.forwardVoltage","electrical.reverseVoltage","electrical.surgeCurrent","mechanical.case","part.partNumber","part.subType","part.technology","thermal.junctionTemperatureMax"],"retraction_reason":"category browse page cited no exact order code; no part-specific document found","box_axes_ambiguous":false,"vrrm":200,"if_avg":3,"vf":0.9,"power_dissipation":null,"qrr":null,"trr":null,"technology":"ultrafast","die_configuration":null,"internal_connection":null,"vz_min_V":null,"vz_max_V":null,"vz_tolerance_pct":null,"clamping_voltage":null,"clamping_current":null,"peak_pulse_power":null,"peak_pulse_current":null,"junction_capacitance":null,"junction_capacitance_vr":null,"clamping_waveform":"","peak_pulse_power_waveform":"","peak_pulse_current_waveform":"","tj_max":175,"qualification":""})KSPEC";
}  // namespace dec_1113_s

TEST_CASE("owner 2026-11-13 S1: a comparison drawn from a retracted-only field is UNVERIFIED",
          "[qarlos][crossref][dec-s1]") {
    using namespace dec_1113_s;
    const json orig = json::parse(kSpecPU1DFSH), cand = json::parse(kSpecVS_6CWH02FN_M3);
    auto r = kelvin::crossref::cross_reference("diode", orig, json::array({cand}));
    REQUIRE(r["candidates"].size() == 1);
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "vrrm") == "unverified");
    CHECK(verdict_of(c, "vf") == "unverified");
    CHECK(verdict_of(c, "tj_max") == "unverified");
    CHECK(verdict_of(c, "if_avg") == "pass");  // live source: graded normally
    CHECK(has_note(c, "rest only on a source its record has retracted (category browse page "
                      "cited no exact order code"));
    CHECK(c["direction"] == "unknown");
    // As the ORIGINAL the same record's fields are unverified too; If(AV) is not.
    auto r2 = kelvin::crossref::cross_reference("diode", cand, json::array({orig}));
    REQUIRE(r2["candidates"].size() == 1);
    const json& c2 = r2["candidates"][0];
    INFO(c2.dump(1));
    CHECK(c2["status"] != "no_substitute");
    CHECK(kelvin_test::require_param(c2, "if_avg")["verdict"] != "unverified");
    CHECK(verdict_of(c2, "vrrm") == "unverified");
    CHECK(has_note(c2, "the comparison against them is unverified"));
    // A record with no retracted-only fields is graded as before.
    json clean = cand;
    clean["retracted_fields"] = json::array();
    auto r3 = kelvin::crossref::cross_reference("diode", orig, json::array({clean}));
    CHECK(verdict_of(r3["candidates"][0], "vrrm") == "pass");
    CHECK_FALSE(has_note(r3["candidates"][0], "retracted"));
}

// ── Qarlos r23-r25 (judge-confirmed on Kelvin 8fc96ea / TAS 6bd04c7) ─────────────────────────
// REAL TAS records: verbatim lines of the frozen bench resistors.ndjson (TAS 6bd04c7) in
// tests/fixtures/qarlos_r23r25_resistors.ndjson.
namespace {
std::string r23r25_line(const char* file, const std::string& mpn) {
    std::ifstream in(std::string(KELVIN_TEST_DIR) + "/fixtures/qarlos_r23r25_" + file);
    std::string line;
    while (std::getline(in, line))
        if (line.find("\"reference\": \"" + mpn + "\"") != std::string::npos ||
            line.find("\"reference\":\"" + mpn + "\"") != std::string::npos)
            return line;
    throw std::runtime_error(std::string("fixture has no record ") + mpn);
}
json r23r25_res(const std::string& mpn) {
    return res_record_spec(r23r25_line("resistors.ndjson", mpn).c_str());
}
}  // namespace

// T1 (bench 20575296) / T2 (bench 20284866): Walsin writes its chip case as an unmarked
// "imperial(metric)" pair. WK12S182 JTLJ "1206(3216)" was called a different case, different
// land pattern, from ERJUP8F1801V "1206"; WR06X5113FTR "0603(1608)" from AC0603FR-07511KL
// "0603" — and the different-case penalty ranked an unknown-footprint part above them.
TEST_CASE("qarlos r23r25 T1/T2: an imperial(metric) chip case pair is the imperial case",
          "[qarlos][crossref][dimensions][r23r25]") {
    using kelvin::crossref::case_identity;
    CHECK(case_identity("resistor", "1206(3216)") == "1206");
    CHECK(case_identity("resistor", "0603(1608)") == "0603");
    CHECK(case_identity("resistor", "0201(0603)") == "0201");    // not metric 0603
    CHECK(case_identity("resistor", "01005(0402)") == "01005");
    CHECK(case_identity("capacitor", "3216 (1206)") == "1206");  // metric first
    CHECK(case_identity("capacitor", "0402 (1005 Metric)") == "0402");
    // Pairs the table cannot settle, and pairs that contradict it, stay as written.
    // owner 2026-11-14: was "25126432"; 6432 is Walsin's metric spelling of 2512
    // (chip_vendor_metric_to_imperial), verified against the catalogue's stated 2512 bodies.
    CHECK(case_identity("resistor", "2512(6432)") == "2512");
    CHECK(case_identity("resistor", "0603(3216)") == "06033216");
    CHECK(case_identity("capacitor", "0603 (3216 Metric)") == "06033216METRIC");

    auto opt = res_opt();
    opt.check_footprint = true;
    for (const auto& [orig, cand] : std::vector<std::pair<std::string, std::string>>{
             {"WK12S182 JTLJ", "ERJUP8F1801V"}, {"WR06X5113FTR", "AC0603FR-07511KL"}}) {
        CAPTURE(orig, cand);
        const auto r = kelvin::crossref::cross_reference("resistor", r23r25_res(orig),
                                                         json::array({r23r25_res(cand)}), opt);
        const json c = res_find(r, cand);
        REQUIRE(!c.is_null());
        CHECK(c.value("footprint", "") != "different_case");
        CHECK_FALSE(has_note(c, "different package/case"));
        CHECK(verdict_of(c, "footprint") != "warn");
    }
}

// T4 (bench 20269028): RNMF14FTC12R4 states its series limiting voltage (200 V); YAGEO
// MFR-25FBF52-12R4 states its rated continuous working voltage, min(sqrt(P x R), 250 V) =
// 1.76 V at 12.4 ohm / 0.25 W (its provenance says so). Compared as stated, the 1.76 V was a
// FAIL against the 200 V for two parts that carry the same voltage. Both are now compared as
// min(maxVoltage, sqrt(P x R)) when both records state all three.
TEST_CASE("qarlos r23r25 T4: a resistor's working voltage is compared like with like",
          "[qarlos][crossref][r23r25]") {
    const json o = r23r25_res("RNMF14FTC12R4"), s = r23r25_res("MFR-25FBF52-12R4");
    REQUIRE(o["max_voltage_V"] == 200.0);
    REQUIRE(s["max_voltage_V"].get<double>() == Catch::Approx(1.760682));
    const auto r = kelvin::crossref::cross_reference("resistor", o, json::array({s}), res_opt());
    const json c = res_find(r, "MFR-25FBF52-12R4");
    REQUIRE(!c.is_null());
    CHECK(verdict_of(c, "max_voltage_V") == "pass");
    CHECK_FALSE(has_note(c, "lower maximum working voltage"));
    CHECK(has_note(c, "maximum voltage stated as 1.761 V against the original's 200 V"));
    CHECK(has_note(c, "the power rating, not the stated voltage, is the limit"));
    // The other way round the limit is still the power rating on both sides: a pass, not a
    // spurious "upgrade" from the 200 V figure.
    const auto r2 = kelvin::crossref::cross_reference("resistor", s, json::array({o}), res_opt());
    const json c2 = res_find(r2, "RNMF14FTC12R4");
    REQUIRE(!c2.is_null());
    CHECK(verdict_of(c2, "max_voltage_V") == "pass");
}

// T7 (r24 30943467) / T8 (r24 31048196): verbatim timing_devices.ndjson lines (TAS 6bd04c7) in
// tests/fixtures/qarlos_r23r25_timing.ndjson.
//   T7: ASDMB-25.000MHZ-XY-T "2520 4-SMD" against Würth 830208483509 "IQXO-951 2520"
//       (2.5 x 2.0 mm stated) was "a different land pattern" with the same penalty as the
//       3225 (8302091569) and 2016 (830208445309) bodies of the same series.
//   T8: ECS-TXO-2016-33-120-TR states only the generic "4-SMD, No Lead", which names no
//       land, yet ATX-H13-E-12.000MHZ-F25 "2016 4-SMD" was "a different land pattern".
TEST_CASE("qarlos r23r25 T7/T8: a timing case string establishes a different land only when "
          "it names a different body",
          "[qarlos][crossref][timing][r23r25]") {
    using dec_1113_s::timing_spec;
    static const std::vector<std::string> lines = [] {
        std::vector<std::string> v;
        std::ifstream in(std::string(KELVIN_TEST_DIR) + "/fixtures/qarlos_r23r25_timing.ndjson");
        for (std::string l; std::getline(in, l);) v.push_back(l);
        return v;
    }();
    auto rec = [&](const std::string& mpn) -> json {
        for (const auto& l : lines)
            if (l.find("\"reference\": \"" + mpn + "\"") != std::string::npos ||
                l.find("\"reference\":\"" + mpn + "\"") != std::string::npos)
                return timing_spec(l.c_str());
        throw std::runtime_error("fixture has no record " + mpn);
    };
    using kelvin::crossref::timing_case_body_code;
    CHECK(timing_case_body_code("2520 4-SMD", std::nullopt, std::nullopt) == "2520");
    CHECK(timing_case_body_code("IQXO-951 2520", 0.0025, 0.002) == "2520");
    CHECK_FALSE(timing_case_body_code("IQXO-951 2520", 0.0032, 0.0025));  // disagrees with dims
    CHECK_FALSE(timing_case_body_code("4-SMD, No Lead", std::nullopt, std::nullopt));
    CHECK_FALSE(timing_case_body_code("2520/3225", std::nullopt, std::nullopt));  // two bodies

    // T7: the same 2520 body is no longer an established land change; 3225 and 2016 still are.
    const auto r = kelvin::crossref::cross_reference(
        "timeBase", rec("ASDMB-25.000MHZ-XY-T"),
        json::array({rec("830208483509"), rec("8302091569"), rec("830208445309")}));
    auto find = [&](const std::string& mpn) {
        for (const auto& c : r["candidates"])
            if (c["mpn"] == mpn) return c;
        return json(nullptr);
    };
    const json same = find("830208483509"), big = find("8302091569"), small = find("830208445309");
    REQUIRE(!same.is_null());
    REQUIRE(!big.is_null());
    REQUIRE(!small.is_null());
    CHECK(same.value("footprint", "") != "different_case");
    CHECK_FALSE(has_note(same, "different package/case"));
    CHECK(has_note(same, "both records name the 2520 body"));
    CHECK(big.value("footprint", "") == "different_case");
    CHECK(small.value("footprint", "") == "different_case");
    // owner 2026-12-04 (ABT #2824, reverses Y3): the same named 2520 body is still UNVERIFIED
    // (not an established land change, above), and an unverified footprint now costs LESS than
    // the established 3225 / 2016 different case.
    INFO("same " << same.value("footprint", "") << " " << same["penalty"] << " big "
                 << big["penalty"] << " small " << small["penalty"]);
    CHECK(same["penalty"].get<double>() < big["penalty"].get<double>());
    CHECK(same["penalty"].get<double>() < small["penalty"].get<double>());

    // T8: a generic package on the original establishes no land, so no different land either.
    const auto r8 = kelvin::crossref::cross_reference(
        "timeBase", rec("ECS-TXO-2016-33-120-TR"), json::array({rec("ATX-H13-E-12.000MHZ-F25")}));
    REQUIRE(r8["candidates"].size() == 1);
    const json c8 = r8["candidates"][0];
    CHECK(c8.value("footprint", "") != "different_case");
    CHECK_FALSE(has_note(c8, "different package/case"));
    CHECK(verdict_of(c8, "footprint") == "unverified");
}

// ── Qarlos r26 (agent X) ─────────────────────────────────────────────────────

// X1: a substitute that states its supply range but not its supply current was told "the
// substitute's record states no supply range": the current_consumption gap set the range
// flag. Real pair (Qarlos r26 32095486), frozen bench data TAS 6bd04c7, distributorsInfo
// dropped.
namespace r26_x {
// timing_devices.ndjson line 7740: ASDMB-50.000MHZ-C-40-T (1.8 V, 16 mA)
const char* kASDMB_50_000MHZ_C_40_T = R"KREC({"timeBase":{"oscillator":{"manufacturerInfo":{"name":"Abracon","reference":"ASDMB-50.000MHZ-C-40-T","status":"production","series":"ASDMB","datasheetInfo":{"part":{"partNumber":"ASDMB-50.000MHZ-C-40-T","series":"ASDMB","package":"2520 4-SMD","case":"2520 4-SMD"},"electrical":{"technology":"mems","frequency":50000000.0,"frequencyStability":4.9999999999999996e-05,"outputType":"cmos","supply":{"minimumSupplyVoltage":1.8,"maximumSupplyVoltage":1.8,"currentConsumption":0.016},"enableFunction":"standby"},"provenance":[{"source":"manufacturerParametric","sourceName":"Abracon parametric search","sourceUrl":"https://abracon.com/Oscillators/ASDMB.pdf","retrievedDate":"2026-07-03","fields":["electrical.technology","electrical.frequency","electrical.frequencyStability","electrical.outputType","electrical.supply","electrical.enableFunction"],"verification":"seriesConfirmed","verificationDate":"2026-10-09"}],"thermal":{"operatingTemperature":{"minimum":0.0,"maximum":70.0}}},"datasheetUrl":"https://abracon.com/Oscillators/ASDMB.pdf"}}}})KREC";
// timing_devices.ndjson line 434: 831056223 (1.8 V, no supply current stated)
const char* k831056223 = R"KREC({"timeBase":{"oscillator":{"manufacturerInfo":{"name":"W\u00fcrth Elektronik","reference":"831056223","series":"WE-SPXO","datasheetUrl":"https://www.we-online.com/components/products/datasheet/831056223.pdf","datasheetInfo":{"part":{"partNumber":"831056223","case":"IQXO-542"},"electrical":{"technology":"crystalOscillator","frequency":50000000.0,"frequencyStability":4.9999999999999996e-05,"outputType":"cmos","supply":{"minimumSupplyVoltage":1.8,"maximumSupplyVoltage":1.8}},"provenance":[{"source":"manufacturerParametric","verification":"citationOnly","verificationDate":"2026-09-07","sourceName":"W\u00fcrth Elektronik product table","sourceUrl":"https://www.we-online.com/en/components/products/WE-SPXO","retrievedDate":"2026-07-02","fields":["part.partNumber","electrical.technology","electrical.frequency","electrical.frequencyStability","electrical.outputType","electrical.supply"]},{"source":"manufacturerDatabase","sourceName":"W\u00fcrth Elektronik product database","verification":"valuesReadFromSource","verificationDate":"2026-09-07","sourceUrl":null,"retrievedDate":"2026-07-02","fields":["mechanical.length","mechanical.width","mechanical.height","mechanical.case","part.case","mechanical.assemblyType","manufacturerInfo.description"]}],"thermal":{"operatingTemperature":{"minimum":-40.0,"maximum":85.0}},"mechanical":{"length":{"nominal":0.002},"width":{"nominal":0.0016},"height":{"nominal":0.0008},"case":"IQXO-542","assemblyType":"smt"}},"description":"WE-SPXO Simple Packaged Quartz Oscillator, IQXO-542, 50 MHz, 50 ppm, 1.8 V"}}}})KREC";
}  // namespace r26_x

TEST_CASE("Qarlos r26 X1: a missing supply current is not reported as a missing supply range",
          "[qarlos][crossref][timing][r26-x1]") {
    using namespace r26_x;
    const json c = dec_1113_s::timing_one(kASDMB_50_000MHZ_C_40_T, k831056223);
    CHECK(verdict_of(c, "supply_min_V") == "pass");
    CHECK(verdict_of(c, "supply_max_V") == "pass");
    CHECK(verdict_of(c, "current_consumption") == "unverified");
    CHECK_FALSE(has_note(c, "states no supply range"));
    CHECK(has_note(c, "the original draws 16 mA from its supply; the substitute's record states "
                      "no supply current"));
}

// X2: the ripple rating's temperature basis. Real pair (Qarlos r26 32304944), frozen bench data
// TAS 6bd04c7, distributorsInfo dropped: 1.67 A @ 120 Hz / 105 degC against 2.25 A @ 100 Hz /
// 85 degC (100 and 120 Hz are one basis, so only the temperature differs).
namespace r26_x {
// capacitors.ndjson line 137427: 600MXH270MEFCSN35X50
const char* k600MXH270MEFCSN35X50 = R"KREC({"capacitor":{"manufacturerInfo":{"name":"Rubycon","reference":"600MXH270MEFCSN35X50","datasheetInfo":{"part":{"partNumber":"600MXH270MEFCSN35X50","technology":"aluminum-electrolytic-wet","series":"MXH","case":"35x50"},"electrical":{"capacitance":{"nominal":0.00027,"minimum":0.00021600000000000002,"maximum":0.000324},"ratedVoltage":600.0,"voltageRatedDcMax":600.0,"polarized":true,"rippleCurrent":1.67,"rippleCurrentFrequency":120.0,"rippleCurrentTemperature":105.0},"mechanical":{"shape":{"assembly":"Snap-In","shapeType":"Radial Cylindrical","volume":{"nominal":4.810563750809372e-05},"footprint":{"nominal":0.0009621127501618743}},"dimensions":{"diameter":{"nominal":0.035},"length":{"nominal":0.05}}},"thermal":{"temperature":{"minimum":-25.0,"maximum":105.0}},"lifetime":{"lifetimeEndurance":3000.0},"modelParams":{"cs":0.00027},"provenance":[{"source":"manufacturerParametric","sourceName":"Rubycon product list","sourceUrl":"https://www.rubycon.co.jp/wp-content/uploads/catalog-aluminum/MXH.pdf","retrievedDate":"2026-08-01"},{"source":"manufacturerParametric","sourceName":"Rubycon Product Search CSV export","sourceUrl":"https://tools.rubycon.co.jp/product-search/?class=1","retrievedDate":"2026-10-10","fields":["electrical.capacitance","electrical.ratedVoltage","electrical.voltageRatedDcMax","thermal.temperature","mechanical.dimensions.diameter","mechanical.dimensions.length","part.case"],"verification":"valuesReadFromSource","verificationDate":"2026-10-18"}]},"datasheetUrl":"https://www.rubycon.co.jp/wp-content/uploads/catalog-aluminum/MXH.pdf"}}})KREC";
// capacitors.ndjson line 632051: B43541A8277M060
const char* kB43541A8277M060 = R"KREC({"capacitor":{"manufacturerInfo":{"name":"TDK","reference":"B43541A8277M060","status":"production","datasheetUrl":"https://product.tdk.com/en/search/capacitor/aluminum-electrolytic/snap_multi_large/info?part_no=B43541A8277M060","datasheetInfo":{"part":{"partNumber":"B43541A8277M060","technology":"aluminum-electrolytic-wet","series":"B43541"},"electrical":{"capacitance":{"nominal":0.00027,"minimum":0.000216,"maximum":0.000324},"ratedVoltage":600.0,"voltageRatedDcMax":600.0,"rippleCurrent":2.25,"rippleCurrentFrequency":100.0,"rippleCurrentTemperature":85.0},"mechanical":{"dimensions":{"diameter":{"nominal":0.035},"length":{"nominal":0.05}},"shape":{"assembly":"THT","shapeType":"Snap-in"}},"provenance":[{"source":"manufacturerParametric","sourceName":"TDK product center","sourceUrl":"https://product.tdk.com/en/search/capacitor/aluminum-electrolytic/snap_multi_large/info?part_no=B43541A8277M060","retrievedDate":"2026-11-07","fields":["part.partNumber","electrical.capacitance","part.technology","part.series","electrical.ratedVoltage","electrical.rippleCurrent","electrical.rippleCurrentFrequency","electrical.rippleCurrentTemperature","mechanical.dimensions","manufacturerInfo.status"],"verification":"partNamed","verificationDate":"2026-11-07","verificationMethod":"Part number, capacitance, tolerance, voltage ratings, dimensions and lifecycle status read from the TDK Product Center part listing row for this exact code"}]}}}})KREC";
// cap_spec (web/src/crossref.js) plus the v22 ripple temperature, as crossref.js passes it.
json cap_spec_t(const kelvin::CapacitorRow& r) {
    json s = cap_spec(r);
    s["ripple_current_temperature"] =
        std::isnan(r.ripple_current_temperature) ? json(nullptr) : json(r.ripple_current_temperature);
    return s;
}
}  // namespace r26_x

TEST_CASE("Qarlos r26 X2: ripple ratings at different temperatures are not compared",
          "[qarlos][crossref][capacitor][r26-x2]") {
    using namespace r26_x;
    const auto o = cap_row(json::parse(k600MXH270MEFCSN35X50));
    const auto s = cap_row(json::parse(kB43541A8277M060));
    CHECK(o.ripple_current_temperature == 105.0);
    CHECK(s.ripple_current_temperature == 85.0);
    const json orig = cap_spec_t(o);
    const json cand = cap_spec_t(s);
    auto r = kelvin::crossref::cross_reference("capacitor", orig, json::array({cand}));
    REQUIRE(r["candidates"].size() == 1);
    const json c = r["candidates"][0];
    CHECK(verdict_of(c, "ripple_current") == "unverified");
    CHECK(has_note(c, "ripple current quoted at different temperatures (original 1.67 A at +105 "
                      "degC, substitute 2.25 A at +85 degC)"));
    // The same pair with the substitute stated at the original's temperature: compared as
    // stated (pass), and the grade is the same: the pair is minor_review for its unknown
    // footprint either way, so the grade cannot show the temperature-basis cap (owner
    // 2026-11-13 Z3), which is covered by the Z3 test on an otherwise drop-in pair below.
    json same = cand;
    same["ripple_current_temperature"] = 105.0;
    auto r2 = kelvin::crossref::cross_reference("capacitor", orig, json::array({same}));
    const json c2 = r2["candidates"][0];
    CHECK(verdict_of(c2, "ripple_current") == "pass");
    CHECK_FALSE(has_note(c2, "different temperatures"));
    CHECK(c["grade"] == c2["grade"]);
    // Substitute states no temperature: UNVERIFIED with the one-sided note.
    json none = cand;
    none["ripple_current_temperature"] = nullptr;
    auto r3 = kelvin::crossref::cross_reference("capacitor", orig, json::array({none}));
    CHECK(verdict_of(r3["candidates"][0], "ripple_current") == "unverified");
    CHECK(has_note(r3["candidates"][0], "states 2.25 A at no temperature"));
}

// X4: a package string that says "SMD" as a word classifies the mount. Real pair (Qarlos r26
// 32200215), frozen bench data TAS 6bd04c7, distributorsInfo dropped: the SMD Abracon crystal
// (package "11x5 4-SMD, No Lead", no assemblyType) against the through-hole WE-XTAL (HC49/4H,
// assemblyType tht), which ranked #1 at minor_review.
namespace r26_x {
// timing_devices.ndjson line 883: ABC2-7.3728MHZ-4-T
const char* kABC2_7_3728MHZ_4_T = R"KREC({"timeBase":{"oscillator":{"manufacturerInfo":{"name":"Abracon","reference":"ABC2-7.3728MHZ-4-T","status":"production","series":"ABC2","datasheetInfo":{"part":{"partNumber":"ABC2-7.3728MHZ-4-T","series":"ABC2","package":"11x5 4-SMD, No Lead","case":"11x5 4-SMD, No Lead"},"electrical":{"technology":"quartzCrystal","outputType":"none","frequency":7372800.0,"frequencyTolerance":2.9999999999999997e-05,"frequencyStability":2.9999999999999997e-05,"loadCapacitance":1.8e-11,"equivalentSeriesResistance":50.0,"mode":"fundamental"},"provenance":[{"source":"manufacturerParametric","sourceName":"Abracon parametric search","sourceUrl":"https://abracon.com/Resonators/ABC2.pdf","retrievedDate":"2026-07-03","fields":["electrical.technology","electrical.outputType","electrical.frequency","electrical.frequencyTolerance","electrical.frequencyStability","electrical.loadCapacitance","electrical.equivalentSeriesResistance","electrical.mode"],"verification":"seriesConfirmed","verificationDate":"2026-10-09"}],"thermal":{"operatingTemperature":{"minimum":-10.0,"maximum":60.0}}},"datasheetUrl":"https://abracon.com/Resonators/ABC2.pdf"}}}})KREC";
// timing_devices.ndjson line 73: 830003336
const char* k830003336 = R"KREC({"timeBase":{"oscillator":{"manufacturerInfo":{"name":"W\u00fcrth Elektronik","reference":"830003336","series":"WE-XTAL","datasheetUrl":"https://www.we-online.com/components/products/datasheet/830003336.pdf","datasheetInfo":{"part":{"partNumber":"830003336","case":"HC49/4H"},"electrical":{"technology":"quartzCrystal","frequency":7372800.0,"frequencyTolerance":1.4999999999999999e-05,"frequencyStability":2.9999999999999997e-05,"loadCapacitance":1.8e-11,"outputType":"none","mode":"fundamental"},"provenance":[{"source":"manufacturerParametric","verification":"seriesConfirmed","verificationDate":"2026-10-09","sourceName":"W\u00fcrth Elektronik product table","sourceUrl":"https://www.we-online.com/en/components/products/WE-XTAL","retrievedDate":"2026-07-02","fields":["part.partNumber","electrical.technology","electrical.frequency","electrical.frequencyTolerance","electrical.frequencyStability","electrical.loadCapacitance"]},{"source":"manufacturerDatabase","sourceName":"W\u00fcrth Elektronik product database","sourceUrl":null,"retrievedDate":"2026-07-02","fields":["mechanical.length","mechanical.width","mechanical.height","mechanical.case","part.case","mechanical.assemblyType","manufacturerInfo.description"]}],"thermal":{"operatingTemperature":{"minimum":-10.0,"maximum":60.0}},"mechanical":{"length":{"nominal":0.011349999999999999},"width":{"nominal":0.004849999999999999},"height":{"nominal":0.004},"case":"HC49/4H","assemblyType":"tht"}},"description":"WE-XTAL Quartz Crystal, THT, HC49/4H, 7.3728 MHz, \u00b115ppm"}}}})KREC";
}  // namespace r26_x

TEST_CASE("Qarlos r26 X4: an SMD-package crystal is not offered a through-hole one",
          "[qarlos][crossref][timing][r26-x4]") {
    using namespace r26_x;
    using kelvin::crossref::is_smd;
    CHECK(is_smd("11x5 4-SMD, No Lead"));
    CHECK(is_smd("3225 4-SMD"));
    CHECK(is_smd("HC-49/US SMD 4.0mm Height"));
    CHECK(is_smd("SMD"));
    CHECK_FALSE(is_smd("Not SMD"));       // 880 capacitor case strings: a negation
    CHECK_FALSE(is_smd("SMDIP (SDIP)"));  // not a whole word
    const json c = dec_1113_s::timing_one(kABC2_7_3728MHZ_4_T, k830003336);
    CHECK(c["status"] == "no_substitute");
    CHECK(verdict_of(c, "mounting") == "fail");
    CHECK(has_note(c, "mount type incompatible: 11x5 4-SMD, No Lead -> tht"));
}

// X3: a wholly retracted ORIGINAL. Real records (Qarlos r26 31990757), frozen bench data TAS
// 6bd04c7: the Vishay RGF1K's only provenance entry is retracted ("category browse page cited
// no exact order code; ..."). The reason reached neither the row nor any candidate note; the
// only signal was original_unverified. Specs are web/src/crossref.js's diode spec of the v22
// shard rows built BEFORE this fix (retraction_reason ""), with the reason the row now carries
// set where the fixed index builder puts it.
namespace r26_x {
// diodes.ndjson line 12645: RGF1K (Vishay), distributorsInfo dropped
const char* kRGF1K_Vishay = R"KREC({"semiconductor":{"diode":{"manufacturerInfo":{"name":"Vishay","reference":"RGF1K","status":"production","datasheetInfo":{"part":{"partNumber":"RGF1K","subType":"rectifier","technology":"Si"},"electrical":{"reverseVoltage":800.0,"forwardCurrent":1.0,"surgeCurrent":30.0,"forwardVoltage":1.3,"reverseRecoveryTime":1.5e-07},"provenance":[{"source":"manufacturerParametric","verification":"citationOnly","verificationDate":"2026-09-07","sourceName":"Vishay parametric search","sourceUrl":"https://www.vishay.com/en/diodes/standard-recovery/","retrievedDate":"2026-07-03","retracted":true,"retractionReason":"category browse page cited no exact order code; no part-specific document found"}],"thermal":{"junctionTemperatureMax":175.0},"mechanical":{"case":"GF1 (DO-214BA)"}}}}}})KREC";
const char* kSpecRGF1K_Vishay = R"KSPEC({"mpn":"RGF1K","lifecycle_status":"production","length_m":null,"width_m":null,"height_m":null,"case_code":"GF1 (DO-214BA)","mount":"","lead_pitch_m":null,"is_production":true,"provenance_retracted":true,"retracted_fields":[],"retraction_reason":"","box_axes_ambiguous":false,"vrrm":800,"if_avg":1,"vf":1.3,"power_dissipation":null,"qrr":null,"trr":1.5e-07,"technology":"rectifier","die_configuration":null,"internal_connection":null,"vz_min_V":null,"vz_max_V":null,"vz_tolerance_pct":null,"clamping_voltage":null,"clamping_current":null,"peak_pulse_power":null,"peak_pulse_current":null,"junction_capacitance":null,"junction_capacitance_vr":null,"clamping_waveform":"","peak_pulse_power_waveform":"","peak_pulse_current_waveform":"","tj_max":175,"qualification":""})KSPEC";
const char* kSpecRGF1K_onsemi = R"KSPEC({"mpn":"RGF1K","lifecycle_status":"production","length_m":null,"width_m":null,"height_m":null,"case_code":"SMA","mount":"","lead_pitch_m":null,"is_production":true,"provenance_retracted":false,"retracted_fields":[],"retraction_reason":"","box_axes_ambiguous":false,"vrrm":800,"if_avg":1,"vf":1.3,"power_dissipation":null,"qrr":null,"trr":5.000000000000001e-7,"technology":"fastRecovery","die_configuration":null,"internal_connection":null,"vz_min_V":null,"vz_max_V":null,"vz_tolerance_pct":null,"clamping_voltage":null,"clamping_current":null,"peak_pulse_power":null,"peak_pulse_current":null,"junction_capacitance":null,"junction_capacitance_vr":null,"clamping_waveform":"","peak_pulse_power_waveform":"","peak_pulse_current_waveform":"","tj_max":null,"qualification":""})KSPEC";
}  // namespace r26_x

TEST_CASE("Qarlos r26 X3: a wholly retracted original is named, with its reason, on candidates",
          "[qarlos][crossref][diode][r26-x3]") {
    using namespace r26_x;
    const std::string why =
        "category browse page cited no exact order code; no part-specific document found";
    const json env = json::parse(kRGF1K_Vishay);
    CHECK(kelvin::all_provenance_retracted(env));
    CHECK(kelvin::all_provenance_retraction_reason(env) == why);
    json orig = json::parse(kSpecRGF1K_Vishay);
    REQUIRE(orig["provenance_retracted"] == true);
    orig["retraction_reason"] = why;
    const json cand = json::parse(kSpecRGF1K_onsemi);
    kelvin::crossref::Options opt;
    opt.original_verified = false;  // web/src/crossref.js: origVerified is false when retracted
    auto r = kelvin::crossref::cross_reference("diode", orig, json::array({cand}), opt);
    REQUIRE(r["candidates"].size() == 1);
    const json c = r["candidates"][0];
    CHECK(c["original_unverified"] == true);
    CHECK(has_note(c, "every source cited by the original's record is retracted (" + why + ")"));
}

// ── Owner 2026-11-13 W1: only axes the ORIGINAL states count toward the 3+ identity-gap cap ──
// Stating extra data must never hurt a candidate. Molex 397360004 (Eurostyle plug, male,
// 4 positions, no pitch / rows on record) took TE 1546931-4 (4 positions, 5 mm pitch, 1 row,
// no gender on record) at major_review: gender (original only) + pitch and rows (substitute
// only) made three gaps. Now only the gender counts. Verbatim lines of
// tools/qarlos/bench/data-6bd04c7/connectors.ndjson (TAS 6bd04c7).
namespace dec_1113_w1 {
// connectors.ndjson line 67161: 397360004
const char* k397360004 = R"KREC({"connector": {"manufacturerInfo": {"name": "Molex", "reference": "397360004", "status": "production", "datasheetInfo": {"part": {"partNumber": "397360004", "matingPolarity": "male", "description": "5.08mm Pitch Eurostyle Horizontal PC Board Plug, with Retention Ends, 4 Circuits", "series": "Eurostyle Pluggable"}, "electrical": {"ratedCurrentPerContact": 12.0, "ratedVoltage": 300.0}, "mechanical": {"positions": 4}, "familyDetails": {"family": "terminalBlock", "pluggable": true}, "environmental": {"operatingTemperature": {"minimum": -40.0, "maximum": 105.0}}, "provenance": [{"source": "manufacturerParametric", "sourceName": "Molex product catalogue", "verification": "valuesReadFromSource", "verificationDate": "2026-09-07", "retrievedDate": "2026-06-24"}, {"source": "manufacturerParametric", "sourceName": "Molex product catalogue (part detail)", "sourceUrl": "https://www.molex.com/en-us/products/part-detail/397360004", "retrievedDate": "2026-11-06", "fields": ["part.partNumber", "part.series", "mechanical.positions", "electrical.ratedCurrentPerContact", "electrical.ratedVoltage", "environmental.operatingTemperature", "familyDetails.family"], "verification": "valuesReadFromSource", "verificationMethod": "Compared the stored values with the values printed in Molex's own per-part product-detail record, which names this exact part number; only the listed fields agree.", "verificationDate": "2026-11-06"}]}, "family": "Eurostyle Pluggable", "description": "5.08mm Pitch Eurostyle Horizontal PC Board Plug, with Retention Ends, 4 Circuits", "datasheetUrl": "https://www.molex.com/content/dam/molex/molex-dot-com/products/automated/en-us/salesdrawingpdf/397/39736/397360004_sd.pdf"}}})KREC";
// connectors.ndjson line 120517: 1546931-4
const char* k1546931_4 = R"KREC({"connector":{"manufacturerInfo":{"name":"TE Connectivity","reference":"1546931-4","status":"production","datasheetInfo":{"part":{"partNumber":"1546931-4","description":"4 Position, Header, Wire-to-Board, 5 mm [.197 in] Centerline, 1 Row, 300 VAC, Printed Circuit Board, Vertical, Through Hole - Solder, Power & Signal","series":null},"electrical":{"ratedCurrentPerContact":12.0,"ratedVoltage":300.0},"mechanical":{"positions":4,"pitch":0.005,"rows":1},"familyDetails":{"family":"terminalBlock"},"environmental":{"operatingTemperature":{"minimum":-40.0,"maximum":105.0}},"provenance":[{"source":"manufacturerParametric","sourceName":"TE Connectivity product catalogue","verification":"valuesReadFromSource","verificationDate":"2026-09-07","retrievedDate":"2026-06-24"},{"source":"manufacturerParametric","sourceName":"TE Connectivity product page","sourceUrl":"https://www.te.com/en/product-1546931-4.html","retrievedDate":"2026-11-09","fields":["mechanical.rows"],"verification":"valuesReadFromSource","verificationDate":"2026-11-09","verificationMethod":"Compared the stored value of each listed field with the attribute list printed on the saved TE product page for this part number (page text names the part): \"Number of Rows : 1\". Unit conversion only: mm to m, um to m, V and A as printed."}]},"description":"4 Position, Header, Wire-to-Board, 5 mm [.197 in] Centerline, 1 Row, 300 VAC, Printed Circuit Board, Vertical, Through Hole - Solder, Power & Signal","datasheetUrl":"https://www.te.com/commerce/DocumentDelivery/DDEController?Action=srchrtrv&DocNm=108-20166&DocType=Specification%20Or%20Standard&DocLang=English&DocFormat=pdf&PartCntxt=1546931-4"}}})KREC";
}  // namespace dec_1113_w1

TEST_CASE("owner 2026-11-13 W1: axes stated only by the substitute are not identity gaps",
          "[qarlos][crossref][connector-identity][dec-w1]") {
    using namespace variant_ids;
    using namespace dec_1113_w1;
    const json orig = spec_of(k397360004), cand = spec_of(k1546931_4);
    REQUIRE(orig["pitch_mm"].is_null());
    REQUIRE(orig["rows"].is_null());
    REQUIRE(cand["polarity"].is_null());
    REQUIRE(cand["pitch_mm"].is_number());
    REQUIRE(cand["rows"].is_number());
    const json c = rank_one(k397360004, k1546931_4);
    REQUIRE(c["status"] != "no_substitute");
    CHECK(c["grade"] != "major_review");
    CHECK(notes_with(c, "connector identity axes are unverified") == 0);
    // The per-axis notes stay: each one-sided axis is still named.
    CHECK(has_note(c, "mating gender not established (original: male, substitute: not stated)"));
    // The same candidate with its pitch and rows left unstated must not rank above it.
    json less = cand;
    less["mpn"] = "1546931-4-less";
    less["lifecycle_status"] = "production";
    less["pitch_mm"] = nullptr;
    less["rows"] = nullptr;
    kelvin::crossref::Options opt;
    opt.max_results = 10;
    const json r = kelvin::crossref::cross_reference("connector", orig,
                                                     json::array({less, cand}), opt);
    REQUIRE(r["candidates"].size() == 2);
    const json& stated = r["candidates"][0]["mpn"] == "1546931-4" ? r["candidates"][0]
                                                                  : r["candidates"][1];
    const json& silent = r["candidates"][0]["mpn"] == "1546931-4" ? r["candidates"][1]
                                                                  : r["candidates"][0];
    const auto grade_rank = [](const std::string& g) {
        return g == "drop_in" ? 0 : g == "minor_review" ? 1 : g == "major_review" ? 2 : 3;
    };
    CHECK(grade_rank(stated["grade"]) <= grade_rank(silent["grade"]));
    CHECK(stated["penalty"].get<double>() <= silent["penalty"].get<double>());
}

// ── Owner 2026-11-13 W2: case codes from different systems that resolve to the same body ──
// CWR06FC475KC/HR (case "D", series CWR06: the CWR06 table's 3.81 x 2.54 mm) against
// CWR09FC475KR (case "1510", body drawn 3.81 x 2.54 mm) was a "different_case" WARN whose own
// note named two identical bodies. Both bodies resolve and agree within kSameChipCodeBodySpread,
// so the case is the same and the footprint passes on the body. Specs as web/src/crossref.js
// builds them from the rows of capacitors.ndjson lines 473306 and 5505 (TAS 6bd04c7).
namespace dec_1113_w2 {
const char* kCWR06FC475KC_HR = R"KSPEC({"mpn":"CWR06FC475KC/HR","length_m":null,"width_m":null,"height_m":null,"case_code":"D","mount":"SMT","lead_pitch_m":null,"is_production":true,"provenance_retracted":false,"box_axes_ambiguous":false,"value_si":4.7e-06,"voltage":10,"esr":4.5,"ripple_current":null,"technology":"tantalum-mno2","dielectric_code":"","family":"CWR06","voltage_ac":null,"esr_frequency":100000,"temp_min_C":-55,"temp_max_C":125,"ripple_current_frequency":null,"safety_class":null,"capacitance_min":4.23e-06,"capacitance_max":5.17e-06,"lead_form":null,"qualified_spec":null,"qualified_grade":null,"qualified_failure_rate":null})KSPEC";
const char* kCWR09FC475KR = R"KSPEC({"mpn":"CWR09FC475KR","lifecycle_status":"production","length_m":0.00381,"width_m":0.00254,"height_m":0.00127,"case_code":"1510","mount":"SMT","lead_pitch_m":null,"is_production":true,"provenance_retracted":false,"box_axes_ambiguous":false,"value_si":4.7e-06,"voltage":10,"esr":4.5,"ripple_current":0.133,"technology":"tantalum-mno2","dielectric_code":"","family":"T409 CWR09","voltage_ac":null,"esr_frequency":100000,"temp_min_C":-55,"temp_max_C":125,"ripple_current_frequency":100000,"safety_class":null,"capacitance_min":4.23e-06,"capacitance_max":5.17e-06,"lead_form":null,"qualified_spec":null,"qualified_grade":null,"qualified_failure_rate":null})KSPEC";
}  // namespace dec_1113_w2

TEST_CASE("owner 2026-11-13 W2: different case systems, the same resolved body, are one case",
          "[qarlos][crossref][capacitor][dec-w2]") {
    using namespace dec_1113_w2;
    const json orig = json::parse(kCWR06FC475KC_HR), cand = json::parse(kCWR09FC475KR);
    auto r = kelvin::crossref::cross_reference("capacitor", orig, json::array({cand}));
    REQUIRE(r["candidates"].size() == 1);
    const json& c = r["candidates"][0];
    CHECK(c["footprint"] == "fits");
    CHECK(verdict_of(c, "footprint") == "pass");
    CHECK_FALSE(has_note(c, "different package/case"));
    // Boundary: a body more than 10 % longer is still a different case.
    json longer = cand;
    longer["length_m"] = 0.00381 * 1.15;
    auto r2 = kelvin::crossref::cross_reference("capacitor", orig, json::array({longer}));
    REQUIRE(r2["candidates"].size() == 1);
    CHECK(r2["candidates"][0]["footprint"] == "different_case");
    CHECK(has_note(r2["candidates"][0], "different package/case (D -> 1510)"));
}

// ── Owner 2026-11-13 W4: transformer turns ratio rejects beyond 15 %; every configuration ──
// (a) beyond 15 % (or a different number of ratios in every configuration pair) is a
// rejection with the reason, not a listed FAIL: IT213TH (0.833) -> IT211TH (1.0, +20 %).
// (b) a record may list several wiring configurations; every configuration of the original is
// set against every configuration of the substitute and the best pair decides. iNRCORE PL10533
// (one configuration, 8) -> Würth 750370024 ("all windings" [8, 6], "auxiliary windings open"
// [8]): only the second configuration matches, and it is credited;
// the same with the original listing the configurations (750310742 -> 750315126). Verbatim lines of
// tools/qarlos/bench/data-6bd04c7/magnetics.ndjson (TAS 6bd04c7).
namespace dec_1113_w4 {
const char* kRecPL10533 = R"KREC({"magnetic": {"manufacturerInfo": {"name": "iNRCORE", "reference": "PL10533", "status": "production", "datasheetInfo": {"part": {"family": "planar-transformers", "description": "iNRCORE planar transformers"}, "electrical": [{"subtype": "transformer", "inductance": {"nominal": 0.00145}, "dcResistances": [{"maximum": 0.024}, {"maximum": 0.0005}], "turnsRatios": [{"nominal": 8.0}], "leakageInductance": {"nominal": 1.1e-06}}], "mechanical": {"assemblyType": "THT"}, "thermal": {"operatingTemperature": {"minimum": -55.0, "maximum": 130.0}}, "provenance": [{"source": "scrape", "sourceName": "iNRCORE product catalogue", "retrievedDate": "2026-06-22"}, {"source": "manufacturerParametric", "sourceName": "iNRCORE product page", "sourceUrl": "https://inrcore.com/products/power/planar-transformers/pl10533/", "retrievedDate": "2026-10-09", "verification": "partNamed", "verificationDate": "2026-10-09"}]}}}})KREC";
const char* kRec750370024 = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Würth Elektronik","reference":"750370024","status":"production","datasheetUrl":"https://www.we-online.com/components/products/datasheet/750370024.pdf","family":"MID-OLSTM","datasheetInfo":{"part":{"insulationGrade":"reinforced","numberOfWindings":3},"electrical":[{"subtype":"transformer","name":"all windings","inductance":{"nominal":0.0015999999999999999},"turnsRatios":[{"nominal":8.0},{"nominal":6.0}],"dcResistances":[{"nominal":6.2},{"nominal":0.1},{"nominal":1}],"leakageInductance":{"maximum":4.9999999999999996e-05},"saturationCurrentPeak":0.34,"saturationCurrents":[{"percentInductanceDrop":20.0,"current":0.34}],"insulationTestVoltageAC":4000,"ratedVoltageAC":169},{"subtype":"transformer","name":"auxiliary windings open","inductance":{"nominal":0.0015999999999999999},"turnsRatios":[{"nominal":8.0}],"dcResistances":[{"nominal":6.2},{"nominal":0.1}],"leakageInductance":{"maximum":4.9999999999999996e-05},"saturationCurrentPeak":0.34,"saturationCurrents":[{"percentInductanceDrop":20.0,"current":0.34}],"insulationTestVoltageAC":4000,"ratedVoltageAC":169}],"mechanical":{"mounting":"tht","length":{"nominal":0.013720000000000001},"width":{"nominal":0.02045},"height":{"nominal":0.0108}},"provenance":[{"source":"manufacturerDatabase","sourceName":"Würth Elektronik Midcom Smart Transformer Selector","retrievedDate":"2026-09-13","verification":"valuesReadFromSource","verificationDate":"2026-09-13","fields":["electrical.inductance","electrical.leakageInductance","electrical.dcResistances","electrical.insulationTestVoltageAC","electrical.ratedVoltageAC","part.insulationGrade","mechanical"]},{"source":"derived","retrievedDate":"2026-09-13","fields":["electrical.turnsRatios","electrical.dcResistances","electrical.name","part.numberOfWindings"],"derivation":"windings from the transformer selector winding sections"},{"source":"manufacturerDatasheet","sourceUrl":"https://www.we-online.com/components/products/datasheet/750370024.pdf","retrievedDate":"2026-09-13","verification":"valuesReadFromSource","verificationDate":"2026-09-13","verificationMethod":"ISAT at |dL/L| < 20 %","fields":["electrical.saturationCurrentPeak","electrical.saturationCurrents"]},{"source":"manufacturerDatasheet","sourceUrl":"https://www.we-online.com/components/products/datasheet/750370024.pdf","retrievedDate":"2026-09-13","verification":"valuesReadFromSource","verificationDate":"2026-09-13","fields":["electrical.inductance","electrical.leakageInductance","electrical.dcResistances"]},{"source":"manufacturerDatabase","sourceName":"Würth Elektronik database","sourceUrl":"https://www.we-online.com/components/products/datasheet/750370024.pdf","retrievedDate":"2026-08-01","retracted":true,"retractionReason":"superseded by Würth Elektronik Midcom Smart Transformer Selector"}]}}}})KREC";
// magnetics.ndjson line 1844: 750310742 ("all windings" [2, 1.818], "auxiliary windings open" [2])
const char* kRec750310742 = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Würth Elektronik","reference":"750310742","status":"production","datasheetUrl":"https://www.we-online.com/components/products/datasheet/750310742.pdf","family":"WE-PoE-PLUS","datasheetInfo":{"part":{"insulationGrade":"functional","numberOfWindings":3},"electrical":[{"subtype":"transformer","name":"all windings","inductance":{"nominal":3.7999999999999995e-05},"turnsRatios":[{"nominal":2.0},{"nominal":1.8181818181818181}],"dcResistances":[{"nominal":0.085},{"nominal":0.025},{"nominal":0.155}],"leakageInductance":{"maximum":4.6999999999999995e-07},"saturationCurrentPeak":3.5,"saturationCurrents":[{"percentInductanceDrop":20.0,"current":3.5}],"insulationTestVoltageAC":1500},{"subtype":"transformer","name":"auxiliary windings open","inductance":{"nominal":3.7999999999999995e-05},"turnsRatios":[{"nominal":2.0}],"dcResistances":[{"nominal":0.085},{"nominal":0.025}],"leakageInductance":{"maximum":4.6999999999999995e-07},"saturationCurrentPeak":3.5,"saturationCurrents":[{"percentInductanceDrop":20.0,"current":3.5}],"insulationTestVoltageAC":1500}],"mechanical":{"mounting":"smt","length":{"nominal":0.013460000000000001},"width":{"nominal":0.017750000000000002},"height":{"nominal":0.0127}},"provenance":[{"source":"manufacturerDatabase","sourceName":"Würth Elektronik Midcom Smart Transformer Selector","retrievedDate":"2026-09-13","verification":"valuesReadFromSource","verificationDate":"2026-09-13","fields":["electrical.inductance","electrical.leakageInductance","electrical.dcResistances","electrical.insulationTestVoltageAC","electrical.ratedVoltageAC","part.insulationGrade","mechanical"]},{"source":"derived","retrievedDate":"2026-09-13","fields":["electrical.turnsRatios","electrical.dcResistances","electrical.name","part.numberOfWindings"],"derivation":"windings from the transformer selector winding sections"},{"source":"manufacturerDatasheet","sourceUrl":"https://www.we-online.com/components/products/datasheet/750310742.pdf","retrievedDate":"2026-09-13","verification":"valuesReadFromSource","verificationDate":"2026-09-13","verificationMethod":"ISAT at |dL/L| < 20 %","fields":["electrical.saturationCurrentPeak","electrical.saturationCurrents"]},{"source":"manufacturerDatasheet","sourceUrl":"https://www.we-online.com/components/products/datasheet/750310742.pdf","retrievedDate":"2026-09-13","verification":"valuesReadFromSource","verificationDate":"2026-09-13","fields":["electrical.inductance","electrical.leakageInductance","electrical.dcResistances"]},{"source":"manufacturerDatabase","sourceName":"Würth Elektronik database","sourceUrl":"https://www.we-online.com/components/products/datasheet/750310742.pdf","retrievedDate":"2026-08-01","retracted":true,"retractionReason":"superseded by Würth Elektronik Midcom Smart Transformer Selector"}]}}}})KREC";
// magnetics.ndjson line 82514: 750315126 (one configuration, 2)
const char* kRec750315126 = R"KREC({"magnetic":{"manufacturerInfo":{"name":"Würth Elektronik","reference":"750315126","status":"production","datasheetUrl":"https://www.we-online.com/components/products/datasheet/750315126.pdf","family":"MID-FLYLT","datasheetInfo":{"part":{"insulationGrade":"functional","numberOfWindings":2},"electrical":[{"subtype":"transformer","inductance":{"nominal":3.9999999999999996e-05},"turnsRatios":[{"nominal":2.0}],"dcResistances":[{"nominal":0.075},{"nominal":0.0309}],"leakageInductance":{"maximum":1e-06},"saturationCurrentPeak":3.8,"saturationCurrents":[{"percentInductanceDrop":20.0,"current":3.8}],"insulationTestVoltageAC":1500}],"mechanical":{"mounting":"smt","length":{"nominal":0.013460000000000001},"width":{"nominal":0.017750000000000002},"height":{"nominal":0.0127}},"provenance":[{"source":"manufacturerDatabase","sourceName":"Würth Elektronik Midcom Smart Transformer Selector","retrievedDate":"2026-09-13","verification":"valuesReadFromSource","verificationDate":"2026-09-13","fields":["electrical.inductance","electrical.leakageInductance","electrical.dcResistances","electrical.insulationTestVoltageAC","electrical.ratedVoltageAC","part.insulationGrade","mechanical"]},{"source":"derived","retrievedDate":"2026-09-13","fields":["electrical.turnsRatios","electrical.dcResistances","electrical.name","part.numberOfWindings"],"derivation":"windings from the transformer selector winding sections"},{"source":"manufacturerDatasheet","sourceUrl":"https://www.we-online.com/components/products/datasheet/750315126.pdf","retrievedDate":"2026-09-13","verification":"valuesReadFromSource","verificationDate":"2026-09-13","verificationMethod":"ISAT at |dL/L| < 20 %","fields":["electrical.saturationCurrentPeak","electrical.saturationCurrents"]},{"source":"manufacturerDatasheet","sourceUrl":"https://www.we-online.com/components/products/datasheet/750315126.pdf","retrievedDate":"2026-09-13","verification":"valuesReadFromSource","verificationDate":"2026-09-13","fields":["electrical.inductance","electrical.leakageInductance"]}]}}}})KREC";
}  // namespace dec_1113_w4

TEST_CASE("owner 2026-11-13 W4: turns ratio beyond 15 % rejects; the best configuration "
          "pair is credited",
          "[qarlos][views][crossref][magnetic][turns_ratio][dec-w4]") {
    using namespace dec_1113_w4;
    // (a)
    auto ra = kelvin::crossref::cross_reference(
        "magnetic", mag_spec_r(real_row(kRecIT213TH)),
        json::array({mag_spec_r(real_row(kRecIT211TH))}));
    const json* it211 = cand_by_mpn(ra, "IT211TH");
    REQUIRE(it211);
    CHECK(it211->value("status", "") == "no_substitute");
    CHECK(it211->value("reason", "") ==
          "transformer turns ratio more than 15 % from the original's");
    CHECK(has_note(*it211, "turns ratio 1 vs the original's 0.8333 (+20 %)"));
    // (b)
    const auto pl = real_row(kRecPL10533), we = real_row(kRec750370024);
    REQUIRE(we.turns_ratio_configs.size() == 2);
    REQUIRE(we.turns_ratio_configs[0].size() == 2);
    REQUIRE(we.turns_ratio_configs[1].size() == 1);
    auto rb = kelvin::crossref::cross_reference("magnetic", mag_spec_r(pl),
                                                json::array({mag_spec_r(we)}));
    const json* c = cand_by_mpn(rb, "750370024");
    REQUIRE(c);
    CHECK(c->value("status", "") != "no_substitute");
    CHECK(verdict_of(*c, "turns_ratio") == "pass");
    CHECK(has_note(*c, "turns ratio 8 matches the original's 8 on the substitute's wiring "
                       "configuration 2 of 2"));
    // The other direction: the original's second configuration against the substitute's one.
    // 750310742 ([2, 1.818] or [2]) -> 750315126 ([2]).
    auto rc = kelvin::crossref::cross_reference(
        "magnetic", mag_spec_r(real_row(kRec750310742)),
        json::array({mag_spec_r(real_row(kRec750315126))}));
    const json* c2 = cand_by_mpn(rc, "750315126");
    REQUIRE(c2);
    CHECK(c2->value("status", "") != "no_substitute");
    CHECK(verdict_of(*c2, "turns_ratio") == "pass");
    CHECK(has_note(*c2, "on the original's wiring configuration 2 of 2"));
}

// ── Owner decisions 2026-11-13 (dec-y) ───────────────────────────────────────────────────
// Y1: a primary current rating (MOSFET Id, diode If(AV), IGBT Ic) stated on one side only is
// UNVERIFIED, noted and capped at minor_review. REAL records (n2c fixture, verbatim TAS lines):
// TI CSD88584Q5DC (dual halfBridge, 40 V, dies state no Id) against Nexperia PSMN4R2-40VSH
// (dual halfBridge, 40 V, states Id), both directions.
TEST_CASE("owner 2026-11-13 Y1: a current rating stated on one side only caps minor_review",
          "[qarlos][crossref][mosfet][dec-1113y]") {
    const json csd = mosfet_spec(n2c::row("CSD88584Q5DC"));
    const json psmn = mosfet_spec(n2c::row("PSMN4R2-40VSH"));
    REQUIRE(csd["id"].is_null());
    REQUIRE(psmn["id"].is_number());
    // Original states Id, substitute does not.
    const json a = kelvin::crossref::cross_reference("mosfet", psmn, json::array({csd}))
                       ["candidates"][0];
    CHECK(verdict_of(a, "id") == "unverified");
    CHECK(a["grade"] != "drop_in");
    CHECK(has_note(a, "the original states a continuous drain current (Id) of"));
    CHECK(has_note(a, "the substitute's record states none"));
    // Original states none, substitute states Id.
    const json b = kelvin::crossref::cross_reference("mosfet", csd, json::array({psmn}))
                       ["candidates"][0];
    CHECK(verdict_of(b, "id") == "unverified");
    CHECK(b["grade"] != "drop_in");
    CHECK(has_note(b, "the substitute states a continuous drain current (Id) of"));
    CHECK(has_note(b, "the original's record states none"));
    // The real pair also differs on Qg / Coss / package, so its grade is decided elsewhere.
    // The same record with only Id removed isolates the rule, both ways round.
    json no_id = psmn;
    no_id["mpn"] = "PSMN_NO_ID";
    no_id["lifecycle_status"] = "production";
    no_id["id"] = nullptr;
    json same = psmn;
    same["mpn"] = "PSMN_SAME";
    same["lifecycle_status"] = "production";
    const json r1 = kelvin::crossref::cross_reference("mosfet", psmn, json::array({no_id, same}));
    CHECK(find_mpn(r1, "PSMN_SAME")["grade"] == "drop_in");
    CHECK(find_mpn(r1, "PSMN_NO_ID")["grade"] == "minor_review");
    const json r2 = kelvin::crossref::cross_reference("mosfet", no_id, json::array({same}));
    CHECK(r2["candidates"][0]["grade"] == "minor_review");
    CHECK(verdict_of(r2["candidates"][0], "id") == "unverified");
}

// Y2: a primary rating missing on the ORIGINAL only caps every candidate at minor_review.
// REAL records (TAS 6bd04c7, data-6bd04c7/magnetics.ndjson), as web/src/crossref.js builds the
// spec from the v22 shard row: Eaton ACE1V3225-110-R states only its 11 uH; Murata
// LQH32NH120J23L states Isat (table) and a 0.27 A rated current. It came back drop_in.
namespace dec1113y {
const char* kACE1V3225 = R"KSPEC({"mpn":"ACE1V3225-110-R","length_m":0.0034,"width_m":0.0027,"height_m":0.0025,"case_code":"","mount":"SMT","lead_pitch_m":null,"is_production":true,"provenance_retracted":false,"retracted_fields":[],"retraction_reason":"","box_axes_ambiguous":false,"value_si":0.000011,"saturation_current":null,"saturation_points":null,"rated_current":null,"dcr":null,"srf":null,"temp_min_C":null,"temp_max_C":125,"tolerance_minus_pct":null,"tolerance_plus_pct":null,"turns_ratios":null,"turns_ratio_configs":null})KSPEC";
const char* kLQH32NH120 = R"KSPEC({"mpn":"LQH32NH120J23L","lifecycle_status":"production","length_m":0.0032,"width_m":0.0025,"height_m":0.0022,"case_code":"Nonstandard","mount":"smt","lead_pitch_m":null,"is_production":true,"provenance_retracted":false,"retracted_fields":[],"retraction_reason":"","box_axes_ambiguous":false,"value_si":0.000012,"saturation_current":0.7019672099867867,"saturation_points":[{"current":0.635,"percent_drop":10,"temperature":20},{"current":0.7019672099867867,"percent_drop":20,"temperature":20},{"current":0.7297123122349586,"percent_drop":30,"temperature":20}],"rated_current":0.27,"dcr":0.6,"srf":null,"temp_min_C":-40,"temp_max_C":125,"tolerance_minus_pct":19.999999999999996,"tolerance_plus_pct":19.999999999999996,"turns_ratios":null,"turns_ratio_configs":null})KSPEC";
}  // namespace dec1113y

TEST_CASE("owner 2026-11-13 Y2: a primary rating missing on the original only caps minor_review",
          "[qarlos][crossref][magnetic][dec-1113y]") {
    const json o = json::parse(dec1113y::kACE1V3225), c = json::parse(dec1113y::kLQH32NH120);
    const json r = kelvin::crossref::cross_reference("magnetic", o, json::array({c}));
    const json cand = r["candidates"][0];
    CHECK(cand["grade"] == "minor_review");
    CHECK(cand["direction"] == "unknown");
    CHECK(has_note(cand, "the original's record states no saturation current, rated current; "
                         "the substitute's does"));
    // Reverse: the original states both, nothing caps from this rule.
    const json rr = kelvin::crossref::cross_reference("magnetic", c, json::array({c}));
    CHECK(!has_note(rr["candidates"][0], "nothing holds it to the original's requirement"));
    // Across families: a 40 V MOSFET whose ORIGINAL states no Vds.
    const json psmn = mosfet_spec(n2c::row("PSMN4R2-40VSH"));
    json no_vds = psmn;
    no_vds["mpn"] = "PSMN_NO_VDS";
    no_vds["vds"] = nullptr;
    const json m = kelvin::crossref::cross_reference("mosfet", no_vds, json::array({psmn}));
    CHECK(m["candidates"][0]["grade"] == "minor_review");
    CHECK(has_note(m["candidates"][0], "states no drain-source voltage rating (Vds)"));
}

// Y3 / Y4: REAL records (TAS 6bd04c7, data-6bd04c7/diodes.ndjson), as web/src/crossref.js builds
// the spec from the v22 shard row: Nexperia BAS70L (70 V / 70 mA Schottky, DFN1006-2), onsemi
// MBRS3200T3G (200 V / 3 A, no package on record), onsemi NSR0170HT1G and BAS70LT1G (70 V
// small-signal Schottkys in other cases).
namespace dec1113y {
const char* kBAS70L = R"KSPEC({"mpn":"BAS70L","length_m":null,"width_m":null,"height_m":null,"case_code":"DFN1006-2","mount":"","lead_pitch_m":null,"is_production":true,"provenance_retracted":false,"retracted_fields":[],"retraction_reason":"","box_axes_ambiguous":false,"vrrm":70,"if_avg":0.07,"vf":1,"power_dissipation":null,"qrr":null,"trr":null,"technology":"schottky","die_configuration":null,"internal_connection":null,"vz_min_V":null,"vz_max_V":null,"vz_tolerance_pct":null,"clamping_voltage":null,"clamping_current":null,"peak_pulse_power":null,"peak_pulse_current":null,"junction_capacitance":null,"junction_capacitance_vr":null,"clamping_waveform":"","peak_pulse_power_waveform":"","peak_pulse_current_waveform":"","tj_max":null,"qualification":""})KSPEC";
const char* kMBRS3200T3G = R"KSPEC({"mpn":"MBRS3200T3G","lifecycle_status":"production","length_m":null,"width_m":null,"height_m":null,"case_code":"","mount":"","lead_pitch_m":null,"is_production":true,"provenance_retracted":false,"retracted_fields":[],"retraction_reason":"","box_axes_ambiguous":false,"vrrm":200,"if_avg":3,"vf":0.7,"power_dissipation":null,"qrr":null,"trr":null,"technology":"schottky","die_configuration":null,"internal_connection":null,"vz_min_V":null,"vz_max_V":null,"vz_tolerance_pct":null,"clamping_voltage":null,"clamping_current":null,"peak_pulse_power":null,"peak_pulse_current":null,"junction_capacitance":null,"junction_capacitance_vr":null,"clamping_waveform":"","peak_pulse_power_waveform":"","peak_pulse_current_waveform":"","tj_max":150,"qualification":""})KSPEC";
const char* kNSR0170HT1G = R"KSPEC({"mpn":"NSR0170HT1G","lifecycle_status":"production","length_m":null,"width_m":null,"height_m":null,"case_code":"SOD-323","mount":"","lead_pitch_m":null,"is_production":true,"provenance_retracted":false,"retracted_fields":[],"retraction_reason":"","box_axes_ambiguous":false,"vrrm":70,"if_avg":0.07,"vf":0.64,"power_dissipation":null,"qrr":null,"trr":null,"technology":"schottky","die_configuration":null,"internal_connection":null,"vz_min_V":null,"vz_max_V":null,"vz_tolerance_pct":null,"clamping_voltage":null,"clamping_current":null,"peak_pulse_power":null,"peak_pulse_current":null,"junction_capacitance":null,"junction_capacitance_vr":null,"clamping_waveform":"","peak_pulse_power_waveform":"","peak_pulse_current_waveform":"","tj_max":null,"qualification":""})KSPEC";
const char* kBAS70LT1G = R"KSPEC({"mpn":"BAS70LT1G","lifecycle_status":"production","length_m":null,"width_m":null,"height_m":null,"case_code":"SOT-23 (TO-236) 2.90x1.30x1.00, 1.90P","mount":"","lead_pitch_m":null,"is_production":true,"provenance_retracted":false,"retracted_fields":[],"retraction_reason":"","box_axes_ambiguous":false,"vrrm":70,"if_avg":0.07,"vf":0.41,"power_dissipation":null,"qrr":null,"trr":null,"technology":"schottky","die_configuration":null,"internal_connection":null,"vz_min_V":null,"vz_max_V":null,"vz_tolerance_pct":null,"clamping_voltage":null,"clamping_current":null,"peak_pulse_power":null,"peak_pulse_current":null,"junction_capacitance":2e-12,"junction_capacitance_vr":null,"clamping_waveform":"","peak_pulse_power_waveform":"","peak_pulse_current_waveform":"","tj_max":null,"qualification":""})KSPEC";
}  // namespace dec1113y

// Owner 2026-12-04 (ABT #2824) reversed Y3: a known different case now ranks BELOW an unknown
// footprint. Same records; only the ordering assertions are reversed (approved).
TEST_CASE("owner 2026-12-04 #2824: a known different case ranks below an unknown footprint",
          "[qarlos][crossref][diode][dec-1113y]") {
    using namespace dec1113y;
    STATIC_REQUIRE(kelvin::crossref::kEstablishedFootprintMismatchPenalty >
                   kelvin::crossref::kUnknownDimPenalty);
    const json r = kelvin::crossref::cross_reference(
        "diode", json::parse(kBAS70L),
        json::array({json::parse(kMBRS3200T3G), json::parse(kNSR0170HT1G),
                     json::parse(kBAS70LT1G)}));
    std::vector<std::string> order;
    for (const auto& c : r["candidates"]) order.push_back(c["mpn"]);
    REQUIRE(order.size() == 3);
    INFO(r["candidates"].dump());
    CHECK(find_mpn(r, "MBRS3200T3G")["footprint"] == "unknown");
    CHECK(find_mpn(r, "NSR0170HT1G")["footprint"] == "different_case");
    CHECK(find_mpn(r, "BAS70LT1G")["footprint"] == "different_case");
    // MBRS3200T3G also pays two other owner penalties: no physical data at all (2026-11-14) and
    // gross over-rating, 3 A vs 0.07 A (Y4). With them taken out, its
    // unknown footprint costs less than either known different case (owner 2026-12-04: assert
    // the footprint term).
    const double mbrs_footprint_basis = find_mpn(r, "MBRS3200T3G")["penalty"].get<double>() -
                                        kelvin::crossref::kNoPhysicalDataPenalty -
                                        kelvin::crossref::kGrossOverRatingPenalty;
    CHECK(mbrs_footprint_basis < find_mpn(r, "NSR0170HT1G")["penalty"].get<double>());
    CHECK(mbrs_footprint_basis < find_mpn(r, "BAS70LT1G")["penalty"].get<double>());
    // Expectation changed with Alf's yes, 2026-12-27 (ABT #4211); it was MBRS3200T3G. The original's
    // DFN1006-2 now has a size, 1.0 x 0.6 mm, and the SOT-23 is 6.3x its area.
    CHECK(order.back() == "BAS70LT1G");
}

// Y4: gross over-rating (> 3x the original's primary V / A rating) costs a small penalty and a
// note; grade and direction unchanged. Real pair: BAS70L (70 V / 0.07 A) -> MBRS3200T3G
// (200 V = 2.86x, below the factor; 3 A = 43x, above it).
TEST_CASE("owner 2026-11-13 Y4: a grossly over-rated substitute pays a small penalty and a note",
          "[qarlos][crossref][diode][dec-1113y]") {
    using namespace dec1113y;
    const json o = json::parse(kBAS70L);
    json near = json::parse(kMBRS3200T3G);
    near["mpn"] = "MBRS3200T3G (0.2 A)";
    near["lifecycle_status"] = "production";
    near["if_avg"] = 0.2;  // 2.86x: inside the factor
    const json r = kelvin::crossref::cross_reference(
        "diode", o, json::array({json::parse(kMBRS3200T3G), near}));
    const json big = find_mpn(r, "MBRS3200T3G"), ref = find_mpn(r, "MBRS3200T3G (0.2 A)");
    CHECK(has_note(big, "average forward current rating 3 A is 42.9x the original's 0.07 A"));
    CHECK_FALSE(has_note(big, "reverse voltage rating 200 V is"));  // 2.86x is not gross
    CHECK_FALSE(has_note(ref, "far above what the original is rated for"));
    CHECK(big["grade"] == ref["grade"]);
    CHECK(big["direction"] == ref["direction"]);
    const double d = big["penalty"].get<double>() - ref["penalty"].get<double>();
    CHECK(d >= kelvin::crossref::kGrossOverRatingPenalty - 1e-9);
    CHECK(d < kelvin::crossref::kVerdictWarnPenalty);
}

// Y5: diode Vf compared only at a common test current (electrical.forwardVoltageAt). REAL
// records (TAS 6bd04c7, verbatim lines of data-6bd04c7/diodes.ndjson in
// tests/fixtures/qarlos_1113_y_diodes.ndjson), through the real extractor and shard.
namespace dec1113y {
json drow(const std::string& mpn) {
    static const json rows = [] {
        auto sh = kelvin::build_diode_shard(std::string(KELVIN_TEST_DIR) +
                                            "/fixtures/qarlos_1113_y_diodes.ndjson");
        return kelvin::browse::browse_rows(sh, json{{"limit", 100}, {"curves", true}})["rows"];
    }();
    for (const auto& r : rows)
        if (r.value("mpn", "") == mpn) return r;
    throw std::runtime_error("fixture has no diode " + mpn);
}
}  // namespace dec1113y

TEST_CASE("owner 2026-11-13 Y5: diode Vf is compared only at a common test current",
          "[qarlos][crossref][diode][dec-1113y]") {
    using dec1113y::drow;
    // The row carries the test current; unstated is null, never 0.
    CHECK(drow("SS34")["vf_test_current"] == 3.0);
    CHECK(drow("RB050LAM-40TR")["vf_test_current"] == 1.5);
    CHECK(drow("BAS316")["vf_test_current"].is_null());
    // Vishay SS34 (0.5 V at 3 A) -> ROHM RB050LAM-40TR (0.5 V at 1.5 A): not comparable.
    const json ss34 = diode_spec(drow("SS34"));
    const json r = kelvin::crossref::cross_reference(
        "diode", ss34,
        json::array({diode_spec(drow("RB050LAM-40TR")), diode_spec(drow("B340A"))}));
    const json rb = find_mpn(r, "RB050LAM-40TR");
    CHECK(verdict_of(rb, "vf") == "unverified");
    CHECK(verdict_of(rb, "vf_basis") == "unverified");
    CHECK(has_note(rb, "forward voltage quoted at different forward currents (original 0.5 V "
                       "at 3 A, substitute 0.5 V at 1.5 A)"));
    // Diodes Inc. B340A states its 0.5 V at the same 3 A: compared as stated.
    const json b = find_mpn(r, "B340A");
    CHECK(verdict_of(b, "vf") == "pass");
    CHECK(verdict_of(b, "vf_basis") == "");
    // onsemi NSVBAV70TT3G states no test current: compared as stated (1.25 V vs 1.0 V).
    CHECK(drow("NSVBAV70TT3G")["vf_test_current"].is_null());
    const json n = kelvin::crossref::cross_reference(
        "diode", diode_spec(drow("NSVBAV70TT3G")), json::array({diode_spec(drow("BAS316"))}))
        ["candidates"][0];
    CHECK(verdict_of(n, "vf_basis") == "");
    CHECK(verdict_of(n, "vf") != "unverified");
}

// ── Owner 2026-11-13 Z1: a retracted-only PRIMARY rating is not stated ─────────────────────
// VS-6CWH02FN-M3's reverseVoltage rests only on a retracted category-page citation (S1
// above). The rating is now removed from its row, so the diode pool's hard floor
// (web/src/crossref.js hardMin vrrm_rated >= 0.9 x the original's) leaves it out exactly like
// a record stating no Vr. Real records (dec_1113_s, frozen bench diodes.ndjson) through the
// real index builder and browse.
TEST_CASE("owner 2026-11-13 Z1: a retracted-only Vr leaves the candidate out of the pool",
          "[qarlos][index][browse][dec-z1]") {
    using namespace dec_1113_s;
    namespace fs = std::filesystem;
    const kelvin_test::TempDir dir;
    const std::string path = dir.file("dec_z1_diodes.ndjson");
    {
        std::ofstream o(path);
        o << kPU1DFSH << "\n" << kVS_6CWH02FN_M3 << "\n";
    }
    const auto shard = kelvin::build_diode_shard(path);
    fs::remove(path);
    const json all = kelvin::browse::browse_rows(shard, json{{"limit", 10}, {"curves", true}});
    REQUIRE(all.at("total") == 2);
    double pu_vrrm = 0;
    for (const json& r : all.at("rows")) {
        if (r.at("mpn") == "VS-6CWH02FN-M3") {
            CHECK(r.at("vrrm_rated").is_null());          // not exposed
            CHECK(r.at("if_avg_rated") == 3.0);           // live source: kept
            CHECK(r.at("vf_typ") == 0.9);                 // secondary axis: S1 rule, kept
        } else {
            pu_vrrm = r.at("vrrm_rated").get<double>();
        }
    }
    REQUIRE(pu_vrrm == 200.0);
    // PU1DFSH's pool, cut as web/src/crossref.js runCrossRef cuts it.
    const json pool = kelvin::browse::browse_rows(
        shard, json{{"filters", {{"vrrm_rated", {{"min", pu_vrrm * 0.9}}}}}, {"limit", 10}, {"curves", true}});
    REQUIRE(pool.at("total") == 1);
    CHECK(pool.at("rows")[0].at("mpn") == "PU1DFSH");
}

TEST_CASE("owner 2026-11-13 Z1: MOSFET Vds and capacitor ratings on retracted sources only",
          "[qarlos][views][dec-z1]") {
    kelvin::MosfetRow m;
    m.vds_rated = 60;
    m.retracted_fields = {"electrical.onResistance"};
    CHECK(kelvin::unstate_retracted_ratings(m) == 0);
    CHECK(m.vds_rated == 60);
    m.retracted_fields = {"electrical.drainSourceVoltage"};
    CHECK(kelvin::unstate_retracted_ratings(m) == 1);
    CHECK(std::isnan(m.vds_rated));
    kelvin::CapacitorRow c;
    c.v_rated = 50;
    c.v_rated_ac = 30;
    c.retracted_fields = {"electrical.voltageRatedAcMax"};
    CHECK(kelvin::unstate_retracted_ratings(c) == 1);
    CHECK(c.v_rated == 50);
    CHECK(std::isnan(c.v_rated_ac));
    kelvin::DiodeRow t;  // a TVS's rating is its standoff; its breakdown window stays
    t.technology = "tvs";
    t.vrrm_rated = 5;
    t.vz_min = 6;
    t.vz_max = 7;
    t.retracted_fields = {"electrical.breakdownVoltage"};
    CHECK(kelvin::unstate_retracted_ratings(t) == 0);
    t.retracted_fields = {"electrical.standoffVoltage"};
    CHECK(kelvin::unstate_retracted_ratings(t) == 1);
    CHECK(std::isnan(t.vrrm_rated));
    CHECK(t.vz_min == 6);
}

// ── Owner 2026-11-13 Z3: a ripple TEMPERATURE basis mismatch demotes and caps minor_review ──
// Consistent with the ripple FREQUENCY basis rule: UNVERIFIED, demoted (never 'recommended')
// and the grade at most minor_review. The r26 X2 pair (600MXH270MEFCSN35X50 ->
// B43541A8277M060) is already minor_review on its unknown footprint, so the cap is shown on a
// real pair that is otherwise a drop-in: Nichicon GWC1E471MCO1GS (470 uF 25 V +/-20 %, 3.7 A at
// 100 kHz / 135 degC) -> TDK B40910A5477M000 (same, 5.1 A at 100 kHz / 125 degC). Verbatim lines of
// tools/qarlos/bench/data-6bd04c7/capacitors.ndjson, distributorsInfo dropped.
namespace dec_1113_z3 {
// capacitors.ndjson line 581139: GWC1E471MCO1GS
const char* kGWC1E471MCO1GS = R"KREC({"capacitor":{"manufacturerInfo":{"name":"Nichicon","reference":"GWC1E471MCO1GS","datasheetUrl":"https://www.nichicon.co.jp/series_items/catalog_pdf/ja/pdf/xja042/gwc.pdf","status":"production","datasheetInfo":{"part":{"partNumber":"GWC1E471MCO1GS","series":"GWC","technology":"aluminum-hybrid-polymer","case":"10x12.5"},"electrical":{"capacitance":{"nominal":0.00047,"minimum":0.000376,"maximum":0.000564},"ratedVoltage":25.0,"voltageRatedDcMax":25.0,"polarized":true,"dissipationFactor":0.14,"dissipationFactorFrequency":120,"leakageCurrent":0.0001175,"esr":0.014,"esrFrequency":100000,"rippleCurrent":3.7,"rippleCurrentTemperature":135.0,"rippleCurrentFrequency":100000.0},"application":"AEC-Q200","thermal":{"temperature":{"minimum":-55.0,"maximum":135.0}},"mechanical":{"dimensions":{"diameter":{"nominal":0.01},"length":{"nominal":0.0125}},"shape":{"assembly":"SMT","shapeType":"SMD Chip"}},"lifetime":{"lifetimeEndurance":4000.0},"provenance":[{"source":"manufacturerParametric","sourceName":"Nichicon aluminum electrolytic capacitor product search","sourceUrl":"https://www.nichicon.co.jp/products/electronics/aec/","retrievedDate":"2026-11-08","fields":["part.partNumber","part.series","part.technology","part.case","electrical.capacitance","electrical.ratedVoltage","electrical.voltageRatedDcMax","electrical.polarized","electrical.dissipationFactor","electrical.leakageCurrent","electrical.esr","electrical.rippleCurrent","electrical.rippleCurrentTemperature","electrical.rippleCurrentFrequency","application","thermal.temperature","mechanical.dimensions.diameter","mechanical.dimensions.length","mechanical.shape","lifetime.lifetimeEndurance","manufacturerInfo.status","manufacturerInfo.datasheetUrl"],"verification":"valuesReadFromSource","verificationDate":"2026-11-08","verificationMethod":"Capacitance and tolerance, rated voltage, case diameter and height, category temperature range, endurance hours, tan delta, leakage current (the search table prints whole microamperes), rated ripple current with its stated temperature and frequency, ESR at 20 C and 100 kHz where printed, and lifecycle status read from this exact part number's row of the Nichicon aluminum electrolytic capacitor search table; capacitance and rated voltage compared with the codes in the part number"},{"source":"manufacturerDatasheet","sourceName":"Nichicon GWC series catalogue","sourceUrl":"https://www.nichicon.co.jp/series_items/catalog_pdf/ja/pdf/xja042/gwc.pdf","retrievedDate":"2026-11-08","fields":["electrical.dissipationFactorFrequency","electrical.leakageCurrent","electrical.esrFrequency"],"verification":"seriesConfirmed","verificationDate":"2026-11-08","verificationMethod":"Test conditions (tan delta at 120 Hz and 20 C, ESR specified at 20 C and 100 kHz) read from the series specification table; leakage current read from this part's row of the series ratings table, which prints it to a finer digit than the search table"}]}}}})KREC";
// capacitors.ndjson line 625380: B40910A5477M000
const char* kB40910A5477M000 = R"KREC({"capacitor":{"manufacturerInfo":{"name":"TDK","reference":"B40910A5477M000","status":"production","datasheetUrl":"https://product.tdk.com/en/search/capacitor/aluminum-electrolytic/hybrid-polymer/info?part_no=B40910A5477M000","datasheetInfo":{"part":{"partNumber":"B40910A5477M000","technology":"aluminum-hybrid-polymer","series":"B40910"},"electrical":{"capacitance":{"nominal":0.00047,"minimum":0.000376,"maximum":0.000564},"ratedVoltage":25.0,"voltageRatedDcMax":25.0,"rippleCurrent":5.1,"rippleCurrentFrequency":100000.0,"rippleCurrentTemperature":125.0},"mechanical":{"dimensions":{"diameter":{"nominal":0.01},"length":{"nominal":0.0125}},"shape":{"assembly":"SMT","shapeType":"SMD"}},"provenance":[{"source":"manufacturerParametric","sourceName":"TDK product center","sourceUrl":"https://product.tdk.com/en/search/capacitor/aluminum-electrolytic/hybrid-polymer/info?part_no=B40910A5477M000","retrievedDate":"2026-11-07","fields":["part.partNumber","electrical.capacitance","part.technology","part.series","electrical.ratedVoltage","electrical.rippleCurrent","electrical.rippleCurrentFrequency","electrical.rippleCurrentTemperature","mechanical.dimensions","manufacturerInfo.status"],"verification":"partNamed","verificationDate":"2026-11-07","verificationMethod":"Part number, capacitance, tolerance, voltage ratings, dimensions and lifecycle status read from the TDK Product Center part listing row for this exact code"}]}}}})KREC";
}  // namespace dec_1113_z3

TEST_CASE("owner 2026-11-13 Z3: ripple temperature basis mismatch demotes and caps",
          "[qarlos][crossref][capacitor][dec-z3]") {
    using namespace r26_x;
    using namespace dec_1113_z3;
    const json orig = cap_spec_t(cap_row(json::parse(kGWC1E471MCO1GS)));
    const json cand = cap_spec_t(cap_row(json::parse(kB40910A5477M000)));
    REQUIRE(orig["ripple_current_temperature"] == 135.0);
    REQUIRE(cand["ripple_current_temperature"] == 125.0);
    auto r = kelvin::crossref::cross_reference("capacitor", orig, json::array({cand}));
    REQUIRE(r["candidates"].size() == 1);
    const json c = r["candidates"][0];
    INFO(c.dump());
    CHECK(verdict_of(c, "ripple_current") == "unverified");
    CHECK(has_note(c, "ripple current quoted at different temperatures"));
    CHECK(c["status"] == "partial");
    CHECK(c["grade"] == "minor_review");
    // Premise: at a common temperature the same pair is a drop-in, so the cap above is the
    // temperature basis's.
    json same = cand;
    same["ripple_current_temperature"] = 135.0;
    const json c2 =
        kelvin::crossref::cross_reference("capacitor", orig, json::array({same}))["candidates"][0];
    INFO(c2.dump());
    CHECK(c2["status"] == "recommended");
    CHECK(c2["grade"] == "drop_in");
    // The X2 pair still reads the basis as unverified, with its note.
    const json x2 = kelvin::crossref::cross_reference(
        "capacitor", cap_spec_t(cap_row(json::parse(k600MXH270MEFCSN35X50))),
        json::array({cap_spec_t(cap_row(json::parse(kB43541A8277M060)))}))["candidates"][0];
    CHECK(verdict_of(x2, "ripple_current") == "unverified");
    CHECK(x2["status"] == "partial");
}

// ── Owner 2026-11-13 Z4: a capacitor's stated tolerance bounds the value PASS window ───────
// VJ0603D750FEBAR (Vishay, 75 pF, stated 74.25-75.75 pF = +/-1 %) took CBR06C680FAGAC (KEMET,
// 68 pF, -9.3 %) as a value PASS inside the 0.90-1.50 window. Now PASS only inside the
// original's stated band; outside it (inside the old window) WARN with a note, ranked after
// the in-tolerance candidates (value_differs tier). An in-band candidate (CBR06C750FAGAC,
// 75 pF) stays PASS. Verbatim lines of tools/qarlos/bench/data-6bd04c7/capacitors.ndjson,
// distributorsInfo dropped.
namespace dec_1113_z4 {
// capacitors.ndjson line 546259: VJ0603D750FEBAR
const char* kVJ0603D750FEBAR = R"KREC({"capacitor":{"manufacturerInfo":{"name":"Vishay","reference":"VJ0603D750FEBAR","datasheetUrl":"https://www.vishay.com/docs/45258/vjhifreqseries.pdf","datasheetInfo":{"part":{"partNumber":"VJ0603D750FEBAR","technology":"ceramic-class-1","dielectricCode":"C0G","case":"0603"},"electrical":{"capacitance":{"nominal":7.5e-11,"minimum":7.425e-11,"maximum":7.575e-11},"ratedVoltage":100.0,"polarized":false,"dissipationFactor":0.0005,"dissipationFactorFrequency":1000000},"thermal":{"temperature":{"minimum":-55,"maximum":125},"temperatureCoefficient":{"nominal":0,"minimum":-30,"maximum":30}},"mechanical":{"shape":{"assembly":"SMT","shapeType":"SMD Chip"}},"provenance":[{"source":"manufacturerDatasheet","sourceName":"Vishay VJ HIFREQ Series datasheet","sourceUrl":"https://www.vishay.com/docs/45258/vjhifreqseries.pdf","retrievedDate":"2026-11-08","fields":["part.technology","part.dielectricCode","part.case","electrical.capacitance","electrical.ratedVoltage","electrical.polarized","electrical.dissipationFactor","thermal.temperature","thermal.temperatureCoefficient","mechanical.shape"],"verification":"seriesConfirmed","verificationDate":"2026-11-08","verificationMethod":"Capacitance, tolerance, voltage, dielectric and case size decoded from the ordering code and compared with the selection-chart row for that capacitance code, case and voltage code; tolerance letter, termination, marking and packaging letters checked against the ordering information and the packaging table; operating temperature range, temperature coefficient (0 +/- 30 ppm/degC) and dissipation factor (0.05 % max at 1.0 VRMS, 1 MHz for values up to 1000 pF, 1 kHz above) from the electrical specifications of the C0G (D) dielectric."},{"source":"manufacturerDatabase","sourceName":"Vishay product part list","sourceUrl":"https://www.vishay.com/en/product/45258/tab/designtools-ppg/","retrievedDate":"2026-11-06","fields":["part.partNumber"],"verification":"partNamed","verificationDate":"2026-11-06","verificationMethod":"Order code listed by Vishay under this series document."}]}}}})KREC";
// capacitors.ndjson line 7996: CBR06C680FAGAC
const char* kCBR06C680FAGAC = R"KREC({"capacitor":{"manufacturerInfo":{"name":"KEMET","reference":"CBR06C680FAGAC","status":"production","datasheetUrl":"https://www.mouser.com/datasheet/3/72/1/CBR06C680FAGAC.pdf","datasheetInfo":{"part":{"partNumber":"CBR06C680FAGAC","technology":"ceramic-class-1","case":"0603","series":""},"electrical":{"capacitance":{"nominal":6.8e-11},"ratedVoltage":250.0,"dissipationFactorFrequency":1000.0,"voltageRatedDcMax":250.0},"thermal":{"temperature":{"minimum":-55,"maximum":125}},"mechanical":{"shape":{"assembly":"SMT","shapeType":"SMD Chip"},"dimensions":{},"landPattern":{"pattern":"singleRow","originDatum":"padCentroid","pads":[{"id":"1","x":-0.000775,"y":0.0,"shape":"rectangle","width":0.0009,"height":0.00095},{"id":"2","x":0.000775,"y":0.0,"shape":"rectangle","width":0.0009,"height":0.00095}]}},"provenance":[{"source":"distributor","sourceName":"datasheet via Mouser listing","sourceUrl":"https://www.mouser.com/datasheet/3/72/1/CBR06C680FAGAC.pdf","verification":"partNamed","verificationDate":"2026-10-10"},{"source":"derived","sourceName":"IPC-7351B","retrievedDate":"2026-08-02","fields":["mechanical.landPattern"],"derivation":"IPC-7351B nominal land pattern for the case code"}]}}}})KREC";
// capacitors.ndjson line 7993: CBR06C750FAGAC
const char* kCBR06C750FAGAC = R"KREC({"capacitor":{"manufacturerInfo":{"name":"KEMET","reference":"CBR06C750FAGAC","status":"production","datasheetUrl":"https://www.mouser.com/datasheet/3/508/1/KEM_C1030_CBR_SMD.pdf","datasheetInfo":{"part":{"partNumber":"CBR06C750FAGAC","technology":"ceramic-class-1","case":"0603","series":""},"electrical":{"capacitance":{"nominal":7.5e-11},"ratedVoltage":250.0,"dissipationFactorFrequency":1000.0,"voltageRatedDcMax":250.0},"thermal":{"temperature":{"minimum":-55,"maximum":125}},"mechanical":{"shape":{"assembly":"SMT","shapeType":"SMD Chip"},"dimensions":{},"landPattern":{"pattern":"singleRow","originDatum":"padCentroid","pads":[{"id":"1","x":-0.000775,"y":0.0,"shape":"rectangle","width":0.0009,"height":0.00095},{"id":"2","x":0.000775,"y":0.0,"shape":"rectangle","width":0.0009,"height":0.00095}]}},"provenance":[{"source":"distributor","sourceName":"datasheet via Mouser listing","sourceUrl":"https://www.mouser.com/datasheet/3/508/1/KEM_C1030_CBR_SMD.pdf","verification":"sourceUnreachable","verificationDate":"2026-09-05"},{"source":"derived","sourceName":"IPC-7351B","retrievedDate":"2026-08-02","fields":["mechanical.landPattern"],"derivation":"IPC-7351B nominal land pattern for the case code"}]}}}})KREC";
}  // namespace dec_1113_z4

TEST_CASE("owner 2026-11-13 Z4: capacitance outside the original's stated tolerance warns",
          "[qarlos][crossref][capacitor][dec-z4]") {
    using namespace dec_1113_z4;
    const json orig = cap_spec(cap_row(json::parse(kVJ0603D750FEBAR)));
    const json off = cap_spec(cap_row(json::parse(kCBR06C680FAGAC)));
    const json in = cap_spec(cap_row(json::parse(kCBR06C750FAGAC)));
    REQUIRE(orig["capacitance_min"].get<double>() == Approx(74.25e-12));
    REQUIRE(orig["capacitance_max"].get<double>() == Approx(75.75e-12));
    // off first in the input: the order of the result is the ranker's.
    auto r = kelvin::crossref::cross_reference("capacitor", orig, json::array({off, in}));
    REQUIRE(r["candidates"].size() == 2);
    const json& first = r["candidates"][0];
    const json& second = r["candidates"][1];
    INFO(r.dump());
    CHECK(first["mpn"] == "CBR06C750FAGAC");
    CHECK(verdict_of(first, "value") == "pass");
    CHECK_FALSE(first.value("value_differs", false));
    CHECK(second["mpn"] == "CBR06C680FAGAC");
    CHECK(verdict_of(second, "value") == "warn");
    CHECK(second.value("value_differs", false));
    CHECK(has_note(second, "outside the original's stated +/-1 % tolerance"));
    // No tolerance stated on the original: the old 0.90-1.50 window, 68 pF passes.
    json bare = orig;
    bare["capacitance_min"] = nullptr;
    bare["capacitance_max"] = nullptr;
    const json c3 =
        kelvin::crossref::cross_reference("capacitor", bare, json::array({off}))["candidates"][0];
    CHECK(verdict_of(c3, "value") == "pass");
    CHECK_FALSE(c3.value("value_differs", false));
}

// ── Owner 2026-11-13 Z2: a wholly retracted ORIGINAL — candidates' PASSes read UNVERIFIED ──
// The Vishay RGF1K's only provenance entry is retracted (r26 X3 above). Its candidates kept
// PASS verdicts and 'upgrade' (only the status was capped); now every PASS reads UNVERIFIED
// and the direction 'unknown', as for a per-field retraction. Specs: web/src/crossref.js's
// diode spec of v22 shard rows built from tools/qarlos/bench/data-6bd04c7/diodes.ndjson
// (kelvin-index -> browse -> famFor().spec).
namespace dec_1113_z2 {
const char* kSpecRGF1K_Vishay = R"KSPEC({"mpn":"RGF1K","lifecycle_status":"production","length_m":null,"width_m":null,"height_m":null,"case_code":"GF1 (DO-214BA)","mount":"","lead_pitch_m":null,"is_production":true,"provenance_retracted":true,"retracted_fields":[],"retraction_reason":"category browse page cited no exact order code; no part-specific document found","box_axes_ambiguous":false,"vrrm":800,"if_avg":1,"vf":1.3,"power_dissipation":null,"qrr":null,"trr":1.5e-07,"technology":"rectifier","die_configuration":null,"internal_connection":null,"vz_min_V":null,"vz_max_V":null,"vz_tolerance_pct":null,"clamping_voltage":null,"clamping_current":null,"peak_pulse_power":null,"peak_pulse_current":null,"junction_capacitance":null,"junction_capacitance_vr":null,"clamping_waveform":"","peak_pulse_power_waveform":"","peak_pulse_current_waveform":"","tj_max":175,"qualification":""})KSPEC";
const char* kSpec1N4006RLG = R"KSPEC({"mpn":"1N4006RLG","lifecycle_status":"production","length_m":null,"width_m":null,"height_m":null,"case_code":"Axial Lead-2","mount":"","lead_pitch_m":0.01016,"is_production":true,"provenance_retracted":false,"retracted_fields":[],"retraction_reason":"","box_axes_ambiguous":false,"vrrm":800,"if_avg":1,"vf":1.1,"power_dissipation":null,"qrr":null,"trr":null,"technology":"rectifier","die_configuration":null,"internal_connection":null,"vz_min_V":null,"vz_max_V":null,"vz_tolerance_pct":null,"clamping_voltage":null,"clamping_current":null,"peak_pulse_power":null,"peak_pulse_current":null,"junction_capacitance":null,"junction_capacitance_vr":null,"clamping_waveform":"","peak_pulse_power_waveform":"","peak_pulse_current_waveform":"","tj_max":null,"qualification":""})KSPEC";
}  // namespace dec_1113_z2

TEST_CASE("owner 2026-11-13 Z2: a wholly retracted original verifies no candidate PASS",
          "[qarlos][crossref][diode][dec-z2]") {
    using namespace dec_1113_z2;
    const json orig = json::parse(kSpecRGF1K_Vishay), cand = json::parse(kSpec1N4006RLG);
    REQUIRE(orig["provenance_retracted"] == true);
    kelvin::crossref::Options opt;
    opt.original_verified = false;  // web/src/crossref.js: origVerified is false when retracted
    auto r = kelvin::crossref::cross_reference("diode", orig, json::array({cand}), opt);
    REQUIRE(r["candidates"].size() == 1);
    const json c = r["candidates"][0];
    INFO(c.dump());
    REQUIRE(c["status"] != "no_substitute");
    CHECK(c["direction"] == "unknown");
    for (const auto& p : c["params"]) CHECK(p["verdict"] != "pass");
    CHECK(verdict_of(c, "vrrm") == "unverified");
    CHECK(c["footprint"] != "fits");
    CHECK(has_note(c, "every source cited by the original's record is retracted"));
    // Premise: the same original with a live source reads the candidate as an upgrade.
    json live = orig;
    live["provenance_retracted"] = false;
    live["retraction_reason"] = "";
    const json c2 = kelvin::crossref::cross_reference("diode", live, json::array({cand}))["candidates"][0];
    INFO(c2.dump());
    CHECK(c2["direction"] == "upgrade");
    CHECK(verdict_of(c2, "vrrm") == "pass");
}

// ── Owner 2026-11-13 Z5: Isat compared on the two L(I) curves ─────────────────────────────
// XFL3012-682MEC (Coilcraft, Isat 0.61 A bare) took VLS3010CX-6R8M-1 (TDK, 0.71 A bare) as a
// saturation PASS. Both records state an inductancePoints curve, and the substitute reaches
// each drop at a lower current: 10 % 0.377 vs 0.538 A, 20 % 0.581 vs 0.741 A, 30 % 0.707 vs
// 0.906 A. Compared on the curves (the original states no structured criterion -> 10/20/30 %,
// graded on the worst) it is no longer a PASS. Specs from v22 shard rows of
// tools/qarlos/bench/data-6bd04c7/magnetics.ndjson through web/src/crossref.js.
namespace dec_1113_z5 {
const char* kSpecXFL3012_682MEC = R"KSPEC({"mpn":"XFL3012-682MEC","length_m":0.0032,"width_m":0.0032,"height_m":0.0013,"case_code":"3012","mount":"smt","lead_pitch_m":null,"is_production":true,"provenance_retracted":false,"retracted_fields":[],"retraction_reason":"","box_axes_ambiguous":false,"value_si":6.799999999999999e-06,"saturation_current":0.61,"saturation_points":[{"current":0.61,"percent_drop":null,"temperature":null}],"rated_current":1.3,"dcr":0.2,"srf":null,"temp_min_C":null,"temp_max_C":null,"tolerance_minus_pct":19.999999999999996,"tolerance_plus_pct":19.999999999999996,"bias_curve":{"current":[0,0.1,0.2,0.3,0.4,0.5,0.6,0.7,0.8,0.9,1,1.1,1.2,1.3,1.4,1.5,1.6],"ratio":[1,0.9971066227783676,0.9887932622597345,0.9731867773742717,0.9490755387197144,0.9158955767434527,0.8737499046095937,0.8233891846686001,0.7661314179871664,0.7037221378126195,0.6381535485884058,0.5714707769811466,0.5055946153809582,0.44218378888563314,0.3825489738949754,0.3276194133920477,0.2779541126583831]},"saturation_from_curve":false,"turns_ratios":null,"turns_ratio_configs":null})KSPEC";
const char* kSpecVLS3010CX_6R8M_1 = R"KSPEC({"mpn":"VLS3010CX-6R8M-1","lifecycle_status":"production","length_m":0.003,"width_m":0.003,"height_m":null,"case_code":"3.0x3.0","mount":"","lead_pitch_m":null,"is_production":true,"provenance_retracted":false,"retracted_fields":[],"retraction_reason":"","box_axes_ambiguous":false,"value_si":6.8e-06,"saturation_current":0.71,"saturation_points":[{"current":0.71,"percent_drop":null,"temperature":null}],"rated_current":1.69,"dcr":0.179,"srf":null,"temp_min_C":-40,"temp_max_C":105,"tolerance_minus_pct":19.999999999999996,"tolerance_plus_pct":19.999999999999996,"bias_curve":{"current":[0,0.1,0.2,0.3,0.4,0.5,0.6,0.7,0.8,0.9],"ratio":[1,0.9905511811023622,0.963779527559055,0.9291338582677166,0.8913385826771654,0.8472440944881889,0.7889763779527559,0.7070866141732284,0.6,0.48031496062992124]},"saturation_from_curve":false,"turns_ratios":null,"turns_ratio_configs":null})KSPEC";
}  // namespace dec_1113_z5

TEST_CASE("owner 2026-11-13 Z5: Isat read at the same drop on both curves",
          "[qarlos][crossref][magnetic][dec-z5]") {
    using namespace dec_1113_z5;
    const json orig = json::parse(kSpecXFL3012_682MEC), cand = json::parse(kSpecVLS3010CX_6R8M_1);
    REQUIRE(orig["bias_curve"].is_object());
    REQUIRE(cand["bias_curve"].is_object());
    const auto cc = kelvin::crossref::isat::compare_curves(orig, cand, 0.9);
    REQUIRE(cc.applies);
    CHECK_FALSE(cc.stated_criterion);
    REQUIRE(cc.rows.size() == 3);
    CHECK(*cc.rows[0].sub_at == Approx(0.377).margin(0.002));
    CHECK(*cc.rows[0].orig_at == Approx(0.538).margin(0.002));
    CHECK(*cc.rows[1].sub_at == Approx(0.581).margin(0.002));
    CHECK(*cc.rows[1].orig_at == Approx(0.741).margin(0.002));
    CHECK(*cc.rows[2].sub_at == Approx(0.707).margin(0.002));
    CHECK(*cc.rows[2].orig_at == Approx(0.906).margin(0.002));
    auto r = kelvin::crossref::cross_reference("magnetic", orig, json::array({cand}));
    REQUIRE(r["candidates"].size() == 1);
    const json c = r["candidates"][0];
    INFO(c.dump());
    CHECK(verdict_of(c, "saturation_current") != "pass");
    CHECK(verdict_of(c, "saturation_current") == "fail");
    // No extrapolation: a drop beyond the substitute's measured range is UNVERIFIED.
    json shallow = cand;
    shallow["bias_curve"]["current"] = json::array({0.0, 0.3, 0.5});
    shallow["bias_curve"]["ratio"] = json::array({1.0, 0.95, 0.85});
    const auto c3 = kelvin::crossref::isat::compare_curves(orig, shallow, 0.9);
    REQUIRE(c3.rows[0].sub_at.has_value());  // 10 % reached at 0.4 A
    CHECK(*c3.rows[0].sub_at == Approx(0.4));
    CHECK_FALSE(c3.rows[1].sub_at.has_value());
    CHECK(std::string(c3.rows[1].verdict) == "unverified");
    // One side without a curve: the bare values are compared as before (pass).
    json bare = cand;
    bare["bias_curve"] = nullptr;
    const json c4 = kelvin::crossref::cross_reference("magnetic", orig, json::array({bare}))["candidates"][0];
    CHECK(verdict_of(c4, "saturation_current") == "pass");
}


// ── Owner 2026-11-13 AA1: diode arrays — dieConfiguration 'array', numberOfElements, dies[] ──
// SAS bcc7a93 added part.dieConfiguration 'array', electrical.numberOfElements (per-diode
// values) and datasheetInfo.dies[] (INSTEAD of electrical when the diodes differ). No TAS
// record states them yet (ABT #2390 asks TAS to fill them), so the tests take REAL records of
// the frozen bench data (tools/qarlos/bench/data-6bd04c7/diodes.ndjson, distributorsInfo
// dropped) and ADD the new fields here, in the test; each addition is named where it is made.
namespace aa1 {
// diodes.ndjson: STPS30L60CT (dual, commonCathode, 15 A per leg).
const char* kSTPS30L60CT = R"J({"semiconductor":{"diode":{"manufacturerInfo":{"name":"STMicroelectronics","reference":"STPS30L60CT","status":"production","datasheetUrl":"https://www.st.com/resource/en/datasheet/stps30l60c.pdf","datasheetInfo":{"part":{"partNumber":"STPS30L60CT","technology":"Si","subType":"schottky","case":"TO-220AB","dieConfiguration":"dual","internalConnection":"commonCathode"},"electrical":{"reverseVoltage":60,"forwardCurrent":15.0,"surgeCurrent":400,"forwardVoltage":0.42,"forwardVoltageAt":15,"reverseLeakageCurrent":0.0003,"junctionCapacitance":1.5e-09,"junctionCapacitanceVr":5,"powerDissipation":75},"thermal":{"thermalResistanceJunctionCase":2.0,"thermalResistanceJunctionAmbient":50,"junctionTemperatureMax":175,"junctionTemperatureMin":-65},"mechanical":{"assemblyType":"tht","case":"TO-220AB","length":{"nominal":0.0157},"width":{"nominal":0.0102},"height":{"nominal":0.0045}},"provenance":[{"source":"manufacturerDatasheet","sourceName":"STMicroelectronics datasheet","sourceUrl":"https://www.st.com/resource/en/datasheet/stps30l60c.pdf","retrievedDate":"2026-10-10","fields":["part.dieConfiguration","part.internalConnection","electrical.forwardCurrent"],"verification":"valuesReadFromSource","verificationDate":"2026-10-10"}]}}}}})J";
// diodes.ndjson: TPD4E02B04 and TPD4E6B06 (TI 4-channel ESD arrays; the records state no
// die configuration — the count and 'array' are added below).
const char* kTPD4E02B04 = R"J({"semiconductor":{"diode":{"manufacturerInfo":{"name":"Texas Instruments","reference":"TPD4E02B04","status":"production","datasheetUrl":"https://www.ti.com/product/TPD4E02B04","datasheetInfo":{"part":{"partNumber":"TPD4E02B04","technology":"Si","subType":"esd","case":"USON"},"electrical":{"junctionCapacitance":2.5e-13,"reverseLeakageCurrent":1e-08,"esdVoltageContact":12000.0,"peakPulseCurrent":2.0,"standoffVoltage":3.6},"thermal":{"junctionTemperatureMin":-40.0,"junctionTemperatureMax":125.0},"mechanical":{"assemblyType":"smt","case":"USON","length":{"nominal":0.0025},"width":{"nominal":0.001}},"provenance":[{"source":"manufacturerParametric","verification":"partNamed","verificationDate":"2026-10-09","sourceName":"Texas Instruments parametric search","sourceUrl":"https://www.ti.com/product/TPD4E02B04"}]}}}}})J";
const char* kTPD4E6B06 = R"J({"semiconductor":{"diode":{"manufacturerInfo":{"name":"Texas Instruments","reference":"TPD4E6B06","status":"production","datasheetUrl":"https://www.ti.com/product/TPD4E6B06","datasheetInfo":{"part":{"partNumber":"TPD4E6B06","technology":"Si","subType":"esd","case":"X2SON"},"electrical":{"junctionCapacitance":4.8e-12,"reverseLeakageCurrent":1e-07,"peakPulseCurrent":3.0,"standoffVoltage":5.5,"peakPulseCurrentWaveform":"8/20"},"thermal":{"junctionTemperatureMin":-40.0,"junctionTemperatureMax":125.0},"mechanical":{"assemblyType":"smt","case":"X2SON","length":{"nominal":0.0008},"width":{"nominal":0.0008}},"provenance":[{"source":"manufacturerParametric","verification":"partNamed","verificationDate":"2026-10-09","sourceName":"Texas Instruments parametric search","sourceUrl":"https://www.ti.com/product/TPD4E6B06"}]}}}}})J";

json& dinfo(json& rec) { return rec["semiconductor"]["diode"]["manufacturerInfo"]["datasheetInfo"]; }
json renamed(json rec, const std::string& mpn) {
    rec["semiconductor"]["diode"]["manufacturerInfo"]["reference"] = mpn;
    dinfo(rec)["part"]["partNumber"] = mpn;
    return rec;
}
// The real record described per die instead of by one block (dies[] added in the test).
json as_dies(const char* raw, const std::string& mpn, bool differ) {
    json rec = renamed(json::parse(raw), mpn);
    json& di = dinfo(rec);
    const json e = di["electrical"];
    const std::string st = di["part"]["subType"];
    di.erase("electrical");
    json d2 = e;
    if (differ) d2["forwardVoltage"] = 0.55;  // a second diode with a different V_F
    di["dies"] = json::array({{{"name", "D1"}, {"subType", st}, {"electrical", e}},
                              {{"name", "D2"}, {"subType", st}, {"electrical", d2}}});
    return rec;
}
const json& rows() {
    static const json r = [] {
        namespace fs = std::filesystem;
        json stps = json::parse(kSTPS30L60CT);
        dinfo(stps)["electrical"]["numberOfElements"] = 2;  // added: SAS 'a dual ... is then 2'
        json tpd = json::parse(kTPD4E02B04);
        dinfo(tpd)["part"]["dieConfiguration"] = "array";   // added: a 4-channel ESD array
        dinfo(tpd)["electrical"]["numberOfElements"] = 4;   // added: TPD4E = 4 channels
        const kelvin_test::TempDir dir;
        const std::string path = dir.file("aa1_diodes.ndjson");
        {
            std::ofstream o(path);
            o << stps.dump() << "\n"
              << tpd.dump() << "\n"
              << kTPD4E6B06 << "\n"
              << as_dies(kSTPS30L60CT, "STPS30L60CT-DIES", false).dump() << "\n"
              << as_dies(kSTPS30L60CT, "STPS30L60CT-DIFFER", true).dump() << "\n";
        }
        const auto sh = kelvin::build_diode_shard(path);
        fs::remove(path);
        return kelvin::browse::browse_rows(sh, json{{"limit", 100}, {"curves", true}})["rows"];
    }();
    return r;
}
json row(const std::string& mpn) {
    for (const auto& r : rows())
        if (r.value("mpn", "") == mpn) return r;
    return json(nullptr);
}
}  // namespace aa1

TEST_CASE("owner 2026-11-13 AA1: diode count and identical dies are read; differing dies unread",
          "[qarlos][views][index][browse][aa1]") {
    const json stps = aa1::row("STPS30L60CT");
    REQUIRE(stps.is_object());
    CHECK(stps["number_of_elements"] == 2.0);
    CHECK(stps["die_configuration"] == "dual");
    const json tpd = aa1::row("TPD4E02B04");
    REQUIRE(tpd.is_object());
    CHECK(tpd["die_configuration"] == "array");
    CHECK(tpd["number_of_elements"] == 4.0);
    // A record that states no count reads as before: null, not 1 and not a pin count.
    const json plain = aa1::row("TPD4E6B06");
    REQUIRE(plain.is_object());
    CHECK(plain["number_of_elements"].is_null());
    // Identical dies: that die's values are the part's, per diode, and the count is the dies'.
    const json dies = aa1::row("STPS30L60CT-DIES");
    REQUIRE(dies.is_object());
    CHECK(dies["number_of_elements"] == 2.0);
    CHECK(dies["technology"] == "schottky");
    CHECK(dies["vrrm_rated"] == 60.0);
    CHECK(dies["if_avg_rated"] == 15.0);
    CHECK(dies["vf_typ"] == 0.42);
    CHECK(dies["junction_capacitance"] == 1.5e-09);
    // Differing dies: no single V_F for the part — left unread, not given D1's numbers.
    CHECK(aa1::row("STPS30L60CT-DIFFER").is_null());
}

TEST_CASE("owner 2026-11-13 AA1: diode count is graded as an identity",
          "[qarlos][crossref][aa1]") {
    // TPD4E6B06 (it states its surge waveform, so nothing else caps a copy of it), with
    // 'array' / 4 channels added at spec level; the same record with the count varied
    // isolates the rule.
    json orig = diode_spec(aa1::row("TPD4E6B06"));
    orig["die_configuration"] = "array";
    orig["number_of_elements"] = 4.0;
    auto as = [&](const char* mpn, json n, json dc = "array") {
        json s = orig;
        s["mpn"] = mpn;
        s["number_of_elements"] = n;
        s["die_configuration"] = dc;
        return s;
    };
    auto r = kelvin::crossref::cross_reference(
        "diode", orig,
        json::array({as("SAME4", 4.0), as("SIX", 6.0), as("UNCOUNTED", nullptr)}));
    const json same = find_mpn(r, "SAME4");
    CHECK(verdict_of(same, "number_of_elements") == "pass");
    // owner 2026-11-14 (both-unknown primary cap): was drop_in; neither record states the
    // ESD array's power dissipation, a primary rating for an ESD part.
    CHECK(same["grade"] == "minor_review");
    CHECK(has_note(same, "neither record states the power dissipation rating"));
    const json six = find_mpn(r, "SIX");
    CHECK(six["status"] == "no_substitute");
    CHECK(verdict_of(six, "number_of_elements") == "fail");
    CHECK(has_note(six, "the original holds 4, the substitute 6"));
    const json unc = find_mpn(r, "UNCOUNTED");
    CHECK(verdict_of(unc, "number_of_elements") == "unverified");
    CHECK(unc["grade"] == "minor_review");
    CHECK(has_note(unc, "states 4 diodes in the package and the substitute's states no count"));

    // A stated 'dual' without a count is 2 (SAS): it matches a dual stating 2 and is told
    // apart from a 3-count; nothing is graded when neither side states a count.
    const json dual = diode_spec(aa1::row("STPS30L60CT-DIES"));  // dual, 2 dies
    json dual_uncounted = dual;
    dual_uncounted["mpn"] = "DUAL_NO_COUNT";
    dual_uncounted["number_of_elements"] = nullptr;
    auto r2 = kelvin::crossref::cross_reference("diode", dual_uncounted, json::array({dual}));
    CHECK(verdict_of(find_mpn(r2, "STPS30L60CT-DIES"), "number_of_elements") == "pass");
    json dual_uncounted2 = dual_uncounted;
    dual_uncounted2["mpn"] = "DUAL_NO_COUNT_2";
    dual_uncounted2["lifecycle_status"] = "production";
    auto r3 = kelvin::crossref::cross_reference("diode", dual_uncounted,
                                                json::array({dual_uncounted2}));
    CHECK(verdict_of(find_mpn(r3, "DUAL_NO_COUNT_2"), "number_of_elements") == "");
}

// ── Owner 2026-11-13 AA2: resistor networks — numberOfElements, internalConnection, elements[] ─
// RAS 3ba21f6 / 66a3d72 added electrical.numberOfElements (per-element values),
// part.internalConnection and datasheetInfo.elements[]. No TAS record states them yet (ABT
// #2390), so the tests take REAL records of tools/qarlos/bench/data-6bd04c7/resistors.ndjson
// (distributorsInfo dropped) and ADD the fields here, in the test.
namespace aa2 {
// resistors.ndjson: Panasonic EXB14V100JX, whose record's own matchcodeDescription reads
// "Number of Elements: 2; Type of Circuit: Isolated Circuit" (Kelvin never parses it; the
// structured fields carrying that are added below).
const char* kEXB14V100JX = R"J({"resistor":{"manufacturerInfo":{"name":"Panasonic","reference":"EXB14V100JX","status":"production","datasheetUrl":"https://industrial.panasonic.com/cdbs/www-data/pdf/AOC0000/AOC0000C14.pdf","family":"Chip Resistor Array","datasheetInfo":{"part":{"partNumber":"EXB14V100JX","technology":"thickFilm","series":"Chip Resistor Array","matchcodeDescription":"Number of Elements: 2; Type of Circuit: Isolated Circuit"},"electrical":{"resistance":{"nominal":10.0},"tolerance":0.05,"powerRating":0.031,"temperatureCoefficient":200.0},"mechanical":{"length":{"nominal":0.0008},"width":{"nominal":0.0006}}}}}})J";
// resistors.ndjson: Stackpole RAVF104DFT10R0, case "0402x4" (four 0402 elements).
const char* kRAVF104DFT10R0 = R"J({"resistor":{"manufacturerInfo":{"name":"SEI Stackpole","reference":"RAVF104DFT10R0","datasheetUrl":"https://www.seielect.com/catalog/SEI-RAVF.pdf","datasheetInfo":{"part":{"partNumber":"RAVF104DFT10R0","series":"RAVF","description":"RES ARRAY, 10 ohm, 1%, 0402x4, CONVEX | Convex Termination Thick Film Chip Resistor Array","technology":"thickFilm","case":"0402x4"},"electrical":{"resistance":{"nominal":10.0},"powerRating":0.063,"tolerance":0.01,"temperatureCoefficient":200.0,"maxVoltage":25.0},"thermal":{"operatingTemperature":{"minimum":-55.0,"maximum":155.0}},"mechanical":{"assemblyType":"smt"}}}}})J";

json& rinfo(json& rec) { return rec["resistor"]["manufacturerInfo"]["datasheetInfo"]; }
json renamed(json rec, const std::string& mpn) {
    rec["resistor"]["manufacturerInfo"]["reference"] = mpn;
    rinfo(rec)["part"]["partNumber"] = mpn;
    return rec;
}
json as_elements(const std::string& mpn, bool differ) {
    json rec = renamed(json::parse(kEXB14V100JX), mpn);
    json& di = rinfo(rec);
    const json e = di["electrical"];
    di.erase("electrical");
    json e2 = e;
    if (differ) e2["resistance"] = {{"nominal", 22.0}};  // a divider-like second element
    di["elements"] = json::array({{{"name", "R1"}, {"electrical", e}},
                                  {{"name", "R2"}, {"electrical", e2}}});
    di["part"]["internalConnection"] = "isolated";
    return rec;
}
json exb_counted() {
    json rec = json::parse(kEXB14V100JX);
    rinfo(rec)["electrical"]["numberOfElements"] = 2;          // added (record's own text: 2)
    rinfo(rec)["part"]["internalConnection"] = "isolated";     // added ("Isolated Circuit")
    return rec;
}
const json& rows() {
    static const json r = [] {
        namespace fs = std::filesystem;
        const kelvin_test::TempDir dir;
        const std::string path = dir.file("aa2_resistors.ndjson");
        {
            std::ofstream o(path);
            o << exb_counted().dump() << "\n"
              << kRAVF104DFT10R0 << "\n"
              << as_elements("EXB14V100JX-ELEMENTS", false).dump() << "\n"
              << as_elements("EXB14V100JX-DIFFER", true).dump() << "\n";
        }
        const auto sh = kelvin::build_resistor_shard(path);
        fs::remove(path);
        return kelvin::browse::browse_rows(sh, json{{"limit", 100}, {"curves", true}})["rows"];
    }();
    return r;
}
json row(const std::string& mpn) {
    for (const auto& r : rows())
        if (r.value("mpn", "") == mpn) return r;
    return json(nullptr);
}
}  // namespace aa2

TEST_CASE("owner 2026-11-13 AA2: resistor element count, connection and identical elements are read",
          "[qarlos][views][index][browse][aa2]") {
    const json exb = aa2::row("EXB14V100JX");
    REQUIRE(exb.is_object());
    CHECK(exb["number_of_elements"] == 2.0);
    CHECK(exb["internal_connection"] == "isolated");
    // A record that states neither reads as before (the case string is not copied in).
    const json ravf = aa2::row("RAVF104DFT10R0");
    REQUIRE(ravf.is_object());
    CHECK(ravf["number_of_elements"].is_null());
    CHECK(ravf["internal_connection"] == "");
    // Identical elements: the element's values are the part's, the count is the elements'.
    const json el = aa2::row("EXB14V100JX-ELEMENTS");
    REQUIRE(el.is_object());
    CHECK(el["number_of_elements"] == 2.0);
    CHECK(el["resistance"] == 10.0);
    CHECK(el["tolerance"] == 0.05);
    CHECK(el["power_rating"] == 0.031);
    // Differing elements: no single resistance — left unread.
    CHECK(aa2::row("EXB14V100JX-DIFFER").is_null());
}

TEST_CASE("owner 2026-11-13 AA2: resistor element count and internal connection are identities",
          "[qarlos][crossref][aa2]") {
    kelvin::crossref::Options opt = res_opt();
    json orig = res_record_spec(aa2::exb_counted().dump().c_str());
    auto as = [&](const char* mpn, json n, json ic) {
        json s = orig;
        s["mpn"] = mpn;
        s["number_of_elements"] = n;
        s["internal_connection"] = ic;
        return s;
    };
    auto r = kelvin::crossref::cross_reference(
        "resistor", orig,
        json::array({as("SAME", 2.0, "isolated"), as("FOUR", 4.0, "isolated"),
                     as("UNCOUNTED", nullptr, "isolated"), as("BUSSED", 2.0, "bussed"),
                     as("NO_CONN", 2.0, nullptr)}),
        opt);
    const json same = res_find(r, "SAME");
    REQUIRE(same.is_object());
    CHECK(verdict_of(same, "number_of_elements") == "pass");
    CHECK(verdict_of(same, "internal_connection") == "pass");
    CHECK(same["grade"] == "drop_in");
    const json four = res_find(r, "FOUR");
    REQUIRE(four.is_object());
    CHECK(four["status"] == "no_substitute");
    CHECK(verdict_of(four, "number_of_elements") == "fail");
    // One side uncounted (still a declared array by its family): UNVERIFIED, capped at
    // minor_review (owner 2026-11-14; a self-contradicting count keeps major_review, below).
    const json unc = res_find(r, "UNCOUNTED");
    REQUIRE(unc.is_object());
    CHECK(verdict_of(unc, "number_of_elements") == "unverified");
    CHECK(unc["grade"] == "minor_review");
    const json bus = res_find(r, "BUSSED");
    REQUIRE(bus.is_object());
    CHECK(bus["status"] == "no_substitute");
    CHECK(verdict_of(bus, "internal_connection") == "fail");
    const json nc = res_find(r, "NO_CONN");
    REQUIRE(nc.is_object());
    CHECK(verdict_of(nc, "internal_connection") == "unverified");
    CHECK(nc["grade"] == "minor_review");

    // Case-derived count (RAVF "0402x4" = 4) against a stated 2: different -> rejected.
    json ravf = res_record_spec(aa2::kRAVF104DFT10R0);
    json two = ravf;
    two["mpn"] = "RAVF_STATED_2_OTHER_CASE";
    two["case_code"] = "";
    two["family"] = "Chip Resistor Array";
    two["number_of_elements"] = 2.0;
    auto r2 = kelvin::crossref::cross_reference("resistor", ravf, json::array({two}), opt);
    const json t = res_find(r2, "RAVF_STATED_2_OTHER_CASE");
    REQUIRE(t.is_object());
    CHECK(verdict_of(t, "number_of_elements") == "fail");
    CHECK(t["status"] == "no_substitute");
    // A record stating a count its own case contradicts: reported as a data defect, not chosen.
    json defect = ravf;
    defect["mpn"] = "RAVF_DEFECT";
    defect["lifecycle_status"] = "obsolete";
    defect["number_of_elements"] = 2.0;  // the case says 4
    auto r3 = kelvin::crossref::cross_reference("resistor", ravf, json::array({defect}), opt);
    const json d = res_find(r3, "RAVF_DEFECT");
    REQUIRE(d.is_object());
    CHECK(verdict_of(d, "number_of_elements") == "unverified");
    CHECK(has_note(d, "data defect: the substitute's record states 2 elements but its case "
                      "'0402x4' names 4"));
    CHECK(d["grade"] == "major_review");
    // A stated count wins over the case: RAVF + a stated 4 against a non-case array stating 4.
    json four_stated = two;
    four_stated["mpn"] = "STATED_4";
    four_stated["lifecycle_status"] = "obsolete";
    four_stated["number_of_elements"] = 4.0;
    auto r4 = kelvin::crossref::cross_reference("resistor", ravf, json::array({four_stated}), opt);
    CHECK(verdict_of(res_find(r4, "STATED_4"), "number_of_elements") == "pass");
    // A stated count declares a network: against a discrete original it is the
    // array<->discrete configuration FAIL (the existing network cap).
    json discrete = ravf;
    discrete["mpn"] = "DISCRETE";
    discrete["case_code"] = "0402";
    discrete["family"] = "";
    json counted = discrete;
    counted["mpn"] = "COUNTED_NO_FAMILY";
    counted["lifecycle_status"] = "obsolete";
    counted["number_of_elements"] = 4.0;
    auto r5 = kelvin::crossref::cross_reference("resistor", discrete, json::array({counted}), opt);
    const json cn = res_find(r5, "COUNTED_NO_FAMILY");
    REQUIRE(cn.is_object());
    CHECK(verdict_of(cn, "configuration") == "fail");
}

// ── Owner 2026-11-13 (C): a retracted-only PRIMARY VALUE is not stated ───────────────────────
// The per-field retracted-only rule (Z1, voltage ratings) extends to each family's primary value:
// capacitance, resistance, varistor voltage, inductance / chip-bead impedance, timing frequency
// (and a programmable blank's span) and connector positions. Real records, verbatim lines of
// tools/qarlos/bench/data-6bd04c7/capacitors.ndjson: Samsung CL10C020BB8NNNC (line 5202) states
// 2 pF / 50 V, but its only source for them is a Digi-Key datasheet entry RETRACTED ("cited
// document is for a different part"; the live entries cover only part.dielectricCode /
// part.technology and the derived land pattern). CL10C1R5CB8NNNC (line 5206, 1.5 pF, same
// series) rests on live sources. Of the frozen bench (data-6bd04c7), it is the only record whose
// primary value rests on retracted sources only: capacitors 1 of 112 records with a retracted
// entry, connectors 0 of 1532, magnetics 0 of 2338, resistors and timing 0 (no retracted entry).
namespace dec_1113_c {
// capacitors.ndjson line 5202: CL10C020BB8NNNC
const char* kCL10C020BB8NNNC = R"KREC({"capacitor":{"manufacturerInfo":{"name":"Samsung Electro-Mechanics","reference":"CL10C020BB8NNNC","status":"production","datasheetInfo":{"part":{"partNumber":"CL10C020BB8NNNC","technology":"ceramic-class-1","case":"0603 (1608 Metric)","series":"","dielectricCode":"C0G"},"electrical":{"capacitance":{"nominal":2e-12,"minimum":1.9e-12,"maximum":2.1e-12},"ratedVoltage":50.0,"dissipationFactorFrequency":1000.0,"voltageRatedDcMax":50.0},"thermal":{"temperature":{"minimum":-55.0,"maximum":125.0}},"mechanical":{"dimensions":{"length":{"nominal":0.0016},"width":{"nominal":0.0008}},"shape":{"assembly":"SMT","shapeType":"SMD Chip"},"landPattern":{"pattern":"singleRow","originDatum":"padCentroid","pads":[{"id":"1","x":-0.000775,"y":0.0,"shape":"rectangle","width":0.0009,"height":0.00095},{"id":"2","x":0.000775,"y":0.0,"shape":"rectangle","width":0.0009,"height":0.00095}]}},"provenance":[{"source":"distributor","sourceName":"datasheet via Digi-Key listing","sourceUrl":"https://mm.digikey.com/Volume0/opasdata/d220001/medias/docus/658/CL10C020CB8NNNC_Spec.pdf","verification":"disproven","verificationDate":"2026-09-05","retracted":true,"retractionReason":"cited document is for a different part"},{"source":"manufacturerDatasheet","sourceName":"Samsung Electro-Mechanics MLCC catalogue, December 2025","sourceUrl":"https://product.samsungsem.com/resources/file/product-catalog/MLCC_2512.pdf","retrievedDate":"2026-08-01","fields":["part.dielectricCode","part.technology"]},{"source":"derived","sourceName":"IPC-7351B","retrievedDate":"2026-08-02","fields":["mechanical.landPattern"],"derivation":"IPC-7351B nominal land pattern for the case code"}]}},"distributorsInfo":[{"name":"Digi-Key","reference":"1276-1815-2-ND","link":"https://www.digikey.com/en/products/detail/samsung-electro-mechanics/CL10C020BB8NNNC/3887473","cost":{"value":0.0,"currency":"USD"},"quantity":0,"updatedAt":"2026-04-12"}]}})KREC";
// capacitors.ndjson line 5206: CL10C1R5CB8NNNC
const char* kCL10C1R5CB8NNNC = R"KREC({"capacitor":{"manufacturerInfo":{"name":"Samsung Electro-Mechanics","reference":"CL10C1R5CB8NNNC","status":"production","datasheetUrl":"https://weblib.samsungsem.com/mlcc/mlcc-ec-data-sheet.do?partNumber=CL05Y105KP6VPN","datasheetInfo":{"part":{"partNumber":"CL10C1R5CB8NNNC","technology":"ceramic-class-1","case":"0603 (1608 Metric)","series":"","dielectricCode":"C0G"},"electrical":{"capacitance":{"nominal":1.5e-12,"minimum":1.425e-12,"maximum":1.575e-12},"ratedVoltage":50.0,"dissipationFactorFrequency":1000.0,"voltageRatedDcMax":50.0},"thermal":{"temperature":{"minimum":-55.0,"maximum":125.0}},"mechanical":{"dimensions":{"length":{"nominal":0.0016},"width":{"nominal":0.0008}},"shape":{"assembly":"SMT","shapeType":"SMD Chip"},"landPattern":{"pattern":"singleRow","originDatum":"padCentroid","pads":[{"id":"1","x":-0.000775,"y":0.0,"shape":"rectangle","width":0.0009,"height":0.00095},{"id":"2","x":0.000775,"y":0.0,"shape":"rectangle","width":0.0009,"height":0.00095}]}},"provenance":[{"source":"manufacturerDatasheet","sourceName":"Samsung Electro-Mechanics datasheet","sourceUrl":"https://weblib.samsungsem.com/mlcc/mlcc-ec-data-sheet.do?partNumber=CL05Y105KP6VPN"},{"source":"manufacturerDatasheet","sourceName":"Samsung Electro-Mechanics MLCC catalogue, December 2025","sourceUrl":"https://product.samsungsem.com/resources/file/product-catalog/MLCC_2512.pdf","retrievedDate":"2026-08-01","fields":["part.dielectricCode","part.technology"]},{"source":"derived","sourceName":"IPC-7351B","retrievedDate":"2026-08-02","fields":["mechanical.landPattern"],"derivation":"IPC-7351B nominal land pattern for the case code"}]}},"distributorsInfo":[{"name":"Digi-Key","reference":"1276-1819-2-ND","link":"https://www.digikey.com/en/products/detail/samsung-electro-mechanics/CL10C1R5CB8NNNC/3887477","cost":{"value":0.0,"currency":"USD"},"quantity":0,"updatedAt":"2026-04-12"}]}})KREC";
}  // namespace dec_1113_c

TEST_CASE("owner 2026-11-13 C: a retracted-only capacitance is not stated: no original, out of "
          "the pool",
          "[qarlos][index][browse][dec-c]") {
    using namespace dec_1113_c;
    namespace fs = std::filesystem;
    const kelvin_test::TempDir dir;
    const std::string path = dir.file("dec_c_caps.ndjson");
    {
        std::ofstream o(path);
        o << kCL10C1R5CB8NNNC << "\n" << kCL10C020BB8NNNC << "\n";
    }
    const auto shard = kelvin::build_capacitor_shard(path);
    fs::remove(path);
    const json all = kelvin::browse::browse_rows(shard, json{{"limit", 10}, {"curves", true}});
    REQUIRE(all.at("total") == 2);  // the record is still indexed and browsable
    double live_c = 0;
    for (const json& r : all.at("rows")) {
        if (r.at("mpn") == "CL10C020BB8NNNC") {
            // Not stated: web/src/crossref.js spec() reads value_si = nz(capacitance) = null,
            // so runCrossRef refuses it as an original ("has no C value in the catalogue").
            CHECK(r.at("capacitance").is_null());
        } else {
            live_c = r.at("capacitance").get<double>();
        }
    }
    REQUIRE(live_c == 1.5e-12);
    // CL10C1R5CB8NNNC's pool on the primary value alone, cut as runCrossRef cuts it
    // (filters[primary.row] = {min: C x acceptLo 0.80, max: C x acceptHi 4.00}): the stated 2 pF
    // would be inside it; not stated, it is left out like a record stating no capacitance.
    const json pool = kelvin::browse::browse_rows(
        shard, json{{"filters", {{"capacitance", {{"min", live_c * 0.80}, {"max", live_c * 4.00}}}}},
                    {"limit", 10}, {"curves", true}});
    REQUIRE(pool.at("total") == 1);
    CHECK(pool.at("rows")[0].at("mpn") == "CL10C1R5CB8NNNC");
}

TEST_CASE("owner 2026-11-13 C: each family's primary value on retracted sources only",
          "[qarlos][views][dec-c]") {
    kelvin::CapacitorRow c;
    c.capacitance = 2e-12;
    c.capacitance_min = 1.9e-12;
    c.capacitance_max = 2.1e-12;
    c.retracted_fields = {"electrical.esr"};
    CHECK(kelvin::unstate_retracted_ratings(c) == 0);
    CHECK(c.capacitance == 2e-12);
    c.retracted_fields = {"electrical.capacitance"};
    CHECK(kelvin::unstate_retracted_ratings(c) == 1);
    CHECK(std::isnan(c.capacitance));
    CHECK(std::isnan(c.capacitance_min));  // the band is read from the same field
    CHECK(std::isnan(c.capacitance_max));

    kelvin::ResistorRow r;
    r.resistance = 1000;
    r.retracted_fields = {"electrical.powerRating"};
    CHECK(kelvin::unstate_retracted_ratings(r) == 0);
    r.retracted_fields = {"electrical.resistance"};
    CHECK(kelvin::unstate_retracted_ratings(r) == 1);
    CHECK(std::isnan(r.resistance));

    kelvin::VaristorRow v;
    v.varistor_voltage = 470;
    v.retracted_fields = {"electrical.varistorVoltage"};
    CHECK(kelvin::unstate_retracted_ratings(v) == 1);
    CHECK(std::isnan(v.varistor_voltage));

    kelvin::MagneticRow m;
    m.inductance = 1e-6;
    m.inductance_tol_minus_pct = 20;
    m.inductance_tol_plus_pct = 20;
    m.impedance_100mhz = 600;
    m.retracted_fields = {"electrical.dcResistance"};
    CHECK(kelvin::unstate_retracted_ratings(m) == 0);
    m.retracted_fields = {"electrical.inductance"};
    CHECK(kelvin::unstate_retracted_ratings(m) == 1);
    CHECK(std::isnan(m.inductance));
    CHECK(std::isnan(m.inductance_tol_minus_pct));
    CHECK(m.impedance_100mhz == 600);
    m.retracted_fields = {"electrical.impedancePoints"};
    CHECK(kelvin::unstate_retracted_ratings(m) == 1);
    CHECK(std::isnan(m.impedance_100mhz));

    kelvin::TimingRow t;
    t.frequency = 25e6;
    t.frequency_min = 1e6;
    t.frequency_max = 100e6;
    t.retracted_fields = {"electrical.frequencyTolerance"};
    CHECK(kelvin::unstate_retracted_ratings(t) == 0);
    t.retracted_fields = {"electrical.frequency"};
    CHECK(kelvin::unstate_retracted_ratings(t) == 1);
    CHECK(std::isnan(t.frequency));
    CHECK(t.frequency_min == 1e6);
    t.retracted_fields = {"electrical.frequencyRange"};
    CHECK(kelvin::unstate_retracted_ratings(t) == 1);
    CHECK(std::isnan(t.frequency_min));
    CHECK(std::isnan(t.frequency_max));

    kelvin::ConnectorRow k;
    k.positions = 20;
    k.retracted_fields = {"mechanical.pitch"};
    CHECK(kelvin::unstate_retracted_ratings(k) == 0);
    k.retracted_fields = {"mechanical.positions"};
    CHECK(kelvin::unstate_retracted_ratings(k) == 1);
    CHECK(std::isnan(k.positions));
}

// The selectors' own value filters: a NaN primary value compares false against both bounds, so
// without its own reason it would pass the capacitance window and the resistance deviation.
TEST_CASE("owner 2026-11-13 C: a not-stated primary value fails the selector filters",
          "[qarlos][select][dec-c]") {
    kelvin::Shard<kelvin::CapacitorRow> cs;
    kelvin::CapacitorRow c;
    c.mpn = "C-RETRACTED";
    c.is_production = true;
    c.v_rated = 50;
    c.capacitance = kelvin::kNaN();  // unstated, as unstate_retracted_ratings leaves it
    cs.rows.push_back(c);
    kelvin::CapacitorConstraints cc;
    cc.capacitance_min = 1e-12;
    cc.capacitance_max = 3e-12;
    cc.v_rated_min = 10;
    CHECK_THROWS_AS(kelvin::select_capacitor(cs, cc, kelvin::CapacitorTiebreaker::LowestEsr),
                    kelvin::NoCandidates);
    kelvin::Shard<kelvin::ResistorRow> rs;
    kelvin::ResistorRow r;
    r.mpn = "R-RETRACTED";
    r.tolerance = 0.01;
    r.resistance = kelvin::kNaN();
    rs.rows.push_back(r);
    kelvin::ResistorConstraints rc;
    rc.target_ohms = 1000;
    CHECK_THROWS_AS(kelvin::select_resistor(rs, rc), kelvin::NoCandidates);
}

// ── Qarlos r29-r31, group BB ─────────────────────────────────────────────────────────────
// REAL TAS records: every line of tests/fixtures/qarlos_r29_*.ndjson is a verbatim line of
// tools/qarlos/bench/data-524a699 (TAS 524a699), run through the real extractor and browse row.
namespace r29_bb {
json mos_row(const std::string& mpn) {
    static const json rows = [] {
        auto sh = kelvin::build_mosfet_shard(std::string(KELVIN_TEST_DIR) +
                                             "/fixtures/qarlos_r29_mosfets.ndjson");
        return kelvin::browse::browse_rows(sh, json{{"limit", 100}, {"curves", true}})["rows"];
    }();
    for (const auto& r : rows)
        if (r.value("mpn", "") == mpn) return r;
    throw std::runtime_error("fixture has no mosfet record " + mpn);
}
json mos_spec(const std::string& mpn) {
    const json r = mos_row(mpn);
    json s = mosfet_spec(r);
    s["coss_vds"] = nz_(r["coss_vds"]);
    return s;
}
}  // namespace r29_bb

// BB2 (r29 seed 33666421): ROHM's SCT3060AL 'TO-247N' (record body 21 x 16 x 5 mm) against
// Infineon's IMW65R060M2H 'TO247' / PG-TO247-3 was graded different_case and ranked below a TOLL
// part. TO-247N is ROHM's name for the 3-lead TO-247.
TEST_CASE("qarlos r29 BB2: ROHM TO-247N is the 3-lead TO-247", "[qarlos][crossref][r29-bb]") {
    using kelvin::crossref::case_identity;
    CHECK(case_identity("mosfet", "TO-247N") == case_identity("mosfet", "TO247"));
    CHECK(case_identity("mosfet", "TO-247N") == case_identity("mosfet", "PG-TO247-3"));
    CHECK(case_identity("mosfet", "TO-247N") != case_identity("mosfet", "TO-247-4L"));
    kelvin::crossref::Options opt;
    opt.max_results = 5;
    const json r = kelvin::crossref::cross_reference(
        "mosfet", r29_bb::mos_spec("SCT3060AL"),
        json::array({r29_bb::mos_spec("IMW65R060M2H")}), opt);
    REQUIRE(r["candidates"].size() == 1);
    const json& c = r["candidates"][0];
    CHECK(c["footprint"] == "fits");
    CHECK(verdict_of(c, "footprint") == "pass");
}

// BB4 (r31): ASEM1-14.31818MHZ-LC-T "3225 4-SMD" against IQD's 831025493 "CFPS-39" (a vendor
// package code naming no body; the record states 3.2 x 2.5 mm) was graded different_case with
// the note "3.2 x 2.5 mm against 3.2 x 2.5 mm — different land pattern". A record stating the
// body the other side's case names is the same body: not an established land change (pads
// still unverified). The 7 x 5 mm CFPS-73 (831018538) stays a different case.
TEST_CASE("qarlos r31 BB4: a timing record stating the body the other case names is that body",
          "[qarlos][crossref][timing][r29-bb]") {
    using dec_1113_s::timing_spec;
    auto rec = [](const std::string& mpn) -> json {
        std::ifstream in(std::string(KELVIN_TEST_DIR) + "/fixtures/qarlos_r29_timing.ndjson");
        for (std::string l; std::getline(in, l);)
            if (l.find("\"reference\": \"" + mpn + "\"") != std::string::npos ||
                l.find("\"reference\":\"" + mpn + "\"") != std::string::npos)
                return timing_spec(l.c_str());
        throw std::runtime_error("fixture has no record " + mpn);
    };
    using kelvin::crossref::timing_body_agrees;
    CHECK(timing_body_agrees("3225", 0.0032, 0.0025));
    CHECK_FALSE(timing_body_agrees("3225", 0.007, 0.005));
    CHECK_FALSE(timing_body_agrees("3225", 0.0032, std::nullopt));
    const auto r = kelvin::crossref::cross_reference(
        "timeBase", rec("ASEM1-14.31818MHZ-LC-T"),
        json::array({rec("831025493"), rec("831018538")}));
    json same, big;
    for (const auto& c : r["candidates"]) {
        if (c["mpn"] == "831025493") same = c;
        if (c["mpn"] == "831018538") big = c;
    }
    REQUIRE(!same.is_null());
    REQUIRE(!big.is_null());
    CHECK(same.value("footprint", "") != "different_case");
    CHECK_FALSE(has_note(same, "different land pattern"));
    CHECK(has_note(same, "names the 3225 body and the substitute's record states that body"));
    CHECK(big.value("footprint", "") == "different_case");
}

// BB5 (bench 20680025): CWR06FH335KCB's case-gate note gave "5.08 x 1.27 mm", a size its record
// (case "C", series CWR06) states nowhere. It is CWR06's case C from the series' case table
// (Vishay doc 40009, owner 2026-11-13) — correct, but the note now says where it comes from.
// Specs: web/src/crossref.js specs of the data-524a699 rows.
namespace r29_bb {
const char* kCWR06FH335KCB = R"KSPEC({"mpn":"CWR06FH335KCB","length_m":null,"width_m":null,"height_m":null,"case_code":"C","mount":"SMT","lead_pitch_m":null,"is_production":false,"provenance_retracted":false,"retracted_fields":[],"retraction_reason":"","box_axes_ambiguous":false,"value_si":0.0000033,"voltage":10,"esr":5.5,"ripple_current":null,"technology":"tantalum-mno2","dielectric_code":"","family":"CWR06","voltage_ac":null,"esr_frequency":100000,"temp_min_C":-55,"temp_max_C":125,"ripple_current_frequency":null,"ripple_current_temperature":null,"safety_class":null,"capacitance_min":0.00000297,"capacitance_max":0.00000363,"lead_form":null,"qualified_spec":null,"qualified_grade":null,"qualified_failure_rate":null})KSPEC";
const char* kCWR11HH335KB = R"KSPEC({"mpn":"CWR11HH335KB","lifecycle_status":"production","length_m":0.0035,"width_m":0.0028,"height_m":0.0019,"case_code":"1411","mount":"SMT","lead_pitch_m":null,"is_production":true,"provenance_retracted":false,"retracted_fields":[],"retraction_reason":"","box_axes_ambiguous":false,"value_si":0.0000032999999999999997,"voltage":15,"esr":5,"ripple_current":0.13,"technology":"tantalum-mno2","dielectric_code":"","family":"T492 CWR11","voltage_ac":null,"esr_frequency":100000,"temp_min_C":-55,"temp_max_C":125,"ripple_current_frequency":100000,"ripple_current_temperature":25,"safety_class":null,"capacitance_min":0.00000297,"capacitance_max":0.00000363,"lead_form":null,"qualified_spec":null,"qualified_grade":null,"qualified_failure_rate":null})KSPEC";
}  // namespace r29_bb
TEST_CASE("qarlos bench BB5: a table land in the case-gate note names its table",
          "[qarlos][crossref][r29-bb]") {
    const json r = kelvin::crossref::cross_reference(
        "capacitor", json::parse(r29_bb::kCWR06FH335KCB),
        json::array({json::parse(r29_bb::kCWR11HH335KB)}));
    REQUIRE(r["candidates"].size() == 1);
    const json& c = r["candidates"][0];
    CHECK(c["footprint"] == "different_case");
    CHECK(has_note(c, "different package/case (C -> 1411) — 5.08 x 1.27 mm against 3.5 x 2.8 mm"));
    CHECK(has_note(c, "the original's from the CWR06 series' case C in its case table"));
    // The substitute's 3.5 x 2.8 mm is its record's own drawing: no source is claimed for it.
    CHECK_FALSE(has_note(c, "the substitute's from"));
}

// Owner decision 2026-11-14 (both-unknown primary cap): a primary axis stated by NEITHER record
// caps the grade at minor_review with a note, but only where the axis is a real datasheet
// rating for the original's technology (both_unknown_cap_applies). Real records: the Vishay
// inductor IHSM5832ER151L against TDK B82477G2154M000 (neither states an Isat) is capped and
// says so; two Würth MLCCs (neither states a ripple current, which no MLCC datasheet rates)
// stay drop_in.
namespace both_unknown_cap {
json cap_fixture(const std::string& mpn) {
    std::ifstream in(std::string(KELVIN_TEST_DIR) + "/fixtures/capacitors.ndjson");
    std::string line;
    while (std::getline(in, line))
        if (line.find("\"reference\": \"" + mpn + "\"") != std::string::npos)
            return cap_spec(cap_row(json::parse(line)));
    throw std::runtime_error("fixture has no capacitor record " + mpn);
}
}  // namespace both_unknown_cap

TEST_CASE("owner 2026-11-14: a primary rating stated by neither record caps only where the "
          "technology rates it",
          "[qarlos][crossref][both-unknown-cap]") {
    using kelvin::crossref::both_unknown_cap_applies;
    // The table itself.
    CHECK(both_unknown_cap_applies("capacitor", "ripple_current", "aluminum-electrolytic-wet"));
    CHECK(both_unknown_cap_applies("capacitor", "ripple_current", "aluminum-electrolytic-polymer"));
    CHECK(both_unknown_cap_applies("capacitor", "ripple_current", "tantalum-polymer"));
    CHECK_FALSE(both_unknown_cap_applies("capacitor", "ripple_current", "ceramic-class-2"));
    CHECK_FALSE(both_unknown_cap_applies("capacitor", "ripple_current", "film-polypropylene"));
    CHECK_FALSE(both_unknown_cap_applies("capacitor", "ripple_current", "tantalum-mno2"));
    CHECK_FALSE(both_unknown_cap_applies("capacitor", "voltage", "aluminum-electrolytic-wet"));
    CHECK(both_unknown_cap_applies("diode", "if_avg", "schottky"));
    CHECK_FALSE(both_unknown_cap_applies("diode", "if_avg", "tvs"));
    CHECK_FALSE(both_unknown_cap_applies("diode", "if_avg", "zener"));
    CHECK(both_unknown_cap_applies("diode", "peak_pulse_power", "esd"));
    CHECK_FALSE(both_unknown_cap_applies("diode", "peak_pulse_power", "rectifier"));
    CHECK(both_unknown_cap_applies("diode", "power_dissipation", "zener"));
    CHECK_FALSE(both_unknown_cap_applies("diode", "power_dissipation", "schottky"));
    CHECK_FALSE(both_unknown_cap_applies("diode", "power_dissipation", ""));
    CHECK(both_unknown_cap_applies("magnetic", "saturation_current", "inductor"));
    CHECK_FALSE(both_unknown_cap_applies("magnetic", "saturation_current", "transformer"));
    CHECK(both_unknown_cap_applies("mosfet", "rds_on", ""));
    CHECK(both_unknown_cap_applies("connector", "rated_current_A", ""));
    CHECK_FALSE(both_unknown_cap_applies("connector", "rated_voltage_V", ""));
    CHECK_FALSE(both_unknown_cap_applies("resistor", "power_rating", ""));

    // Positive, real records: an inductor pair with no Isat on either side.
    {
        using namespace isat_both_unstated;
        const json o = spec(kIHSM5832ER151L), s = spec(kB82477G2154M000);
        REQUIRE(o["device_type"] == "inductor");
        REQUIRE(o["saturation_current"].is_null());
        REQUIRE(s["saturation_current"].is_null());
        const json c = one(o, s);
        CHECK(c["grade"] == "minor_review");
        CHECK(has_note(c, "neither record states the saturation current"));
    }
    // Negative, real records: two MLCCs, neither stating a ripple current.
    {
        const json o = both_unknown_cap::cap_fixture("885012206095");
        const json s = both_unknown_cap::cap_fixture("885012206095R");
        REQUIRE(o["technology"] == "ceramic-class-2");
        REQUIRE(o["ripple_current"].is_null());
        REQUIRE(s["ripple_current"].is_null());
        auto r = kelvin::crossref::cross_reference("capacitor", o,
                                                   json::array({with_status(s, "production")}));
        REQUIRE(r["candidates"].size() == 1);
        const json c = r["candidates"][0];
        CHECK_FALSE(has_note(c, "neither record states"));
        CHECK(c["grade"] == "drop_in");
    }
}

namespace r29_bb {
json res(const std::string& mpn) {
    std::ifstream in(std::string(KELVIN_TEST_DIR) + "/fixtures/qarlos_r29_resistors.ndjson");
    std::string line;
    while (std::getline(in, line))
        if (line.find("\"reference\": \"" + mpn + "\"") != std::string::npos ||
            line.find("\"reference\":\"" + mpn + "\"") != std::string::npos)
            return res_record_spec(line.c_str());
    throw std::runtime_error("fixture has no resistor record " + mpn);
}
}  // namespace r29_bb

// BB3 (r30 seed 34190066): Walsin's WR25X3650FTR "2512(6432)" against Panasonic's ERJS1TF3650U
// (a 2512 stated 6.4 x 3.2 mm) was graded different_case. 6432 is Walsin's metric spelling of
// 2512, verified against the bodies the catalogue's 2512 records state; 1218(3248) is not.
TEST_CASE("qarlos r30 BB3: Walsin 2512(6432) is the 2512 chip", "[qarlos][crossref][r29-bb]") {
    using kelvin::crossref::canonical_chip_case;
    CHECK(canonical_chip_case("2512(6432)") == "2512");
    CHECK(canonical_chip_case("6432(2512)") == "2512");
    CHECK(canonical_chip_case("1218(3248)") != "1218");
    CHECK(canonical_chip_case("6432M") != "2512");  // a vendor spelling is read only in a pair
    CHECK(canonical_chip_case("2010(6432)") != "2010");
    kelvin::crossref::Options opt;
    opt.max_results = 5;
    const json r = kelvin::crossref::cross_reference(
        "resistor", r29_bb::res("WR25X3650FTR"),
        json::array({r29_bb::res("ERJS1TF3650U"), r29_bb::res("RC1218FK-07365RL")}), opt);
    bool seen_erj = false;
    for (const auto& c : r["candidates"]) {
        if (c["mpn"] == "ERJS1TF3650U") {
            seen_erj = true;
            CHECK(c["footprint"] != "different_case");
            CHECK(verdict_of(c, "footprint") != "warn");
        } else {
            // a 1218 is not a 2512; its terminals are on the long sides (ABT #3424; this check
            // updated from "different_case" with Alf's approval, 2026-12-13)
            CHECK(c["footprint"] == "different_land_pattern");
        }
    }
    CHECK(seen_erj);
}

// Owner decision 2026-11-14: a resistor's power rating joins the gross over-rating axes (Y4,
// kGrossOverRatingFactor / kGrossOverRatingPenalty): a substitute rated more than 3x the
// original's power takes the small penalty and a note; 3x or less, neither. The original is the
// real Walsin WR06X5113FTR (0.1 W); the candidates are that record with only the power raised.
TEST_CASE("owner 2026-11-14: a resistor power rating more than 3x the original's is a gross "
          "over-rating",
          "[qarlos][crossref][resistor][gross-over-rating]") {
    const json orig = r23r25_res("WR06X5113FTR");
    REQUIRE(orig["power_rating"] == 0.1);
    auto with_power = [&](const char* mpn, double w) {
        json c = orig;
        c["mpn"] = mpn;
        c["power_rating"] = w;
        return c;
    };
    const auto r = kelvin::crossref::cross_reference(
        "resistor", orig,
        json::array({with_status(with_power("P_X5", 0.5), "obsolete"),
                     with_status(with_power("P_X2_5", 0.25), "obsolete"),
                     with_status(with_power("P_SAME", 0.1), "obsolete")}),
        res_opt());
    const json x5 = res_find(r, "P_X5"), x25 = res_find(r, "P_X2_5"), same = res_find(r, "P_SAME");
    REQUIRE(!x5.is_null());
    REQUIRE(!x25.is_null());
    REQUIRE(!same.is_null());
    CHECK(verdict_of(x5, "power_rating") == "pass");
    CHECK(has_note(x5, "power rating 0.5 W is 5x the original's 0.1 W"));
    // Alf 2026-12-08 (ABT #3407): P_X5 is the original's own 0603 record with only the power
    // raised, so the records show the same body and the note claims no bigger one.
    CHECK_FALSE(has_note(x5, "bigger body"));
    CHECK_FALSE(has_note(x25, "far above what the original is rated for"));
    CHECK(x5["penalty"].get<double>() >
          x25["penalty"].get<double>() + 0.9 * kelvin::crossref::kGrossOverRatingPenalty);
    CHECK(x5["grade"] == same["grade"]);  // an ordering step, not a grade change
}

// Owner decision 2026-11-14 (Qarlos r31 seed 34608982, data-524a699): Vishay D2TO020C1R910FTE3,
// whose record states no physical data at all (case "", no dimensions, no mount), was offered for
// the Bourns 0201 chip CR0201-F/-1R91GLF. A candidate stating nothing physical against an original
// that states something is capped at minor_review, takes kNoPhysicalDataPenalty and a note, so a
// part of known size ranks first. Its twin stating the original's case is the known-size control.
TEST_CASE("owner 2026-11-14: a candidate stating no physical data ranks after known-size parts",
          "[qarlos][crossref][resistor][no-physical-data]") {
    const json orig = r29_bb::res("CR0201-F/-1R91GLF");
    const json bare = r29_bb::res("D2TO020C1R910FTE3");
    REQUIRE(orig["case_code"] == "0201");
    // The premise: nothing physical on the candidate's record.
    REQUIRE(bare.value("case_code", "") == "");
    REQUIRE(bare.value("mount", "") == "");
    REQUIRE(bare["length_m"].is_null());
    REQUIRE(bare["width_m"].is_null());
    json sized = bare;
    sized["mpn"] = "D2TO020_WITH_CASE";
    sized["lifecycle_status"] = "production";
    sized["case_code"] = "0201";
    auto opt = res_opt();
    opt.check_footprint = true;
    const auto r =
        kelvin::crossref::cross_reference("resistor", orig, json::array({bare, sized}), opt);
    const json b = res_find(r, "D2TO020C1R910FTE3"), s = res_find(r, "D2TO020_WITH_CASE");
    REQUIRE(!b.is_null());
    REQUIRE(!s.is_null());
    CHECK(has_note(b, "states no physical data at all"));
    CHECK(b["grade"] != "drop_in");
    CHECK_FALSE(has_note(s, "states no physical data at all"));
    CHECK(b["penalty"].get<double>() >
          s["penalty"].get<double>() + 0.9 * kelvin::crossref::kNoPhysicalDataPenalty);
    CHECK(r["candidates"][0]["mpn"] == "D2TO020_WITH_CASE");
}

// Qarlos r28 seed 33352234 (data-524a699 records, verbatim in
// tests/fixtures/qarlos_r28_capacitors.ndjson): Vishay MKP1847H61525JP4 (500 V DC, 250 V AC, no
// safety class) took WIMA's DCP4H151506G4LJS00 (500 V DC, no AC rating) with no AC verdict or
// note. An original's AC rating is compared even without a safety class.
namespace r28_cap {
json spec(const std::string& mpn) {
    std::ifstream in(std::string(KELVIN_TEST_DIR) + "/fixtures/qarlos_r28_capacitors.ndjson");
    std::string line;
    while (std::getline(in, line))
        if (line.find("\"reference\":\"" + mpn + "\"") != std::string::npos ||
            line.find("\"reference\": \"" + mpn + "\"") != std::string::npos) {
            auto r = kelvin::extract_capacitor(json::parse(line));
            REQUIRE(r.has_value());
            json s = cap_spec(*r);
            s["voltage_ac"] =
                std::isnan(r->v_rated_ac) ? json(nullptr) : json(r->v_rated_ac);
            return s;
        }
    throw std::runtime_error("fixture has no capacitor record " + mpn);
}
}  // namespace r28_cap

TEST_CASE("qarlos r28: an original's AC rating is compared without a safety class",
          "[qarlos][crossref][capacitor][r28-ac]") {
    const json orig = r28_cap::spec("MKP1847H61525JP4");
    const json dc = r28_cap::spec("DCP4H151506G4LJS00");
    REQUIRE(orig["voltage_ac"] == 250.0);
    REQUIRE(dc["voltage_ac"].is_null());
    kelvin::crossref::Options opt;
    opt.max_results = 10;
    auto r = kelvin::crossref::cross_reference("capacitor", orig, json::array({dc}), opt);
    REQUIRE(r["candidates"].size() == 1);
    const json c = r["candidates"][0];
    CHECK(verdict_of(c, "voltage_ac") == "unverified");
    CHECK(has_note(c, "the original is rated 250 V AC"));
    // owner 2026-11-14: capped at minor_review like a missing primary rating.
    CHECK(c["grade"] != "drop_in");
    CHECK(c["grade"] != "upgrade");
    CHECK(c["status"] != "recommended");
    // The cap in isolation: the original's own record with only its AC rating removed would be
    // a drop-in; without the AC rating it is capped at minor_review.
    json no_ac = orig;
    no_ac["mpn"] = "SAME_NO_AC";
    no_ac["lifecycle_status"] = "production";
    no_ac["voltage_ac"] = nullptr;
    auto r1 = kelvin::crossref::cross_reference("capacitor", orig, json::array({no_ac}), opt);
    REQUIRE(r1["candidates"].size() == 1);
    CHECK(r1["candidates"][0]["grade"] == "minor_review");
    CHECK(r1["candidates"][0]["status"] != "recommended");
    // Both stated: compared like the rated voltage (the original's own record against an AC
    // rating 5 % and 20 % lower).
    json warm = orig, low = orig;
    warm["mpn"] = "AC_237V";
    warm["lifecycle_status"] = "production";
    warm["voltage_ac"] = 237.5 - 1.0;
    low["mpn"] = "AC_200V";
    low["voltage_ac"] = 200.0;
    auto r2 = kelvin::crossref::cross_reference("capacitor", orig,
                                                json::array({orig, warm, low}), opt);
    bool seen_same = false, seen_warm = false, seen_low = false;
    for (const auto& x : r2["candidates"]) {
        if (x["mpn"] == "MKP1847H61525JP4") {
            seen_same = true;
            CHECK(verdict_of(x, "voltage_ac") == "pass");
        }
        if (x["mpn"] == "AC_237V") {
            seen_warm = true;
            CHECK(verdict_of(x, "voltage_ac") == "warn");
            CHECK(has_note(x, "AC rating below the original's"));
        }
        if (x["mpn"] == "AC_200V") {  // below 0.9x: rejected like the rated voltage
            seen_low = true;
            CHECK(verdict_of(x, "voltage_ac") == "fail");
            CHECK(x["status"] == "no_substitute");
        }
    }
    CHECK(seen_same);
    CHECK(seen_warm);
    CHECK(seen_low);
}

// Qarlos r28 seed 33352234 (data-524a699 records, verbatim in
// tests/fixtures/qarlos_r28_diodes.ndjson): Nexperia PMEG3005ESFYL's case "DSN0603-2" was read as
// the imperial 0603 chip (1.6 x 0.8 mm); DSN0603 is a 0.6 x 0.3 mm outline. A named package
// family's digits are never read as a chip code.
TEST_CASE("qarlos r28: a DSN0603 package is not the imperial 0603 chip",
          "[qarlos][crossref][diode][r28-dsn]") {
    using kelvin::crossref::resolve_dimensions;
    CHECK_FALSE(resolve_dimensions("DSN0603-2", "diode").has_value());
    CHECK_FALSE(resolve_dimensions("X3-DFN0603-2", "diode").has_value());
    CHECK_FALSE(resolve_dimensions("DSN0603-2", "").has_value());
    CHECK(resolve_dimensions("0603", "diode").has_value());  // a bare chip code still reads
    CHECK(resolve_dimensions("SMD SC1812", "capacitor").has_value());  // WIMA's 1812 chip
    auto sh = kelvin::build_diode_shard(std::string(KELVIN_TEST_DIR) +
                                        "/fixtures/qarlos_r28_diodes.ndjson");
    const json rows = kelvin::browse::browse_rows(sh, json{{"limit", 10}, {"curves", true}})["rows"];
    json orig, cand;
    for (const auto& x : rows) {
        if (x["mpn"] == "JAN1N6857UR-1") orig = diode_spec(x);
        if (x["mpn"] == "PMEG3005ESFYL") cand = diode_spec(x);
    }
    REQUIRE(!orig.is_null());
    REQUIRE(!cand.is_null());
    REQUIRE(cand["case_code"] == "DSN0603-2");
    auto r = kelvin::crossref::cross_reference("diode", orig, json::array({cand}));
    REQUIRE(r["candidates"].size() == 1);
    const json c = r["candidates"][0];
    CHECK_FALSE(has_note(c, "1.6"));
    CHECK_FALSE(has_note(c, "0603 chip"));
}

// Qarlos r28 (data-524a699 records, verbatim in tests/fixtures/qarlos_r28_timing.ndjson): Abracon
// ABM13N-48.0000MHZ-8-D1X-T5 (-40..85 degC) took Wurth 830108049101 (-30..85 degC) with only a
// temp_min WARN. Owner 2026-11-14: timing and connectors drop the 15 degC band; a substitute that
// does not cover the original's operating range FAILs at that end, as in the other families.
TEST_CASE("qarlos r28: a timing substitute not covering the original's cold end fails",
          "[qarlos][crossref][timing][r28-temp]") {
    std::ifstream in(std::string(KELVIN_TEST_DIR) + "/fixtures/qarlos_r28_timing.ndjson");
    std::string line, orig_line, cand_line;
    while (std::getline(in, line)) {
        if (line.find("ABM13N-48.0000MHZ-8-D1X-T5") != std::string::npos) orig_line = line;
        if (line.find("\"830108049101\"") != std::string::npos) cand_line = line;
    }
    REQUIRE(!orig_line.empty());
    REQUIRE(!cand_line.empty());
    const json o = timing_tech::spec(orig_line.c_str()), s = timing_tech::spec(cand_line.c_str());
    REQUIRE(o["temp_min_C"] == -40.0);
    REQUIRE(s["temp_min_C"] == -30.0);
    auto r = kelvin::crossref::cross_reference("timeBase", o, json::array({s}));
    REQUIRE(r["candidates"].size() == 1);
    const json c = r["candidates"][0];
    CHECK(verdict_of(c, "temp_min_C") == "fail");
    CHECK(has_note(c, "does not cover the original's cold end"));
    CHECK(c["status"] != "recommended");
    CHECK(c["grade"] != "minor_review");
    CHECK(c["grade"] != "drop_in");
}

// ── Overnight fix agent C (Qarlos rounds 32-34, Kelvin 9416f0b, shards-v25) ─────────────────

// r32 seeds 35132627 / 35237356 (r34 36075188): SMF4L16AH, TESDS5V0A and 1KSMB10CA state
// electrical.polarity in their records but sit in no decoded part-number series, so the ranker
// said "stated by neither record". The extractor carries the record's polarity; the ranker
// reads it before the part-number decode.
TEST_CASE("qarlos night C: a TVS polarity stated by the record is read", "[qarlos-night-c-tvs]") {
    auto uni = kelvin::extract_diode(
        tvs_env("SMF4L16AH", {{"standoffVoltage", 16.0}, {"polarity", "unidirectional"}}));
    REQUIRE(uni.has_value());
    CHECK(uni->tvs_polarity == "unidirectional");
    auto bi = kelvin::extract_diode(
        tvs_env("TESDS5V0B", {{"standoffVoltage", 5.0}, {"polarity", "bidirectional"}}));
    REQUIRE(bi.has_value());
    CHECK(bi->tvs_polarity == "bidirectional");
    auto none = kelvin::extract_diode(tvs_env("X5V0", {{"standoffVoltage", 5.0}}));
    REQUIRE(none.has_value());
    CHECK(none->tvs_polarity.empty());
    auto junk = kelvin::extract_diode(
        tvs_env("X5V0", {{"standoffVoltage", 5.0}, {"polarity", "both"}}));
    REQUIRE(junk.has_value());
    CHECK(junk->tvs_polarity.empty());

    json orig = tvs("SMF4L16AH", 16.0);
    orig["tvs_polarity"] = "unidirectional";
    json same = with_status(tvs("SMBJ16A", 16.0), "production");     // decodes uni
    json other = with_status(tvs("SMBJ16CA", 16.0), "production");   // decodes bi
    json rec_bi = with_status(tvs("TESDX16", 16.0), "production");   // states bi, no decode
    rec_bi["tvs_polarity"] = "bidirectional";
    auto r = kelvin::crossref::cross_reference("diode", orig, json::array({same, other, rec_bi}));
    bool seen_same = false, seen_other = false, seen_rec = false;
    for (const auto& c : r["candidates"]) {
        if (c["mpn"] == "SMBJ16A") {
            seen_same = true;
            CHECK(verdict_of(c, "polarity") == "pass");
            CHECK_FALSE(has_note(c, "stated by neither record"));
        } else if (c["mpn"] == "SMBJ16CA") {
            seen_other = true;
            CHECK(verdict_of(c, "polarity") == "fail");
            CHECK(has_note(c, "the original stated by its record"));
        } else if (c["mpn"] == "TESDX16") {
            seen_rec = true;
            CHECK(verdict_of(c, "polarity") == "fail");
        }
    }
    CHECK((seen_same && seen_other && seen_rec));
    // A record contradicting its own part-number decode is read neither way.
    json contra = with_status(tvs("SMBJ16A", 16.0), "production");
    contra["mpn"] = "SMBJ16A-X";
    contra["tvs_polarity"] = "bidirectional";
    auto r2 = kelvin::crossref::cross_reference("diode", orig, json::array({contra}));
    CHECK(verdict_of(r2["candidates"][0], "polarity") == "unverified");
    CHECK(has_note(r2["candidates"][0], "contradicts"));
}

// r32 seed 35132627: the over-rating and no-physical-data notes promised "ranked after
// closer-rated parts" / "ranks after parts of a known size", but both are penalties, not sort
// tiers (SRU6013-1R0Y's 13 A VLS6045EX-1R0N-H ranked first; RN73H2ETTD8763F50's size-unknown
// MMP100FRE909K 2nd of 5). The notes now say what the penalty does.
TEST_CASE("qarlos night C: penalty notes do not promise a sort tier", "[qarlos-night-c-note]") {
    json orig = {{"mpn", "SRU6013-1R0Y"}, {"value_si", 1e-6}, {"saturation_current", 2.9},
                 {"rated_current", 3.2}, {"dcr", 0.036}};
    json cand = {{"mpn", "VLS6045EX-1R0N-H"}, {"lifecycle_status", "production"},
                 {"value_si", 1e-6}, {"saturation_current", 13.0}, {"rated_current", 13.0},
                 {"dcr", 0.01}};
    kelvin::crossref::Options opt;
    opt.check_footprint = false;
    auto r = kelvin::crossref::cross_reference("magnetic", orig, json::array({cand}), opt);
    const json& c = r["candidates"][0];
    CHECK(has_note(c, "far above what the original is rated for"));
    CHECK(has_note(c, "ranks after an otherwise equal closer-rated part"));
    CHECK_FALSE(has_note(c, "; ranked after closer-rated parts"));

    json ro = {{"mpn", "RN73H2ETTD8763F50"}, {"value_si", 876000.0}, {"power_rating", 0.5},
               {"case_code", "1210"}, {"length_m", 0.0032}, {"width_m", 0.0025},
               {"mount", "smt"}};
    json rc = {{"mpn", "MMP100FRE909K"}, {"lifecycle_status", "production"},
               {"value_si", 876000.0}, {"power_rating", 1.0}};
    auto rr = kelvin::crossref::cross_reference("resistor", ro, json::array({rc}));
    const json& c2 = rr["candidates"][0];
    CHECK(has_note(c2, "states no physical data at all"));
    CHECK(has_note(c2, "ranks after an otherwise equal part of a known size"));
    CHECK_FALSE(has_note(c2, "so it ranks after parts of a known size"));
}

// r33 seed 35761001: SCRH6D38-220 (1.3 A at 35 % drop) took VLS3012CX-220M-1, whose own 20 degC
// L(I) curve falls 35 % at about 0.65 A, with a WARN "not directly comparable": one stated
// curve now resolves the criterion mismatch (owner curve rule 2026-11-14, as for Coss / Vf / Cj).
TEST_CASE("qarlos night C: one L(I) curve is read at the other side's stated Isat criterion",
          "[qarlos-night-c-isat]") {
    json orig = {{"mpn", "SCRH6D38-220"}, {"value_si", 2.2e-5}, {"saturation_current", 1.3},
                 {"saturation_points", json::array({{{"current", 1.3}, {"percent_drop", 35},
                                                     {"temperature", nullptr}}})},
                 {"saturation_from_curve", false}};
    json cand = {{"mpn", "VLS3012CX-220M-1"}, {"lifecycle_status", "production"},
                 {"value_si", 2.2e-5}, {"saturation_current", 0.62},
                 {"saturation_points", json::array({{{"current", 0.62}, {"percent_drop", nullptr},
                                                     {"temperature", nullptr}}})},
                 {"saturation_from_curve", false},
                 {"bias_curve", {{"current", {0, 0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8, 0.9}},
                                 {"ratio", {1, 0.99095, 0.96833, 0.93213, 0.88688, 0.82353,
                                            0.72398, 0.57466, 0.39885, 0.27843}},
                                 {"temperature", 20}}}};
    kelvin::crossref::Options opt;
    opt.check_footprint = false;
    auto r = kelvin::crossref::cross_reference("magnetic", orig, json::array({cand}), opt);
    REQUIRE(r["candidates"].size() == 1);
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "saturation_current") == "fail");
    CHECK(c["status"] == "no_substitute");  // a hard rating far below: rejected
    CHECK(has_note(c, "stated criterion on the substitute's L(I) curve (substitute vs original: 35 % drop 0.65 A vs 1.3 A)"));
    CHECK_FALSE(has_note(c, "not directly comparable"));
    // A curve at a non-room temperature is not on the stated figure's basis: not read.
    json hot = cand;
    hot["bias_curve"]["temperature"] = 100;
    auto r2 = kelvin::crossref::cross_reference("magnetic", orig, json::array({hot}), opt);
    CHECK(verdict_of(r2["candidates"][0], "saturation_current") == "warn");
    CHECK(has_note(r2["candidates"][0], "not directly comparable"));
    // The mirror: the original's curve read at the substitute's stated criterion.
    json o2 = cand, c2 = orig;
    o2["mpn"] = "ORIG-CURVE";
    c2["mpn"] = "SUB-STATED";
    c2["lifecycle_status"] = "production";
    c2["saturation_points"][0]["current"] = 0.8;  // 0.8 A at 35 %: the curve reads ~0.65 A
    auto r3 = kelvin::crossref::cross_reference("magnetic", o2, json::array({c2}), opt);
    CHECK(verdict_of(r3["candidates"][0], "saturation_current") == "pass");
    CHECK(has_note(r3["candidates"][0], "stated criterion on the original's L(I) curve"));
}

// r33 seed 35551543: AB308-12.000MHZ-18-R50-5 (18 pF) took ECS-120-S-5PX-TR, which states no
// load capacitance, with no note.
TEST_CASE("qarlos night C: a one-sided crystal load capacitance is noted", "[qarlos-night-c-cl]") {
    json orig = {{"mpn", "AB308-12.000MHZ-18-R50-5"}, {"subtype", "oscillator"},
                 {"technology", "quartzCrystal"}, {"frequency", 12e6}, {"load_capacitance", 18e-12}};
    json cand = {{"mpn", "ECS-120-S-5PX-TR"}, {"lifecycle_status", "production"},
                 {"subtype", "oscillator"}, {"technology", "quartzCrystal"}, {"frequency", 12e6}};
    auto r = kelvin::crossref::cross_reference("timeBase", orig, json::array({cand}));
    REQUIRE(r["candidates"].size() == 1);
    CHECK(has_note(r["candidates"][0], "specified at a 18 pF load capacitance; the substitute's record states none"));
    auto r2 = kelvin::crossref::cross_reference("timeBase", cand, json::array({with_status(orig, "production")}));
    CHECK(has_note(r2["candidates"][0], "the substitute is specified at a 18 pF load capacitance"));
}

// r34 seed 36075188: AON2803's dies state 3.8 A at 25 degC ambient only; the note said its record
// "states none" against SiS415DNT's 35 A. The note now names the ambient-referred rating.
TEST_CASE("qarlos night C: a one-sided Id note names the other side's ambient rating",
          "[qarlos-night-c-idamb]") {
    json orig = {{"mpn", "SiS415DNT"}, {"vds", 20.0}, {"id", 35.0}, {"rds_on", 0.006},
                 {"channel", "pChannel"}};
    json cand = {{"mpn", "AON2803"}, {"lifecycle_status", "production"}, {"vds", 20.0},
                 {"rds_on", 0.07}, {"channel", "pChannel"},
                 {"id_ambient_curves", json::array({{{"x", {25.0, 70.0}}, {"y", {3.8, 3.0}}}})}};
    auto r = kelvin::crossref::cross_reference("mosfet", orig, json::array({cand}));
    REQUIRE(r["candidates"].size() == 1);
    CHECK(has_note(r["candidates"][0], "it states only an ambient-referred rating, 3.8 A at 25 degC ambient"));
}

// r34 seed 36075188: 7M-12.000MAHJ-T ("4-SMD, No Lead", stated 3.2 x 2.5 mm) took
// ABM3C-12.000MHZ-D4Y-T ("5032 4-SMD") with no footprint word.
TEST_CASE("qarlos night C: stated timing dims contradicting the other side's body code differ",
          "[qarlos-night-c-body]") {
    json orig = {{"mpn", "7M-12.000MAHJ-T"}, {"subtype", "oscillator"},
                 {"technology", "quartzCrystal"}, {"frequency", 12e6},
                 {"case_code", "4-SMD, No Lead"}, {"length_m", 0.0032}, {"width_m", 0.0025},
                 {"mount", "smt"}};
    json cand = {{"mpn", "ABM3C-12.000MHZ-D4Y-T"}, {"lifecycle_status", "production"},
                 {"subtype", "oscillator"}, {"technology", "quartzCrystal"}, {"frequency", 12e6},
                 {"case_code", "5032 4-SMD"}, {"mount", "smt"}};
    auto r = kelvin::crossref::cross_reference("timeBase", orig, json::array({cand}));
    REQUIRE(r["candidates"].size() == 1);
    const json& c = r["candidates"][0];
    // Was "warn": a timing side is now weighed at the body its case code names (5032 against
    // the stated 3.2 x 2.5 mm), which reads FAIL (approved assertion change, Alf 2026-12-08,
    // ABT #3178).
    CHECK(verdict_of(c, "footprint") == "fail");
    CHECK(c.value("footprint", "") == "different_case");
    CHECK(has_note(c, "the substitute's case names the 5032 body; the original's record states 3.2 x 2.5 mm"));
    // Agreeing dims stay the same body (Qarlos r31), not a different case.
    json same = cand;
    same["case_code"] = "3225 4-SMD";
    auto r2 = kelvin::crossref::cross_reference("timeBase", orig, json::array({same}));
    CHECK(r2["candidates"][0].value("footprint", "") != "different_case");
}

// r34 seed 36389375: SG-8018CG 16.0000M-TJHSA0 (3.5 mA) for AMPMAFB-16.0000T (1.3 mA) carried a
// bare 'warn' current_consumption row.
TEST_CASE("qarlos night C: a timing supply-current warn is noted", "[qarlos-night-c-icc]") {
    json orig = {{"mpn", "AMPMAFB-16.0000T"}, {"subtype", "oscillator"}, {"technology", "mems"},
                 {"output_type", "cmos"}, {"frequency", 16e6}, {"supply_min_V", 1.8},
                 {"supply_max_V", 3.3}, {"current_consumption", 0.0013}};
    json cand = orig;
    cand["mpn"] = "SG-8018CG 16.0000M-TJHSA0";
    cand["lifecycle_status"] = "production";
    cand["current_consumption"] = 0.0035;
    auto r = kelvin::crossref::cross_reference("timeBase", orig, json::array({cand}));
    REQUIRE(r["candidates"].size() == 1);
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "current_consumption") == "warn");
    CHECK(has_note(c, "higher supply current: the substitute draws 3.5 mA against the original's 1.3 mA"));
}

// ── Owner decisions 2026-11-21, C1-C6 (night C) ─────────────────────────────────────────────

// C1: the inductance band is compared by the resistor tolerance rule — tighter or equal PASS,
// up to 2x WARN, wider FAIL; an asymmetric band counts by its wider side. NLV32T-271J-PF
// (270 nH +/-5 %) against LQH43NZ271J03L as catalogued (+/-20 %, Qarlos r34 seed 36389375).
TEST_CASE("owner 2026-11-21 C1: the inductance tolerance band is compared",
          "[qarlos-night-c-c1]") {
    auto mag = [](const char* mpn, std::optional<double> minus, std::optional<double> plus) {
        json j = {{"mpn", mpn}, {"lifecycle_status", "production"}, {"value_si", 2.7e-7},
                  {"rated_current", 0.3}, {"dcr", 1.0}};
        j["tolerance_minus_pct"] = minus ? json(*minus) : json(nullptr);
        j["tolerance_plus_pct"] = plus ? json(*plus) : json(nullptr);
        return j;
    };
    kelvin::crossref::Options opt;
    opt.check_footprint = false;
    auto r = kelvin::crossref::cross_reference(
        "magnetic", mag("NLV32T-271J-PF", 5.0, 5.0),
        json::array({mag("LQH43NZ271J03L", 20.0, 20.0), mag("TEN", 10.0, 10.0),
                     mag("TIGHT", 2.0, 2.0), mag("SAME", 5.0, 5.0), mag("NONE", {}, {})}),
        opt);
    const json* f = cand_by_mpn(r, "LQH43NZ271J03L");
    const json* w = cand_by_mpn(r, "TEN");
    const json* t = cand_by_mpn(r, "TIGHT");
    const json* s = cand_by_mpn(r, "SAME");
    const json* n = cand_by_mpn(r, "NONE");
    REQUIRE((f && w && t && s && n));
    CHECK(verdict_of(*f, "inductance_tolerance") == "fail");
    CHECK(f->value("grade", "") == "major_review");
    CHECK(has_note(*f, "looser inductance tolerance: the substitute guarantees +/-20 % against "
                       "the original's +/-5 %"));
    CHECK(verdict_of(*w, "inductance_tolerance") == "warn");
    CHECK(w->value("grade", "") == "minor_review");
    CHECK(verdict_of(*t, "inductance_tolerance") == "pass");
    CHECK(verdict_of(*s, "inductance_tolerance") == "pass");
    CHECK(s->value("grade", "") == "drop_in");
    CHECK(verdict_of(*n, "inductance_tolerance") == "unverified");
    CHECK(has_note(*n, "the substitute's record states no inductance band"));
    // Asymmetric: +30 / -20 % counts as 30 % against a +/-20 % original (1.5x): WARN.
    auto r2 = kelvin::crossref::cross_reference("magnetic", mag("ORIG20", 20.0, 20.0),
                                                json::array({mag("ASYM", 20.0, 30.0)}), opt);
    CHECK(verdict_of(r2["candidates"][0], "inductance_tolerance") == "warn");
    // An original with no band: not compared.
    auto r3 = kelvin::crossref::cross_reference("magnetic", mag("NOBAND", {}, {}),
                                                json::array({mag("ANY", 20.0, 20.0)}), opt);
    CHECK(verdict_of(r3["candidates"][0], "inductance_tolerance").empty());
}

// C2: two absolute (pF) bands are compared in farads. VJ1111D2R4CLGAT (2.4 pF +/-0.25 pF) and
// C0805C229CDGACTU (2.2 pF +/-0.25 pF), the TAS record values (Qarlos r34 seed 36284646): the
// percentages called the second looser (11.4 % vs 10.4 %).
TEST_CASE("owner 2026-11-21 C2: absolute capacitance bands compare in farads",
          "[qarlos-night-c-c2]") {
    kelvin::crossref::Options opt;
    opt.check_footprint = false;
    json pv = {{"technology", "ceramic-class-1"}, {"dielectricCode", "C0G"}, {"case", "1111"}};
    json pk = {{"series", "SMD Comm C0G HV"}, {"technology", "ceramic-class-1"},
               {"dielectricCode", "C0G"}, {"case", "0805"}};
    auto vj = cap_row(cap_env("Vishay", "VJ1111D2R4CLGAT", pv, json::object(),
        {{"capacitance", cband(2.4e-12, 2.15e-12, 2.65e-12)}, {"ratedVoltage", 1000.0}}));
    auto ck = cap_row(cap_env("KEMET", "C0805C229CDGACTU", pk, json::object(),
        {{"capacitance", cband(2.2e-12, 1.95e-12, 2.45e-12)}, {"ratedVoltage", 1000.0}}));
    auto r = kelvin::crossref::cross_reference(
        "capacitor", cap_spec(vj), json::array({with_status(cap_spec(ck), "production")}), opt);
    REQUIRE(r["candidates"].size() == 1);
    CHECK(verdict_of(r["candidates"][0], "capacitance_tolerance") == "pass");
    CHECK_FALSE(has_note(r["candidates"][0], "looser capacitance tolerance"));
    // A wider absolute band still fails: +/-0.5 pF against +/-0.25 pF.
    auto wide = cap_row(cap_env("X", "WIDE", pk, json::object(),
        {{"capacitance", cband(2.2e-12, 1.7e-12, 2.7e-12)}, {"ratedVoltage", 1000.0}}));
    auto r2 = kelvin::crossref::cross_reference(
        "capacitor", cap_spec(vj), json::array({with_status(cap_spec(wide), "production")}), opt);
    CHECK(verdict_of(r2["candidates"][0], "capacitance_tolerance") == "fail");
    // Percentage bands keep the relative rule: 47 pF +/-1 % against 51 pF +/-1 % passes.
    auto p47 = cap_row(cap_env("X", "P47", pk, json::object(),
        {{"capacitance", cband(4.7e-11, 4.653e-11, 4.747e-11)}, {"ratedVoltage", 100.0}}));
    auto p51 = cap_row(cap_env("X", "P51", pk, json::object(),
        {{"capacitance", cband(5.1e-11, 5.049e-11, 5.151e-11)}, {"ratedVoltage", 100.0}}));
    auto r3 = kelvin::crossref::cross_reference(
        "capacitor", cap_spec(p47), json::array({with_status(cap_spec(p51), "production")}), opt);
    CHECK(verdict_of(r3["candidates"][0], "capacitance_tolerance") == "pass");
}

// C3: the zener test current Iz. 1N4752A (31.35-34.65 V at 7.5 mA) against BZX84C33V-Q1
// (31-35 V at 2 mA), the TAS record values: different Iz -> zener_voltage UNVERIFIED and capped
// at minor_review; the same Iz -> compared as before; Iz on one side only -> a note.
TEST_CASE("owner 2026-11-21 C3: zener Vz is compared only on a common test current",
          "[qarlos-night-c-c3]") {
    auto z = kelvin::extract_diode(
        tvs_env("IZ", {{"standoffVoltage", 5.0}, {"zenerTestCurrent", 0.0075}}));
    REQUIRE(z.has_value());
    CHECK(z->vz_test_current == Approx(0.0075));
    auto z0 = kelvin::extract_diode(tvs_env("NOIZ", {{"standoffVoltage", 5.0}}));
    REQUIRE(z0.has_value());
    CHECK(std::isnan(z0->vz_test_current));

    json orig = {{"mpn", "1N4752A"}, {"technology", "zener"}, {"vrrm", 33.0},
                 {"vz_min_V", 31.35}, {"vz_max_V", 34.65}, {"vz_test_current", 0.0075},
                 {"power_dissipation", 1.0}};
    json bzx = {{"mpn", "BZX84C33V-Q1"}, {"lifecycle_status", "production"},
                {"technology", "zener"}, {"vrrm", 33.0}, {"vz_min_V", 31.0}, {"vz_max_V", 35.0},
                {"vz_test_current", 0.002}, {"power_dissipation", 1.0}};
    json same_iz = bzx;
    same_iz["mpn"] = "SAME-IZ";
    same_iz["vz_test_current"] = 0.0075;
    json self = orig;
    self["mpn"] = "SELF";
    self["lifecycle_status"] = "production";
    json self_2ma = self;
    self_2ma["mpn"] = "SELF-2MA";
    self_2ma["vz_test_current"] = 0.002;
    json self_none = self;
    self_none["mpn"] = "SELF-NONE";
    self_none.erase("vz_test_current");
    kelvin::crossref::Options opt;
    opt.check_footprint = false;
    auto r = kelvin::crossref::cross_reference(
        "diode", orig, json::array({bzx, same_iz, self, self_2ma, self_none}), opt);
    const json* b = cand_by_mpn(r, "BZX84C33V-Q1");
    const json* si = cand_by_mpn(r, "SAME-IZ");
    const json* s = cand_by_mpn(r, "SELF");
    const json* s2 = cand_by_mpn(r, "SELF-2MA");
    const json* sn = cand_by_mpn(r, "SELF-NONE");
    REQUIRE((b && si && s && s2 && sn));
    CHECK(verdict_of(*b, "zener_voltage") == "unverified");
    CHECK(has_note(*b, "zener voltages stated at different test currents (the original's at "
                       "7.5 mA, the substitute's at 2 mA)"));
    CHECK(verdict_of(*si, "zener_voltage") == "fail");  // 31-35 V reaches outside 31.35-34.65 V
    CHECK(verdict_of(*s, "zener_voltage") == "pass");
    CHECK(s->value("grade", "") == "drop_in");
    CHECK(verdict_of(*s2, "zener_voltage") == "unverified");
    CHECK(s2->value("grade", "") == "minor_review");
    CHECK(verdict_of(*sn, "zener_voltage") == "pass");
    CHECK(has_note(*sn, "the original's Vz is stated at 7.5 mA; the substitute's record states "
                        "no test current"));
}

// C4: a transformer whose turns ratio neither record states. Würth 749252100 (a current-sense
// transformer, no turnsRatios on record) against itself: UNVERIFIED, capped at minor_review,
// with a note. An inductor gets no turns-ratio row.
TEST_CASE("owner 2026-11-21 C4: a turns ratio stated by neither transformer record is capped",
          "[qarlos-night-c-c4]") {
    const auto we = real_row(kRec749252100);
    REQUIRE(we.turns_ratios.empty());
    json self = mag_spec_r(we);
    self["mpn"] = "SELF";
    self["lifecycle_status"] = "production";
    auto r = kelvin::crossref::cross_reference("magnetic", mag_spec_r(we), json::array({self}));
    REQUIRE(r["candidates"].size() == 1);
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "turns_ratio") == "unverified");
    CHECK(has_note(c, "neither record states a turns ratio"));
    CHECK(c.value("grade", "") == "minor_review");
    const auto lqw = real_row(kRecLQW15AN7N2G00B);
    json lself = mag_spec_r(lqw);
    lself["mpn"] = "LSELF";
    lself["lifecycle_status"] = "production";
    auto r2 = kelvin::crossref::cross_reference("magnetic", mag_spec_r(lqw), json::array({lself}));
    REQUIRE(r2["candidates"].size() == 1);
    CHECK(verdict_of(r2["candidates"][0], "turns_ratio").empty());
}

// C5: two lands 2x or more apart in area (either way) are a footprint FAIL (major_review); below
// 2x the WARN stands. A 1206 (3.2 x 1.6 mm) original: a 0603 (1.6 x 0.8 mm, 4x smaller) FAILs,
// a 1210 (3.2 x 2.5 mm, 1.56x larger) stays WARN.
TEST_CASE("owner 2026-11-21 C5: a footprint area ratio of 2x or more fails",
          "[qarlos-night-c-c5]") {
    auto res = [](const char* mpn, const char* cc, double l, double w) {
        return json{{"mpn", mpn}, {"lifecycle_status", "production"}, {"value_si", 1000.0},
                    {"power_rating", 0.25}, {"tolerance_pct", 1.0}, {"case_code", cc},
                    {"length_m", l}, {"width_m", w}, {"mount", "smt"}};
    };
    auto r = kelvin::crossref::cross_reference(
        "resistor", res("ORIG1206", "1206", 0.0032, 0.0016),
        json::array({res("SMALL0603", "0603", 0.0016, 0.0008),
                     res("BIG1210", "1210", 0.0032, 0.0025)}));
    const json* sm = cand_by_mpn(r, "SMALL0603");
    const json* bg = cand_by_mpn(r, "BIG1210");
    REQUIRE((sm && bg));
    CHECK(verdict_of(*sm, "footprint") == "fail");
    CHECK(sm->value("grade", "") == "major_review");
    CHECK(has_note(*sm, "footprint area 4x smaller than the original's"));
    CHECK(verdict_of(*bg, "footprint") == "warn");
    CHECK_FALSE(has_note(*bg, "footprint area"));
}

// C6: the 8045 crystal body (8.0 x 4.5 mm), e.g. ABM2-10.000MHZ-D4Y-T's "8045 2-SMD".
TEST_CASE("owner 2026-11-21 C6: the 8045 timing body code is read", "[qarlos-night-c-c6]") {
    using kelvin::crossref::timing_case_body_code;
    CHECK(timing_case_body_code("8045 2-SMD", std::nullopt, std::nullopt) == "8045");
    CHECK(timing_case_body_code("8045 2-SMD", 0.008, 0.0045) == "8045");
    CHECK_FALSE(timing_case_body_code("8045 2-SMD", 0.005, 0.0032));
}

// C10: the C2 absolute-band detection is exactly "both deviations equal an EIA pF step
// (0.05 / 0.1 / 0.25 / 0.5 pF) on a nominal below 10 pF". A +/-0.25 pF band on 15 pF and
// 12 pF nominals, or a +/-0.2 pF band (no EIA step) on 2.4 / 2.2 pF, keeps the percentage
// rule: the substitute's band is the wider percentage, so it fails.
TEST_CASE("owner 2026-11-21 C10: absolute pF bands only below 10 pF and on an EIA step",
          "[qarlos-night-c-c10]") {
    kelvin::crossref::Options opt;
    opt.check_footprint = false;
    json pk = {{"series", "SMD Comm C0G HV"}, {"technology", "ceramic-class-1"},
               {"dielectricCode", "C0G"}, {"case", "0805"}};
    auto cap = [&](const char* mpn, double n, double d) {
        return with_status(cap_spec(cap_row(cap_env("X", mpn, pk, json::object(),
            {{"capacitance", cband(n, n - d, n + d)}, {"ratedVoltage", 100.0}}))), "production");
    };
    auto tol = [&](const json& o, const json& s) {
        auto r = kelvin::crossref::cross_reference("capacitor", o, json::array({s}), opt);
        REQUIRE(r["candidates"].size() == 1);
        return verdict_of(r["candidates"][0], "capacitance_tolerance");
    };
    // 15 pF +/-0.25 pF (1.67 %) -> 12 pF +/-0.25 pF (2.08 %): nominal >= 10 pF, percentages.
    CHECK(tol(cap("O15", 15e-12, 0.25e-12), cap("S12", 12e-12, 0.25e-12)) == "fail");
    // 2.4 pF +/-0.2 pF (8.3 %) -> 2.2 pF +/-0.2 pF (9.1 %): 0.2 pF is no EIA step, percentages.
    CHECK(tol(cap("O24", 2.4e-12, 0.2e-12), cap("S22", 2.2e-12, 0.2e-12)) == "fail");
    // The accepted case itself: +/-0.25 pF on 2.4 / 2.2 pF compares in farads and passes.
    CHECK(tol(cap("A24", 2.4e-12, 0.25e-12), cap("B22", 2.2e-12, 0.25e-12)) == "pass");
}

// C11: a zener whose Vz lies outside the original's window is rejected whatever its test
// current: 1N4752A (31.35-34.65 V at 7.5 mA) against a 36 V part stated at 2 mA.
TEST_CASE("owner 2026-11-21 C11: an out-of-window Vz is rejected regardless of Iz",
          "[qarlos-night-c-c11]") {
    json orig = {{"mpn", "1N4752A"}, {"technology", "zener"}, {"vrrm", 33.0},
                 {"vz_min_V", 31.35}, {"vz_max_V", 34.65}, {"vz_test_current", 0.0075},
                 {"power_dissipation", 1.0}};
    json z36 = {{"mpn", "Z36-2MA"}, {"lifecycle_status", "production"},
                {"technology", "zener"}, {"vrrm", 36.0}, {"vz_min_V", 34.2}, {"vz_max_V", 37.8},
                {"vz_test_current", 0.002}, {"power_dissipation", 1.0}};
    kelvin::crossref::Options opt;
    opt.check_footprint = false;
    auto r = kelvin::crossref::cross_reference("diode", orig, json::array({z36}), opt);
    const json* z = cand_by_mpn(r, "Z36-2MA");
    REQUIRE(z);
    CHECK((*z)["status"] == "no_substitute");
    CHECK(verdict_of(*z, "zener_voltage") == "fail");
    CHECK(has_note(*z, "a different zener voltage, not a substitute"));
}

// C8: a tantalum height read from a case designation is a MAXIMUM and is compared against the
// other side's stated maximum (capacitor row height_max). KEMET T540D156K025DH8710 ("2817",
// 7.3 x 4.3 x 2.8 mm, maximum 3.1 mm) against Vishay T51D156M025C0100 ("D", no drawing): the
// D case's 7343-31 reads 3.1 mm, which is the original's stated maximum, not "taller" than its
// 2.8 mm nominal (Qarlos r36, seed 37541394). TAS records as of shards-v25.
namespace night_c_c8 {
const char* kT540D = R"KREC({"capacitor":{"manufacturerInfo":{"name":"KEMET","reference":"T540D156K025DH8710","datasheetInfo":{"part":{"partNumber":"T540D156K025DH8710","series":"T540 HRA","case":"2817","technology":"tantalum-polymer"},"electrical":{"capacitance":{"nominal":1.5e-05,"minimum":1.35e-05,"maximum":1.65e-05},"ratedVoltage":25.0,"voltageRatedDcMax":25.0,"dissipationFactor":0.1,"dissipationFactorFrequency":120.0,"leakageCurrent":3.8e-05,"esr":0.1,"esrFrequency":100000.0,"rippleCurrent":1.5,"rippleCurrentFrequency":100000.0,"rippleCurrentTemperature":45.0},"thermal":{"temperature":{"minimum":-55.0,"maximum":125.0}},"mechanical":{"shape":{"assembly":"SMT","shapeType":"SMD Chip"},"dimensions":{"length":{"nominal":0.0073,"minimum":0.007,"maximum":0.0076},"thickness":{"nominal":0.00013},"height":{"nominal":0.0028,"minimum":0.0025,"maximum":0.0031},"width":{"nominal":0.0043,"minimum":0.004,"maximum":0.0046}}},"provenance":[{"source":"manufacturerParametric","retrievedDate":"2026-10-11","fields":["part.series","part.case","part.description","part.technology","electrical.capacitance.nominal","electrical.ratedVoltage","electrical.voltageRatedDcMax","electrical.dissipationFactor","electrical.dissipationFactorFrequency","electrical.leakageCurrent","electrical.esr","electrical.esrFrequency","electrical.rippleCurrent","electrical.rippleCurrentFrequency","electrical.rippleCurrentTemperature","thermal.temperature","mechanical.dimensions.length","mechanical.dimensions.thickness","mechanical.dimensions.height","mechanical.dimensions.width","mechanical.shape"],"verification":"valuesReadFromSource","verificationDate":"2026-10-11"},{"source":"derived","retrievedDate":"2026-10-11","fields":["electrical.capacitance.minimum","electrical.capacitance.maximum"],"derivation":"nominal x (1 -/+ tolerance), tolerance 10% as listed by the vendor"},{"source":"manufacturerParametric","retrievedDate":"2026-10-11","fields":["electrical.capacitance"],"verification":"valuesReadFromSource","verificationDate":"2026-10-18"}]},"datasheetUrl":"https://yageogroup.com/content/datasheet/asset/file/KEM_T2077_T540-541"}}})KREC";
const char* kT51D = R"KREC({"capacitor":{"manufacturerInfo":{"name":"Vishay","reference":"T51D156M025C0100","status":"production","datasheetUrl":"https://www.vishay.com/doc?40259","datasheetInfo":{"part":{"partNumber":"T51D156M025C0100","technology":"tantalum-polymer","series":"T51","case":"D"},"electrical":{"capacitance":{"nominal":1.4999999999999999e-05,"minimum":1.2e-05,"maximum":1.8e-05},"ratedVoltage":25.0,"polarized":true,"leakageCurrent":3.75e-05,"dissipationFactor":0.1,"dissipationFactorFrequency":120.0,"esr":0.1,"esrFrequency":100000.0,"rippleCurrent":2.12,"rippleCurrentFrequency":100000.0,"rippleCurrentTemperature":45.0},"mechanical":{"shape":{"assembly":"SMT","shapeType":"SMD, molded"}},"provenance":[{"source":"manufacturerDatasheet","retrievedDate":"2026-09-07","verification":"valuesReadFromSource","verificationDate":"2026-09-07","fields":["part.case","electrical.capacitance","electrical.ratedVoltage","electrical.leakageCurrent","electrical.dissipationFactor","electrical.dissipationFactorFrequency","electrical.esr","electrical.esrFrequency","electrical.rippleCurrent","electrical.rippleCurrentFrequency","electrical.rippleCurrentTemperature"]}]}}}})KREC";
json spec(const kelvin::CapacitorRow& r) {
    json s = cap_spec(r);
    s["height_max"] = std::isnan(r.height_max) ? json(nullptr) : json(r.height_max);
    return with_status(s, "production");
}
}  // namespace night_c_c8

TEST_CASE("owner 2026-11-21 C8: a designation height is a maximum, compared with a stated maximum",
          "[qarlos-night-c-c8]") {
    using namespace night_c_c8;
    const auto k = cap_row(json::parse(kT540D));
    const auto v = cap_row(json::parse(kT51D));
    CHECK(k.height_m == Approx(0.0028));
    CHECK(k.height_max == Approx(0.0031));
    CHECK(std::isnan(v.height_max));
    auto one = [](const json& o, const json& s) {
        kelvin::crossref::Options opt;
        auto r = kelvin::crossref::cross_reference("capacitor", o, json::array({s}), opt);
        REQUIRE(r["candidates"].size() == 1);
        return r["candidates"][0];
    };
    const json c = one(spec(k), spec(v));
    CHECK(c["height_fit"] == "fits");
    CHECK(verdict_of(c, "height") == "pass");
    CHECK_FALSE(has_note(c, "taller than the original"));
    CHECK(has_note(c, "against the original's stated maximum (3.1 mm)"));
    // The other way: the D case (3.1 mm maximum) original against the 3.1 mm stated maximum.
    const json back = one(spec(v), spec(k));
    CHECK(back["height_fit"] == "fits");
    CHECK(has_note(back, "against the substitute's stated maximum (3.1 mm)"));
}

// C14: an original that states only a generic package string with no size ("4-SMD, No Lead")
// states no land under N1b, so no candidate is capped for footprint. EPSON FA-20H
// 24.0000MF15Y-W3 ("4-SMD, No Lead", no dimensions) capped ABM10N-24.0000MHZ-12-D1G-T3
// ("2520 4-SMD", 2.5 x 2.0 mm) at minor_review while ECS-240-12-36Q-CWY-TR (the same generic
// string, no dimensions) was drop_in (Qarlos r36, seed 37122478). Values as on the shard rows.
namespace night_c_c14 {
json xtal(const char* mpn, const char* cc) {
    return json{{"mpn", mpn}, {"subtype", "oscillator"}, {"technology", "quartzCrystal"},
                {"frequency", 24e6}, {"load_capacitance_pF", 12.0}, {"esr", 80.0},
                {"mode", "fundamental"}, {"output_type", "none"}, {"tolerance_ppm", 10.0},
                {"stability_ppm", 15.0}, {"temp_min_C", -30.0}, {"temp_max_C", 85.0},
                {"case_code", cc}};
}
}  // namespace night_c_c14

TEST_CASE("owner 2026-11-21 C14: a generic package with no size states no land under N1b",
          "[qarlos-night-c-c14]") {
    using namespace night_c_c14;
    const json orig = xtal("FA-20H 24.0000MF15Y-W3", "4-SMD, No Lead");
    json abm = with_status(xtal("ABM10N-24.0000MHZ-12-D1G-T3", "2520 4-SMD"), "production");
    abm["length_m"] = 0.0025;
    abm["width_m"] = 0.002;
    const json ecs = with_status(xtal("ECS-240-12-36Q-CWY-TR", "4-SMD, No Lead"), "production");
    auto r = kelvin::crossref::cross_reference("timeBase", orig, json::array({abm, ecs}));
    const json* a = cand_by_mpn(r, "ABM10N-24.0000MHZ-12-D1G-T3");
    const json* e = cand_by_mpn(r, "ECS-240-12-36Q-CWY-TR");
    REQUIRE((a && e));
    INFO("ABM10N " << a->value("grade", "") << " / ECS-240 " << e->value("grade", ""));
    CHECK(verdict_of(*a, "footprint") == "unverified");
    CHECK(a->value("footprint", "") == "unknown");
    CHECK(a->value("grade", "") == "drop_in");
    CHECK(e->value("grade", "") == "drop_in");
    // Still penalised for the unknown fit.
    CHECK(a->value("penalty", 0.0) >= kelvin::crossref::kUnknownDimPenalty);
    // The generic string still decides the mount (smd on both): nothing else is unverified.
    CHECK(verdict_of(*a, "mounting") != "unverified");
}

// Owner 2026-11-21: Littelfuse's TP5.0SMDJ / TP8.0SMDJ series decode their polarity with the
// SMDJ grade rule ("CA" bidirectional, "A" unidirectional). None of the 86 TAS records states
// electrical.polarity, so TP8.0SMDJ300CA (bi) against a uni 5.0SMDJ300A was only UNVERIFIED.
TEST_CASE("owner 2026-11-21: TP5.0SMDJ / TP8.0SMDJ polarity decodes",
          "[qarlos-night-c-tpsmdj]") {
    using kelvin::crossref::TvsPolarity;
    using kelvin::crossref::tvs_polarity_from_mpn;
    CHECK(tvs_polarity_from_mpn("TP8.0SMDJ300CA") == TvsPolarity::Bi);
    CHECK(tvs_polarity_from_mpn("TP5.0SMDJ300CA") == TvsPolarity::Bi);
    CHECK(tvs_polarity_from_mpn("TP5.0SMDJ300A") == TvsPolarity::Uni);
    CHECK(tvs_polarity_from_mpn("TP5.0SMDJ10CAS") == TvsPolarity::Bi);
    CHECK(tvs_polarity_from_mpn("TP5.0SMDJ10AS") == TvsPolarity::Uni);

    json orig = tvs("TP8.0SMDJ300CA", 300.0);
    json uni = with_status(tvs("5.0SMDJ300A", 300.0), "production");
    auto r = kelvin::crossref::cross_reference("diode", orig, json::array({uni}));
    const json& c = r["candidates"][0];
    CHECK(verdict_of(c, "polarity") == "fail");
    CHECK(has_note(c, "unidirectional substitute for a bidirectional original"));
    CHECK(has_note(c, "the original decoded from its part number"));

    // The record's own electrical.polarity is read first; the decode only fills silence.
    orig["tvs_polarity"] = "bidirectional";
    auto r2 = kelvin::crossref::cross_reference("diode", orig, json::array({uni}));
    CHECK(verdict_of(r2["candidates"][0], "polarity") == "fail");
    CHECK(has_note(r2["candidates"][0], "the original stated by its record"));
    // A record contradicting the decode is read neither way (the existing rule).
    orig["tvs_polarity"] = "unidirectional";
    auto r3 = kelvin::crossref::cross_reference("diode", orig, json::array({uni}));
    CHECK(verdict_of(r3["candidates"][0], "polarity") == "unverified");
    CHECK(has_note(r3["candidates"][0], "contradicts"));
}

// ABT #2624 (owner 2026-11-29, "SMD<->THT is a FAIL"): a STATED SMD <-> through-hole change is a
// mount FAIL in every family, diodes and MOSFETs included; an unstated mount on either side stays
// UNVERIFIED. Diodes were off the mount gate altogether (series-specific package strings), which
// also discarded the mount the record STATES, so an smt original and a tht substitute compared as
// the same mount. Verbatim live records (tests/fixtures/qarlos_2624_diode_mount.ndjson): Vishay
// SS34 (smt, DO-214AA), Vishay SK34 (smt, DO-214AA), Vishay 1N5822 (tht, DO-201AD) and Taiwan
// Semiconductor 1N5822 (no assemblyType on record), all 40 V / 3 A schottkys.
TEST_CASE("ABT #2624: a stated SMD <-> through-hole change is a mount FAIL for diodes",
          "[qarlos][crossref][diode][abt2624]") {
    auto sh = kelvin::build_diode_shard(std::string(KELVIN_TEST_DIR) +
                                        "/fixtures/qarlos_2624_diode_mount.ndjson");
    const json rows = kelvin::browse::browse_rows(sh, json{{"limit", 10}})["rows"];
    auto spec = [&](const std::string& mpn, const std::string& mfr) {
        for (const auto& x : rows)
            if (x["mpn"] == mpn && x.value("manufacturer", "") == mfr) return diode_spec(x);
        FAIL("fixture row missing: " << mpn << " / " << mfr);
        return json();
    };
    const json ss34 = spec("SS34", "Vishay"), sk34 = spec("SK34", "Vishay"),
               n5822_tht = spec("1N5822", "Vishay"),
               n5822_unstated = spec("1N5822", "Taiwan Semiconductor");
    // Premise: the mounts are the records' own statements.
    REQUIRE(ss34["mount"] == "smt");
    REQUIRE(sk34["mount"] == "smt");
    REQUIRE(n5822_tht["mount"] == "tht");
    REQUIRE(n5822_unstated["mount"] == "");
    // One candidate per call: two records share the MPN 1N5822, and a spec carries no maker.
    auto one = [](const json& orig, const json& cand) {
        const json r = kelvin::crossref::cross_reference("diode", orig, json::array({cand}));
        REQUIRE(r["candidates"].size() == 1);
        return r["candidates"][0];
    };
    // SMD original: the stated through-hole part is a mount FAIL (no substitute); the stated
    // same-mount part is not, and the unstated one is UNVERIFIED.
    const json tht = one(ss34, n5822_tht);
    CHECK(verdict_of(tht, "mounting") == "fail");
    CHECK(tht["status"] == "no_substitute");
    const json same = one(ss34, sk34);
    CHECK(verdict_of(same, "mounting") != "fail");
    CHECK(same["status"] != "no_substitute");
    CHECK(verdict_of(one(ss34, n5822_unstated), "mounting") == "unverified");
    // Through-hole original: the stated SMD parts are a mount FAIL the other way round.
    const json r2 =
        kelvin::crossref::cross_reference("diode", n5822_tht, json::array({ss34, sk34}));
    REQUIRE(r2["candidates"].size() == 2);
    for (const auto& c : r2["candidates"]) {
        CHECK(verdict_of(c, "mounting") == "fail");
        CHECK(c["status"] == "no_substitute");
    }
}

// ABT #2625 (owner 2026-11-29, "Zener: Vz rules, no vrrm"): a zener's breakdown nominal is
// stored as vrrm_rated, so the 'vrrm' rating row compared the same Vz again and its PASS granted
// drop_in while zener_voltage was UNVERIFIED. For a zener original the 'vrrm' row is not graded;
// every UNVERIFIED Vz caps the grade below drop_in, and a nominal-only Vz is UNVERIFIED (a
// nominal is not a window). A zener SUBSTITUTE's vrrm slot holds its Vz, not a Vrrm, so it is
// read as unstated against a non-zener original. Verbatim live records
// (tests/fixtures/qarlos_2625_zener_vz.ndjson; the non-zener original is Taiwan Semiconductor
// 1N5822 from tests/fixtures/qarlos_2624_diode_mount.ndjson).
TEST_CASE("ABT #2625: a zener is graded on Vz alone and an unverified Vz is never drop_in",
          "[qarlos][crossref][diode][zener][abt2625]") {
    auto rows_of = [](const char* f) {
        auto sh = kelvin::build_diode_shard(std::string(KELVIN_TEST_DIR) + "/fixtures/" + f);
        return kelvin::browse::browse_rows(sh, json{{"limit", 10}})["rows"];
    };
    const json zrows = rows_of("qarlos_2625_zener_vz.ndjson");
    const json mrows = rows_of("qarlos_2624_diode_mount.ndjson");
    auto spec = [](const json& rows, const std::string& mpn, const std::string& mfr) {
        for (const auto& x : rows)
            if (x["mpn"] == mpn && x.value("manufacturer", "") == mfr) return diode_spec(x);
        FAIL("fixture row missing: " << mpn << " / " << mfr);
        return json();
    };
    auto one = [](const json& orig, const json& cand) {
        const json r = kelvin::crossref::cross_reference("diode", orig, json::array({cand}));
        REQUIRE(r["candidates"].size() == 1);
        return r["candidates"][0];
    };
    // 1. The reported case: BZT52H-A4V7-QX states a 4.65-4.75 V band; the Taiwan Semiconductor
    //    BZT52C4V7 / BZT52B4V7 state a 4.7 V nominal only, at the same 5 mA.
    const json a4v7 = spec(zrows, "BZT52H-A4V7-QX", "Nexperia");
    REQUIRE(a4v7["technology"] == "zener");
    REQUIRE(a4v7["vz_min_V"].is_number());
    REQUIRE(a4v7["vz_max_V"].is_number());
    for (const char* mpn : {"BZT52C4V7", "BZT52B4V7"}) {
        const json cand = spec(zrows, mpn, "Taiwan Semiconductor");
        REQUIRE(cand["vz_min_V"].is_null());
        REQUIRE(cand["vrrm"] == a4v7["vrrm"]);  // premise: the Vz number sits in the vrrm slot
        const json c = one(a4v7, cand);
        INFO(mpn);
        CHECK(verdict_of(c, "zener_voltage") == "unverified");
        CHECK(verdict_of(c, "vrrm") == "");  // no Vz-as-Vrrm row
        CHECK(c["grade"] != "drop_in");
        CHECK(c["status"] != "recommended");
    }
    // 2. DDZ33DSF states a 32.3 V nominal and no window; Vishay PLZ33D-G3/H states a
    //    31.49-33.11 V band around the same 32.3 V, at the same 5 mA. Nothing guarantees the
    //    original's window, so Vz is UNVERIFIED and the grade is not drop_in.
    const json ddz = spec(zrows, "DDZ33DSF", "Diodes Inc.");
    REQUIRE(ddz["vz_min_V"].is_null());
    REQUIRE(ddz["vz_max_V"].is_null());
    const json plz = one(ddz, spec(zrows, "PLZ33D-G3/H", "Vishay"));
    CHECK(verdict_of(plz, "zener_voltage") == "unverified");
    CHECK(verdict_of(plz, "vrrm") == "");
    CHECK(plz["grade"] != "drop_in");
    // 3. A zener offered for a non-zener original (Taiwan Semiconductor 1N5822, a 40 V
    //    schottky): onsemi MMSZ43T1G's 43 V in the vrrm slot is its Vz, not a reverse rating, so
    //    the original's Vrrm is UNVERIFIED, never a PASS on the Vz number.
    const json sch = spec(mrows, "1N5822", "Taiwan Semiconductor");
    REQUIRE(sch["technology"] != "zener");
    REQUIRE(sch["vrrm"].is_number());
    const json mmsz = spec(zrows, "MMSZ43T1G", "onsemi");
    REQUIRE(mmsz["technology"] == "zener");
    REQUIRE(mmsz["vrrm"].get<double>() > sch["vrrm"].get<double>());
    const json z = one(sch, mmsz);
    CHECK(verdict_of(z, "vrrm") == "unverified");
    CHECK(z["grade"] != "drop_in");
}

// ABT #2683 (owner 2026-11-30): Littelfuse / Vishay TPSMA, TPSMB, TPSMC and TPSMD decode their
// polarity with the SMxJ grade rule ("CA" bidirectional, "A" unidirectional); 2 of the 682 live
// records state electrical.polarity. Verbatim live records
// (tests/fixtures/qarlos_2683_tvs_tpsm.ndjson): Littelfuse TPSMC47CA / TPSMC47A, Vishay
// 1.5SMC47A-E3/57T / 1.5SMC47CA-E3/57T.
TEST_CASE("ABT #2683: TPSMA / TPSMB / TPSMC / TPSMD polarity decodes",
          "[qarlos][crossref][diode][abt2683]") {
    using kelvin::crossref::TvsPolarity;
    using kelvin::crossref::tvs_polarity_from_mpn;
    CHECK(tvs_polarity_from_mpn("TPSMC47CA") == TvsPolarity::Bi);
    CHECK(tvs_polarity_from_mpn("TPSMC47A") == TvsPolarity::Uni);
    CHECK(tvs_polarity_from_mpn("TPSMA100CA-EVR") == TvsPolarity::Bi);
    CHECK(tvs_polarity_from_mpn("TPSMA10AHE3_B/H") == TvsPolarity::Uni);
    CHECK(tvs_polarity_from_mpn("TPSMB10CA-VR") == TvsPolarity::Bi);
    CHECK(tvs_polarity_from_mpn("TPSMD10A") == TvsPolarity::Uni);
    CHECK(tvs_polarity_from_mpn("TPSMD10CA") == TvsPolarity::Bi);
    // TPSMA6L (a letter after the standoff code) is not read.
    CHECK(tvs_polarity_from_mpn("TPSMA6L9.0CA") == TvsPolarity::Unknown);
    CHECK(tvs_polarity_from_mpn("TPSMA6L10A") == TvsPolarity::Unknown);

    auto sh = kelvin::build_diode_shard(std::string(KELVIN_TEST_DIR) +
                                        "/fixtures/qarlos_2683_tvs_tpsm.ndjson");
    const json rows = kelvin::browse::browse_rows(sh, json{{"limit", 10}})["rows"];
    // The spec as crossref.js builds it, with the record's own polarity (empty when unstated).
    auto spec = [&](const std::string& mpn) {
        for (const auto& x : rows)
            if (x["mpn"] == mpn) {
                json s = diode_spec(x);
                const std::string p = x.value("tvs_polarity", "");
                s["tvs_polarity"] = p.empty() ? json(nullptr) : json(p);
                return s;
            }
        FAIL("fixture row missing: " << mpn);
        return json();
    };
    const json bi_orig = spec("TPSMC47CA"), uni_orig = spec("TPSMC47A");
    const json uni = spec("1.5SMC47A-E3/57T"), bi = spec("1.5SMC47CA-E3/57T");
    // Premise: no record states its polarity; the part numbers are all there is.
    for (const json* s : {&bi_orig, &uni_orig, &uni, &bi}) REQUIRE((*s)["tvs_polarity"].is_null());
    auto one = [](const json& o, const json& c) {
        const json r = kelvin::crossref::cross_reference("diode", o, json::array({c}));
        REQUIRE(r["candidates"].size() == 1);
        return r["candidates"][0];
    };
    // Bidirectional original: the uni substitute FAILS polarity, the bi one passes.
    const json u = one(bi_orig, uni);
    CHECK(verdict_of(u, "polarity") == "fail");
    CHECK(has_note(u, "unidirectional substitute for a bidirectional original (the original "
                      "decoded from its part number"));
    CHECK(verdict_of(one(bi_orig, bi), "polarity") == "pass");
    // Unidirectional original: the other way round.
    CHECK(verdict_of(one(uni_orig, uni), "polarity") == "pass");
    CHECK(verdict_of(one(uni_orig, bi), "polarity") == "fail");
    // Ranked together, the uni part sits below the bi one for the bi original.
    const json r = kelvin::crossref::cross_reference("diode", bi_orig, json::array({uni, bi}));
    REQUIRE(r["candidates"].size() == 2);
    CHECK(r["candidates"][0]["mpn"] == "1.5SMC47CA-E3/57T");
}


// ABT #2649 (owner decision 2026-11-30): the missing-junction-capacitance consequence (original
// states Cj, substitute does not: FAIL penalty, capped at major_review) is skipped for POWER
// diodes only. A Schottky original counts as power only when its own rated If(AV) is stated and
// above 0.5 A (kDiodeCjPowerSchottkyMinIfAvg); at or below it (BAS70JW, md10) the cap stays.
// Verbatim live records (tests/fixtures/qarlos_2649_diode_cj_tech.ndjson).
namespace {
json abt2649_spec(const std::string& mpn) {
    static const json rows = [] {
        auto sh = kelvin::build_diode_shard(std::string(KELVIN_TEST_DIR) +
                                            "/fixtures/qarlos_2649_diode_cj_tech.ndjson");
        return kelvin::browse::browse_rows(sh, json{{"limit", 100}})["rows"];
    }();
    for (const auto& x : rows)
        if (x["mpn"] == mpn) return diode_spec(x);
    FAIL("fixture row missing: " << mpn);
    return json();
}
}  // namespace

// The Qarlos case (seed 95939696): Central CMSH1-20M (20 V / 1 A Schottky, SMA, Cj 42 pF) against
// Vishay SS12 (same SMA land, no Cj on record) and the onsemi SOD-123FL Schottkys SS19FA /
// S110FA / S110FP / S115FA / S115FP (Cj stated, different land, Vrrm 4.5-7.5x).
TEST_CASE("ABT #2649: a 1 A Schottky original does not cap a substitute's missing Cj",
          "[qarlos][crossref][diode][abt2649]") {
    const json orig = abt2649_spec("CMSH1-20M");
    const json ss12 = abt2649_spec("SS12");
    // Premise: a Schottky original rated above 0.5 A stating Cj; a same-land substitute
    // whose record states none.
    REQUIRE(orig["technology"] == "schottky");
    REQUIRE(orig["if_avg"].get<double>() > 0.5);
    REQUIRE(orig["junction_capacitance"].is_number());
    REQUIRE(ss12["junction_capacitance"].is_null());
    json cands = json::array({ss12});
    for (const char* m : {"SS19FA", "S110FA", "S110FP", "S115FA", "S115FP"}) {
        cands.push_back(abt2649_spec(m));
        REQUIRE(cands.back()["junction_capacitance"].is_number());
    }
    const json r = kelvin::crossref::cross_reference("diode", orig, cands);
    REQUIRE(r["candidates"].size() == 6);
    const json& top = r["candidates"][0];
    CHECK(top["mpn"] == "SS12");
    CHECK(verdict_of(top, "junction_capacitance") == "unverified");
    CHECK(top["grade"] != "major_review");
    CHECK(top["penalty"].get<double>() < 1.0);
    CHECK(has_note(top, "the original states 42 pF; a secondary rating for a schottky original"));
}

// Both sides of the 0.5 A threshold against ONE substitute on the same SOD-123F land: Nexperia
// PMEG2010AEH-Q (20 V / 1 A Schottky, no Cj on record). PMEG2010AEH (1 A, Cj 70 pF) is a power
// Schottky: noted only. PMEG2005EH (0.5 A, Cj 80 pF) is at the threshold: the cap stays.
TEST_CASE("ABT #2649: a Schottky original at or below 0.5 A If(AV) keeps the missing-Cj cap",
          "[qarlos][crossref][diode][abt2649]") {
    const json sub = abt2649_spec("PMEG2010AEH-Q");
    REQUIRE(sub["junction_capacitance"].is_null());

    const json above = abt2649_spec("PMEG2010AEH");
    REQUIRE(above["technology"] == "schottky");
    REQUIRE(above["if_avg"].get<double>() > 0.5);
    REQUIRE(above["junction_capacitance"].is_number());
    const json ra = kelvin::crossref::cross_reference("diode", above, json::array({sub}));
    REQUIRE(ra["candidates"].size() == 1);
    const json& ca = ra["candidates"][0];
    CHECK(verdict_of(ca, "junction_capacitance") == "unverified");
    CHECK(ca["grade"] != "major_review");
    CHECK(ca["penalty"].get<double>() < 1.0);
    CHECK(has_note(ca, "the original states 70 pF; a secondary rating for a schottky original"));

    const json at = abt2649_spec("PMEG2005EH");
    REQUIRE(at["technology"] == "schottky");
    REQUIRE(at["if_avg"].get<double>() == 0.5);
    REQUIRE(at["junction_capacitance"].is_number());
    const json rb = kelvin::crossref::cross_reference("diode", at, json::array({sub}));
    REQUIRE(rb["candidates"].size() == 1);
    const json& cb = rb["candidates"][0];
    CHECK(verdict_of(cb, "junction_capacitance") == "unverified");
    CHECK(cb["grade"] == "major_review");
    CHECK(cb["penalty"].get<double>() >= 3.0);
    CHECK(has_note(cb, "the original states 80 pF; confirm it from the datasheet before this swap"));
}
