// Qarlos rounds 42-44, MOSFET / diode batch. Real catalogue records, copied verbatim from the live
// data (tools/qarlos/bench/refresh-1203/public-data) into tests/fixtures/qarlos_3*.ndjson. Each is
// extracted into a shard, browsed (the row the web receives), turned into the ranker spec the way
// web/src/crossref.js builds it, and ranked.
#include <algorithm>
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

// web/src/crossref.js XREF mosfet spec().
json mosfet_spec(const json& r) {
    json s = base(r);
    s["vds"] = num_at(r, "vds_rated");
    s["id"] = num_at(r, "id_continuous");
    s["rds_on"] = num_at(r, "rds_on");
    s["qg"] = num_at(r, "qg_total");
    s["qg_vgs"] = num_at(r, "qg_vgs");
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
    s["rth_jc"] = num_at(r, "rth_jc");
    s["qrr"] = raw(r, "qrr");
    s["trr"] = raw(r, "trr");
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
    s["rectified_output_current"] = num_at(r, "rectified_output_current");
    s["esd_voltage_contact"] = num_at(r, "esd_voltage_contact");
    s["esd_voltage_air"] = num_at(r, "esd_voltage_air");
    s["reverse_leakage"] = num_at(r, "reverse_leakage");  // ABT #3166
    s["tj_max"] = raw(r, "tj_max");
    s["qualification"] = r.value("qualification", "");
    return s;
}

// Rows keyed "manufacturer|mpn": several vendors share one MPN.
template <class Shard>
json rows_by_key(const Shard& sh) {
    json m = json::object();
    const json b = kelvin::browse::browse_rows(sh, json{{"limit", 100}});
    for (const auto& r : b.at("rows"))
        m[r.at("manufacturer").get<std::string>() + "|" + r.at("mpn").get<std::string>()] = r;
    return m;
}

json only_candidate(const json& r) {
    REQUIRE(r.at("candidates").size() == 1);
    return r.at("candidates").at(0);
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
}  // namespace

// ABT #3382 / #3459. Two Qg figures whose records state no Vgs were graded with no word about the
// missing basis. The computed verdict stands (pass for SiR532DP, warn for IQEH84NE2LM7UCG), the
// note says neither record states the Vgs, and the gap adds no row and no cap.
TEST_CASE("ABT #3382 / #3459: Qg stated at no Vgs by either record keeps its verdict, with a note",
          "[qarlos-3382][qarlos-3459][crossref][mosfet]") {
    const json rows =
        rows_by_key(kelvin::build_mosfet_shard(fixture("qarlos_3382_qg_no_vgs.ndjson")));
    REQUIRE(rows.size() == 4);
    struct Pair { const char* orig; const char* sub; const char* verdict; };
    for (const Pair& p : {Pair{"Infineon|IPP011N03LF2S", "Vishay|SiR532DP", "pass"},
                          Pair{"Texas Instruments|CSD16556Q5B", "Infineon|IQEH84NE2LM7UCG", "warn"}}) {
        REQUIRE(rows.at(p.orig).at("qg_vgs").is_null());
        REQUIRE(rows.at(p.sub).at("qg_vgs").is_null());
        const json c = only_candidate(kelvin::crossref::cross_reference(
            "mosfet", mosfet_spec(rows.at(p.orig)), json::array({mosfet_spec(rows.at(p.sub))})));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "qg") == p.verdict);
        CHECK(verdict_of(c, "qg_basis") == "");
        CHECK(has_note(c, "gate charge"));
        CHECK(c.value("grade", "") == "minor_review");  // the grade before the note
    }
}

