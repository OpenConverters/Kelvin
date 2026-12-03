// Qarlos 2026-12-03 batch (ABT #2827, #2845, #2855, #2875). Real catalogue records, copied
// verbatim from the live data (tools/qarlos/bench/refresh-1203/public-data) into
// tests/fixtures/qarlos_28*.ndjson. Each is extracted into a shard, browsed (the row the web
// receives), turned into the ranker spec the way web/src/crossref.js builds it, and ranked.
#include <map>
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
    s["power_dissipation"] = num_at(r, "power_dissipation");  // v27 (ABT #2845)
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
    s["esd_voltage_contact"] = num_at(r, "esd_voltage_contact");  // v27 (ABT #2855)
    s["esd_voltage_air"] = num_at(r, "esd_voltage_air");          // v27 (ABT #2855)
    s["tj_max"] = raw(r, "tj_max");
    s["qualification"] = r.value("qualification", "");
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
    s["qualification"] = r.value("qualification", "");  // v27 (ABT #2875)
    return s;
}

template <class Shard>
json rows_by_mpn(const Shard& sh) {
    json m = json::object();
    const json b = kelvin::browse::browse_rows(sh, json{{"limit", 100}});
    for (const auto& r : b.at("rows")) m[r.at("mpn").get<std::string>()] = r;
    return m;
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
}  // namespace

// ABT #2827. Wolfspeed C2M0080120D states its Rds(on) at Vgs = 20 V (the drive level the ranker
// reads as the existing circuit's) and a 25 V maximum gate-source voltage. Infineon IMW120R045M1
// and IMW120R060M1H state Vgs max 18 V. IMW120R045M1 came back minor_review with a note that
// "the original's own 20 V drive reaches [its 18 V Rds(on) condition], so it does fully enhance
// there", beside a separate "check the existing gate drive cannot exceed it" caveat: the 20 V
// drive already exceeds the 18 V rating, an established overstress.
TEST_CASE("ABT #2827: the original's gate drive above the substitute's Vgs max FAILs, never "
          "cited as enhancing it",
          "[qarlos-2827][crossref][mosfet]") {
    const json rows =
        rows_by_mpn(kelvin::build_mosfet_shard(fixture("qarlos_2827_mosfet_vgs_drive.ndjson")));
    REQUIRE(rows.size() == 3);
    REQUIRE(rows.at("C2M0080120D").at("rds_on_vgs").get<double>() == 20.0);
    REQUIRE(rows.at("IMW120R045M1").at("vgs_max").get<double>() == 18.0);
    REQUIRE(rows.at("IMW120R060M1H").at("vgs_max").get<double>() == 18.0);

    const json r = kelvin::crossref::cross_reference(
        "mosfet", mosfet_spec(rows.at("C2M0080120D")),
        json::array({mosfet_spec(rows.at("IMW120R045M1")),
                     mosfet_spec(rows.at("IMW120R060M1H"))}));
    for (const char* mpn : {"IMW120R045M1", "IMW120R060M1H"}) {
        const json* c = cand(r, mpn);
        REQUIRE(c != nullptr);
        INFO(c->dump(1));
        CHECK(verdict_of(*c, "vgs_max") == "fail");
        CHECK(has_note(*c, "the original's 20 V gate drive (the Vgs its Rds(on) is specified "
                           "at) exceeds the substitute's maximum gate-source voltage of 18 V"));
        CHECK_FALSE(has_note(*c, "drive reaches, so it does fully enhance"));
        CHECK_FALSE(has_note(*c, "check the existing gate drive cannot exceed it"));
        CHECK(c->value("grade", "") != "drop_in");
        CHECK(c->value("grade", "") != "minor_review");
    }
}

// ABT #2845. Toshiba TK9Q65W (IPAK) states electrical.powerDissipation 80 W. Infineon
// IPN70R450P7S (SOT-223, 7.1 W), IPA70R360P7S (TO-220 FullPAK, 26.5 W) and IPU80R600P7 (IPAK,
// 60 W) came back 'upgrade' / minor_review: MosfetRow carried no power rating, so an 11x drop in
// thermal capability was never compared. The mirror: C2M0080120D (178 W) -> IMW120R045M1
// (228 W) passes the row.
TEST_CASE("ABT #2845: a MOSFET's power dissipation is carried and graded, lower = regression",
          "[qarlos-2845][crossref][mosfet]") {
    const json rows =
        rows_by_mpn(kelvin::build_mosfet_shard(fixture("qarlos_2845_mosfet_pd.ndjson")));
    REQUIRE(rows.size() == 4);
    REQUIRE(rows.at("TK9Q65W").value("power_dissipation", 0.0) == 80.0);
    REQUIRE(rows.at("IPN70R450P7S").value("power_dissipation", 0.0) == 7.1);

    const json r = kelvin::crossref::cross_reference(
        "mosfet", mosfet_spec(rows.at("TK9Q65W")),
        json::array({mosfet_spec(rows.at("IPN70R450P7S")), mosfet_spec(rows.at("IPA70R360P7S")),
                     mosfet_spec(rows.at("IPU80R600P7"))}));
    for (const auto& [mpn, note] :
         {std::pair<const char*, const char*>{
              "IPN70R450P7S",
              "lower power dissipation rating: 7.1 W against the original's 80 W (11.3x lower)"},
          std::pair<const char*, const char*>{
              "IPA70R360P7S",
              "lower power dissipation rating: 26.5 W against the original's 80 W (3.02x lower)"},
          std::pair<const char*, const char*>{
              "IPU80R600P7", "lower power dissipation rating: 60 W against the original's 80 W"}}) {
        const json* c = cand(r, mpn);
        REQUIRE(c != nullptr);
        INFO(c->dump(1));
        CHECK(verdict_of(*c, "power_dissipation") == "fail");
        CHECK(has_note(*c, note));
        CHECK(c->value("direction", "") != "upgrade");
        CHECK(c->value("grade", "") != "drop_in");
        CHECK(c->value("grade", "") != "minor_review");
    }

    const json m = rows_by_mpn(
        kelvin::build_mosfet_shard(fixture("qarlos_2827_mosfet_vgs_drive.ndjson")));
    const json back = kelvin::crossref::cross_reference(
        "mosfet", mosfet_spec(m.at("C2M0080120D")),
        json::array({mosfet_spec(m.at("IMW120R045M1"))}));
    REQUIRE(back["candidates"].size() == 1);
    INFO(back.dump(1));
    CHECK(verdict_of(back["candidates"][0], "power_dissipation") == "pass");
    CHECK_FALSE(has_note(back["candidates"][0], "power dissipation rating"));
}

