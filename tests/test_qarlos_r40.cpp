// Qarlos rounds 40-42 (Kelvin v27 49e5758). Real catalogue records, copied verbatim from the live
// data (tools/qarlos/bench/refresh-1203/public-data) into tests/fixtures/qarlos_3*.ndjson. Each
// is extracted into a shard, browsed (the row the web receives), turned into the ranker spec the
// way web/src/crossref.js builds it, and ranked.
#include <algorithm>
#include <string>
#include <tuple>
#include <vector>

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
    s["rms_phase_jitter"] = num_at(r, "rms_phase_jitter");
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    return s;
}

// web/src/crossref.js XREF resistor spec().
json resistor_spec(const json& r) {
    json s = base(r);
    s["value_si"] = num_at(r, "resistance");
    s["power_rating"] = num_at(r, "power_rating");
    s["tolerance_pct"] = r.contains("tolerance") && r["tolerance"].is_number() &&
                                 r["tolerance"].get<double>() > 0
                             ? json(r["tolerance"].get<double>() * 100)
                             : json(nullptr);
    s["family"] = r.value("family", "");
    s["power_rating_temperature"] = raw(r, "power_rating_temperature");
    s["derating_temperature"] = raw(r, "derating_temperature");
    s["derating_amplitude"] = raw(r, "derating_amplitude");
    s["technology"] = r.value("technology", "");
    s["tcr"] = raw(r, "tcr");
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["current_sense"] = r.value("current_sense", false) == true;
    s["pulse_withstanding"] = r.value("pulse_withstanding", false) == true;
    s["max_voltage_V"] = num_at(r, "max_voltage");
    s["number_of_elements"] = num_at(r, "number_of_elements");
    s["internal_connection"] = str_or_null(r, "internal_connection");
    return s;
}

// web/src/crossref.js XREF varistor spec().
json varistor_spec(const json& r) {
    json s = base(r);
    s["value_si"] = num_at(r, "varistor_voltage");
    s["clamping_voltage"] = num_at(r, "clamping_voltage");
    s["peak_surge_current"] = num_at(r, "peak_surge_current");
    s["max_continuous_dc_voltage"] = num_at(r, "max_continuous_dc_voltage");
    s["capacitance"] = num_at(r, "capacitance");
    s["max_continuous_ac_voltage"] = num_at(r, "max_continuous_ac_voltage");
    s["energy_absorption"] = num_at(r, "energy_absorption");
    s["surge_waveform"] = r.value("surge_waveform", "");
    s["clamping_current"] = num_at(r, "clamping_current");
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["technology"] = r.value("technology", "");
    return s;
}

template <class Shard>
json rows_by_mpn(const Shard& sh) {
    json m = json::object();
    const json b = kelvin::browse::browse_rows(sh, json{{"limit", 100}});
    for (const auto& r : b.at("rows")) m[r.at("mpn").get<std::string>()] = r;
    return m;
}

