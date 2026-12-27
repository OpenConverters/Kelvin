// Magnetic cross-reference rules decided by Alf on 2026-12-25.
//
// #4135: the original states a rated current and the substitute states neither a rated nor a
// saturation current: at most major_review.
// #4134: two common-mode chokes stating different winding counts: rejected.
// #4138: two cable cores of different mounting forms: warn, at most minor_review.
// #4137: a rated current's temperature rise, or an inductance band, on one record only: a note.
// #4136: two drawn lands are graded from the lands, however the case is written.
// #2779: typical DCRs compared beside a listed maximum: a note with the two typicals.
//
// Every record in fixtures/w7_mag2_magnetic.ndjson is copied verbatim from TAS (origin/main
// 179d9a8) data/magnetics.ndjson, extracted into a shard, browsed with its curves (the row the
// web receives), turned into the ranker spec the way web/src/crossref.js builds it, and ranked.
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "Index.hpp"
#include "Views.hpp"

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

// web/src/crossref.js magneticCurves().
void magnetic_curves(const json& r, json& s) {
    for (const char* k : {"impedance_curve", "resistance_curve", "reactance_curve",
                          "dm_impedance_curve", "cm_insertion_loss_curve",
                          "dm_insertion_loss_curve"})
        s[k] = raw(r, k);
    s["impedance_spot"] = num_at(r, "impedance_spot");
    s["impedance_spot_freq"] = num_at(r, "impedance_spot_freq");
}

// web/src/crossref.js XREF magnetic spec().
json magnetic_spec(const json& r) {
    json s = base(r);
    s["value_si"] = num_at(r, "inductance");
    s["saturation_current"] = num_at(r, "saturation_current");
    s["device_type"] = r.value("device_type", "");
    s["saturation_points"] = r.contains("saturation_points") && r["saturation_points"].is_array() &&
                                     !r["saturation_points"].empty()
                                 ? r["saturation_points"]
                                 : json(nullptr);
    s["rated_current"] = num_at(r, "rated_current");
    s["dcr"] = num_at(r, "dcr");
    s["dcr_maximum"] = num_at(r, "dcr_maximum");  // v34 (ABT #2779)
    s["dcr_typical"] = num_at(r, "dcr_typical");
    s["srf"] = num_at(r, "srf");
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["tolerance_minus_pct"] = raw(r, "inductance_tol_minus_pct");
    s["tolerance_plus_pct"] = raw(r, "inductance_tol_plus_pct");
    s["bias_curve"] = r.contains("bias_curve") && r["bias_curve"].is_object() &&
                              r["bias_curve"].contains("current")
                          ? r["bias_curve"]
                          : json(nullptr);
    s["saturation_from_curve"] = r.value("saturation_from_curve", false) == true;
    s["inductance_curves"] = raw(r, "inductance_curves");
    s["rated_current_points"] = raw(r, "rated_current_points");
    s["shielded"] = str_or_null(r, "shielded");
    s["automotive"] = str_or_null(r, "automotive");
    s["application"] = raw(r, "application");
    s["turns_ratios"] = raw(r, "turns_ratios");
    s["turns_ratio_configs"] = raw(r, "turns_ratio_configs");
    s["number_of_windings"] = num_at(r, "number_of_windings");  // v34 (ABT #4134)
    magnetic_curves(r, s);
    return s;
}

// web/src/crossref.js BEAD_VARIANT spec().
json bead_spec(const json& r) {
    json s = base(r);
    for (const char* k : {"impedance_100mhz", "impedance_peak", "impedance_peak_freq", "srf", "dcr",
                          "rated_current", "dcr_maximum", "dcr_typical", "number_of_windings"})
        s[k] = num_at(r, k);
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["device_type"] = r.value("device_type", "");
    s["rated_current_points"] = raw(r, "rated_current_points");
    s["automotive"] = str_or_null(r, "automotive");
    s["application"] = raw(r, "application");
    magnetic_curves(r, s);
    return s;
}