// ABT #3395. SiA923AEDJ's gate is rated 8 V; AONS21113's 2.2 mOhm is specified at 10 V, a drive
// the original's circuit cannot apply. rds_on read 'pass' with no note.
TEST_CASE("ABT #3395: an Rds(on) specified above the original's maximum Vgs is unverified",
          "[qarlos-3395][crossref][mosfet]") {
    const json rows = rows_by_key(
        kelvin::build_mosfet_shard(fixture("qarlos_3395_rds_on_above_gate_rating.ndjson")));
    REQUIRE(rows.size() == 2);
    const json orig = mosfet_spec(rows.at("Vishay|SiA923AEDJ"));
    const json sub = mosfet_spec(rows.at("Alpha & Omega Semiconductor|AONS21113"));
    REQUIRE(orig.at("vgs_max") == 8.0);
    REQUIRE(orig.at("rds_on_vgs").is_null());
    REQUIRE(sub.at("rds_on_vgs") == 10.0);
    auto rank = [](const json& o, const json& s) {
        return only_candidate(
            kelvin::crossref::cross_reference("mosfet", o, json::array({s})));
    };
    {
        const json c = rank(orig, sub);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "rds_on") == "unverified");
        CHECK(verdict_of(c, "rds_on_basis") == "unverified");
        CHECK(has_note(c, "maximum gate-source voltage of 8 V"));
    }
    // The cap and the demotion, with nothing else in the way: the original's own spec, then the
    // same spec with its Rds(on) stated at 10 V. No live pair isolates them (every real one found
    // is already 'partial' for another axis), so these substitute specs are DERIVED, not records.
    {
        const json same = rank(orig, orig);
        INFO(same.dump(1));
        REQUIRE(same.value("status", "") == "recommended");
        REQUIRE(same.value("grade", "") == "drop_in");
        json at10 = orig;
        at10["rds_on_vgs"] = 10.0;
        const json c = rank(orig, at10);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "rds_on") == "unverified");
        CHECK(c.value("status", "") == "partial");
        CHECK(c.value("grade", "") == "minor_review");
        // A worse Rds(on) keeps its own verdict.
        json worse = at10;
        worse["rds_on"] = orig.at("rds_on").get<double>() * 3.0;
        CHECK(verdict_of(rank(orig, worse), "rds_on") == "fail");
        // A shared basis is exempt, whatever the gate rating says.
        CHECK(verdict_of(rank(at10, at10), "rds_on") == "pass");
        CHECK(verdict_of(rank(at10, at10), "rds_on_basis") == "");
    }
}

// ABT #3425. Both records' only whole-record provenance entry is verification 'disproven' (the
// source contradicts the record), not flagged retracted; live entries cover the gate charge only.
// Everything else rests on that entry, so it takes the per-field retraction path, and the Vds
// rating is not stated.
TEST_CASE("ABT #3425: a 'disproven' provenance entry withdraws the fields it covers",
          "[qarlos-3425][provenance][mosfet]") {
    const json rows = rows_by_key(
        kelvin::build_mosfet_shard(fixture("qarlos_3425_disproven_provenance.ndjson")));
    REQUIRE(rows.size() == 2);
    for (const char* k : {"Infineon|IPI60R199CP", "Infineon|IPP60R280C6"}) {
        const json& r = rows.at(k);
        INFO(r.dump(1));
        CHECK_FALSE(r.value("provenanceRetracted", false));
        const json fields = raw(r, "provenanceRetractedFields");
        REQUIRE(fields.is_array());
        auto withdrawn = [&](const char* f) {
            return std::find(fields.begin(), fields.end(), json(f)) != fields.end();
        };
        CHECK(withdrawn("electrical.drainSourceVoltage"));
        CHECK(withdrawn("electrical.onResistance"));
        CHECK_FALSE(withdrawn("electrical.totalGateChargeVgs"));  // a live entry names it
        CHECK_FALSE(r.value("provenanceRetractionReason", "").empty());
        CHECK(raw(r, "vds_rated").is_null());
        CHECK(r.at("qg_vgs") == 10.0);
    }
}

// ABT #3401. An original with no mount, package or dimensions took through-hole parts that state
// no mount as drop_in, while the same part from a maker stating tht was capped.
TEST_CASE("ABT #3401: a through-hole package and no stated mount is not a drop_in for an original "
          "of unknown mount",
          "[qarlos-3401][crossref][diode][mosfet]") {
    auto check = [](const char* cat, const json& orig, const json& sub) {
        REQUIRE(orig.at("mount") == "");
        REQUIRE(orig.at("case_code") == "");
        const json c =
            only_candidate(kelvin::crossref::cross_reference(cat, orig, json::array({sub})));
        INFO(c.dump(1));
        int rows = 0;
        for (const auto& p : c.at("params")) rows += p.value("name", "") == "mounting";
        CHECK(rows == 1);
        CHECK(verdict_of(c, "mounting") == "unverified");
        CHECK(c.value("grade", "") == "minor_review");
        CHECK(has_note(c, "mount type not established"));
    };
    const json d =
        rows_by_key(kelvin::build_diode_shard(fixture("qarlos_3401_diode_leaded_no_mount.ndjson")));
    REQUIRE(d.size() == 4);
    // onsemi states tht: the same ladder through the stated-mount gate, and one row only.
    for (const char* k : {"Panjit|MBR1060", "Taiwan Semiconductor|MBR1060", "onsemi|MBR1060"})
        check("diode", diode_spec(d.at("Microchip|JAN1N6842U3")), diode_spec(d.at(k)));
    const json m = rows_by_key(
        kelvin::build_mosfet_shard(fixture("qarlos_3401_mosfet_leaded_no_mount.ndjson")));
    REQUIRE(m.size() == 4);
    check("mosfet", mosfet_spec(m.at("Unknown|AM4417P-T1-PF")),
          mosfet_spec(m.at("Infineon|IPP200N15N3")));
    check("mosfet", mosfet_spec(m.at("Infineon|IPB60R190P6")),
          mosfet_spec(m.at("Infineon|IPZA60R099CM8")));
}