const json& cand_of(const json& r, const std::string& mpn) {
    for (const auto& c : r.at("candidates"))
        if (c.value("mpn", "") == mpn) return c;
    FAIL("candidate " << mpn << " not ranked");
    static const json none;
    return none;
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

// ABT #3115. RMS phase jitter (TDAS electrical.rmsPhaseJitter) reached the row but never the
// ranker, so a 100 fs VCXO took a 6 ps one with no word about it. Now: lower or equal passes, a
// higher figure WARNs with a note naming both (R1, a stated field compared in its natural
// direction; not a primary limit, so never a FAIL). The ticket's own pair (AK1BDBR1-156.2500T3,
// 35 fs, against 634L15623I2T, no figure on record) gets the jitter row as UNVERIFIED instead of
// no row at all.
TEST_CASE("ABT #3115: RMS phase jitter is compared, a higher figure WARNs with both values",
          "[qarlos-3115][crossref][timing]") {
    const json rows = rows_by_mpn(kelvin::build_timing_shard(fixture("qarlos_3115_timing_jitter.ndjson")));
    REQUIRE(rows.size() == 5);
    REQUIRE(rows.at("ABLJO-V-120.000MHZ").at("rms_phase_jitter").get<double>() == 1e-13);
    REQUIRE(rows.at("ASVV-120.000MHZ-N102-T").at("rms_phase_jitter").get<double>() == 6e-12);

    const json r = kelvin::crossref::cross_reference(
        "timeBase", timing_spec(rows.at("ABLJO-V-120.000MHZ")),
        json::array({timing_spec(rows.at("ABLJO-V-120.000MHZ-T")),
                     timing_spec(rows.at("ASVV-120.000MHZ-N102-T"))}));
    const json& same = cand_of(r, "ABLJO-V-120.000MHZ-T");
    const json& worse = cand_of(r, "ASVV-120.000MHZ-N102-T");
    INFO(worse.dump(1));
    CHECK(verdict_of(same, "rms_phase_jitter") == "pass");
    CHECK_FALSE(has_note(same, "phase jitter"));
    CHECK(verdict_of(worse, "rms_phase_jitter") == "warn");
    CHECK(has_note(worse, "higher RMS phase jitter: the substitute's 6000 fs against the "
                          "original's 100 fs"));
    CHECK(worse.value("grade", "") != "drop_in");

    // The ticket's pair: the substitute's record states no jitter.
    const json t = kelvin::crossref::cross_reference(
        "timeBase", timing_spec(rows.at("AK1BDBR1-156.2500T3")),
        json::array({timing_spec(rows.at("634L15623I2T"))}));
    CHECK(verdict_of(cand_of(t, "634L15623I2T"), "rms_phase_jitter") == "unverified");
}

// ABT #3243. AX7DAF1-408.0000T states 125 fs RMS phase jitter; XLL736408.000000I states none.
// The swap came back 'equivalent' with no word about jitter. Now the jitter row is UNVERIFIED,
// a note names the original's figure, and the direction is 'unknown' (the timing rule for an
// accuracy figure the original states and the substitute does not). No cap (R1).
TEST_CASE("ABT #3243: an RMS phase jitter stated by the original only is disclosed",
          "[qarlos-3243][crossref][timing]") {
    const json rows = rows_by_mpn(
        kelvin::build_timing_shard(fixture("qarlos_3243_timing_jitter_one_side.ndjson")));
    REQUIRE(rows.size() == 2);
    REQUIRE(rows.at("AX7DAF1-408.0000T").at("rms_phase_jitter").get<double>() == 1.25e-13);
    REQUIRE(rows.at("XLL736408.000000I").at("rms_phase_jitter").is_null());

    const json r = kelvin::crossref::cross_reference(
        "timeBase", timing_spec(rows.at("AX7DAF1-408.0000T")),
        json::array({timing_spec(rows.at("XLL736408.000000I"))}));
    const json& c = cand_of(r, "XLL736408.000000I");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "rms_phase_jitter") == "unverified");
    CHECK(has_note(c, "the original's RMS phase jitter is 125 fs; the substitute's record states "
                      "none"));
    CHECK(c.value("direction", "") == "unknown");
}

// ABT #3152. XLH530133.330000I (pin 1 outputEnable) against ASFL1-133.330MHZ-EC-T (standby):
// rejected, rightly (a different control function), but the note called it "a different
// pinout". Both parts have the control pin; the records establish a different FUNCTION on it.
// R4: the note no longer claims a pinout difference for two control functions.
TEST_CASE("ABT #3152: an outputEnable / standby difference is a different pin function, not a "
          "different pinout",
          "[qarlos-3152][crossref][timing]") {
    const json rows = rows_by_mpn(
        kelvin::build_timing_shard(fixture("qarlos_3152_timing_pin_function.ndjson")));
    REQUIRE(rows.size() == 2);
    REQUIRE(rows.at("XLH530133.330000I").at("enable_function") == "outputEnable");
    REQUIRE(rows.at("ASFL1-133.330MHZ-EC-T").at("enable_function") == "standby");

    const json r = kelvin::crossref::cross_reference(
        "timeBase", timing_spec(rows.at("XLH530133.330000I")),
        json::array({timing_spec(rows.at("ASFL1-133.330MHZ-EC-T"))}));
    const json& c = cand_of(r, "ASFL1-133.330MHZ-EC-T");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "enable_function") == "fail");
    CHECK(c.value("status", "") == "no_substitute");
    CHECK(has_note(c, "control-pin function differs: the original's is 'outputEnable', the "
                      "substitute's 'standby' — the same control pin with a different function"));
    CHECK_FALSE(has_note(c, "different pinout"));
}

