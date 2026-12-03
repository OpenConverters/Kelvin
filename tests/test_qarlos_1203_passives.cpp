// Passive / timing / diode cross-reference fixes from the Qarlos audit of 2026-12-03 (ABT #2831,
// #2782 / #2785, #2776, #2807, #2808, #2824, #2844, #2873). Every case runs on REAL catalogue records,
// copied verbatim from the 2026-12-03 public data into tests/fixtures/qarlos_28xx_*.ndjson:
// extracted into a shard, written and read back (the shard format), browsed with curves (the
// row the web receives), turned into the ranker spec the way web/src/crossref.js builds it, and
// ranked.
#include <cmath>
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
std::string fixture_path(const std::string& f) {
    return std::string(KELVIN_TEST_DIR) + "/fixtures/" + f;
}
std::string tmp_path(const std::string& f) {
    return (std::filesystem::temp_directory_path() /
            (std::to_string(static_cast<long>(::getpid())) + "_" + f))
        .string();
}

json nz(const json& v) { return v.is_number() && v.get<double>() > 0 ? v : json(nullptr); }
json raw(const json& r, const char* k) {
    return r.contains(k) && !r[k].is_null() ? r[k] : json(nullptr);
}
json num_at(const json& r, const char* k) { return r.contains(k) ? nz(r[k]) : json(nullptr); }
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