// The catalogue's own spellings.
TEST_CASE("ABT #3401: packages that are through-hole by their JEDEC outline",
          "[qarlos-3401][crossref][dimensions]") {
    using kelvin::crossref::through_hole_by_outline;
    for (const char* p :
         {"TO-220", "TO220", "TO220F", "ITO-220AB", "TO-220SIS", "TO-220 FullPAK 2L", "TO-247-3",
          "TO\xE2\x88\x92" "247\xE2\x88\x92" "2LD", "PG-TO247-4", "TO-262AA", "I2PAK (PG-TO262-3)",
          "IPAK short leads", "TO-251 (I-PAK)", "TO-251-3", "DO-41 (DO-204AL)", "DO-204AC (DO-15)",
          "DO-201AD", "Axial Lead / DO-41"}) {
        INFO(p);
        CHECK(through_hole_by_outline(p));
    }
    for (const char* p :
         {"", "TO-220SM(W)", "ITO-220S", "I2PAK-3 / D2PAK-3 STRAIGHT LEAD", "D2PAK", "DPAK",
          "TO-252AA (DPAK)", "TO-263-3", "HU3PAK", "DO-214AC (SMA)", "DO-218AB", "SOT-227",
          "TO-277A", "Module"}) {
        INFO(p);
        CHECK_FALSE(through_hole_by_outline(p));
    }
}

// ABT #3442. The original states trr, the substitute does not: trr read 'unverified' with no
// note, and the pair came back 'recommended' / 'upgrade'.
TEST_CASE("ABT #3442: a trr the substitute does not state is noted, and not recommended for a "
          "fast-switching original",
          "[qarlos-3442][crossref][diode]") {
    const json rows =
        rows_by_key(kelvin::build_diode_shard(fixture("qarlos_3442_diode_trr_one_sided.ndjson")));
    REQUIRE(rows.size() == 11);
    auto rank = [&](const char* o, const char* s) {
        return only_candidate(kelvin::crossref::cross_reference(
            "diode", diode_spec(rows.at(o)), json::array({diode_spec(rows.at(s))})));
    };
    struct Pair { const char* orig; const char* sub; const char* technology; };
    for (const Pair& p :
         {Pair{"Panjit|UF101G", "Littelfuse|MRF121G", "ultrafast"},
          Pair{"Vishay|UF4002", "Littelfuse|MRF121G", "ultrafast"},
          Pair{"Taiwan Semiconductor|FR303G-K", "Vishay|RGP30D-E3/54", "fastRecovery"},
          Pair{"Vishay|BAV100-GS08", "Vishay|LL4148-GS08", "switching"}}) {
        REQUIRE(rows.at(p.orig).at("technology") == p.technology);
        const json c = rank(p.orig, p.sub);
        INFO(p.orig << " " << c.dump(1));
        CHECK(verdict_of(c, "trr") == "unverified");
        CHECK(has_note(c, "trr stated by the original only"));
        CHECK(c.value("status", "") == "partial");
        CHECK(c.value("direction", "") == "unknown");
    }
    // A general-purpose rectifier: the note alone.
    {
        const json c = rank("Central Semiconductor|CMR2-02", "Bourns|CD214B-S3D");
        INFO(c.dump(1));
        CHECK(has_note(c, "trr stated by the original only"));
        CHECK(c.value("status", "") == "recommended");
        CHECK(c.value("direction", "") == "upgrade");
    }
    // Qrr stated by the original only: the note, without a demotion.
    {
        const json c = rank("onsemi|FFSH10120A", "STMicroelectronics|STPSC10H12");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "qrr") == "unverified");
        CHECK(has_note(c, "Qrr stated by the original only"));
        CHECK(c.value("status", "") == "recommended");
    }
    // The other way round: the original's is the missing one.
    CHECK(has_note(rank("Littelfuse|MRF121G", "Vishay|UF4002"), "trr stated by the substitute only"));
}
