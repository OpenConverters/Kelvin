// Qarlos rounds 52-53, MOSFET / diode rules (wave 7, group "fet2"). Real records, copied verbatim
// from TAS 179d9a8 into tests/fixtures/w7_fet2_*.ndjson, extracted into a shard, browsed (the row
// the web receives), turned into the ranker spec the way web/src/crossref.js builds it, and ranked.
#include <string>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "Index.hpp"

using nlohmann::json;

namespace {
std::string fixture(const char* f) { return std::string(KELVIN_TEST_DIR) + "/fixtures/" + f; }

json raw(const json& r, const char* k) {
    return r.contains(k) && !r[k].is_null() ? r[k] : json(nullptr);
}
json num_at(const json& r, const char* k) {
    const json v = raw(r, k);
    return v.is_number() && v.get<double>() > 0 ? v : json(nullptr);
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

// web/src/crossref.js XREF diode spec(), the fields these cases read.
json diode_spec(const json& r) {
    json s = base(r);
    s["vrrm"] = num_at(r, "vrrm_rated");
    s["vrrm_withdrawn"] = num_at(r, "vrrm_withdrawn");
    s["if_avg"] = num_at(r, "if_avg_rated");
    s["vf"] = num_at(r, "vf_typ");
    s["vf_test_current"] = num_at(r, "vf_test_current");
    s["qrr"] = raw(r, "qrr");
    s["trr"] = raw(r, "trr");
    s["technology"] = r.value("technology", "");
    s["qualification"] = r.value("qualification", "");
    s["tj_max"] = raw(r, "tj_max");
    s["junction_capacitance_vr"] = raw(r, "junction_capacitance_vr");
    for (const char* k : {"clamping_voltage", "clamping_current", "peak_pulse_power",
                          "peak_pulse_current", "junction_capacitance", "surge_current",
                          "reverse_leakage", "power_dissipation", "number_of_elements"})
        s[k] = num_at(r, k);
    for (const char* k : {"clamping_waveform", "peak_pulse_power_waveform",
                          "peak_pulse_current_waveform"})
        s[k] = r.value(k, "");
    for (const char* k : {"tvs_polarity", "die_configuration", "internal_connection"})
        s[k] = str_or_null(r, k);
    return s;
}

// web/src/crossref.js XREF mosfet spec(), the fields these cases read.
json mosfet_spec(const json& r) {
    json s = base(r);
    s["vds"] = num_at(r, "vds_rated");
    s["id"] = num_at(r, "id_continuous");
    s["qg"] = num_at(r, "qg_total");
    for (const char* k : {"rds_on", "rds_on_vgs", "qg_vgs", "coss", "coss_vds", "vgs_max",
                          "vgs_threshold_max", "vgs_threshold_typ", "power_dissipation", "rth_jc",
                          "id_pulsed", "vds_withdrawn"})
        s[k] = num_at(r, k);
    for (const char* k : {"tj_max", "qrr", "trr", "id_ambient_ta", "id_ambient_a",
                          "id_transient_ta", "id_transient_a", "id_transient_s", "pd_ambient_ta",
                          "pd_ambient_w", "pd_ambient_limit_s"})
        s[k] = raw(r, k);
    s["technology"] = r.value("technology", "");
    s["qualification"] = r.value("qualification", "");
    for (const char* k : {"channel", "die_configuration", "internal_connection"})
        s[k] = str_or_null(r, k);
    return s;
}

// Rows keyed "manufacturer|mpn".
template <class Shard>
json rows_by_key(const Shard& sh) {
    json m = json::object();
    const json page = kelvin::browse::browse_rows(sh, json{{"limit", 100}});
    for (const auto& r : page.at("rows"))
        m[r.at("manufacturer").template get<std::string>() + "|" +
          r.at("mpn").template get<std::string>()] = r;
    return m;
}
json diodes() {
    return rows_by_key(kelvin::build_diode_shard(fixture("w7_fet2_diodes.ndjson")));
}
json mosfets() {
    return rows_by_key(kelvin::build_mosfet_shard(fixture("w7_fet2_mosfets.ndjson")));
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

// ABT #4124. BAY73 is a 125 V signal diode whose record states no class; 1.5KE150CA is a TVS with
// a 128 V standoff. Old code: vrrm "pass", direction "equivalent", no word on the TVS, so every
// check on the substitute below fails.
TEST_CASE("ABT #4124: a TVS for a diode that is not a protection part", "[w7-fet2][crossref][diode]") {
    const json rows = diodes();
    const json bay = diode_spec(rows.at("onsemi|BAY73")),
               tvs = diode_spec(rows.at("Littelfuse|1.5KE150CA")),
               sig = diode_spec(rows.at("Central Semiconductor|1N4148"));
    REQUIRE(bay.at("technology") == "");
    REQUIRE(bay.at("vrrm") == 125.0);
    REQUIRE(tvs.at("technology") == "tvs");
    REQUIRE(tvs.at("vrrm") == 128.0);
    REQUIRE(sig.at("technology") == "switching");
    {  // The original states no class: no inference about it.
        const json c = rank("diode", bay, tvs);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "vrrm") == "unverified");
        CHECK(verdict_of(c, "technology").empty());
        CHECK(c.at("direction") != "equivalent");
        CHECK(c.at("direction") != "upgrade");
        CHECK(has_note(c, "the substitute is a surge-protection part (TVS diode)"));
    }
    {  // The original states another class: FAIL on the class.
        const json c = rank("diode", sig, tvs);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "technology") == "fail");
        CHECK(verdict_of(c, "vrrm") == "unverified");
        CHECK(c.at("grade") == "major_review");
        CHECK(has_note(c, "is a different class (switching)"));
    }
    {  // A TVS for a TVS, and a plain diode for a plain one: untouched.
        const json c = rank("diode", tvs, tvs);
        CHECK(verdict_of(c, "vrrm") == "pass");
        CHECK_FALSE(has_note(c, "surge-protection part"));
        CHECK_FALSE(has_note(rank("diode", bay, sig), "surge-protection part"));
    }
}