// ABT #2855. Littelfuse AQ3400-02UTG (ESD array) states electrical.esdVoltageContact and
// esdVoltageAir 30 kV. Neither reached the row, so onsemi DF3A6.8FUT1G (no ESD rating on record)
// came back 'equivalent' / minor_review with no word about it. With the ratings carried:
// DF3A6.8FUT1G is UNVERIFIED on both with notes; Nexperia PESD5V0L1UA-QX (26 kV contact,
// 15 kV air) FAILs both; PESD5V0L1BA,115 (30 kV contact, 15 kV air) passes contact, FAILs air.
TEST_CASE("ABT #2855: a diode's IEC 61000-4-2 ESD ratings are carried and graded",
          "[qarlos-2855][crossref][diode]") {
    const json rows =
        rows_by_mpn(kelvin::build_diode_shard(fixture("qarlos_2855_diode_esd.ndjson")));
    REQUIRE(rows.size() == 4);
    REQUIRE(rows.at("AQ3400-02UTG").value("esd_voltage_contact", 0.0) == 30000.0);
    REQUIRE(rows.at("AQ3400-02UTG").value("esd_voltage_air", 0.0) == 30000.0);

    const json r = kelvin::crossref::cross_reference(
        "diode", diode_spec(rows.at("AQ3400-02UTG")),
        json::array({diode_spec(rows.at("DF3A6.8FUT1G")), diode_spec(rows.at("PESD5V0L1UA-QX")),
                     diode_spec(rows.at("PESD5V0L1BA,115"))}));
    const json* none = cand(r, "DF3A6.8FUT1G");
    REQUIRE(none != nullptr);
    {
        INFO(none->dump(1));
        CHECK(verdict_of(*none, "esd_voltage_contact") == "unverified");
        CHECK(verdict_of(*none, "esd_voltage_air") == "unverified");
        CHECK(has_note(*none, "the original is rated 30 kV ESD (IEC 61000-4-2 contact discharge); "
                              "the substitute's record states no contact rating"));
        CHECK(has_note(*none, "the original is rated 30 kV ESD (IEC 61000-4-2 air discharge); "
                              "the substitute's record states no air rating"));
    }
    const json* lower = cand(r, "PESD5V0L1UA-QX");
    REQUIRE(lower != nullptr);
    {
        INFO(lower->dump(1));
        CHECK(verdict_of(*lower, "esd_voltage_contact") == "fail");
        CHECK(verdict_of(*lower, "esd_voltage_air") == "fail");
        CHECK(has_note(*lower, "lower ESD withstand rating (IEC 61000-4-2 contact discharge): "
                               "26 kV against the original's 30 kV"));
        CHECK(lower->value("grade", "") != "drop_in");
    }
    const json* split = cand(r, "PESD5V0L1BA,115");
    REQUIRE(split != nullptr);
    {
        INFO(split->dump(1));
        CHECK(verdict_of(*split, "esd_voltage_contact") == "pass");
        CHECK(verdict_of(*split, "esd_voltage_air") == "fail");
        CHECK(has_note(*split, "lower ESD withstand rating (IEC 61000-4-2 air discharge): "
                               "15 kV against the original's 30 kV"));
    }
}

// ABT #2875. TI TLC2274A-Q1 states part.qualification "Automotive". AnalogRow never carried it,
// so the bare-Automotive-label gate never engaged and Analog Devices ADA4084-4S / AD8625 (no
// qualification on record) took it with no automotive-grade word. With it carried, each is
// automotive_grade UNVERIFIED with the label's note.
TEST_CASE("ABT #2875: an analog IC's qualification is carried, an Automotive original engages "
          "the automotive-grade gate",
          "[qarlos-2875][crossref][analog]") {
    const json rows = rows_by_mpn(
        kelvin::build_analog_shard(fixture("qarlos_2875_analog_qualification.ndjson")));
    REQUIRE(rows.size() == 3);
    REQUIRE(rows.at("TLC2274A-Q1").value("qualification", "") == "Automotive");
    REQUIRE(rows.at("ADA4084-4S").value("qualification", "") == "");

    const json r = kelvin::crossref::cross_reference(
        "analog", analog_spec(rows.at("TLC2274A-Q1")),
        json::array({analog_spec(rows.at("ADA4084-4S")), analog_spec(rows.at("AD8625"))}));
    for (const char* mpn : {"ADA4084-4S", "AD8625"}) {
        const json* c = cand(r, mpn);
        REQUIRE(c != nullptr);
        INFO(c->dump(1));
        CHECK(verdict_of(*c, "automotive_grade") == "unverified");
        CHECK(has_note(*c, "original is labelled \"Automotive\" (an automotive part); the "
                           "substitute's record states no qualification"));
        CHECK(c->value("grade", "") != "drop_in");
    }
}