// web/src/crossref.js XREF capacitor spec().
json capacitor_spec(const json& r) {
    json s = base(r);
    s["value_si"] = num_at(r, "capacitance");
    s["voltage"] = num_at(r, "v_rated");
    s["esr"] = num_at(r, "esr");
    s["ripple_current"] = num_at(r, "ripple_current_rms");
    s["technology"] = r.value("technology", "");
    s["dielectric_code"] = r.value("dielectric_code", "");
    s["family"] = r.value("family", "");
    s["voltage_ac"] = num_at(r, "v_rated_ac");
    s["esr_frequency"] = num_at(r, "esr_frequency");
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["ripple_current_frequency"] = num_at(r, "ripple_current_frequency");
    s["ripple_current_temperature"] = raw(r, "ripple_current_temperature");
    s["safety_class"] = str_or_null(r, "safety_class");
    for (const char* k : {"esr_curve", "impedance_curve", "capacitance_frequency_curve",
                          "esl_curve", "capacitance_bias_curve", "ripple_f_curve",
                          "ripple_t_curve"})
        s[k] = raw(r, k);
    s["esr_from_curve"] = r.value("esr_from_curve", false);
    s["capacitance_min"] = num_at(r, "capacitance_min");
    s["capacitance_max"] = num_at(r, "capacitance_max");
    s["lead_form"] = str_or_null(r, "lead_form");
    s["qualified_spec"] = str_or_null(r, "qualified_spec");
    s["qualified_grade"] = str_or_null(r, "qualified_grade");
    s["qualified_failure_rate"] = raw(r, "qualified_failure_rate");
    s["height_max"] = num_at(r, "height_max");
    s["endurance_h"] = num_at(r, "lifetime_endurance");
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

// web/src/crossref.js XREF timing spec().
json timing_spec(const json& r) {
    json s = base(r);
    s["subtype"] = r.value("device_type", "");
    s["technology"] = r.value("technology", "");
    s["device_type"] = r.value("device_type", "");
    s["frequency"] = num_at(r, "frequency");
    s["frequency_range_min"] = num_at(r, "frequency_min");
    s["frequency_range_max"] = num_at(r, "frequency_max");
    s["load_capacitance"] = num_at(r, "load_capacitance");
    s["load_capacitance_pF"] = r.contains("load_capacitance") && r["load_capacitance"].is_number()
                                   ? json(r["load_capacitance"].get<double>() * 1e12)
                                   : json(nullptr);
    s["built_in_capacitance"] = num_at(r, "built_in_capacitance");
    s["esr"] = num_at(r, "esr");
    s["output_type"] = str_or_null(r, "output_type");
    s["mode"] = str_or_null(r, "mode");
    s["enable_function"] = str_or_null(r, "enable_function");
    s["supply_min_V"] = num_at(r, "vsupply_min");
    s["supply_max_V"] = num_at(r, "vsupply_max");
    s["current_consumption"] = num_at(r, "current_consumption");
    s["tolerance_ppm"] = r.contains("frequency_tolerance") && r["frequency_tolerance"].is_number()
                             ? json(r["frequency_tolerance"].get<double>() * 1e6)
                             : json(nullptr);
    s["stability_ppm"] = r.contains("frequency_stability") && r["frequency_stability"].is_number()
                             ? json(r["frequency_stability"].get<double>() * 1e6)
                             : json(nullptr);
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    return s;
}

// web/src/crossref.js XREF diode spec().
json diode_spec(const json& r) {
    json s = base(r);
    s["vrrm"] = num_at(r, "vrrm_rated");
    s["if_avg"] = num_at(r, "if_avg_rated");
    s["vf"] = num_at(r, "vf_typ");
    s["power_dissipation"] = num_at(r, "power_dissipation");
    s["qrr"] = raw(r, "qrr");
    s["trr"] = raw(r, "trr");
    s["technology"] = r.value("technology", "");
    s["die_configuration"] = str_or_null(r, "die_configuration");
    s["internal_connection"] = str_or_null(r, "internal_connection");
    s["number_of_elements"] = num_at(r, "number_of_elements");
    s["vz_min_V"] = num_at(r, "vz_min");
    s["vz_max_V"] = num_at(r, "vz_max");
    s["vz_tolerance_pct"] = r.contains("vz_tolerance") && r["vz_tolerance"].is_number()
                                ? json(r["vz_tolerance"].get<double>() * 100)
                                : json(nullptr);
    for (const char* k : {"clamping_voltage", "clamping_current", "peak_pulse_power",
                          "peak_pulse_current", "junction_capacitance"})
        s[k] = num_at(r, k);
    s["junction_capacitance_vr"] = raw(r, "junction_capacitance_vr");
    s["vf_test_current"] = num_at(r, "vf_test_current");
    for (const char* k : {"vf_curve", "ir_curve", "cj_curve"}) s[k] = raw(r, k);
    for (const char* k : {"clamping_waveform", "peak_pulse_power_waveform",
                          "peak_pulse_current_waveform"})
        s[k] = r.value(k, "");
    s["tvs_polarity"] = str_or_null(r, "tvs_polarity");
    s["vz_test_current"] = num_at(r, "vz_test_current");
    s["surge_current"] = num_at(r, "surge_current");
    s["tj_max"] = raw(r, "tj_max");
    s["qualification"] = r.value("qualification", "");
    return s;
}

// mpn -> browse row (with curves), from a shard written to disk and read back.
template <class Build, class Read>
std::map<std::string, json> rows_of(const std::string& fixture, Build build, Read read) {
    const std::string out = tmp_path("kelvin_test_1203_" + fixture + ".kidx");
    kelvin::write_shard(out, build(fixture_path(fixture)));
    const auto sh = read(out);
    std::map<std::string, json> m;
    const json b = kelvin::browse::browse_rows(sh, json{{"limit", 200}, {"curves", true}});
    for (const auto& r : b.at("rows")) m[r.at("mpn").get<std::string>()] = r;
    std::filesystem::remove(out);
    return m;
}
const json& row(const std::map<std::string, json>& rows, const std::string& mpn) {
    auto it = rows.find(mpn);
    if (it == rows.end()) throw std::runtime_error("fixture row missing: " + mpn);
    return it->second;
}
std::map<std::string, json> capacitor_rows(const std::string& f) {
    return rows_of(f, [](const std::string& p) { return kelvin::build_capacitor_shard(p); },
                   [](const std::string& p) { return kelvin::read_capacitor_shard(p); });
}
std::map<std::string, json> resistor_rows(const std::string& f) {
    return rows_of(f, [](const std::string& p) { return kelvin::build_resistor_shard(p); },
                   [](const std::string& p) { return kelvin::read_resistor_shard(p); });
}
std::map<std::string, json> timing_rows(const std::string& f) {
    return rows_of(f, [](const std::string& p) { return kelvin::build_timing_shard(p); },
                   [](const std::string& p) { return kelvin::read_timing_shard(p); });
}
std::map<std::string, json> diode_rows(const std::string& f) {
    return rows_of(f, [](const std::string& p) { return kelvin::build_diode_shard(p); },
                   [](const std::string& p) { return kelvin::read_diode_shard(p); });
}

const json& only_cand(const json& result, const std::string& mpn) {
    for (const auto& c : result.at("candidates"))
        if (c.value("mpn", "") == mpn) return c;
    throw std::runtime_error("candidate missing: " + mpn);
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

// ABT #2831: Walsin WF12P5R76FTLJ writes its case "1206(3216)" (3.1 x 1.6 mm), Panasonic
// ERJUP8F5R76V "1206" (3.2 x 1.6 mm). The same-chip-code allowance compared the bare
// normalised strings ("12063216" vs "1206") and called the 3.2 % longer drawing one case size
// larger.
TEST_CASE("ABT #2831: a '1206(3216)' original and a '1206' substitute are the same chip code",
          "[qarlos][crossref][resistor][footprint][abt2831]") {
    const auto rows = resistor_rows("qarlos_2831_resistor_1206_3216.ndjson");
    REQUIRE(row(rows, "WF12P5R76FTLJ").value("caseCode", "") == "1206(3216)");
    REQUIRE(row(rows, "ERJUP8F5R76V").value("caseCode", "") == "1206");
    const json r = kelvin::crossref::cross_reference(
        "resistor", resistor_spec(row(rows, "WF12P5R76FTLJ")),
        json::array({resistor_spec(row(rows, "ERJUP8F5R76V"))}));
    const json& c = only_cand(r, "ERJUP8F5R76V");
    INFO(notes_of(c));
    CHECK(c.value("footprint", "") == "fits");
    CHECK(verdict_of(c, "footprint") == "pass");
    CHECK_FALSE(has_note(c, "one case size larger"));
}

// ABT #2782 / #2785: a capacitor's gross over-voltage note promised "more capacitance" for
// candidates whose stated capacitance equals the original's (value: pass).
TEST_CASE("ABT #2782: a capacitor's over-voltage note makes no capacitance claim",
          "[qarlos][crossref][capacitor][abt2782]") {
    const auto rows = capacitor_rows("qarlos_2782_capacitor_over_voltage.ndjson");
    for (const auto& [o, s] : {std::pair<const char*, const char*>{"C0805X220M3HAC7800",
                                                                   "DK11XEA220K86HAH01"},
                               {"C1210X123F5JAC7800", "C3225C0G3A123J250AC"}}) {
        const json r = kelvin::crossref::cross_reference(
            "capacitor", capacitor_spec(row(rows, o)), json::array({capacitor_spec(row(rows, s))}));
        const json& c = only_cand(r, s);
        INFO(o << " -> " << s << " " << notes_of(c));
        // Premise: equal capacitance, and the gross over-rating note fires.
        CHECK(verdict_of(c, "value") == "pass");
        REQUIRE(has_note(c, "far above what the original is rated for"));
        CHECK(has_note(c, "a bigger body and higher cost are likely"));
        CHECK_FALSE(has_note(c, "more capacitance"));
    }
}

// ABT #2776: Cornell Dubilier 330R123U016HS2 quotes 0.0097 ohm at 20 kHz and carries an ESR
// curve from 120 Hz (0.0176 ohm); Vishay MAL215815123E3 / MAL215825123E3 quote 0.056 / 0.059
// ohm at 100 Hz. 100 Hz and 120 Hz are one basis (owner 2026-11-09), so the original's curve
// is read at its 120 Hz point: a 3.2x / 3.4x ESR, FAIL, not "not directly comparable".
TEST_CASE("ABT #2776: a 100 Hz ESR is compared against the original's curve at 120 Hz",
          "[qarlos][crossref][capacitor][abt2776]") {
    const auto rows = capacitor_rows("qarlos_2776_capacitor_esr_mains.ndjson");
    const json& orig = row(rows, "330R123U016HS2");
    REQUIRE(orig.contains("esr_curve"));
    REQUIRE(orig["esr_curve"].is_object());
    for (const char* s : {"MAL215815123E3", "MAL215825123E3"}) {
        REQUIRE(row(rows, s).value("esr_frequency", 0.0) == 100.0);
        const json r = kelvin::crossref::cross_reference(
            "capacitor", capacitor_spec(orig), json::array({capacitor_spec(row(rows, s))}));
        const json& c = only_cand(r, s);
        INFO(s << " " << notes_of(c));
        CHECK(verdict_of(c, "esr") == "fail");
        CHECK(verdict_of(c, "esr_basis").empty());
        CHECK(has_note(c, "at its 120 Hz point, the same mains basis"));
        CHECK_FALSE(has_note(c, "not directly comparable; confirm the substitute's ESR"));
    }
}

// ABT #2807: KOA RN73R2ATTE2431B50 and YAGEO RT0805BRB072K43L both state 150 V; the FAIL is
// the power-limited sqrt(P x R) (17.4 V against 24.6 V). The note headlined "lower maximum
// working voltage ... 150 V against the original's 150 V".
TEST_CASE("ABT #2807: equal maximum voltages with a lower sqrt(P x R) are named as such",
          "[qarlos][crossref][resistor][abt2807]") {
    const auto rows = resistor_rows("qarlos_2807_resistor_working_voltage.ndjson");
    const json r = kelvin::crossref::cross_reference(
        "resistor", resistor_spec(row(rows, "RN73R2ATTE2431B50")),
        json::array({resistor_spec(row(rows, "RT0805BRB072K43L"))}));
    const json& c = only_cand(r, "RT0805BRB072K43L");
    INFO(notes_of(c));
    REQUIRE(verdict_of(c, "max_voltage_V") == "fail");
    CHECK_FALSE(has_note(c, "lower maximum working voltage"));
    CHECK(has_note(c, "lower power-limited working voltage: the maximum voltage is 150 V against "
                      "the original's 150 V, not lower"));
}

// ABT #2807 (owner 2026-12-03): both records state a derating curve, so sqrt(P x R) takes
// each part's power at the ORIGINAL's 85 degC rating temperature: RT0805BRB072K43L's curve
// (-55 / 70 / 155 degC -> 100 / 100 / 0 %) gives 0.125 x 70/85 = 0.103 W there, so 15.8 V
// against the original's 24.6 V (was 17.4 V, its 0.125 W nameplate at 70 degC).
TEST_CASE("ABT #2807: the working voltage is compared at the original's rating temperature",
          "[qarlos][crossref][resistor][abt2807][abt2807-basis]") {
    const auto rows = resistor_rows("qarlos_2807_resistor_working_voltage.ndjson");
    const json o = resistor_spec(row(rows, "RN73R2ATTE2431B50"));
    const json s = resistor_spec(row(rows, "RT0805BRB072K43L"));
    REQUIRE(o["derating_temperature"].is_array());
    REQUIRE(s["derating_temperature"].is_array());
    const json r = kelvin::crossref::cross_reference("resistor", o, json::array({s}));
    const json& c = only_cand(r, "RT0805BRB072K43L");
    INFO(notes_of(c));
    REQUIRE(verdict_of(c, "max_voltage_V") == "fail");
    CHECK(has_note(c, "from each part's derating curve at the original's +85 degC rating "
                      "temperature (the substitute carries 0.103 W there, the original 0.25 W)"));
    CHECK(has_note(c, "is 15.8"));
    CHECK(has_note(c, " V against the original's 24.648 V, from each part's derating curve"));
    // Without a curve on the substitute's side: the nameplate ratings, as before.
    json s_nc = s;
    s_nc["derating_temperature"] = nullptr;
    s_nc["derating_amplitude"] = nullptr;
    const json r2 = kelvin::crossref::cross_reference("resistor", o, json::array({s_nc}));
    const json& c2 = only_cand(r2, "RT0805BRB072K43L");
    INFO(notes_of(c2));
    CHECK(has_note(c2, "from the nameplate power ratings (the substitute's power rated at +70 "
                       "degC, the original's at +85 degC)"));
    CHECK(has_note(c2, "is 17.428 V against the original's 24.648 V, from the nameplate"));
}

// ABT #2808: Vishay CDR31BX472BKURAJ states its chip thickness only as a maximum (1.3 mm);
// KEMET CEU4J2X7R2A472K125AE is 1.25 mm nominal, up to 1.5 mm. The maximum was lost in
// extraction and the 1.25 mm nominal passed against the 1.3 mm ceiling.
TEST_CASE("ABT #2808: a maximum-only original height is held against the substitute's maximum",
          "[qarlos][crossref][capacitor][views][abt2808]") {
    const auto rows = capacitor_rows("qarlos_2808_capacitor_height_max.ndjson");
    const json& orig = row(rows, "CDR31BX472BKURAJ");
    const json& sub = row(rows, "CEU4J2X7R2A472K125AE");
    CHECK(orig.value("heightM", 0.0) == 0.0013);
    CHECK(orig.value("height_max", 0.0) == 0.0013);
    CHECK(sub.value("height_max", 0.0) == 0.0015);
    const json r = kelvin::crossref::cross_reference(
        "capacitor", capacitor_spec(orig), json::array({capacitor_spec(sub)}));
    const json& c = only_cand(r, "CEU4J2X7R2A472K125AE");
    INFO(notes_of(c));
    CHECK(verdict_of(c, "height") == "warn");
    CHECK(has_note(c, "height compared maximum against maximum"));
}

// ABT #2844: Suntsu SXT11410EE38-27.120M states no case string, only 1.6 x 1.2 mm; Abracon
// ABM12N "1612 4-SMD". The same-body note printed the original's empty case string as "()".
TEST_CASE("ABT #2844: the same-body note names the stated dimensions when there is no case string",
          "[qarlos][crossref][timing][footprint][abt2844]") {
    const auto rows = timing_rows("qarlos_2844_timing_body_dims.ndjson");
    REQUIRE(row(rows, "SXT11410EE38-27.120M").value("caseCode", "").empty());
    const json r = kelvin::crossref::cross_reference(
        "timeBase", timing_spec(row(rows, "SXT11410EE38-27.120M")),
        json::array({timing_spec(row(rows, "ABM12N-27.1200MHZ-10-D1G-T3"))}));
    const json& c = only_cand(r, "ABM12N-27.1200MHZ-10-D1G-T3");
    INFO(notes_of(c));
    CHECK(has_note(c, "the original's record states that body (1.6 x 1.2 mm)"));
    CHECK_FALSE(has_note(c, "()"));
}

// ABT #2873: onsemi 1N5817G ("Axial Lead-2", no body dimensions) states a 10.16 mm lead pitch,
// the same as Vishay SB120's; the note said the original "states no land dimensions".
TEST_CASE("ABT #2873: an original stating only its lead pitch is not said to state no land",
          "[qarlos][crossref][diode][footprint][abt2873]") {
    const auto rows = diode_rows("qarlos_2873_diode_land_pattern.ndjson");
    REQUIRE(row(rows, "1N5817G").value("leadPitchM", 0.0) == 0.01016);
    REQUIRE(row(rows, "SB120").value("leadPitchM", 0.0) == 0.01016);
    const json r = kelvin::crossref::cross_reference(
        "diode", diode_spec(row(rows, "1N5817G")), json::array({diode_spec(row(rows, "SB120"))}));
    const json& c = only_cand(r, "SB120");
    INFO(notes_of(c));
    CHECK(verdict_of(c, "footprint") == "unverified");
    CHECK_FALSE(has_note(c, "states no land dimensions"));
    CHECK(has_note(c, "only a lead pitch of 10.16 mm, the same as this substitute's"));
}

// ABT #2824 (owner 2026-12-03): TXC 7V-11.0592MAAV-T is "4-SMD, No Lead", 3.2 x 2.5 mm. ECS
// ECS-110.5-S-1 "HC-49/U", ECS-110.5-S-4X and Abracon ABLS-11.0592MHZ-S-B4-T "HC-49/US" state
// no dimensions and were graded footprint 'unknown' (ABLS ranked first). HC-49/U and HC-49/US
// are named 2-lead holders of about 11 x 4.7 mm: a different pad count, a different case.
TEST_CASE("ABT #2824: a named HC-49 holder against a 4-pad SMD original is a different case",
          "[qarlos][crossref][timing][footprint][abt2824]") {
    using kelvin::crossref::timing_named_outline;
    CHECK(timing_named_outline("HC-49/US").has_value());
    CHECK(timing_named_outline("HC-49/U").has_value());
    CHECK(std::string(timing_named_outline("HC-49/US SMD 4.5mm Height")->name) == "HC-49/US");
    CHECK_FALSE(timing_named_outline("HC-49/US - 3 Lead").has_value());
    CHECK_FALSE(timing_named_outline("HC-49/US SMD Half Size").has_value());
    CHECK_FALSE(timing_named_outline("HC49/4H").has_value());

    const auto rows = timing_rows("qarlos_2824_timing_hc49_outline.ndjson");
    const json& orig = row(rows, "7V-11.0592MAAV-T");
    REQUIRE(orig.value("caseCode", "") == "4-SMD, No Lead");
    json cands = json::array();
    for (const char* m : {"ABLS-11.0592MHZ-S-B4-T", "ECS-110.5-S-4X", "ECS-110.5-S-1",
                          "ECS-110.5-S-18-TR", "ECS-110.5-S-20A-TR"})
        cands.push_back(timing_spec(row(rows, m)));
    const json r = kelvin::crossref::cross_reference("timeBase", timing_spec(orig), cands);
    for (const char* m : {"ABLS-11.0592MHZ-S-B4-T", "ECS-110.5-S-4X", "ECS-110.5-S-1"}) {
        const json& c = only_cand(r, m);
        INFO(m << " " << notes_of(c));
        CHECK(c.value("footprint", "") == "different_case");
        CHECK(verdict_of(c, "footprint") == "warn");
        CHECK(has_note(c, "4 pads against 2"));
        CHECK(has_note(c, "-lead crystal holder of about 11 x 4.7 mm"));
    }
    // The same-pad-count control is not touched by the outline table.
    CHECK(only_cand(r, "ECS-110.5-S-18-TR").value("footprint", "") != "different_case");
}
