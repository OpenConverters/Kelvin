// Footprint, case and package fixes from Qarlos round 38 (Kelvin v27 e20d913; ABT #2922 / #2923, #2954, #2957, #2936, #2986).
// Every case runs on REAL catalogue records, copied verbatim from the
// 2026-12-05 public data into tests/fixtures/qarlos_29xx_*.ndjson, indexed by the real shard
// builder, read back through browse_rows (the row the web receives), turned into the ranker
// spec the way web/src/crossref.js builds it, and ranked.
#include <cmath>
#include <string>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "CrossRefDimensions.hpp"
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

// web/src/crossref.js XREF bjt spec().
json bjt_spec(const json& r) {
    json s = base(r);
    s["vceo"] = num_at(r, "vceo_rated");
    s["ic"] = num_at(r, "ic_continuous");
    s["hfe_min"] = num_at(r, "hfe_min");
    s["hfe_ic"] = num_at(r, "hfe_ic");
    s["transition_frequency"] = num_at(r, "transition_frequency");
    s["power_dissipation"] = num_at(r, "power_dissipation");
    s["polarity"] = str_or_null(r, "polarity");
    s["vce_sat"] = num_at(r, "vce_sat");
    s["vce_sat_ic"] = num_at(r, "vce_sat_ic");
    s["tj_max"] = raw(r, "tj_max");
    s["technology"] = r.value("technology", "");
    s["prebiased"] = r.contains("prebiased") && r["prebiased"].is_boolean() ? r["prebiased"]
                                                                           : json(nullptr);
    s["bias_r1"] = num_at(r, "bias_r1");
    s["bias_r2"] = num_at(r, "bias_r2");
    s["bias_r2_open"] = r.value("bias_r2_open", false) == true;
    return s;
}

