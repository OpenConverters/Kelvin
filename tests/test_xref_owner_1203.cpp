// Owner-decided ranker rules of 2026-12-03 (Alf): ABT #2816 (MOSFET Vgs(th) is directional),
// #2774 (chip-bead impedance bands), #2857 (connector pitch unstated by the substitute) and
// #1945 (three tiers within a grade). Real records, copied verbatim from the 2026-12-03 public
// data into tests/fixtures/xref_<ticket>_*.ndjson, indexed by the real shard builder, read back
// through browse_rows with their curves, turned into the ranker spec the way web/src/crossref.js
// builds it, and ranked with the options the web passes.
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
json num_at(const json& r, const char* k) { return r.contains(k) ? nz(r[k]) : json(nullptr); }
json raw(const json& r, const char* k) {
    return r.contains(k) && !r[k].is_null() ? r[k] : json(nullptr);
}
json str_or_null(const json& r, const char* k) {
    const std::string v = r.contains(k) && r[k].is_string() ? r[k].get<std::string>() : "";
    return v.empty() ? json(nullptr) : json(v);
}
json str_or_empty(const json& r, const char* k) {
    return r.contains(k) && r[k].is_string() ? r[k] : json("");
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
    s["technology"] = str_or_empty(r, "technology");
    s["qualification"] = str_or_empty(r, "qualification");
    s["channel"] = str_or_null(r, "channel");
    s["die_configuration"] = str_or_null(r, "die_configuration");
    s["internal_connection"] = str_or_null(r, "internal_connection");
    for (const char* k : {"ciss_curve", "coss_curve", "crss_curve", "rds_on_id_curve",
                          "rds_on_tj_curve", "qg_curve", "id_ambient_curves", "tj_max"})
        s[k] = raw(r, k);
    return s;
}

template <class Shard>
json rows_by_mpn(const Shard& sh) {
    json m = json::object();
    const json page = kelvin::browse::browse_rows(sh, json{{"limit", 100}, {"curves", true}});
    for (const auto& r : page.at("rows")) m[r.at("mpn").template get<std::string>()] = r;
    return m;
}

std::string verdict_of(const json& c, const std::string& name) {
    for (const auto& p : c.at("params"))
        if (p.value("name", "") == name) return p.value("verdict", "");
    return "";
}
size_t rank_of(const json& result, const std::string& mpn) {
    const json& cs = result.at("candidates");
    for (size_t i = 0; i < cs.size(); ++i)
        if (cs[i].value("mpn", "") == mpn) return i;
    FAIL("candidate " << mpn << " not ranked");
    return cs.size();
}
// const char*, not std::string: a temporary string argument makes GCC flag the returned
// reference (into result) as possibly dangling.
const json& cand(const json& result, const char* mpn) {
    return result.at("candidates").at(rank_of(result, mpn));
}
// web/src/crossref.js BEAD_VARIANT spec() (the chip-bead view of the magnetic catalogue).
json bead_spec(const json& r) {
    json s = base(r);
    for (const char* k : {"impedance_100mhz", "impedance_peak", "impedance_peak_freq", "srf",
                          "dcr", "rated_current"})
        s[k] = num_at(r, k);
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["device_type"] = r.value("device_type", "");
    s["rated_current_points"] = raw(r, "rated_current_points");
    for (const char* k : {"impedance_curve", "resistance_curve", "reactance_curve",
                          "dm_impedance_curve", "cm_insertion_loss_curve",
                          "dm_insertion_loss_curve"})
        s[k] = raw(r, k);
    return s;
}
// web/src/crossref.js XREF connector spec().
json connector_spec(const json& r) {
    json s = base(r);
    s["family"] = r.value("family", "");
    s["positions"] = num_at(r, "positions");
    s["polarity"] = str_or_null(r, "polarity");
    s["interface_standard"] = str_or_null(r, "interface_standard");
    s["pitch_mm"] = r.contains("pitch") && r["pitch"].is_number() && r["pitch"].get<double>() > 0
                        ? json(r["pitch"].get<double>() * 1e3)
                        : json(nullptr);
    s["rows"] = num_at(r, "rows");
    s["rated_current_A"] = num_at(r, "rated_current");
    s["rated_voltage_V"] = num_at(r, "rated_voltage");
    s["current_ambient_curve"] = raw(r, "current_ambient_curve");
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["contact_plating"] = str_or_null(r, "contact_plating");
    s["termination"] = str_or_null(r, "termination");
    s["mounting"] = str_or_null(r, "mount");
    s["orientation"] = str_or_null(r, "orientation");
    const std::string pl = r.value("pluggable", "");
    s["pluggable"] = pl == "true" ? json(true) : pl == "false" ? json(false) : json(nullptr);
    for (const char* k : {"actuator_type", "shell_size", "coding", "coupling_type"})
        s[k] = str_or_null(r, k);
    s["mating_cycles"] = num_at(r, "mating_cycles");
    return s;
}
bool has_note(const json& c, const std::string& needle) {
    if (!c.contains("notes") || !c["notes"].is_array()) return false;
    for (const auto& n : c["notes"])
        if (n.get<std::string>().find(needle) != std::string::npos) return true;
    return false;
}
}  // namespace

