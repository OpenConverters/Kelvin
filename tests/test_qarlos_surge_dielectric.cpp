// ABT #2609 (diode surge current, IFSM) and ABT #2606 (MIL BX dielectric), owner decisions
// 2026-11-29. Real catalogue records, copied verbatim from the live data into
// tests/fixtures/qarlos_2609_diode_surge.ndjson and qarlos_2606_capacitor_bx.ndjson. Each is
// extracted into a shard, written and read back (the shard format), browsed (the row the web
// receives), turned into the ranker spec the way web/src/crossref.js builds it, and ranked.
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
#include "CrossRefClasses.hpp"
#include "Index.hpp"

using nlohmann::json;

namespace {
std::string fixture_path(const char* f) { return std::string(KELVIN_TEST_DIR) + "/fixtures/" + f; }
std::string tmp_path(const char* f) {
    return (std::filesystem::temp_directory_path() /
            (std::to_string(static_cast<long>(::getpid())) + "_" + f))
        .string();
}

json nz(const json& v) {
    return v.is_number() && v.get<double>() > 0 ? v : json(nullptr);
}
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

// mpn -> browse row, from a shard written to disk and read back.
const std::map<std::string, json>& diode_rows() {
    static const std::map<std::string, json> rows = [] {
        const std::string out = tmp_path("kelvin_test_2609_diode.kidx");
        kelvin::write_shard(out, kelvin::build_diode_shard(
                                     fixture_path("qarlos_2609_diode_surge.ndjson")));
        const auto sh = kelvin::read_diode_shard(out);
        std::map<std::string, json> m;
        const json b = kelvin::browse::browse_rows(sh, json{{"limit", 100}, {"curves", true}});
        for (const auto& r : b.at("rows")) m[r.at("mpn").get<std::string>()] = r;
        return m;
    }();
    return rows;
}
const std::map<std::string, json>& capacitor_rows() {
    static const std::map<std::string, json> rows = [] {
        const std::string out = tmp_path("kelvin_test_2606_capacitor.kidx");
        kelvin::write_shard(out, kelvin::build_capacitor_shard(
                                     fixture_path("qarlos_2606_capacitor_bx.ndjson")));
        const auto sh = kelvin::read_capacitor_shard(out);
        std::map<std::string, json> m;
        const json b = kelvin::browse::browse_rows(sh, json{{"limit", 100}, {"curves", true}});
        for (const auto& r : b.at("rows")) m[r.at("mpn").get<std::string>()] = r;
        return m;
    }();
    return rows;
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
}  // namespace

// ABT #2609. CMSH1-20M (Central, SMA, 20 V 1 A Schottky) states electrical.surgeCurrent 30 A;
// onsemi NSR1020MW2T1G / NSR0320MW2T1G (SOD-323) state 5 A. The surge rating never reached the
// shard, so both came back 'upgrade' with no word about a 6x lower I_FSM. Vishay SS12 (30 A)
// and onsemi MBRA120ET3G (40 A) carry it; Toshiba CRS06 states none.
TEST_CASE("ABT #2609: a diode's surge current (IFSM) is carried and graded, lower = downgrade",
          "[qarlos-2609][crossref][diode]") {
    const auto& rows = diode_rows();
    REQUIRE(rows.size() == 6);
    // Premise: the shard row carries the record's I_FSM; an unstated one is null, never 0.
    CHECK(rows.at("CMSH1-20M").value("surge_current", json()) == json(30.0));
    CHECK(rows.at("NSR1020MW2T1G").value("surge_current", json()) == json(5.0));
    CHECK(rows.at("NSR0320MW2T1G").value("surge_current", json()) == json(5.0));
    CHECK(rows.at("SS12").value("surge_current", json()) == json(30.0));
    CHECK(rows.at("MBRA120ET3G").value("surge_current", json()) == json(40.0));
    REQUIRE(rows.at("CRS06").contains("surge_current"));
    CHECK(rows.at("CRS06")["surge_current"].is_null());

    json cands = json::array();
    for (const char* m : {"NSR1020MW2T1G", "NSR0320MW2T1G", "SS12", "MBRA120ET3G", "CRS06"})
        cands.push_back(diode_spec(rows.at(m)));
    const json r =
        kelvin::crossref::cross_reference("diode", diode_spec(rows.at("CMSH1-20M")), cands);

    for (const char* m : {"NSR1020MW2T1G", "NSR0320MW2T1G"}) {
        const json* c = cand(r, m);
        REQUIRE(c != nullptr);
        INFO(m << " " << notes_of(*c));
        CHECK(verdict_of(*c, "surge_current") == "fail");
        CHECK(c->value("direction", "") != "upgrade");
        CHECK(c->value("direction", "") != "equivalent");
        CHECK(has_note(*c, "non-repetitive surge current (IFSM) 5 A against the original's "
                           "30 A (6x lower)"));
    }
    for (const char* m : {"SS12", "MBRA120ET3G"}) {
        const json* c = cand(r, m);
        REQUIRE(c != nullptr);
        INFO(m << " " << notes_of(*c));
        CHECK(verdict_of(*c, "surge_current") == "pass");
        CHECK_FALSE(has_note(*c, "surge current (IFSM)"));
    }
    // The substitute states none: UNVERIFIED and named, not a pass and not a FAIL.
    const json* crs = cand(r, "CRS06");
    REQUIRE(crs != nullptr);
    INFO("CRS06 " << notes_of(*crs));
    CHECK(verdict_of(*crs, "surge_current") == "unverified");
    CHECK(has_note(*crs, "the original's non-repetitive surge current (IFSM) is 30 A; the "
                         "substitute's record states none"));
    // A 5 A part ranks below a 30 A one that matches it otherwise.
    const json* nsr = cand(r, "NSR1020MW2T1G");
    const json* ss12 = cand(r, "SS12");
    REQUIRE((nsr && ss12));
    CHECK(nsr->value("penalty", 0.0) > ss12->value("penalty", 0.0));

    // The original states none: UNVERIFIED, no penalty-bearing verdict, no IFSM note.
    const json back = kelvin::crossref::cross_reference(
        "diode", diode_spec(rows.at("CRS06")), json::array({diode_spec(rows.at("CMSH1-20M"))}));
    REQUIRE(back["candidates"].size() == 1);
    CHECK(verdict_of(back["candidates"][0], "surge_current") == "unverified");
}


// ABT #2606, owner decision 2026-11-29. KEMET C192T473K1X5CP is a MIL-PRF-39014 BX part
// (dielectricCode 'BX', 47 nF 100 V). BX maps to X7R's temperature band (+/-15 %,
// -55..125 degC): Vishay FA14X7R2A473KNU00 (X7R) passes the dielectric check, FA18X7S2A473KRU00
// (X7S, +/-22 %) fails it exactly as X7R -> X7S does. Both were 'unverified' with a "could not
// be compared" note and the same penalty. Every EIA class-2 substitute of a BX original is
// also noted that BX limits the change under rated DC voltage (+15/-25 %), which no EIA code
// states.
TEST_CASE("ABT #2606: a BX original compares as X7R's band; X7S fails, every substitute "
          "gets the DC-bias note",
          "[qarlos-2606][crossref][capacitor]") {
    // The codes themselves.
    CHECK(kelvin::crossref::dielectric_regression("BX", "X7R").empty());
    CHECK(kelvin::crossref::dielectric_regression("X7R", "BX").empty());
    CHECK_FALSE(kelvin::crossref::dielectric_regression("BX", "X7S").empty());
    CHECK_FALSE(kelvin::crossref::class1_tc("BX").has_value());

    const auto& rows = capacitor_rows();
    REQUIRE(rows.size() == 3);
    // Premise: the rows carry the codes the records state.
    CHECK(rows.at("C192T473K1X5CP").value("dielectric_code", "") == "BX");
    CHECK(rows.at("FA14X7R2A473KNU00").value("dielectric_code", "") == "X7R");
    CHECK(rows.at("FA18X7S2A473KRU00").value("dielectric_code", "") == "X7S");

    json cands = json::array();
    for (const char* m : {"FA14X7R2A473KNU00", "FA18X7S2A473KRU00"})
        cands.push_back(capacitor_spec(rows.at(m)));
    const json r = kelvin::crossref::cross_reference(
        "capacitor", capacitor_spec(rows.at("C192T473K1X5CP")), cands);

    const json* x7r = cand(r, "FA14X7R2A473KNU00");
    const json* x7s = cand(r, "FA18X7S2A473KRU00");
    REQUIRE((x7r && x7s));
    for (const json* c : {x7r, x7s}) {
        INFO(c->value("mpn", "") << " " << notes_of(*c));
        CHECK_FALSE(has_note(*c, "could not be compared"));
        CHECK(has_note(*c, "BX also limits the capacitance change under rated DC voltage"));
    }
    {
        INFO("X7R " << notes_of(*x7r));
        CHECK(verdict_of(*x7r, "dielectric_code") == "pass");
        CHECK(verdict_of(*x7r, "dielectric_envelope") == "");
    }
    {
        INFO("X7S " << notes_of(*x7s));
        CHECK(verdict_of(*x7s, "dielectric_code") == "fail");
        CHECK(verdict_of(*x7s, "dielectric_envelope") == "fail");
        CHECK(has_note(*x7s, "+/-22% vs +/-15%"));
        CHECK(x7s->value("penalty", 0.0) > x7r->value("penalty", 0.0));
    }
}