// ABT #3233. ECS-TXO-2520MV-500-AN-TR is specified for 1.7-3.6 V; AST3TQ-V-50.000MHZ-50-C for
// 3.3 V only. Rejected, rightly (the owner's coverage rule), but the note said "it will not run
// correctly from the original's rail" — the rail is not on record, and 3.3 V lies inside the
// original's window. R4: an overlapping window says it runs only on a rail inside it.
TEST_CASE("ABT #3233: a supply window inside the original's does not claim the original's rail",
          "[qarlos-3233][crossref][timing]") {
    const json rows = rows_by_mpn(
        kelvin::build_timing_shard(fixture("qarlos_3233_timing_supply_window.ndjson")));
    REQUIRE(rows.size() == 2);
    REQUIRE(rows.at("ECS-TXO-2520MV-500-AN-TR").at("vsupply_min").get<double>() == 1.7);
    REQUIRE(rows.at("ECS-TXO-2520MV-500-AN-TR").at("vsupply_max").get<double>() == 3.6);
    REQUIRE(rows.at("AST3TQ-V-50.000MHZ-50-C").at("vsupply_min").get<double>() == 3.3);

    const json r = kelvin::crossref::cross_reference(
        "timeBase", timing_spec(rows.at("ECS-TXO-2520MV-500-AN-TR")),
        json::array({timing_spec(rows.at("AST3TQ-V-50.000MHZ-50-C"))}));
    const json& c = cand_of(r, "AST3TQ-V-50.000MHZ-50-C");
    INFO(c.dump(1));
    CHECK(c.value("status", "") == "no_substitute");
    CHECK(has_note(c, "supply range does not cover the original's"));
    CHECK(has_note(c, "it runs only if the design's rail lies inside the substitute's range"));
    CHECK_FALSE(has_note(c, "will not run correctly from the original's rail"));
    CHECK_FALSE(has_note(c, "will not run correctly from any rail"));
}

// ABT #3178. 416F25033ADT states no case string, only a 1.6 x 1.2 mm body. The 3225 candidate
// (read through the chip table as 3.2 x 2.5 mm) met the 2x footprint-area rule (FAIL,
// major_review), while the LARGER 5032 (8.3x) and the 2520 (2.6x) stayed a WARN / minor_review:
// their body codes sized nothing. Each body its case string names is now weighed by the area
// rule. The HC-49/US holder outline keeps its ABT #2986 treatment (an approximate standard
// size: an established different case, WARN, minor_review), untouched here.
TEST_CASE("ABT #3178: a 5032 or 2520 crystal against a 1.6 x 1.2 mm original meets the "
          "footprint-area rule like a 3225",
          "[qarlos-3178][crossref][timing][footprint]") {
    const json rows =
        rows_by_mpn(kelvin::build_timing_shard(fixture("qarlos_3178_timing_body_area.ndjson")));
    REQUIRE(rows.size() == 5);
    const json& o = rows.at("416F25033ADT");
    REQUIRE(o.value("caseCode", "").empty());
    REQUIRE(o.at("lengthM").get<double>() == 0.0016);
    REQUIRE(o.at("widthM").get<double>() == 0.0012);

    json cands = json::array();
    for (const char* m : {"ABM3C-25.000MHZ-B4Y-T", "ABM81-25.000MHZ-B4Y-T3",
                          "ILCX18-FF3F18-25.000 MHZ", "FC4SDCCLF25.0-T1"})
        cands.push_back(timing_spec(rows.at(m)));
    const json r = kelvin::crossref::cross_reference("timeBase", timing_spec(o), cands);
    struct Want {
        const char* mpn;
        const char* area_note;
    };
    for (const Want& w : {Want{"ABM3C-25.000MHZ-B4Y-T", "footprint area 8.33x larger"},
                          Want{"ABM81-25.000MHZ-B4Y-T3", "footprint area 4.17x larger"},
                          Want{"ILCX18-FF3F18-25.000 MHZ", "footprint area 2.6x larger"}}) {
        const json& c = cand_of(r, w.mpn);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "footprint") == "fail");
        CHECK(c.value("footprint", "") == "different_case");
        CHECK(has_note(c, w.area_note));
        CHECK(c.value("grade", "") == "major_review");
    }
    const json& hc49 = cand_of(r, "FC4SDCCLF25.0-T1");
    INFO(hc49.dump(1));
    CHECK(verdict_of(hc49, "footprint") == "warn");
    CHECK(hc49.value("footprint", "") == "different_case");
}

