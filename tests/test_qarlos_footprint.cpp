// Footprint / package / dimension fixes from the Qarlos audit of 2026-11-30 (ABT #2651, #2667,
// #2673, #2677, #2680, #2682). Every case runs on REAL catalogue records, copied verbatim from
// the live data into tests/fixtures/qarlos_26xx_*.ndjson: extracted into a shard, written and
// read back (the shard format), browsed (the row the web receives), turned into the ranker spec
// the way web/src/crossref.js builds it, and ranked.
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

// web/src/crossref.js XREF magnetic spec().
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
    return s;
}

json str_or_null(const json& r, const char* k) {
    const std::string v = r.contains(k) && r[k].is_string() ? r[k].get<std::string>() : "";
    return v.empty() ? json(nullptr) : json(v);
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

// web/src/crossref.js XREF igbt spec().
json igbt_spec(const json& r) {
    json s = base(r);
    s["vces"] = num_at(r, "vces_rated");
    s["ic"] = num_at(r, "ic_continuous");
    s["vce_sat"] = num_at(r, "vce_sat");
    s["vce_sat_ic"] = num_at(r, "vce_sat_ic");
    s["technology"] = r.value("technology", "");
    s["rth_jc"] = num_at(r, "rth_jc");
    s["tj_max"] = raw(r, "tj_max");
    return s;
}

// mpn -> browse row, from a shard written to disk and read back.
template <class Build, class Read>
std::map<std::string, json> rows_of(const std::string& fixture, Build build, Read read) {
    const std::string out = tmp_path("kelvin_test_fp_" + fixture + ".kidx");
    kelvin::write_shard(out, build(fixture_path(fixture)));
    const auto sh = read(out);
    std::map<std::string, json> m;
    const json b = kelvin::browse::browse_rows(sh, json{{"limit", 200}, {"curves", true}});
    for (const auto& r : b.at("rows")) m[r.at("mpn").get<std::string>()] = r;
    return m;
}
const json& row(const std::map<std::string, json>& rows, const std::string& mpn) {
    auto it = rows.find(mpn);
    if (it == rows.end()) throw std::runtime_error("fixture row missing: " + mpn);
    return it->second;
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
bool near(const json& v, double x) { return v.is_number() && std::fabs(v.get<double>() - x) < 1e-9; }
}  // namespace

// ABT #2651: an axial magnetic body (a stated diameter and length, no height, the length the
// longer) lies on the board — the #2032 resistor rule, which the magnetic extractor never
// applied. Verbatim records: tests/fixtures/qarlos_2651_magnetic_axial.ndjson.
TEST_CASE("ABT #2651: an axial magnetic's length is its land length, its diameter W and H",
          "[qarlos][views][magnetic][footprint][abt2651]") {
    const auto rows = rows_of("qarlos_2651_magnetic_axial.ndjson",
                              [](const std::string& p) { return kelvin::build_magnetic_shard(p); },
                              [](const std::string& p) { return kelvin::read_magnetic_shard(p); });
    // The three TDK B82144 axial chokes: diameter 6.5 mm, length 9.2 mm, no height on record.
    for (const char* mpn : {"B82144B1685J000", "B82144F1685J000", "B82144F1685J009"}) {
        INFO(mpn);
        const json& r = row(rows, mpn);
        CHECK(near(r["lengthM"], 0.0092));
        CHECK(near(r["widthM"], 0.0065));
        CHECK(near(r["heightM"], 0.0065));
    }
    // Upright bodies keep the can fold: a ring core shorter than it is wide (KEMET ESD-SR-S47M,
    // diameter 53, length 19 mm) rests on its face, and a body stating its height (Würth
    // 7447462010, diameter 6, height 8.5 mm) stands as stated.
    {
        const json& ring = row(rows, "ESD-SR-S47M");
        CHECK(near(ring["lengthM"], 0.053));
        CHECK(near(ring["widthM"], 0.053));
        CHECK(near(ring["heightM"], 0.019));
        const json& drum = row(rows, "7447462010");
        CHECK(near(drum["lengthM"], 0.006));
        CHECK(near(drum["widthM"], 0.006));
        CHECK(near(drum["heightM"], 0.0085));
    }
    // The reported row: XT34058 (no land on record) against B82144B1685J000 — the note names
    // the substitute's real 9.2 x 6.5 mm land, not the end face.
    const json orig = magnetic_spec(row(rows, "XT34058"));
    const json sub = magnetic_spec(row(rows, "B82144B1685J000"));
    const json r = kelvin::crossref::cross_reference("magnetic", orig, json::array({sub}));
    const json* c = cand(r, "B82144B1685J000");
    REQUIRE(c != nullptr);
    CHECK(has_note(*c, "this substitute is 9.2 x 6.5 mm"));
    CHECK_FALSE(has_note(*c, "6.5 x 6.5 mm"));
}

// ABT #2682: the diode case table had no DPAK outline, so SMA -> DPAK-3 never reached the 2x
// footprint-area rule and stayed a 'warn' / minor_review while the smaller TO-220 jump failed.
// Diodes now size a name the diode groups do not hold from the transistor power outlines
// (mosfet_case_groups: DPAK = DPAK-3 = TO-252 ...). Verbatim records:
// tests/fixtures/qarlos_2682_diode_dpak.ndjson.
TEST_CASE("ABT #2682: a diode in DPAK-3 is sized from the DPAK outline and hits the 2x area rule",
          "[qarlos][crossref][diode][footprint][abt2682]") {
    const auto rows = rows_of("qarlos_2682_diode_dpak.ndjson",
                              [](const std::string& p) { return kelvin::build_diode_shard(p); },
                              [](const std::string& p) { return kelvin::read_diode_shard(p); });
    // Premise: the records state cases only (no body), SMA against DPAK-3 and TO-220.
    CHECK(row(rows, "ES2DA").value("caseCode", "") == "DO-214AC (SMA)");
    CHECK(row(rows, "MURD320T4G").value("caseCode", "") == "DPAK-3");
    CHECK(row(rows, "HER302").value("caseCode", "") == "TO-220");
    const json orig = diode_spec(row(rows, "ES2DA"));
    const json r = kelvin::crossref::cross_reference(
        "diode", orig,
        json::array({diode_spec(row(rows, "MURD320T4G")), diode_spec(row(rows, "HER302"))}));
    const json* dpak = cand(r, "MURD320T4G");
    REQUIRE(dpak != nullptr);
    INFO(dpak->dump(1));
    CHECK(verdict_of(*dpak, "footprint") == "fail");
    CHECK(dpak->value("grade", "") == "major_review");
    // DPAK 6.6 x 6.1 mm against SMA 4.25 x 2.67 mm: 3.55x.
    CHECK(has_note(*dpak, "footprint area 3.55x larger"));
    // The TO-220 candidate keeps the treatment it had (control).
    const json* to220 = cand(r, "HER302");
    REQUIRE(to220 != nullptr);
    CHECK(verdict_of(*to220, "footprint") == "fail");
    CHECK(to220->value("grade", "") == "major_review");
}

// ABT #2667: a 3225 substitute for a 2016 original is 2.5x the area, so the 2x-area rule fails
// it — and then its tier must not still read 'one_size_larger' beside an 'about one case size
// larger — verify board fit' note. When the area rule fires on a one-size-larger tier the
// label is the existing 'different_case' and that note is dropped; the grade stays
// major_review. A 2520 (1.56x) keeps 'one_size_larger'. Verbatim records:
// tests/fixtures/qarlos_2667_magnetic_two_sizes.ndjson.
TEST_CASE("ABT #2667: a one-size-larger body the 2x area rule fails is a different case",
          "[qarlos][crossref][magnetic][footprint][abt2667]") {
    const auto rows = rows_of("qarlos_2667_magnetic_two_sizes.ndjson",
                              [](const std::string& p) { return kelvin::build_magnetic_shard(p); },
                              [](const std::string& p) { return kelvin::read_magnetic_shard(p); });
    const json orig = magnetic_spec(row(rows, "LQM2MPZ4R7MG0L"));
    json cands = json::array();
    for (const char* m : {"BCL322515RT-4R7M-D", "TFM322512ALVA4R7MTAA", "TFM252012ALVA4R7MTAA"})
        cands.push_back(magnetic_spec(row(rows, m)));
    const json r = kelvin::crossref::cross_reference("magnetic", orig, cands);
    for (const char* mpn : {"BCL322515RT-4R7M-D", "TFM322512ALVA4R7MTAA"}) {
        const json* c = cand(r, mpn);
        REQUIRE(c != nullptr);
        INFO(mpn << " " << notes_of(*c));
        CHECK(c->value("footprint", "") == "different_case");
        CHECK(verdict_of(*c, "footprint") == "fail");
        CHECK(c->value("grade", "") == "major_review");
        CHECK(has_note(*c, "footprint area 2.5x larger"));
        CHECK_FALSE(has_note(*c, "about one case size larger"));
    }
    const json* c2520 = cand(r, "TFM252012ALVA4R7MTAA");
    REQUIRE(c2520 != nullptr);
    INFO(notes_of(*c2520));
    CHECK(c2520->value("footprint", "") == "one_size_larger");
    CHECK(verdict_of(*c2520, "footprint") == "warn");
    CHECK(has_note(*c2520, "about one case size larger"));
}

// ABT #2677: two snap-in electrolytics of the same 35 mm diameter, '35x35' against 'Ø35x30',
// were "different package/case ... different land pattern" with "35 x 35 mm against 35 x 35 mm"
// in the same note: the case strings differ only in the can LENGTH. When both case strings are
// pure diameter x length forms with the same diameter and both records state that diameter,
// the case strings no longer call it a different land; neither record states the lead pitch,
// so the existing lead-pitch rule leaves the fit UNVERIFIED (never 'fits'). Verbatim records:
// tests/fixtures/qarlos_2677_capacitor_snapin.ndjson.
TEST_CASE("ABT #2677: same-diameter snap-in cans are not a different land pattern",
          "[qarlos][crossref][capacitor][footprint][abt2677]") {
    const auto rows = rows_of("qarlos_2677_capacitor_snapin.ndjson",
                              [](const std::string& p) { return kelvin::build_capacitor_shard(p); },
                              [](const std::string& p) { return kelvin::read_capacitor_shard(p); });
    // Premise: neither record states a lead pitch; both state a 35 mm diameter.
    CHECK(row(rows, "381EL681M250A032").value("caseCode", "") == "35x35");
    CHECK(row(rows, "MAL225923681E3").value("caseCode", "") == "\xC3\x98" "35x30");
    for (const char* m : {"381EL681M250A032", "MAL225923681E3"}) {
        INFO(m);
        CHECK(num_at(row(rows, m), "leadPitchM").is_null());
        CHECK(near(row(rows, m)["lengthM"], 0.035));
        CHECK(near(row(rows, m)["widthM"], 0.035));
    }
    const json orig = capacitor_spec(row(rows, "381EL681M250A032"));
    const json r = kelvin::crossref::cross_reference(
        "capacitor", orig,
        json::array({capacitor_spec(row(rows, "MAL225923681E3")),
                     capacitor_spec(row(rows, "MAL225933681E3"))}));
    const json* c = cand(r, "MAL225923681E3");
    REQUIRE(c != nullptr);
    INFO(notes_of(*c));
    CHECK(c->value("footprint", "") == "unknown");
    CHECK(verdict_of(*c, "footprint") == "unverified");
    CHECK(has_note(*c, "the lead pitch"));
    CHECK_FALSE(has_note(*c, "different land pattern"));
    // Control: the 30 mm can is still a different case.
    const json* c30 = cand(r, "MAL225933681E3");
    REQUIRE(c30 != nullptr);
    CHECK(c30->value("footprint", "") == "different_case");
}

// ABT #2680: a crystal case string of the 'N-SMD' form states its pad count. ABM3BN
// "5032 4-SMD" against 7A-24.000MAHE-T "2-SMD, No Lead" (no dimensions on record) was footprint
// 'unverified' with only "mechanical dimensions unavailable", ranked first. Both state a pad
// count and they differ: a different case, WARN plus the established-mismatch penalty
// (minor_review), not FAIL (owner 2026-11-30). Verbatim records:
// tests/fixtures/qarlos_2680_timing_pad_count.ndjson.
TEST_CASE("ABT #2680: a stated pad count that differs is a different case",
          "[qarlos][crossref][timing][footprint][abt2680]") {
    using kelvin::crossref::timing_case_pad_count;
    CHECK(timing_case_pad_count("5032 4-SMD") == 4);
    CHECK(timing_case_pad_count("2-SMD, No Lead") == 2);
    CHECK(timing_case_pad_count("3225 2-SMD") == 2);
    CHECK_FALSE(timing_case_pad_count("SMD").has_value());
    CHECK_FALSE(timing_case_pad_count("HC-49/US").has_value());
    CHECK_FALSE(timing_case_pad_count("4-SMD 2-SMD").has_value());

    const auto rows = rows_of("qarlos_2680_timing_pad_count.ndjson",
                              [](const std::string& p) { return kelvin::build_timing_shard(p); },
                              [](const std::string& p) { return kelvin::read_timing_shard(p); });
    // Premise: the substitute states no dimensions; both state a pad count.
    CHECK(row(rows, "ABM3BN-24.000MHZ-12-D4Y-T").value("caseCode", "") == "5032 4-SMD");
    CHECK(row(rows, "7A-24.000MAHE-T").value("caseCode", "") == "2-SMD, No Lead");
    CHECK(num_at(row(rows, "7A-24.000MAHE-T"), "lengthM").is_null());
    const json orig = timing_spec(row(rows, "ABM3BN-24.000MHZ-12-D4Y-T"));
    const json r = kelvin::crossref::cross_reference(
        "timeBase", orig,
        json::array({timing_spec(row(rows, "7A-24.000MAHE-T")),
                     timing_spec(row(rows, "7M-24.000MAHE-T"))}));
    const json* c = cand(r, "7A-24.000MAHE-T");
    REQUIRE(c != nullptr);
    INFO(c->dump(1));
    CHECK(c->value("footprint", "") == "different_case");
    CHECK(verdict_of(*c, "footprint") == "warn");
    CHECK(c->value("grade", "") == "minor_review");
    CHECK(has_note(*c, "different package/case (5032 4-SMD -> 2-SMD, No Lead)"));
    CHECK(has_note(*c, "4 pads against 2"));
    CHECK_FALSE(has_note(*c, "mechanical dimensions unavailable"));
    // Control: 7M (4-SMD, stated 3.2 x 2.5 mm) keeps its different-case FAIL (area 2x).
    const json* m = cand(r, "7M-24.000MAHE-T");
    REQUIRE(m != nullptr);
    CHECK(m->value("footprint", "") == "different_case");
    CHECK(verdict_of(*m, "footprint") == "fail");
}

// ABT #2673: SOT-227, SOT-227B (IXYS / Littelfuse "miniBLOC"), ISOTOP (ST) and "SOT-227
// (ISOTOP)" name one outline, so IXYN200N65B5 "SOT-227B" against VS-GT250SA60S "SOT-227" was a
// "different land pattern" while IXYN140N120A4 "SOT227" fitted. Evidence (owner condition):
//  - IXYS IXTN200N10L2 datasheet (https://www.farnell.com/datasheets/3216279.pdf) prints the
//    package as "miniBLOC, SOT-227" and its drawing as "SOT-227B (IXTN) Outline";
//  - IXYS IXFN200N10P "SOT-227B (IXFN) Outline" (length 38.00-38.23, width 31.50-31.88, mounting
//    holes 30.12-30.30 apart, terminals 14.91-15.11 apart, height 11.68-12.22 mm) against Vishay
//    doc 95423 "SOT-227 Generation 2" (https://www.vishay.com/docs/95423/sot-227g2.pdf, the
//    drawing VS-GT250SA60S's datasheet links: 37.80-38.30, 31.50-32.10, 29.80-30.50,
//    14.90-15.20, 11.60-12.30 mm) and ST's ISOTOP table (STTH200W06TV1 datasheet, 37.80-38.20,
//    31.50-31.70, 30.10-30.30, 14.90-15.10, 11.80-12.20 mm): the same outline within tolerance.
// SOT-227U and "SOT-227 not insulated" stay separate. Verbatim records:
// tests/fixtures/qarlos_2673_igbt_sot227.ndjson.
TEST_CASE("ABT #2673: SOT-227 / SOT-227B / ISOTOP are one outline",
          "[qarlos][crossref][igbt][footprint][abt2673]") {
    using kelvin::crossref::case_identity;
    for (const char* fam : {"igbt", "mosfet", "bjt", "diode"}) {
        INFO(fam);
        const std::string id = case_identity(fam, "SOT-227");
        CHECK(case_identity(fam, "SOT227") == id);
        CHECK(case_identity(fam, "SOT-227B") == id);
        CHECK(case_identity(fam, "SOT-227B (minibloc)") == id);
        CHECK(case_identity(fam, "ISOTOP") == id);
        CHECK(case_identity(fam, "ISOTOP\xC2\xAE") == id);
        CHECK(case_identity(fam, "SOT-227 (ISOTOP\xC2\xAE)") == id);
        CHECK(case_identity(fam, "SOT-227U") != id);
        CHECK(case_identity(fam, "SOT-227 not insulated") != id);
    }
    const auto rows = rows_of("qarlos_2673_igbt_sot227.ndjson",
                              [](const std::string& p) { return kelvin::build_igbt_shard(p); },
                              [](const std::string& p) { return kelvin::read_igbt_shard(p); });
    CHECK(row(rows, "VS-GT250SA60S").value("caseCode", "") == "SOT-227");
    CHECK(row(rows, "IXYN200N65B5").value("caseCode", "") == "SOT-227B");
    const json orig = igbt_spec(row(rows, "VS-GT250SA60S"));
    const json r = kelvin::crossref::cross_reference(
        "igbt", orig,
        json::array({igbt_spec(row(rows, "IXYN200N65B5")), igbt_spec(row(rows, "IXYN140N120A4"))}));
    for (const char* mpn : {"IXYN200N65B5", "IXYN140N120A4"}) {
        const json* c = cand(r, mpn);
        REQUIRE(c != nullptr);
        INFO(mpn << " " << notes_of(*c));
        CHECK(c->value("footprint", "") == "fits");
        CHECK(verdict_of(*c, "footprint") == "pass");
        CHECK_FALSE(has_note(*c, "different land pattern"));
    }
}