// ABT #4127. BSC120N03MS G carries 39 A continuously; AON2420 states 32 A pulsed, 8 A at 25 degC
// ambient and no continuous rating. Old code: id "unverified", direction "upgrade", and no word on
// the 32 A, so every check of the first block fails.
TEST_CASE("ABT #4127: a pulsed drain current below the original's continuous one",
          "[w7-fet2][crossref][mosfet]") {
    const json rows = mosfets();
    const json o = mosfet_spec(rows.at("Infineon|BSC120N03MS G")),
               s = mosfet_spec(rows.at("Alpha & Omega Semiconductor|AON2420"));
    REQUIRE(o.at("id") == 39.0);
    REQUIRE(o.at("id_pulsed") == 156.0);
    REQUIRE(s.at("id").is_null());
    REQUIRE(s.at("id_pulsed") == 32.0);
    {
        const json c = rank("mosfet", o, s);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "id") == "warn");
        CHECK(c.at("grade") != "no_substitute");  // a WARN, not a rejection
        CHECK(c.at("direction") != "upgrade");
        CHECK(c.at("direction") != "equivalent");
        CHECK(has_note(c, "PULSED drain current limit, 32 A, is below the original's continuous "
                          "drain current (Id) of 39 A"));
        CHECK(has_note(c, "8 A at 25 degC ambient"));
    }
    {  // In-test probe: a pulsed limit above it proves nothing, so the one-sided rule stands.
        json p = s;
        p["id_pulsed"] = 45.0;
        const json c = rank("mosfet", o, p);
        CHECK(verdict_of(c, "id") == "unverified");
        CHECK_FALSE(has_note(c, "PULSED"));
    }
    {  // The substitute states a continuous rating: its pulsed one is not read.
        const json c = rank("mosfet", o, o);
        CHECK(verdict_of(c, "id") == "pass");
        CHECK_FALSE(has_note(c, "PULSED"));
    }
}