template <class Shard>
json rows_by_mpn(const Shard& sh) {
    json m = json::object();
    const json page = kelvin::browse::browse_rows(sh, json{{"limit", 100}, {"curves", true}});
    for (const auto& r : page.at("rows"))
        m[r.at("mpn").template get<std::string>()] = r;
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

// web/src/crossref.js CABLE_CORE_VARIANT spec().
json cable_core_spec(const json& r) {
    json s = bead_spec(r);
    s["cable_max_diameter_m"] = num_at(r, "cable_max_diameter");
    s["number_turns"] = num_at(r, "number_turns");
    s["mounting_form"] = raw(r, "mounting_form");  // v34 (ABT #4138)
    return s;
}

json rank_specs(const json& o, const json& s, const char* category = "magnetic") {
    const json r = kelvin::crossref::cross_reference(category, o, json::array({s}));
    const json* c = cand(r, s.at("mpn").get<std::string>());
    REQUIRE(c != nullptr);
    return *c;
}
json rank_pair(const json& rows, const char* orig, const char* sub) {
    return rank_specs(magnetic_spec(rows.at(orig)), magnetic_spec(rows.at(sub)));
}

json load_rows() {
    return rows_by_mpn(kelvin::build_magnetic_shard(fixture("w7_mag2_magnetic.ndjson")));
}
}  // namespace

// ── ABT #4135 ────────────────────────────────────────────────────────────────

// Before: the four chips were minor_review, above SPM12565VT-3R3M-D.
TEST_CASE("ABT #4135: a substitute stating no current at all is at most major_review",
          "[w7-mag2][abt4135][crossref][magnetic]") {
    const json rows = load_rows();
    const json orig = magnetic_spec(rows.at("IHDM1008BCEV3R3M30"));
    REQUIRE(orig.at("rated_current") == 70.0);
    REQUIRE(orig.at("saturation_current").is_null());
    for (const char* mpn : {"NLFV32T-3R3M-EFT", "LQH32DZ3R3M23L", "LQH44NN3R3M03L",
                            "LQH66SN3R3M03L"}) {
        const json sub = magnetic_spec(rows.at(mpn));
        REQUIRE(sub.at("rated_current").is_null());
        REQUIRE(sub.at("saturation_current").is_null());
        REQUIRE(sub.at("saturation_points").is_null());
        const json c = rank_specs(orig, sub);
        INFO(c.dump(1));
        CHECK(c.at("grade") == "major_review");
        CHECK(c.at("status") == "partial");
        CHECK(verdict_of(c, "rated_current") == "unverified");  // absent, not a regression
        CHECK(has_note(c, "neither a rated nor a saturation current"));
    }
    // The part that states its (too low) Isat is no longer a grade behind them.
    const json spm = rank_pair(rows, "IHDM1008BCEV3R3M30", "SPM12565VT-3R3M-D");
    INFO(spm.dump(1));
    CHECK(spm.at("grade") == "major_review");
    CHECK_FALSE(has_note(spm, "neither a rated nor a saturation current"));
}

TEST_CASE("ABT #4135: either current on the substitute, or none on the original, lifts the cap",
          "[w7-mag2][abt4135][crossref][magnetic]") {
    const json rows = load_rows();
    const json orig = magnetic_spec(rows.at("IHDM1008BCEV3R3M30"));
    const json sub = magnetic_spec(rows.at("NLFV32T-3R3M-EFT"));
    json rated = sub, isat = sub, unrated = orig;
    rated["rated_current"] = 70.0;
    isat["saturation_current"] = 80.0;
    unrated["rated_current"] = nullptr;
    for (const json& c : {rank_specs(orig, rated), rank_specs(orig, isat),
                          rank_specs(unrated, sub)}) {
        INFO(c.dump(1));
        CHECK(c.at("grade") == "minor_review");
        CHECK_FALSE(has_note(c, "neither a rated nor a saturation current"));
    }
}