// ABT #3239. Vishay RN60C2343BRSL (axial, 8.74 x 3.68 mm) against KOA MF1/2CC2343D (axial THT,
// 9 x 3.5 mm) read "about one case size larger" at +3 % length, inside both vendors' drawing
// tolerances. Rule (owner 2026-12-08): two axial resistor bodies whose length and diameter each
// differ by at most 5 % are the same size: no 'one_size_larger' tier and no note.
TEST_CASE("ABT #3239: two axial resistor bodies within 5 % on length and diameter are the same "
          "size",
          "[qarlos-3239][crossref][resistor][footprint]") {
    const json rows = rows_by_mpn(
        kelvin::build_resistor_shard(fixture("qarlos_3239_resistor_axial_same_size.ndjson")));
    REQUIRE(rows.size() == 2);
    const json& rn60 = rows.at("RN60C2343BRSL");
    const json& mf = rows.at("MF1/2CC2343D");
    REQUIRE(rn60.at("lengthM").get<double>() == 0.00874);
    REQUIRE(rn60.at("widthM").get<double>() == 0.00368);
    REQUIRE(mf.at("lengthM").get<double>() == 0.009);
    REQUIRE(mf.at("widthM").get<double>() == 0.0035);

    // Both directions: the difference is taken against the larger body.
    for (const auto& [o, s, smpn] : {std::tuple{&rn60, &mf, "MF1/2CC2343D"},
                                     std::tuple{&mf, &rn60, "RN60C2343BRSL"}}) {
        const json r = kelvin::crossref::cross_reference("resistor", resistor_spec(*o),
                                                         json::array({resistor_spec(*s)}));
        const json& c = cand_of(r, smpn);
        INFO(c.dump(1));
        // RN60C2343BRSL states no mount and MF1/2CC2343D states THT, so main's one-sided mount
        // rule leaves the footprint 'unknown'; what #3239 changes is the size tier only.
        CHECK(c.value("footprint", "") != "one_size_larger");
        CHECK_FALSE(has_note(c, "case size larger"));
    }
}

