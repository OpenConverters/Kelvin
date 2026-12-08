// Qarlos rounds 40-42 (Kelvin v27 49e5758), diode family. Real catalogue records, copied verbatim
// from the live data (tools/qarlos/bench/refresh-1203/public-data) into tests/fixtures/qarlos_31*.ndjson.
// Each is extracted into a shard, browsed (the row the web receives), turned into the ranker spec
// the way web/src/crossref.js builds it, and ranked.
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
json only_candidate(const json& r) {
    REQUIRE(r.at("candidates").size() == 1);
    return r.at("candidates").at(0);
}
}  // namespace

// ABT #3117, #3139, #3141, #3244. A TVS breakdown grade is DERIVED from the two band edges a
// datasheet prints to 0.1 V, so two 5 % grades come out 4.87-5.05 %. The strict compare graded
// the higher one a "looser breakdown grade" (vz_tolerance_pct WARN). Lead 2026-12-08 (R3): the
// #3023 rounding rule (an edge difference of at most 0.5 % of the nominal) also covers the
// derived grade, i.e. a substitute grade at most 0.5 points above the original's is the same
// grade: PASS, no note. A 10 % grade against a 5 % one is still a looser grade (control).
TEST_CASE("ABT #3117 #3139 #3141 #3244: two 5 % TVS grades apart only by datasheet rounding are "
          "the same grade",
          "[qarlos-3117][crossref][diode]") {
    const json rows =
        rows_by_key(kelvin::build_diode_shard(fixture("qarlos_3117_tvs_grade_rounding.ndjson")));
    REQUIRE(rows.size() == 10);
    struct Pair { const char* orig; const char* sub; };
    const Pair same[] = {
        {"Taiwan Semiconductor|1.5KE51CA", "Littelfuse|LCE45A"},           // #3117 5.00 / 5.03 %
        {"Panjit|SMF22A", "Nexperia|PTVS24VS1UTR-QX"},                     // #3139 4.87 / 4.98 %
        {"Vishay|SM15T36CA-M3/9AT", "Littelfuse|SMDJ33A"},                 // #3141 5.00 / 5.05 %
        {"Alpha & Omega Semiconductor|SMCJ6.0CA", "Littelfuse|5.0SMDJ6.5CAS"},  // #3244 4.99 / 5.00 %
    };
    for (const auto& p : same) {
        INFO(p.orig << " -> " << p.sub);
        const json& o = rows.at(p.orig);
        const json& s = rows.at(p.sub);
        REQUIRE(o.at("vz_tolerance").is_number());
        REQUIRE(s.at("vz_tolerance").is_number());
        // The premise: the substitute's derived grade IS numerically above the original's.
        REQUIRE(s.at("vz_tolerance").get<double>() > o.at("vz_tolerance").get<double>());
        const json c = only_candidate(
            kelvin::crossref::cross_reference("diode", diode_spec(o), json::array({diode_spec(s)})));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "vz_tolerance_pct") == "pass");
        CHECK_FALSE(has_note(c, "looser breakdown grade"));
    }

    // Control: Taiwan SMAJ24 (26.7-32.6 V, a 9.95 % grade) for SMAJ24A (26.7-29.5 V, 4.98 %).
    const json c = only_candidate(kelvin::crossref::cross_reference(
        "diode", diode_spec(rows.at("Taiwan Semiconductor|SMAJ24A")),
        json::array({diode_spec(rows.at("Taiwan Semiconductor|SMAJ24"))})));
    INFO(c.dump(1));
    CHECK(verdict_of(c, "vz_tolerance_pct") == "warn");
    CHECK(has_note(c, "looser breakdown grade"));
}