// Alf 2026-12-25: the capped part "then can't outrank a part with a known shortfall just because
// its data is missing". Before: all five are major_review in one tier (unverified: the original
// states no Isat, so the failed one does not count) and the chips' lower penalty listed them first.
TEST_CASE("ABT #4135: inside major_review a part with no current data ranks after one stating it",
          "[w7-mag2][abt4135][crossref][magnetic]") {
    const json rows = load_rows();
    const json orig = magnetic_spec(rows.at("IHDM1008BCEV3R3M30"));
    const std::vector<std::string> chips = {"NLFV32T-3R3M-EFT", "LQH32DZ3R3M23L",
                                            "LQH44NN3R3M03L", "LQH66SN3R3M03L"};
    json pool = json::array();
    for (const auto& mpn : chips) pool.push_back(magnetic_spec(rows.at(mpn)));
    pool.push_back(magnetic_spec(rows.at("SPM12565VT-3R3M-D")));
    const json ranked = kelvin::crossref::cross_reference("magnetic", orig, pool).at("candidates");
    INFO(ranked.dump(1));
    REQUIRE(ranked.size() == 5);
    for (const auto& c : ranked) REQUIRE(c.at("grade") == "major_review");
    CHECK(ranked[0].at("mpn") == "SPM12565VT-3R3M-D");
    // The order is not the penalty's: that is what put the chips first.
    CHECK(ranked[1].at("penalty").get<double>() < ranked[0].at("penalty").get<double>());
    // Among the parts with no current data the penalty still orders.
    for (size_t i = 2; i < ranked.size(); ++i)
        CHECK(ranked[i - 1].at("penalty").get<double>() <= ranked[i].at("penalty").get<double>());
}

// ── ABT #4134 ────────────────────────────────────────────────────────────────

TEST_CASE("ABT #4134: a row carries the winding count its record states, through the shard bytes",
          "[w7-mag2][abt4134][views]") {
    const json rows = load_rows();
    CHECK(rows.at("744253200").at("number_of_windings") == 3.0);
    CHECK(rows.at("744252220").at("number_of_windings") == 2.0);
    CHECK(rows.at("3PCMC-20115").at("number_of_windings").is_null());
    const auto shard = kelvin::build_magnetic_shard(fixture("w7_mag2_magnetic.ndjson"));
    const auto back = kelvin::deserialize_magnetic_shard(kelvin::serialize_shard(shard));
    REQUIRE(back.rows.size() == shard.rows.size());
    size_t stated = 0;
    for (size_t i = 0; i < back.rows.size(); ++i) {
        INFO(back.rows[i].mpn);
        const bool st = kelvin::present(shard.rows[i].number_of_windings);
        CHECK(kelvin::present(back.rows[i].number_of_windings) == st);
        if (!st) continue;
        ++stated;
        CHECK(back.rows[i].number_of_windings == shard.rows[i].number_of_windings);
    }
    CHECK(stated >= 2);
}

// Before: 744252220 (two windings) was a recommended drop_in for 744253200 (three).
TEST_CASE("ABT #4134: common-mode chokes with different winding counts are rejected",
          "[w7-mag2][abt4134][crossref][magnetic]") {
    const json rows = load_rows();
    for (const bool bead : {false, true}) {  // both models rank common-mode chokes
        const json o = bead ? bead_spec(rows.at("744253200")) : magnetic_spec(rows.at("744253200"));
        const json s = bead ? bead_spec(rows.at("744252220")) : magnetic_spec(rows.at("744252220"));
        const json c = rank_specs(o, s, bead ? "chipBead" : "magnetic");
        INFO(c.dump(1));
        CHECK(c.at("grade") == "no_substitute");
        CHECK(verdict_of(c, "number_of_windings") == "fail");
        CHECK(has_note(c, "2 windings, the original has 3 windings"));
    }
    // The same count passes, and changes nothing else.
    const json self = rank_pair(rows, "744253200", "744253200");
    INFO(self.dump(1));
    CHECK(self.at("grade") == "drop_in");
    CHECK(verdict_of(self, "number_of_windings") == "pass");
}