// ABT #2816 (owner 2026-12-03): the gate threshold is directional. onsemi HUF75329D3ST (55 V,
// Vgs(th) max 4 V, Rds(on) at 10 V) against Infineon IPD220N06L3 G, a logic-level part whose
// maximum is 2.2 V (Rds(on) also at 10 V). A LOWER maximum passes, with a note on the off-state
// noise margin and Miller turn-on; before the rule it passed in silence.
TEST_CASE("ABT #2816: a MOSFET with a lower Vgs(th) max passes, with a noise-margin note",
          "[abt-2816][crossref][mosfet]") {
    const json rows =
        rows_by_mpn(kelvin::build_mosfet_shard(fixture("xref_2816_mosfet_vgs_th_lower.ndjson")));
    REQUIRE(rows.size() == 2);
    const json orig = mosfet_spec(rows.at("HUF75329D3ST"));
    const json sub = mosfet_spec(rows.at("IPD220N06L3 G"));
    // Premise: the two stated maxima, the substitute's the lower, both at a 10 V drive.
    REQUIRE(orig.at("vgs_threshold_max") == 4.0);
    REQUIRE(sub.at("vgs_threshold_max") == 2.2);
    REQUIRE(orig.at("rds_on_vgs") == 10.0);
    REQUIRE(sub.at("rds_on_vgs") == 10.0);
    kelvin::crossref::Options opt;
    opt.original_verified = true;
    opt.max_results = 12;
    const json r = kelvin::crossref::cross_reference("mosfet", orig, json::array({sub}), opt);
    INFO(r.dump(1));
    REQUIRE(r.at("candidates").size() == 1);
    const json& c = r.at("candidates").at(0);
    // The verdict is unchanged: a lower threshold is not a regression.
    CHECK(verdict_of(c, "vgs_threshold_max") == "pass");
    CHECK(verdict_of(c, "gate_drive") == "");
    // The rule: it is not silent.
    CHECK(has_note(c, "lower gate threshold than the original"));
}

// ABT #2774 (owner 2026-12-03): a chip bead's impedance at its rated frequency (100 MHz),
// substitute / original: 0.5x-2x passes; 2x-4x passes with a note; above 4x or below 0.5x is a
// WARN with a note, capped at major_review. Murata BLM03AG700SN1D (0201, 70 ohm) against five
// live beads: Pulse BBSJ00060303750Y00 (75 ohm, 1.07x), TDK MAF0603FAL470BT000 (47 ohm, 0.67x;
// a FAIL under the old 0.8x band), Pulse BBSJ00060303241Y00 (240 ohm, 3.43x), TDK MPZ2012S102A
// (1000 ohm, 14.3x; a silent pass before) and Wurth 782219100 (10 ohm, 0.14x; a FAIL before).
TEST_CASE("ABT #2774: chip-bead impedance at 100 MHz is judged on the owner's ratio bands",
          "[abt-2774][crossref][chipBead]") {
    const json rows = rows_by_mpn(
        kelvin::build_magnetic_shard(fixture("xref_2774_bead_impedance_bands.ndjson")));
    REQUIRE(rows.size() == 6);
    const json orig = bead_spec(rows.at("BLM03AG700SN1D"));
    REQUIRE(orig.at("device_type") == "chipBead");
    REQUIRE(orig.at("impedance_100mhz") == 70.0);
    json pool = json::array();
    for (const char* m : {"BBSJ00060303750Y00", "MAF0603FAL470BT000", "BBSJ00060303241Y00",
                          "MPZ2012S102A", "782219100"})
        pool.push_back(bead_spec(rows.at(m)));
    // Premise: each candidate states its 100 MHz impedance, at the ratio the case is about.
    REQUIRE(pool[0].at("impedance_100mhz") == 75.0);
    REQUIRE(pool[1].at("impedance_100mhz") == 47.0);
    REQUIRE(pool[2].at("impedance_100mhz") == 240.0);
    REQUIRE(pool[3].at("impedance_100mhz") == 1000.0);
    REQUIRE(pool[4].at("impedance_100mhz") == 10.0);
    kelvin::crossref::Options opt;
    opt.original_verified = true;
    opt.max_results = 12;
    const json r = kelvin::crossref::cross_reference("chipBead", orig, pool, opt);
    INFO(r.dump(1));
    REQUIRE(r.at("candidates").size() == 5);
    const std::string kNote = "bead impedance at 100 MHz is ";

    const json& near_up = cand(r, "BBSJ00060303750Y00");
    CHECK(verdict_of(near_up, "impedance_100mhz") == "pass");
    CHECK_FALSE(has_note(near_up, kNote));

    const json& near_down = cand(r, "MAF0603FAL470BT000");
    CHECK(verdict_of(near_down, "impedance_100mhz") == "pass");
    CHECK_FALSE(has_note(near_down, kNote));

    const json& noted = cand(r, "BBSJ00060303241Y00");
    CHECK(verdict_of(noted, "impedance_100mhz") == "pass");
    CHECK(has_note(noted, kNote));

    for (const char* m : {"MPZ2012S102A", "782219100"}) {
        const json& far = cand(r, m);
        INFO(m);
        CHECK(verdict_of(far, "impedance_100mhz") == "warn");
        CHECK(has_note(far, kNote));
        const std::string g = far.at("grade");
        CHECK(g != "drop_in");
        CHECK(g != "minor_review");
    }
}