// ABT #3090. 561KD32 (25 kA, no surge waveform on record) took V350SM10 (5 kA, no waveform) above
// V351HA32 (25 kA at 8/20 us) and V351HA40 (40 kA, no waveform): every one of them is UNVERIFIED
// on the surge rating (A3/A8, minor_review). Rule (owner 2026-12-08): the row stays UNVERIFIED and
// the grade stays, but the stated surge figure is a tie-break inside that tier, so a figure below
// the original's never ranks above one at or above it.
TEST_CASE("ABT #3090: an unweighed varistor surge figure below the original's ranks after the "
          "25-40 kA parts, grade unchanged",
          "[qarlos-3090][crossref][varistor]") {
    const json rows = rows_by_mpn(
        kelvin::build_varistor_shard(fixture("qarlos_3090_varistor_surge_tiebreak.ndjson")));
    REQUIRE(rows.size() == 6);
    REQUIRE(rows.at("561KD32").at("peak_surge_current").get<double>() == 25000);
    REQUIRE(rows.at("561KD32").value("surge_waveform", "").empty());
    REQUIRE(rows.at("V350SM10").at("peak_surge_current").get<double>() == 5000);

    json cands = json::array();
    for (const char* m : {"V350SM10", "V350NSM20", "MOV-14D561K", "V351HA32", "V351HA40"})
        cands.push_back(varistor_spec(rows.at(m)));
    const json r = kelvin::crossref::cross_reference("varistor", varistor_spec(rows.at("561KD32")),
                                                     cands);
    INFO(r.dump(1));
    std::vector<std::string> order;
    for (const auto& c : r.at("candidates")) order.push_back(c.value("mpn", ""));
    auto pos = [&](const std::string& m) {
        return std::find(order.begin(), order.end(), m) - order.begin();
    };
    for (const char* low : {"V350SM10", "V350NSM20", "MOV-14D561K"})
        for (const char* high : {"V351HA32", "V351HA40"}) {
            INFO(low << " vs " << high);
            CHECK(pos(low) > pos(high));
        }
    // Grade and verdict unchanged: every one stays UNVERIFIED on the surge basis, minor_review.
    for (const auto& c : r.at("candidates")) {
        INFO(c.value("mpn", ""));
        CHECK(verdict_of(c, "peak_surge_current_basis") == "unverified");
        CHECK(c.value("grade", "") == "minor_review");
    }
}

// ABT #3407. RNC55H1583BSRSL (0.125 W, 6.35 x 2.39 mm axial) took MFS1/2CC1583D (0.5 W, 6.3 x
// 2.3 mm) with the gross over-rating note "a bigger body and higher cost are likely", although the
// records show the substitute's body is no bigger. Alf 2026-12-08: the capacitor rule of #3080
// extends to resistors and magnetics: the body claim only when the records show a bigger body.
// Control: the same substitute with its recorded length doubled (an in-test probe) keeps it.
TEST_CASE("ABT #3407: a resistor power over-rating note claims no bigger body the records "
          "contradict",
          "[qarlos-3407][crossref][resistor]") {
    const json rows = rows_by_mpn(
        kelvin::build_resistor_shard(fixture("qarlos_3407_resistor_same_body.ndjson")));
    REQUIRE(rows.size() == 2);
    const json& o = rows.at("RNC55H1583BSRSL");
    const json& s = rows.at("MFS1/2CC1583D");
    // The premise: more than 3x the power, a body no larger on the records.
    REQUIRE(o.at("power_rating").get<double>() == 0.125);
    REQUIRE(s.at("power_rating").get<double>() == 0.5);
    REQUIRE(s.at("lengthM").get<double>() <= o.at("lengthM").get<double>());
    {
        const json r = kelvin::crossref::cross_reference("resistor", resistor_spec(o),
                                                         json::array({resistor_spec(s)}));
        const json& c = cand_of(r, "MFS1/2CC1583D");
        INFO(c.dump(1));
        CHECK(has_note(c, "power rating 0.5 W is 4x the original's 0.125 W"));
        CHECK(has_note(c, "higher cost is likely"));
        CHECK_FALSE(has_note(c, "bigger body"));
    }
    {
        json big = resistor_spec(s);
        big["mpn"] = "MFS_PROBE_LONG";
        big["length_m"] = 2 * s.at("lengthM").get<double>();
        const json r = kelvin::crossref::cross_reference("resistor", resistor_spec(o),
                                                         json::array({big}));
        const json& c = cand_of(r, "MFS_PROBE_LONG");
        INFO(c.dump(1));
        CHECK(has_note(c, "a bigger body and higher cost are likely (the recorded body is bigger"));
    }
}