TEST_CASE("ABT #4134: a winding count on one side only is unverified, on neither side a note",
          "[w7-mag2][abt4134][crossref][magnetic]") {
    const json rows = load_rows();
    // 744238202 states no count.
    const json one = rank_pair(rows, "744253200", "744238202");
    INFO(one.dump(1));
    CHECK(verdict_of(one, "number_of_windings") == "unverified");
    CHECK(has_note(one, "the substitute's record states no winding count"));

    // No cap: the drop_in pair above with either count withheld stays a recommended drop_in.
    const json o = magnetic_spec(rows.at("744253200")), s = magnetic_spec(rows.at("744252220"));
    for (const bool on_original : {false, true}) {
        json oo = o, ss = s;
        (on_original ? oo : ss)["number_of_windings"] = nullptr;
        const json c = rank_specs(oo, ss);
        INFO(c.dump(1));
        CHECK(c.at("grade") == "drop_in");
        CHECK(c.at("status") == "recommended");
        CHECK(verdict_of(c, "number_of_windings") == "unverified");
    }

    // The ticket's original: neither record states a count.
    const json none = rank_pair(rows, "3PCMC-20115", "SCT29XV-250-2R2A008JH");
    INFO(none.dump(1));
    CHECK(none.at("grade") == "minor_review");  // unchanged
    CHECK(verdict_of(none, "number_of_windings").empty());
    CHECK(has_note(none, "neither record states how many windings"));
}

TEST_CASE("ABT #4134: the winding count is read for coupled inductors too",
          "[w7-mag2][abt4134][crossref][magnetic]") {
    const json rows = load_rows();
    json o = magnetic_spec(rows.at("744253200")), s = magnetic_spec(rows.at("744252220"));
    o["device_type"] = s["device_type"] = "coupledInductor";
    const json c = rank_specs(o, s);
    INFO(c.dump(1));
    // Expectation changed with Alf's yes, 2026-12-27 (ABT #4210); it was "not compared".
    CHECK(verdict_of(c, "number_of_windings") == "fail");
    CHECK(c.at("status") == "no_substitute");
    CHECK(has_note(c, "windings"));
}

// ── ABT #4138 ────────────────────────────────────────────────────────────────

TEST_CASE("ABT #4138: a cable core's row carries its mounting form, through the shard bytes",
          "[w7-mag2][abt4138][views]") {
    const json rows = load_rows();
    CHECK(rows.at("CST26/13/29-4S2").at("mounting_form") == "solidRing");
    CHECK(rows.at("CSA26/13/29-4S2").at("mounting_form") == "snapOn");
    CHECK(rows.at("74270118").at("mounting_form").is_null());
    CHECK(rows.at("744253200").at("mounting_form").is_null());  // not a cable core
    const auto shard = kelvin::build_magnetic_shard(fixture("w7_mag2_magnetic.ndjson"));
    const auto back = kelvin::deserialize_magnetic_shard(kelvin::serialize_shard(shard));
    REQUIRE(back.rows.size() == shard.rows.size());
    for (size_t i = 0; i < back.rows.size(); ++i) {
        INFO(back.rows[i].mpn);
        CHECK(back.rows[i].mounting_form == shard.rows[i].mounting_form);
    }
}