// ABT #4127, last comment (r52 #123). 96 nC at 10 V against 32 nC at no stated Vgs: Qg stays
// unverified, but the higher figure cannot stand beside "upgrade". Old code: "upgrade".
TEST_CASE("ABT #4127: no upgrade while a higher gate charge is unverified",
          "[w7-fet2][crossref][mosfet]") {
    const json rows = mosfets();
    const json o = mosfet_spec(rows.at("Vishay|SiHP186N60EF")),
               s = mosfet_spec(rows.at("Infineon|IPP60R125C6"));
    REQUIRE(o.at("qg_vgs").is_null());
    REQUIRE(s.at("qg_vgs") == 10.0);
    const json c = rank("mosfet", o, s);
    INFO(c.dump(1));
    CHECK(verdict_of(c, "qg") == "unverified");
    CHECK(c.at("direction") == "mixed");
    // In-test probe: the lower figure, still unverified, leaves the direction alone.
    json p = s;
    p["qg"] = 2.0e-8;
    const json d = rank("mosfet", o, p);
    CHECK(verdict_of(d, "qg") == "unverified");
    CHECK(d.at("direction") == "upgrade");
}

// ABT #4126. 17 mohm -> 23 mohm (+35 %) was a "warn" row with nothing beside it. Old code: no such
// note, so the first has_note check fails.
TEST_CASE("ABT #4126: an Rds(on) warn names both values and the conduction loss",
          "[w7-fet2][crossref][mosfet]") {
    const json rows = mosfets();
    const json o = mosfet_spec(rows.at("Infineon|IPDQ65R017CFD7A")),
               s = mosfet_spec(rows.at("Littelfuse|IXTK120N65X2"));
    const json c = rank("mosfet", o, s);
    INFO(c.dump(1));
    CHECK(verdict_of(c, "rds_on") == "warn");
    CHECK(has_note(c, "higher on-resistance: 23 mohm against the original's 17 mohm (+35"));
    CHECK(has_note(c, "conduction loss rises in the same proportion"));
    // The other way round it is lower: a pass, and no such note.
    const json d = rank("mosfet", s, o);
    CHECK(verdict_of(d, "rds_on") == "pass");
    CHECK_FALSE(has_note(d, "higher on-resistance"));
}

// ABT #4125. The record holds 600 V and 17 ns under a source it has retracted. Old code: "the
// original's record states no reverse voltage rating", and no word on the trr behind the worse
// verdict, so the notes and the vrrm_withdrawn premise all fail there.
TEST_CASE("ABT #4125: a withdrawn rating and a withdrawn trr are named",
          "[w7-fet2][crossref][diode]") {
    const json rows = diodes();
    const json o = diode_spec(rows.at("Vishay|VS-HFA08TA60C-M3"));
    REQUIRE(o.at("vrrm").is_null());
    REQUIRE(o.at("vrrm_withdrawn") == 600.0);
    for (const char* mpn : {"SF1005G", "UG1004G"}) {
        const json s = diode_spec(rows.at(std::string("Taiwan Semiconductor|") + mpn));
        REQUIRE(s.at("vrrm_withdrawn").is_null());
        const json c = rank("diode", o, s);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "vrrm") == "unverified");
        CHECK(has_note(c, "the original's reverse voltage rating of 600 V is withdrawn: its only "
                          "source is retracted (category browse page cited no exact order code"));
        CHECK_FALSE(has_note(c, "states no reverse voltage rating"));
        const std::string trr = verdict_of(c, "trr");
        CHECK((trr == "warn" || trr == "fail"));  // the verdict stands
        CHECK(has_note(c, "the comparison came out worse and that verdict stands"));
        CHECK(has_note(c, kelvin::crossref::param_label("trr")));
    }
    // As the substitute: the hard rating is withdrawn, not "none".
    const json b = rank("diode", diode_spec(rows.at("Taiwan Semiconductor|SF1005G")), o);
    INFO(b.dump(1));
    CHECK(has_note(b, "the substitute's rating of 600 V is withdrawn"));
}
