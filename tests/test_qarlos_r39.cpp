// Qarlos round 39 (Kelvin v27 49e5758). Real catalogue records, copied verbatim from the live
// data (tools/qarlos/bench/refresh-1203/public-data) into tests/fixtures/qarlos_30*.ndjson. Each
// is extracted into a shard, browsed (the row the web receives), turned into the ranker spec the
// way web/src/crossref.js builds it, and ranked.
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
    s["power_dissipation"] = num_at(r, "power_dissipation");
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
    s["tj_max"] = raw(r, "tj_max");
    s["qualification"] = r.value("qualification", "");
    return s;
}

// Rows keyed "manufacturer|mpn": two vendors' 1SMA5940 share one MPN.
template <class Shard>
json rows_by_key(const Shard& sh) {
    json m = json::object();
    const json b = kelvin::browse::browse_rows(sh, json{{"limit", 100}});
    for (const auto& r : b.at("rows"))
        m[r.at("manufacturer").get<std::string>() + "|" + r.at("mpn").get<std::string>()] = r;
    return m;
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
bool lists(const json& row, const char* field) {
    if (!row.contains("provenanceRetractedFields")) return false;
    for (const auto& f : row["provenanceRetractedFields"])
        if (f == field) return true;
    return false;
}
}  // namespace

// ABT #3023. Vishay SMAZ5940B-M3/5A and the Taiwan Semiconductor / Panjit 1SMA5940 are the same
// 43 V 5 % zener (Vz 43 V at 8.7 mA). Vishay prints its window rounded to 0.1 V (40.9-45.2 V),
// the others unrounded (40.85-45.15 V). That 0.05 V (0.12 % of 43 V) was graded a looser
// breakdown grade (vz_tolerance_pct WARN, 4.99 % vs 5 %) and a band "reaching outside the
// original's" (zener_voltage FAIL), so the substitute came back a major_review downgrade.
// Owner 2026-12-06: a Vz difference of at most 0.5 % of the nominal is rounding — the same
// voltage, PASS and no note.
TEST_CASE("ABT #3023: a zener band differing from the original's by datasheet rounding is the "
          "same voltage",
          "[qarlos-3023][crossref][diode]") {
    const json rows =
        rows_by_key(kelvin::build_diode_shard(fixture("qarlos_3023_zener_rounding.ndjson")));
    REQUIRE(rows.size() == 3);
    const json& o = rows.at("Vishay|SMAZ5940B-M3/5A");
    REQUIRE(o.at("vz_min").get<double>() == 40.9);
    REQUIRE(o.at("vz_max").get<double>() == 45.2);
    REQUIRE(o.at("vrrm_rated").get<double>() == 43.0);
    for (const char* key : {"Taiwan Semiconductor|1SMA5940", "Panjit|1SMA5940"}) {
        REQUIRE(rows.at(key).at("vz_min").get<double>() == 40.85);
        REQUIRE(rows.at(key).at("vz_max").get<double>() == 45.15);
    }

    const json r = kelvin::crossref::cross_reference(
        "diode", diode_spec(o),
        json::array({diode_spec(rows.at("Taiwan Semiconductor|1SMA5940")),
                     diode_spec(rows.at("Panjit|1SMA5940"))}));
    REQUIRE(r.at("candidates").size() == 2);
    for (const auto& c : r.at("candidates")) {
        INFO(c.dump(1));
        CHECK(verdict_of(c, "zener_voltage") == "pass");
        CHECK(verdict_of(c, "vz_tolerance_pct") == "pass");
        CHECK_FALSE(has_note(c, "reaching outside the original's"));
        CHECK_FALSE(has_note(c, "looser breakdown grade"));
        CHECK(c.value("direction", "") != "downgrade");
        CHECK(c.value("grade", "") != "major_review");
        CHECK(c.value("grade", "") != "not_recommended");
    }
}