// Before: the snap-on core was a recommended drop_in, 'upgrade', with no word on the form.
TEST_CASE("ABT #4138: a snap-on core for a closed ring is at most minor_review",
          "[w7-mag2][abt4138][crossref][cable-core]") {
    const json rows = load_rows();
    const json ring = cable_core_spec(rows.at("CST26/13/29-4S2"));
    const json snap = cable_core_spec(rows.at("CSA26/13/29-4S2"));
    const json c = rank_specs(ring, snap, "chipBead");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "mounting_form") == "warn");
    CHECK(c.at("grade") == "minor_review");
    CHECK(c.at("status") == "partial");
    CHECK(c.at("direction") != "upgrade");
    CHECK(has_note(c, "the original is a closed ring, the substitute a snap-on core"));

    const json same = rank_specs(ring, ring, "chipBead");
    INFO(same.dump(1));
    CHECK(verdict_of(same, "mounting_form") == "pass");
    CHECK_FALSE(has_note(same, "mounting form"));

    json bad = snap;
    bad["mounting_form"] = "clip";
    CHECK_THROWS_AS(kelvin::crossref::cross_reference("chipBead", ring, json::array({bad})),
                    std::invalid_argument);
}

// The ticket's pair: 74270118's record states no form, so today this is a note only.
TEST_CASE("ABT #4138: a mounting form on one side only is a note, no cap",
          "[w7-mag2][abt4138][crossref][cable-core]") {
    const json rows = load_rows();
    const json c = rank_specs(cable_core_spec(rows.at("74270118")),
                              cable_core_spec(rows.at("ZCAT3035-1330")), "chipBead");
    INFO(c.dump(1));
    CHECK(c.at("grade") == "drop_in");  // unchanged
    CHECK(verdict_of(c, "mounting_form").empty());
    CHECK(has_note(c, "the substitute is a snap-on core; the original's record states none"));
}

// ── ABT #2779 ────────────────────────────────────────────────────────────────

// Before: dcr passed (0.064 against 0.075, both typical) with no word, beside a listed 0.077.
TEST_CASE("ABT #2779: typical DCRs compared beside a listed maximum get a note with both",
          "[w7-mag2][abt2779][crossref][magnetic]") {
    const json rows = load_rows();
    const json o = magnetic_spec(rows.at("AEBE003225122R2MA1"));
    const json s = magnetic_spec(rows.at("TFM322512ALVA2R2MTAA"));
    REQUIRE(s.at("dcr") == 0.077);
    const std::string note = "the substitute's 0.064 ohm against the original's 0.075 ohm";
    const json c = rank_specs(o, s);
    INFO(c.dump(1));
    CHECK(verdict_of(c, "dcr") == "pass");
    CHECK(has_note(c, note));

    // Typical figures on both sides and no maximum anywhere: the listed ones were compared.
    json only_typical = s;
    only_typical["dcr"] = 0.064;
    only_typical["dcr_maximum"] = nullptr;
    const json plain = rank_specs(o, only_typical);
    INFO(plain.dump(1));
    CHECK_FALSE(has_note(plain, "DCR compared on the typical values"));
    // The note is all that differs.
    CHECK(c.at("grade") == plain.at("grade"));
    CHECK(c.at("penalty") == plain.at("penalty"));
    CHECK(c.at("direction") == plain.at("direction"));
}

// ── ABT #4137 ────────────────────────────────────────────────────────────────

// Before: rated_current passed, 2.43 A against 1.62 A, with no word on the rise.
TEST_CASE("ABT #4137: a temperature rise stated for one rated current only is a note",
          "[w7-mag2][abt4137][crossref][magnetic]") {
    const json rows = load_rows();
    const json o = magnetic_spec(rows.at("CDRH30D14RNP-2R2NC"));
    const json s = magnetic_spec(rows.at("VLS3010CX-2R2M-1"));
    REQUIRE_FALSE(o.at("rated_current_points").is_null());
    REQUIRE(s.at("rated_current_points").is_null());
    const json c = rank_specs(o, s);
    INFO(c.dump(1));
    CHECK(c.at("grade") == "drop_in");  // unchanged
    CHECK(verdict_of(c, "rated_current") == "pass");
    CHECK(has_note(c, "the original's rated current is stated at a temperature rise (1.62 A at "
                      "40 K); the substitute's record states none for its 2.43 A"));

    // Neither states a rise: nothing to say.
    json bare = o;
    bare["rated_current_points"] = nullptr;
    CHECK_FALSE(has_note(rank_specs(bare, s), "stated at a temperature rise"));
}

