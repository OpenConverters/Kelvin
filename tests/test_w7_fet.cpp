// Qarlos rounds 50-51, MOSFET / diode notes and TVS rounding (wave 7, group "fet"). Real records,
// copied verbatim from TAS 179d9a8 into tests/fixtures/qarlos_w7_fet_*.ndjson, extracted into a
// shard, browsed (the row the web receives), turned into the ranker spec the way
// web/src/crossref.js builds it, and ranked.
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

// web/src/crossref.js XREF mosfet spec(), the fields these cases read.
json mosfet_spec(const json& r) {
    json s = base(r);
    s["vds"] = num_at(r, "vds_rated");
    s["id"] = num_at(r, "id_continuous");
    s["rds_on"] = num_at(r, "rds_on");
    s["rds_on_vgs"] = num_at(r, "rds_on_vgs");
    s["vgs_max"] = num_at(r, "vgs_max");
    s["vgs_threshold_max"] = num_at(r, "vgs_threshold_max");
    s["vgs_threshold_typ"] = num_at(r, "vgs_threshold_typ");
    s["technology"] = r.value("technology", "");
    s["qualification"] = r.value("qualification", "");
    s["channel"] = str_or_null(r, "channel");
    s["die_configuration"] = str_or_null(r, "die_configuration");
    s["internal_connection"] = str_or_null(r, "internal_connection");
    return s;
}

// web/src/crossref.js XREF diode spec(), the fields these cases read.
json diode_spec(const json& r) {
    json s = base(r);
    s["vrrm"] = num_at(r, "vrrm_rated");
    s["if_avg"] = num_at(r, "if_avg_rated");
    s["vf"] = num_at(r, "vf_typ");
    s["vf_test_current"] = num_at(r, "vf_test_current");
    s["technology"] = r.value("technology", "");
    s["vz_min_V"] = num_at(r, "vz_min");
    s["vz_max_V"] = num_at(r, "vz_max");
    for (const char* k : {"clamping_voltage", "clamping_current", "peak_pulse_power",
                          "peak_pulse_current"})
        s[k] = num_at(r, k);
    for (const char* k : {"clamping_waveform", "peak_pulse_power_waveform",
                          "peak_pulse_current_waveform"})
        s[k] = r.value(k, "");
    s["tvs_polarity"] = str_or_null(r, "tvs_polarity");
    return s;
}

// Rows keyed "manufacturer|mpn": two makers print the same 5.0SMDJ numbers.
template <class Shard>
json rows_by_key(const Shard& sh) {
    json m = json::object();
    const json page = kelvin::browse::browse_rows(sh, json{{"limit", 100}});
    for (const auto& r : page.at("rows"))
        m[r.at("manufacturer").template get<std::string>() + "|" +
          r.at("mpn").template get<std::string>()] = r;
    return m;
}
[[maybe_unused]] json mosfets() {
    return rows_by_key(kelvin::build_mosfet_shard(fixture("qarlos_w7_fet_mosfets.ndjson")));
}
[[maybe_unused]] json diodes() {
    return rows_by_key(kelvin::build_diode_shard(fixture("qarlos_w7_fet_diodes.ndjson")));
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
json rank(const char* cat, const json& o, const json& s) {
    const json r = kelvin::crossref::cross_reference(cat, o, json::array({s}));
    REQUIRE(r.at("candidates").size() == 1);
    return r["candidates"][0];
}
}  // namespace

