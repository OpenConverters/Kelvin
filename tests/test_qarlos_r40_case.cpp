// Case, package and mount fixes from Qarlos rounds 40-42 (Kelvin v27 49e5758; ABT #3234, #3105,
// #3110, #3186, #3231). Every case runs on REAL catalogue records, copied verbatim from
// the 2026-12-03 refresh public data into tests/fixtures/qarlos_3xxx_*.ndjson, indexed by the
// real shard builder, read back through browse_rows (the row the web receives), turned into
// the ranker spec the way web/src/crossref.js builds it, and ranked.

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

// web/src/crossref.js XREF mosfet spec().
json mosfet_spec(const json& r) {
    json s = base(r);
    s["vds"] = num_at(r, "vds_rated");
    s["id"] = num_at(r, "id_continuous");
    s["rds_on"] = num_at(r, "rds_on");
    s["qg"] = num_at(r, "qg_total");
    s["coss"] = num_at(r, "coss");
    s["coss_vds"] = num_at(r, "coss_vds");
    s["vgs_threshold_max"] = num_at(r, "vgs_threshold_max");
    s["vgs_threshold_typ"] = num_at(r, "vgs_threshold_typ");
    s["rds_on_vgs"] = num_at(r, "rds_on_vgs");
    s["vgs_max"] = num_at(r, "vgs_max");
    s["technology"] = r.value("technology", "");
    s["qualification"] = r.value("qualification", "");
    s["channel"] = str_or_null(r, "channel");
    s["die_configuration"] = str_or_null(r, "die_configuration");
    s["internal_connection"] = str_or_null(r, "internal_connection");
    for (const char* k : {"ciss_curve", "coss_curve", "crss_curve", "rds_on_id_curve",
                          "rds_on_tj_curve", "qg_curve", "id_ambient_curves"})
        s[k] = raw(r, k);
    s["tj_max"] = raw(r, "tj_max");
    s["power_dissipation"] = num_at(r, "power_dissipation");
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

// The same registered outline on both sides: the case is kept, no "different package" note.
void check_same_case(const json& c) {
    INFO(notes_of(c));
    CHECK(c.value("footprint", "") == "fits");
    CHECK(verdict_of(c, "footprint") == "pass");
    CHECK_FALSE(has_note(c, "different package/case"));
}
}  // namespace

// ABT #3234: Vishay VB30202C-M3/4W "D2PAK (TO-263AB)" against onsemi MBRB40250TT4G "D2PAK-3 /
// TO-263-2": the diode case table held no D2PAK group, so the one outline under two spellings
// was "a different land pattern".
TEST_CASE("ABT #3234: a diode's D2PAK (TO-263AB) and D2PAK-3 / TO-263-2 are one outline",
          "[qarlos][crossref][diode][footprint][abt3234]") {
    using kelvin::crossref::canonical_diode_case;
    CHECK(canonical_diode_case("D2PAK (TO-263AB)") == canonical_diode_case("D2PAK-3 / TO-263-2"));
    // Vishay's SMPD (TO-263AC) is another outline and stays apart.
    CHECK(canonical_diode_case("SMPD (TO-263AC)") != canonical_diode_case("D2PAK (TO-263AB)"));

    const json rows =
        rows_by_mpn(kelvin::build_diode_shard(fixture("qarlos_3234_diode_d2pak3.ndjson")));
    REQUIRE(rows.size() == 2);
    REQUIRE(rows.at("VB30202C-M3/4W").value("caseCode", "") == "D2PAK (TO-263AB)");
    REQUIRE(rows.at("MBRB40250TT4G").value("caseCode", "") == "D2PAK-3 / TO-263-2");
    const json r = kelvin::crossref::cross_reference(
        "diode", diode_spec(rows.at("VB30202C-M3/4W")),
        json::array({diode_spec(rows.at("MBRB40250TT4G"))}));
    check_same_case(only_cand(r, "MBRB40250TT4G"));
}

// ABT #3105: Taiwan Semiconductor SRS20150 / SRS20150H "TO-263AB (D²-PAK)" against Vishay
// VB20150S-E3/8W "D2PAK (TO-263AB)": the superscript two was dropped, so "D²-PAK" read "DPAK".
TEST_CASE("ABT #3105: TO-263AB (D²-PAK) is the D2PAK, not the DPAK",
          "[qarlos][crossref][diode][footprint][abt3105]") {
    using kelvin::crossref::canonical_diode_case;
    using kelvin::crossref::canonical_mosfet_case;
    CHECK(canonical_diode_case("TO-263AB (D²-PAK)") == canonical_diode_case("D2PAK (TO-263AB)"));
    CHECK(canonical_mosfet_case("D²PAK") == canonical_mosfet_case("D2PAK"));
    CHECK(canonical_mosfet_case("D²PAK") != canonical_mosfet_case("DPAK"));

    const json rows = rows_by_mpn(
        kelvin::build_diode_shard(fixture("qarlos_3105_diode_d2pak_superscript.ndjson")));
    REQUIRE(rows.size() == 3);
    REQUIRE(rows.at("VB20150S-E3/8W").value("caseCode", "") == "D2PAK (TO-263AB)");
    for (const char* s : {"SRS20150", "SRS20150H"}) {
        REQUIRE(rows.at(s).value("caseCode", "") == "TO-263AB (D²-PAK)");
        const json r = kelvin::crossref::cross_reference(
            "diode", diode_spec(rows.at("VB20150S-E3/8W")), json::array({diode_spec(rows.at(s))}));
        INFO(s);
        check_same_case(only_cand(r, s));
    }
}