// ABT #2857 (owner 2026-12-03; related ABT #558): the original states its contact pitch and the
// substitute does not -> pitch UNVERIFIED with a note, capped at minor_review, and never
// 'recommended'. Samtec TW-32-09-F-S-235-090 (2 mm, 32 positions) took TE 6600330-9 (no pitch
// on record) as its top 'recommended' / minor_review candidate.
TEST_CASE("ABT #2857: a connector whose record states no pitch against an original that does "
          "is never 'recommended'",
          "[abt-2857][crossref][connector]") {
    const json rows = rows_by_mpn(
        kelvin::build_connector_shard(fixture("xref_2857_connector_pitch_unstated.ndjson")));
    REQUIRE(rows.size() == 2);
    const json orig = connector_spec(rows.at("TW-32-09-F-S-235-090"));
    const json sub = connector_spec(rows.at("6600330-9"));
    // Premise: the original states a 2 mm pitch; the substitute's record states none.
    REQUIRE(orig.at("pitch_mm").is_number());
    REQUIRE(sub.at("pitch_mm").is_null());
    kelvin::crossref::Options opt;
    opt.original_verified = true;
    opt.max_results = 12;
    const json r = kelvin::crossref::cross_reference("connector", orig, json::array({sub}), opt);
    INFO(r.dump(1));
    REQUIRE(r.at("candidates").size() == 1);
    const json& c = r.at("candidates").at(0);
    CHECK(verdict_of(c, "pitch_mm") == "unverified");
    CHECK(has_note(c, "contact pitch not established"));
    const std::string g = c.at("grade");
    CHECK(g != "drop_in");
    // The rule: not 'recommended'.
    CHECK(c.at("status") != "recommended");
}

// ABT #1945 follow-up (owner 2026-12-03): three tiers within a grade — every primary rating the
// original states passes, then any unverified, then any failed. Infineon IAUZN04S7N032 (40 V,
// 3.25 mOhm) against three live candidates of its major_review group: Infineon IAUZN04S7L019
// (Vds and Rds(on) pass), Infineon IPB047N10N5 (every source retracted: Rds(on) unverified) and
// Infineon IAUZN10S7N078 (7.8 mOhm: Rds(on) FAIL, nothing else off). By penalty the failed one
// ranks ABOVE the unverified one, and the previous rule (only an unverified rating demoted) kept
// it there; the three tiers put it last.
TEST_CASE("ABT #1945 three tiers: a MOSFET with a failed primary rating sorts after an "
          "unverified one in its grade",
          "[abt-1945][abt-1945-tiers][crossref][mosfet][ranking]") {
    const json rows =
        rows_by_mpn(kelvin::build_mosfet_shard(fixture("xref_1945_mosfet_three_tiers.ndjson")));
    REQUIRE(rows.size() == 4);
    const json orig = mosfet_spec(rows.at("IAUZN04S7N032"));
    REQUIRE(orig.at("vds").is_number());
    REQUIRE(orig.at("rds_on").is_number());
    json pool = json::array();
    for (const char* m : {"IAUZN04S7L019", "IPB047N10N5", "IAUZN10S7N078"})
        pool.push_back(mosfet_spec(rows.at(m)));
    kelvin::crossref::Options opt;
    opt.original_verified = true;  // what the web passes for this original (origVerified)
    opt.max_results = 12;
    const json r = kelvin::crossref::cross_reference("mosfet", orig, pool, opt);
    INFO(r.dump(1));
    REQUIRE(r.at("candidates").size() == 3);

    const json& ok = cand(r, "IAUZN04S7L019");
    const json& unv = cand(r, "IPB047N10N5");
    const json& bad = cand(r, "IAUZN10S7N078");
    // Premise: one group (grade, status, value tier), the verdicts the case is about, and the
    // penalty order that put the failed candidate above the unverified one.
    for (const json* c : {&ok, &unv, &bad}) {
        REQUIRE(c->at("grade") == "major_review");
        REQUIRE(c->at("status") == ok.at("status"));
        REQUIRE(c->value("value_differs", false) == ok.value("value_differs", false));
    }
    REQUIRE(verdict_of(ok, "vds") == "pass");
    REQUIRE(verdict_of(ok, "rds_on") == "pass");
    REQUIRE(verdict_of(unv, "rds_on") == "unverified");
    REQUIRE(verdict_of(bad, "rds_on") == "fail");
    REQUIRE(verdict_of(bad, "vds") != "unverified");
    REQUIRE(bad.at("penalty").get<double>() < unv.at("penalty").get<double>());

    // The rule: pass, then unverified, then failed.
    CHECK(rank_of(r, "IAUZN04S7L019") == 0);
    CHECK(rank_of(r, "IPB047N10N5") == 1);
    CHECK(rank_of(r, "IAUZN10S7N078") == 2);
}