// ABT #3166. ROHM RBR2LB40CTBR1 (40 V 2 A SMB Schottky) states a reverse leakage of 100 uA; Panjit
// SR34 states 200 uA and Vishay SS34 500 uA. The value was in the shard (DiodeRow.reverse_leakage)
// but never reached the ranker, so SR34 came back drop_in with no word about 2x the leakage. Lead
// 2026-12-08 (R1): the catalogue states it, so it is compared lower-is-better: a higher value
// WARNs with a note naming both (a secondary axis: never FAIL), a lower one passes, one side
// unstated is UNVERIFIED with a note.
TEST_CASE("ABT #3166: a diode substitute with higher stated reverse leakage warns",
          "[qarlos-3166][crossref][diode]") {
    const json rows =
        rows_by_key(kelvin::build_diode_shard(fixture("qarlos_3166_reverse_leakage.ndjson")));
    REQUIRE(rows.size() == 5);
    const json& o = rows.at("ROHM|RBR2LB40CTBR1");
    REQUIRE(o.at("reverse_leakage").get<double>() == 0.0001);
    REQUIRE(rows.at("Panjit|SR34").at("reverse_leakage").get<double>() == 0.0002);
    REQUIRE(rows.at("Vishay|SS34").at("reverse_leakage").get<double>() == 0.0005);
    REQUIRE(rows.at("Bourns|CD214B-B240R").at("reverse_leakage").get<double>() == 2.5e-05);
    REQUIRE(rows.at("Diodes Inc.|B240").at("reverse_leakage").is_null());

    auto rank = [&](const char* key) {
        return only_candidate(kelvin::crossref::cross_reference(
            "diode", diode_spec(o), json::array({diode_spec(rows.at(key))})));
    };
    for (const char* key : {"Panjit|SR34", "Vishay|SS34"}) {
        const json c = rank(key);
        INFO(key << "\n" << c.dump(1));
        CHECK(verdict_of(c, "reverse_leakage") == "warn");
        CHECK(has_note(c, "higher reverse leakage"));
        CHECK(c.value("grade", "") != "drop_in");
    }
    {
        const json c = rank("Bourns|CD214B-B240R");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "reverse_leakage") == "pass");
        CHECK_FALSE(has_note(c, "reverse leakage"));
    }
    {
        const json c = rank("Diodes Inc.|B240");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "reverse_leakage") == "unverified");
        CHECK(has_note(c, "reverse leakage stated by the original only (100 uA)"));
    }
}

// ABT #3259. 15KP24A (Littelfuse-style 15 kW TVS) states 369 A / 15 kW at 10/1000 us; the Nexperia
// MMBZ27VUA-QX states 4.5 A at 8/20 us. The 2026-10-25 rule left every mismatched waveform
// UNVERIFIED, so the 4.5 A part came back with its peak pulse current 'unverified'. Alf
// 2026-12-08: a TVS rating only falls as the impulse lengthens, so a rating at a SHORTER impulse
// already below the original's at a LONGER one FAILS. Every other mismatch stays UNVERIFIED: the
// reverse direction (the 369 A at 10/1000 offered for the 4.5 A at 8/20) proves nothing.
TEST_CASE("ABT #3259: a peak pulse current below the original's at a shorter impulse fails",
          "[qarlos-3259][crossref][diode]") {
    const json rows = rows_by_key(
        kelvin::build_diode_shard(fixture("qarlos_3259_tvs_waveform_dominance.ndjson")));
    REQUIRE(rows.size() == 2);
    json big, small;
    for (const auto& [k, r] : rows.items()) {
        if (r.at("mpn") == "15KP24A") big = r;
        if (r.at("mpn") == "MMBZ27VUA-QX") small = r;
    }
    REQUIRE(big.is_object());
    REQUIRE(small.is_object());
    // The premise: 369 A at 10/1000 against 4.5 A at 8/20, as the records state.
    REQUIRE(big.at("peak_pulse_current").get<double>() == 369.0);
    REQUIRE(big.at("peak_pulse_current_waveform") == "10/1000");
    REQUIRE(small.at("peak_pulse_current").get<double>() == 4.5);
    REQUIRE(small.at("peak_pulse_current_waveform") == "8/20");
    {
        const json c = only_candidate(kelvin::crossref::cross_reference(
            "diode", diode_spec(big), json::array({diode_spec(small)})));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "peak_pulse_current") == "fail");
        CHECK(has_note(c, "already below it at a shorter impulse"));
        CHECK_FALSE(has_note(c, "peak pulse current stated at different or unstated impulses"));
        CHECK(c.value("grade", "") != "drop_in");
        CHECK(c.value("status", "") != "recommended");
    }
    {  // The reverse: a longer-impulse rating says nothing about the shorter one.
        const json c = only_candidate(kelvin::crossref::cross_reference(
            "diode", diode_spec(small), json::array({diode_spec(big)})));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "peak_pulse_current") == "unverified");
        CHECK(has_note(c, "peak pulse current stated at different or unstated impulses"));
        CHECK_FALSE(has_note(c, "already below it at a shorter impulse"));
    }
}