// Before: silent. The other direction (original stated, substitute not) already had its note.
TEST_CASE("ABT #4137: an inductance band on the substitute only is a note, no row",
          "[w7-mag2][abt4137][crossref][magnetic]") {
    const json rows = load_rows();
    const json c = rank_pair(rows, "AISC-Q1008-153K-T", "SRU2009-150Y");
    INFO(c.dump(1));
    CHECK(c.at("grade") == "minor_review");  // unchanged
    CHECK(verdict_of(c, "inductance_tolerance").empty());
    CHECK(has_note(c, "the substitute guarantees its inductance to +/-30"));
    CHECK(has_note(c, "the original's record states no inductance band"));
}

// ── ABT #4136 ────────────────────────────────────────────────────────────────

// Before: MJHL ("0806 (2016 Metric)") was different_case and major_review; MJH (no code) and MJHB
// ("2016/0806"), the same 2.0 x 1.6 mm body, overflows and redesign.
TEST_CASE("ABT #4136: one body gets one footprint however its case is written",
          "[w7-mag2][abt4136][crossref][magnetic][footprint]") {
    const json rows = load_rows();
    const json o = magnetic_spec(rows.at("MLJ1608WR10JT000"));
    for (const char* mpn : {"LQM2MPZR10MJHL", "LQM2MPZR10MJH", "LQM2MPZR10MJHB"}) {
        const json s = magnetic_spec(rows.at(mpn));
        REQUIRE(s.at("length_m") == 0.0020);
        REQUIRE(s.at("width_m") == 0.0016);
        const json c = rank_specs(o, s);
        INFO(c.dump(1));
        CHECK(c.at("footprint") == "overflows");
        CHECK(c.at("grade") == "redesign");
    }
    // Without a drawn land on the original the codes still decide.
    json undrawn = o;
    undrawn["length_m"] = undrawn["width_m"] = nullptr;
    const json c = rank_specs(undrawn, magnetic_spec(rows.at("LQM2MPZR10MJHL")));
    INFO(c.dump(1));
    CHECK(c.at("footprint") == "different_case");
}

TEST_CASE("ABT #4136: 2016/0806 is one chip size, a bare 2016 is not read",
          "[w7-mag2][abt4136][footprint]") {
    using kelvin::crossref::magnetic_case_codes_differ;
    using kelvin::crossref::magnetic_chip_case_readings;
    CHECK(magnetic_chip_case_readings("2016/0806") == std::set<std::string>{"0806"});
    CHECK(magnetic_chip_case_readings("0806/2016") == std::set<std::string>{"0806"});
    CHECK(magnetic_chip_case_readings("2016").empty());
    CHECK_FALSE(magnetic_case_codes_differ("2016/0806", "0806 (2016 Metric)"));
    CHECK(magnetic_case_codes_differ("2016/0806", "0603 (1608 Metric)"));
}

// ── Alf 2026-12-26: transformers (ABT #4134) and chip beads (ABT #4136) too ──────────────────
namespace {
json load_more() {
    return rows_by_mpn(
        kelvin::build_magnetic_shard(fixture("w7_mag2_windings_beads.ndjson")));
}
}  // namespace

// Before: the count was not read for a transformer and the pair was ranked.
TEST_CASE("ABT #4134: transformers with different winding counts are rejected",
          "[w7-mag2][abt4134][crossref][magnetic]") {
    const json rows = load_more();
    const json three = magnetic_spec(rows.at("A9786-ALD")), two = magnetic_spec(rows.at("A0152-ALD"));
    REQUIRE(three.at("number_of_windings") == 3.0);
    REQUIRE(two.at("number_of_windings") == 2.0);
    const json c = rank_specs(three, two);
    INFO(c.dump(1));
    CHECK(verdict_of(c, "number_of_windings") == "fail");
    CHECK(c.at("status") == "no_substitute");
    CHECK(has_note(c, "the substitute is a transformer with 2 windings, the original has 3"));

    const json same = rank_specs(three, three);
    INFO(same.dump(1));
    CHECK(verdict_of(same, "number_of_windings") == "pass");
    CHECK(same.at("status") != "no_substitute");
}