// ABT #4047. Neither IRF730 nor IPP60R120C7 states the Vgs its Rds(on) is specified at; the pair
// passed Rds(on) with no word on it. Old code: no such note, so the has_note check fails.
TEST_CASE("ABT #4047: two on-resistances with no stated Vgs are compared as stated, and noted",
          "[qarlos-4047][crossref][mosfet]") {
    const json rows = mosfets();
    const json &o = rows.at("Vishay|IRF730"), &s = rows.at("Infineon|IPP60R120C7");
    REQUIRE(o.at("rds_on_vgs").is_null());
    REQUIRE(s.at("rds_on_vgs").is_null());
    const json c = rank("mosfet", mosfet_spec(o), mosfet_spec(s));
    INFO(c.dump(1));
    CHECK(verdict_of(c, "rds_on") == "pass");
    CHECK(verdict_of(c, "rds_on_basis") == "");
    CHECK(has_note(c, "on-resistance (original 1 ohm, substitute 0.12 ohm) is compared as stated: "
                      "neither record states the Vgs"));
    // Both stated (10 V): no such note.
    const json d = rank("mosfet", mosfet_spec(rows.at("Diodes Inc.|DMTH3002LPS")),
                        mosfet_spec(rows.at("Infineon|BSC010N04LS6")));
    CHECK_FALSE(has_note(d, "is compared as stated: neither record states the Vgs"));
}


// ABT #4048. 387.7 A and 387.6 A, both 5000 W and 12.9 V at 10/1000 us, are one rating printed
// twice. Old code: peak_pulse_current 'warn' with the "survives less surge current" note.
TEST_CASE("ABT #4048: a TVS pulse current within 0.5 % at the same power and clamp is the same",
          "[qarlos-4048][crossref][diode]") {
    const json rows = diodes();
    const json o = diode_spec(rows.at("Bourns|5.0SMDJ7.5A"));
    const json s = diode_spec(rows.at("Littelfuse|5.0SMDJ7.5AS"));
    REQUIRE(o.at("peak_pulse_current") == 387.7);
    REQUIRE(s.at("peak_pulse_current") == 387.6);
    {
        const json c = rank("diode", o, s);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "peak_pulse_current") == "pass");
        CHECK_FALSE(has_note(c, "survives less surge current"));
    }
    {  // A real shortfall: 367.6 A at 13.6 V.
        const json c = rank("diode", o, diode_spec(rows.at("Littelfuse|5.0SMDJ8.0AS")));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "peak_pulse_current") == "warn");
        CHECK(has_note(c, "survives less surge current"));
    }
    {  // In-test probe: a different clamping voltage is not the same rating, so it still warns.
        json p = s;
        p["clamping_voltage"] = 13.0;
        CHECK(verdict_of(rank("diode", o, p), "peak_pulse_current") == "warn");
    }
}


// ABT #4049. "states 0.95 V at no forward current" read as a voltage at zero current. Old code
// prints that text, so both note checks fail.
TEST_CASE("ABT #4049: a forward voltage with no test current is said to state none",
          "[qarlos-4049][crossref][diode]") {
    const json rows = diodes();
    const json &o = rows.at("Panjit|SC4200VPC"), &s = rows.at("Taiwan Semiconductor|SS520ALH");
    REQUIRE(o.at("vf_test_current").is_number());
    REQUIRE(s.at("vf_test_current").is_null());
    const json c = rank("diode", diode_spec(o), diode_spec(s));
    INFO(c.dump(1));
    CHECK(verdict_of(c, "vf_basis") == "unverified");
    CHECK(has_note(c, "record states 0.95 V with no test current stated"));
    CHECK_FALSE(has_note(c, "at no forward current"));
}


// ABT #3268. BSC010N04LS6 stores the sheet's MAXIMUM 2.3 V as its nominal (a TAS defect), and the
// note then said "its maximum is higher still", which is false. All the record proves is that the
// maximum is at least the stated figure, so above the original's 2 V. Old code fails both notes.
TEST_CASE("ABT #3268: a nominal gate threshold above the original's maximum claims no higher one",
          "[qarlos-3268][crossref][mosfet]") {
    const json rows = mosfets();
    const json c = rank("mosfet", mosfet_spec(rows.at("Diodes Inc.|DMTH3002LPS")),
                        mosfet_spec(rows.at("Infineon|BSC010N04LS6")));
    INFO(c.dump(1));
    CHECK(verdict_of(c, "vgs_threshold_max") == "warn");
    CHECK(has_note(c, "so its maximum is above it too"));
    CHECK_FALSE(has_note(c, "higher still"));
}