// ABT #3110: onsemi MUN5114T1G "SC-70-3 / SOT-323-3" against Nexperia PDTA114YU "SC-70": the
// pair form with the standard pin count on each name was not the SC-70.
TEST_CASE("ABT #3110: SC-70-3 / SOT-323-3 is the SC-70 / SOT-323 outline",
          "[qarlos][crossref][bjt][footprint][abt3110]") {
    using kelvin::crossref::canonical_transistor_case;
    CHECK(canonical_transistor_case("SC-70-3 / SOT-323-3") == canonical_transistor_case("SC-70"));
    CHECK(canonical_transistor_case("SC-70-3 / SOT-323-3") ==
          canonical_transistor_case("SOT-323"));
    // Other pin counts are other packages.
    CHECK(canonical_transistor_case("SC-70-5 / SOT-323-5") != canonical_transistor_case("SC-70"));
    CHECK(canonical_transistor_case("SC-88-6 / SC-70-6 / SOT-363-6") !=
          canonical_transistor_case("SC-70"));

    const json rows =
        rows_by_mpn(kelvin::build_bjt_shard(fixture("qarlos_3110_bjt_sc70_pair.ndjson")));
    REQUIRE(rows.size() == 3);
    REQUIRE(rows.at("MUN5114T1G").value("caseCode", "") == "SC-70-3 / SOT-323-3");
    REQUIRE(rows.at("PDTA114YU").value("caseCode", "") == "SC-70");
    REQUIRE(rows.at("PDTA114YT").value("caseCode", "") == "SOT23");
    const json r = kelvin::crossref::cross_reference(
        "bjt", bjt_spec(rows.at("MUN5114T1G")),
        json::array({bjt_spec(rows.at("PDTA114YU")), bjt_spec(rows.at("PDTA114YT"))}));
    check_same_case(only_cand(r, "PDTA114YU"));
    // Control: the SOT-23 is still a different case.
    const json& c = only_cand(r, "PDTA114YT");
    INFO(notes_of(c));
    CHECK(c.value("footprint", "") == "different_case");
}

// ABT #3186: Infineon BC847BL3 "TSLP-3-1" (no stated mount) took through-hole onsemi BC550CTA
// "TO-92-3 LF" as its first substitute at minor_review: TSLP did not classify as SMD.
TEST_CASE("ABT #3186: a TSLP leadless original rejects a through-hole TO-92 substitute",
          "[qarlos][crossref][bjt][mount][abt3186]") {
    using kelvin::crossref::mount_class;
    CHECK(mount_class("", "TSLP-3-1") == "smd");

    const json rows = rows_by_mpn(kelvin::build_bjt_shard(fixture("qarlos_3186_bjt_tslp.ndjson")));
    REQUIRE(rows.size() == 3);
    REQUIRE(rows.at("BC847BL3").value("caseCode", "") == "TSLP-3-1");
    REQUIRE(rows.at("BC847BL3").value("mount", "") == "");
    REQUIRE(rows.at("BC550CTA").value("caseCode", "") == "TO-92-3 LF");
    const json r = kelvin::crossref::cross_reference(
        "bjt", bjt_spec(rows.at("BC847BL3")),
        json::array({bjt_spec(rows.at("BC550CTA")), bjt_spec(rows.at("BC817-40"))}));
    const json& tht = only_cand(r, "BC550CTA");
    INFO(notes_of(tht));
    CHECK(verdict_of(tht, "mounting") == "fail");
    CHECK(tht.value("grade", "") == "no_substitute");
    // Control: an SMD SOT-23 substitute is not a mount mismatch.
    const json& smd = only_cand(r, "BC817-40");
    INFO(notes_of(smd));
    CHECK(verdict_of(smd, "mounting") != "fail");
    CHECK(verdict_of(smd, "mounting") != "unverified");
}

// ABT #3231: AOS AOTL66215 "TOLLA" against Infineon IAUTN12S5N017 "TOLL": AOS's TOLLA and TOLL
// outline drawings print the same body, leads and land.
TEST_CASE("ABT #3231: AOS TOLLA is the TOLL outline",
          "[qarlos][crossref][mosfet][footprint][abt3231]") {
    using kelvin::crossref::canonical_mosfet_case;
    CHECK(canonical_mosfet_case("TOLLA") == canonical_mosfet_case("TOLL"));
    CHECK(canonical_mosfet_case("sTOLL") != canonical_mosfet_case("TOLL"));
    CHECK(canonical_mosfet_case("TOLLB") != canonical_mosfet_case("TOLL"));

    const json rows =
        rows_by_mpn(kelvin::build_mosfet_shard(fixture("qarlos_3231_mosfet_tolla.ndjson")));
    REQUIRE(rows.size() == 2);
    REQUIRE(rows.at("IAUTN12S5N017").value("caseCode", "") == "TOLL");
    REQUIRE(rows.at("AOTL66215").value("caseCode", "") == "TOLLA");
    const json r = kelvin::crossref::cross_reference(
        "mosfet", mosfet_spec(rows.at("IAUTN12S5N017")),
        json::array({mosfet_spec(rows.at("AOTL66215"))}));
    check_same_case(only_cand(r, "AOTL66215"));
}