TEST_CASE("ABT #4134: a transformer's winding count on one side is noted, on neither side silent",
          "[w7-mag2][abt4134][crossref][magnetic]") {
    const json rows = load_more();
    const json three = magnetic_spec(rows.at("A9786-ALD"));
    json none = three;  // its own copy with the count not stated
    none["number_of_windings"] = nullptr;
    const json c = rank_specs(three, none);
    INFO(c.dump(1));
    CHECK(verdict_of(c, "number_of_windings") == "unverified");
    CHECK(has_note(c, "the original is a transformer with 3 windings; the substitute's record "
                      "states no winding count"));
    REQUIRE(magnetic_spec(rows.at("750344488")).at("number_of_windings").is_null());
    const json d = rank_specs(magnetic_spec(rows.at("750344488")), none);
    INFO(d.dump(1));
    CHECK(verdict_of(d, "number_of_windings").empty());
    CHECK_FALSE(has_note(d, "how many windings"));
}

// BLM03AX102SN1D is an 0201 bead, 0.6 x 0.3 mm, 1 kOhm, 0.2 A. MMZ0603S102HT000 has the same body and ratings; its
// record's case
// code reads "01005". Before: different_case on the codes.
TEST_CASE("ABT #4136: chip beads with both bodies known are graded from the bodies",
          "[w7-mag2][abt4136][crossref][chip-bead]") {
    const json rows = load_more();
    REQUIRE(rows.at("BLM03AX102SN1D").at("caseCode") == "0201");
    REQUIRE(rows.at("MMZ0603S102HT000").at("caseCode") == "01005");
    const json c = rank_specs(bead_spec(rows.at("BLM03AX102SN1D")),
                              bead_spec(rows.at("MMZ0603S102HT000")), "chipBead");
    INFO(c.dump(1));
    CHECK(c.at("footprint") == "fits");
    CHECK_FALSE(has_note(c, "different package/case"));
}

// ── ABT #4210 ────────────────────────────────────────────────────────────────

// MSD1583-333MED (Coilcraft, 2 windings) copied verbatim from the catalogue. Every coupled inductor
// that states a count states 2, so the other counts are in-test edits of its own spec.
// Before: the count was not read for a coupled inductor and the pair was ranked.
TEST_CASE("ABT #4210: coupled inductors with different winding counts are rejected",
          "[w7-mag2][abt4210][crossref][magnetic]") {
    const json rows = rows_by_mpn(kelvin::build_magnetic_shard(fixture("w7_coupled_windings.ndjson")));
    const json two = magnetic_spec(rows.at("MSD1583-333MED"));
    REQUIRE(two.at("device_type") == "coupledInductor");
    REQUIRE(two.at("number_of_windings") == 2.0);
    json three = two, none = two;
    three["number_of_windings"] = 3.0;
    none["number_of_windings"] = nullptr;
    const json c = rank_specs(two, three);
    INFO(c.dump(1));
    CHECK(verdict_of(c, "number_of_windings") == "fail");
    CHECK(c.at("status") == "no_substitute");
    CHECK(has_note(c, "the substitute is a coupled inductor with 3 windings, the original has 2"));
    const json same = rank_specs(two, two);
    CHECK(verdict_of(same, "number_of_windings") == "pass");
    CHECK(same.at("status") != "no_substitute");
    const json one = rank_specs(two, none);
    CHECK(verdict_of(one, "number_of_windings") == "unverified");
    CHECK(has_note(one, "the original is a coupled inductor with 2 windings; the substitute's record "
                        "states no winding count"));
    CHECK(verdict_of(rank_specs(none, none), "number_of_windings").empty());
}