template <class Shard>
json rows_by_mpn(const Shard& sh) {
    json m = json::object();
    const json page = kelvin::browse::browse_rows(sh, json{{"limit", 100}, {"curves", true}});
    for (const auto& r : page.at("rows")) m[r.at("mpn").template get<std::string>()] = r;
    return m;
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

// ABT #2922 / #2923: Suntsu SXT21410FD48-16.000M and SAX21410AX4A-26.000M state no case string,
// only a 2.0 x 1.6 mm body. Abracon ABM10AIG-16.000MHZ-4Z-T / -26.000MHZ-4Z-T3 state "2520
// 4-SMD" and no dimensions: the case names the 2.5 x 2.0 mm body, which the original's stated
// dimensions contradict (the r34 rule), yet both came back footprint 'unknown', "dimensions
// unavailable", because the case gate required a case string on both sides.
TEST_CASE("ABT #2922: a 2520 case against an original stating only a 2.0 x 1.6 mm body is a "
          "different case",
          "[qarlos][crossref][timing][footprint][abt2922]") {
    const json rows =
        rows_by_mpn(kelvin::build_timing_shard(fixture("qarlos_2922_timing_dims_vs_case_body.ndjson")));
    REQUIRE(rows.size() == 5);
    for (const char* o : {"SXT21410FD48-16.000M", "SAX21410AX4A-26.000M"}) {
        // Premise: no case string, a stated 2.0 x 1.6 mm body.
        REQUIRE(rows.at(o).value("caseCode", "") == "");
        REQUIRE(rows.at(o).value("lengthM", 0.0) == 0.002);
        REQUIRE(rows.at(o).value("widthM", 0.0) == 0.0016);
    }
    for (const char* s : {"ABM10AIG-16.000MHZ-4Z-T", "ABM10AIG-26.000MHZ-4Z-T3"}) {
        REQUIRE(rows.at(s).value("caseCode", "") == "2520 4-SMD");
        REQUIRE(rows.at(s)["lengthM"].is_null());
    }
    const std::pair<const char*, const char*> pairs[] = {
        {"SXT21410FD48-16.000M", "ABM10AIG-16.000MHZ-4Z-T"},
        {"SAX21410AX4A-26.000M", "ABM10AIG-26.000MHZ-4Z-T3"}};
    for (const auto& [o, s] : pairs) {
        const json r = kelvin::crossref::cross_reference(
            "timeBase", timing_spec(rows.at(o)), json::array({timing_spec(rows.at(s))}));
        const json& c = only_cand(r, s);
        INFO(o << " -> " << s << " " << notes_of(c));
        CHECK(c.value("footprint", "") == "different_case");
        CHECK(verdict_of(c, "footprint") == "warn");
        CHECK(has_note(c, "different package/case (no case stated -> 2520 4-SMD)"));
        CHECK(has_note(c, "the substitute's case names the 2520 body; the original's record "
                          "states 2 x 1.6 mm"));
        CHECK_FALSE(has_note(c, "mechanical dimensions unavailable"));
    }
    // Control: a "2016 4-SMD" case the stated body agrees with is still the same body.
    const json same = kelvin::crossref::cross_reference(
        "timeBase", timing_spec(rows.at("SXT21410FD48-16.000M")),
        json::array({timing_spec(rows.at("ABM11N-16.0000MHZ-10-D1X-T3"))}));
    const json& c = only_cand(same, "ABM11N-16.0000MHZ-10-D1X-T3");
    INFO(notes_of(c));
    CHECK(c.value("footprint", "") != "different_case");
    CHECK(has_note(c, "names the 2016 body and the original's record states that body"));
}

// ABT #2954: Bourns CD1005-Z3 states case "1005", which the Bourns CD0603/1005-Z datasheet prints
// as "1005(2512)", 2.4-2.6 x 1.1-1.3 mm. It was read as the metric 1005 chip (1.0 x 0.5 mm), and
// BZX384C3V0 (SOD-323, 1.7 x 1.25 mm table outline) was failed as "4.25x larger".
TEST_CASE("ABT #2954: a diode's bare 1005 case is not read as the metric 1005 chip",
          "[qarlos][crossref][diode][footprint][abt2954]") {
    using kelvin::crossref::resolve_dimensions;
    CHECK_FALSE(resolve_dimensions("1005", "diode").has_value());
    // The imperial reading of the diode chip codes, and the metric reading elsewhere, stay.
    REQUIRE(resolve_dimensions("0603", "diode").has_value());
    CHECK(std::fabs(*resolve_dimensions("0603", "diode")->length - 1.6e-3) < 1e-9);
    REQUIRE(resolve_dimensions("1005", "capacitor").has_value());
    CHECK(std::fabs(*resolve_dimensions("1005", "capacitor")->length - 1.0e-3) < 1e-9);

    const json rows =
        rows_by_mpn(kelvin::build_diode_shard(fixture("qarlos_2954_diode_bourns_1005.ndjson")));
    REQUIRE(rows.size() == 3);
    REQUIRE(rows.at("CD1005-Z3").value("caseCode", "") == "1005");
    REQUIRE(rows.at("CD1005-Z3")["lengthM"].is_null());
    REQUIRE(rows.at("BZX384C3V0").value("caseCode", "") == "SOD-323");
    const json r = kelvin::crossref::cross_reference(
        "diode", diode_spec(rows.at("CD1005-Z3")),
        json::array({diode_spec(rows.at("BZX384C3V0")), diode_spec(rows.at("CD0603-Z3"))}));
    const json& c = only_cand(r, "BZX384C3V0");
    INFO(notes_of(c));
    CHECK_FALSE(has_note(c, "1 x 0.5 mm"));
    CHECK_FALSE(has_note(c, "footprint area"));
    CHECK(verdict_of(c, "footprint") != "fail");
    CHECK(c.value("footprint", "") == "different_case");
    // The Bourns 0603 sibling is still a different, sized case.
    const json& s = only_cand(r, "CD0603-Z3");
    INFO(notes_of(s));
    CHECK(s.value("footprint", "") == "different_case");
}

// ABT #2957: Littelfuse IXYA50N65C3 "TO-263" against its own tape-and-reel IXYS IXYA50N65C3-TRL
// "TO-263AA" was "a different land pattern". TO-263AA is IXYS's name for the D2PAK.
TEST_CASE("ABT #2957: TO-263AA is the D2PAK / TO-263 outline",
          "[qarlos][crossref][igbt][footprint][abt2957]") {
    using kelvin::crossref::canonical_transistor_case;
    CHECK(canonical_transistor_case("TO-263AA") == canonical_transistor_case("TO-263"));
    CHECK(canonical_transistor_case("TO-263AA") == canonical_transistor_case("D2PAK"));
    CHECK(canonical_transistor_case("TO-263AC") != canonical_transistor_case("TO-263"));

    const json rows =
        rows_by_mpn(kelvin::build_igbt_shard(fixture("qarlos_2957_igbt_to263aa.ndjson")));
    REQUIRE(rows.size() == 2);
    REQUIRE(rows.at("IXYA50N65C3").value("caseCode", "") == "TO-263");
    REQUIRE(rows.at("IXYA50N65C3-TRL").value("caseCode", "") == "TO-263AA");
    const json r = kelvin::crossref::cross_reference(
        "igbt", igbt_spec(rows.at("IXYA50N65C3")),
        json::array({igbt_spec(rows.at("IXYA50N65C3-TRL"))}));
    const json& c = only_cand(r, "IXYA50N65C3-TRL");
    INFO(notes_of(c));
    CHECK(c.value("footprint", "") != "different_case");
    CHECK(verdict_of(c, "footprint") != "warn");
    CHECK_FALSE(has_note(c, "different package/case"));
}
// ABT #2936: Bourns BUV48 / TIP35A state case "SOT-93", the through-hole TO-218 class body, and
// ST BD139-16 "SOT-32" (the TO-126 outline); the "SOT" token made them SMD. "SOT-323" stays SMD.
TEST_CASE("ABT #2936: SOT-93 and SOT-32 are through-hole outlines, not SMD",
          "[qarlos][crossref][bjt][mount][abt2936]") {
    using kelvin::crossref::mount_class;
    CHECK(mount_class("", "SOT-93") == "leaded");
    CHECK(mount_class("", "SOT-32") == "leaded");
    CHECK(mount_class("", "SOT-323") == "smd");
    CHECK(mount_class("", "SOT-323 (SC-70)") == "smd");
    CHECK(mount_class("", "SOT-23") == "smd");

    const json rows =
        rows_by_mpn(kelvin::build_bjt_shard(fixture("qarlos_2936_bjt_sot_through_hole.ndjson")));
    REQUIRE(rows.size() == 6);
    REQUIRE(rows.at("BUV48").value("caseCode", "") == "SOT-93");
    REQUIRE(rows.at("TIP35A").value("caseCode", "") == "SOT-93");
    REQUIRE(rows.at("TIP35C").value("caseCode", "") == "TO-218");
    REQUIRE(rows.at("BD139-16").value("caseCode", "") == "SOT-32");
    REQUIRE(rows.at("BD139-10").value("caseCode", "") == "TO-126");

    // The ticket's pair: the mount note no longer calls BUV48 SMD.
    {
        const json r = kelvin::crossref::cross_reference(
            "bjt", bjt_spec(rows.at("NJL3281DG")), json::array({bjt_spec(rows.at("BUV48"))}));
        const json& c = only_cand(r, "BUV48");
        INFO(notes_of(c));
        CHECK_FALSE(has_note(c, "substitute: smd"));
    }
    // A stated-tht TO-218 original against a SOT-93 and a TO-126 one against a SOT-32: the same
    // through-hole board process, never an established mount mismatch.
    const std::pair<const char*, const char*> pairs[] = {{"TIP35C", "TIP35A"},
                                                         {"BD139-10", "BD139-16"}};
    for (const auto& [o, s] : pairs) {
        REQUIRE(rows.at(o).value("mount", "") == "tht");
        const json r = kelvin::crossref::cross_reference(
            "bjt", bjt_spec(rows.at(o)), json::array({bjt_spec(rows.at(s))}));
        const json& c = only_cand(r, s);
        INFO(o << " -> " << s << " " << notes_of(c));
        CHECK(verdict_of(c, "mounting") != "fail");
        CHECK_FALSE(has_note(c, "smd"));
    }
}

// ABT #2986: Suntsu SXT21418FB07-24.000M states no case string, only a 2.0 x 1.6 mm body.
// Abracon ABLS-24.000MHZ-D-R60-1-W-T states "HC-49/US SMD 4.5mm Height" and no dimensions: its
// case names the HC-49/US holder outline (about 11 x 4.7 mm), which the original's stated body
// is far outside, yet it came back minor_review with the footprint only 'unknown'. Decided
// 2026-12-05: outside a 1.5x band on either axis of the outline's body it is a different case;
// inside the band it stays unverified. Control: CTS ATS240 (no case string, a stated
// 10.85 x 4.5 mm HC-49/US-sized body) is inside the band and is not called a different case.
TEST_CASE("ABT #2986: a named HC-49/US outline against an original stating only a 2.0 x 1.6 mm "
          "body is a different case",
          "[qarlos][crossref][timing][footprint][abt2986]") {
    const json rows = rows_by_mpn(
        kelvin::build_timing_shard(fixture("qarlos_2986_timing_named_outline_vs_dims.ndjson")));
    REQUIRE(rows.size() == 3);
    // Premise: the original and the control state no case string, only a length and width.
    REQUIRE(rows.at("SXT21418FB07-24.000M").value("caseCode", "") == "");
    REQUIRE(rows.at("SXT21418FB07-24.000M").value("lengthM", 0.0) == 0.002);
    REQUIRE(rows.at("SXT21418FB07-24.000M").value("widthM", 0.0) == 0.0016);
    REQUIRE(rows.at("ATS240").value("caseCode", "") == "");
    REQUIRE(rows.at("ATS240").value("lengthM", 0.0) == 0.01085);
    REQUIRE(rows.at("ATS240").value("widthM", 0.0) == 0.0045);
    // The substitute names the HC-49/US outline and states no dimensions.
    const char* hc49 = "ABLS-24.000MHZ-D-R60-1-W-T";
    REQUIRE(rows.at(hc49).value("caseCode", "") == "HC-49/US SMD 4.5mm Height");
    REQUIRE(rows.at(hc49)["lengthM"].is_null());
    REQUIRE(kelvin::crossref::timing_named_outline("HC-49/US SMD 4.5mm Height"));

    const json r = kelvin::crossref::cross_reference(
        "timeBase", timing_spec(rows.at("SXT21418FB07-24.000M")),
        json::array({timing_spec(rows.at(hc49))}));
    const json& c = only_cand(r, hc49);
    INFO(notes_of(c));
    CHECK(c.value("footprint", "") == "different_case");
    CHECK(verdict_of(c, "footprint") == "warn");
    // An established land-pattern change: the footprint WARN plus
    // kEstablishedFootprintMismatchPenalty, never a clean drop-in.
    CHECK(c.value("grade", "") != "drop_in");
    CHECK(has_note(c, "different package/case (no case stated -> HC-49/US SMD 4.5mm Height)"));
    CHECK(has_note(c, "the substitute's case names the HC-49/US, a 2-lead crystal holder of "
                      "about 11 x 4.7 mm"));
    CHECK(has_note(c, "the original's record states 2 x 1.6 mm"));
    CHECK_FALSE(has_note(c, "mechanical dimensions unavailable"));

    // The mirror image: the HC-49/US part as the original, the 2.0 x 1.6 mm part as the
    // substitute.
    const json m = kelvin::crossref::cross_reference(
        "timeBase", timing_spec(rows.at(hc49)),
        json::array({timing_spec(rows.at("SXT21418FB07-24.000M"))}));
    const json& mc = only_cand(m, "SXT21418FB07-24.000M");
    INFO(notes_of(mc));
    CHECK(mc.value("footprint", "") == "different_case");
    CHECK(has_note(mc, "the original's case names the HC-49/US"));
    CHECK(has_note(mc, "the substitute's record states 2 x 1.6 mm"));

    // Control: an HC-49/US-sized original (inside the band) is not a different case.
    const json same = kelvin::crossref::cross_reference(
        "timeBase", timing_spec(rows.at("ATS240")), json::array({timing_spec(rows.at(hc49))}));
    const json& sc = only_cand(same, hc49);
    INFO(notes_of(sc));
    CHECK(sc.value("footprint", "") != "different_case");
    CHECK_FALSE(has_note(sc, "different package/case"));
}
