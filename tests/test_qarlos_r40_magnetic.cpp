// Qarlos rounds 40-42 (Kelvin v27 49e5758), magnetic family, on the rules Alf set on 2026-12-08
// (ABT #3127, #3077, #3199, #3263). Real catalogue records, copied verbatim from the live data
// (tools/qarlos/bench/refresh-1203/public-data) into tests/fixtures/qarlos_3*_*.ndjson. Each is
// extracted into a shard, browsed with its curves (the row the web receives), turned into the
// ranker spec the way web/src/crossref.js builds it, and ranked.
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
    magnetic_curves(r, s);
    return s;
}

// web/src/crossref.js BEAD_VARIANT spec().
json bead_spec(const json& r) {
    json s = base(r);
    for (const char* k : {"impedance_100mhz", "impedance_peak", "impedance_peak_freq", "srf",
                          "dcr", "rated_current"})
        s[k] = num_at(r, k);
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["device_type"] = r.value("device_type", "");
    s["rated_current_points"] = raw(r, "rated_current_points");
    s["automotive"] = str_or_null(r, "automotive");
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
}  // namespace

// ── ABT #3127: the datasheet Isat at the shared criterion decides ────────────────────────
// Taiyo Yuden LLXED4040WFL150M states Isat 0.9 A at 30 % drop and no curve. TDK
// VLCF5028T-150MR85-2 states 0.85 A at 30 % drop AND a typical L(I) curve that falls 30 % at
// 0.971 A. The curve was read at the original's criterion and decided the saturation verdict
// as 0.971 A vs 0.9 A, hiding the lower datasheet figure. Owner 2026-12-08: the datasheet value
// at the same criterion decides; the curve is a note only.
TEST_CASE("ABT #3127: a stated Isat at the original's criterion decides over the typical curve",
          "[qarlos-3127][crossref][magnetic]") {
    const json rows = rows_by_mpn(
        kelvin::build_magnetic_shard(fixture("qarlos_3127_magnetic_isat_stated.ndjson")));
    REQUIRE(rows.size() == 2);
    const json orig = magnetic_spec(rows.at("LLXED4040WFL150M"));
    const json sub = magnetic_spec(rows.at("VLCF5028T-150MR85-2"));
    // Premise: both state Isat at 30 % drop, from their tables; only the substitute has a curve.
    REQUIRE(orig.at("bias_curve").is_null());
    REQUIRE(sub.at("bias_curve").is_object());
    REQUIRE(kelvin::crossref::isat::stated_isat_at(orig, 30.0) == 0.9);
    REQUIRE(kelvin::crossref::isat::stated_isat_at(sub, 30.0) == 0.85);
    // The one-curve reading is not applied; it leaves a reference note.
    const auto one = kelvin::crossref::isat::compare_one_curve(orig, sub, 0.9);
    CHECK_FALSE(one.applies);
    CHECK_FALSE(one.not_applied_note.empty());

    const json r = kelvin::crossref::cross_reference("magnetic", orig, json::array({sub}));
    const json* c = cand(r, "VLCF5028T-150MR85-2");
    REQUIRE(c != nullptr);
    INFO(c->dump(1));
    // Stated 0.85 A vs 0.9 A: inside the like-for-like 0.9x margin, a PASS on the datasheets.
    CHECK(verdict_of(*c, "saturation_current") == "pass");
    CHECK(has_note(*c, "typical L(I) curve read for reference only"));
    CHECK_FALSE(has_note(*c, "stated criterion on the substitute's L(I) curve"));
}

// ── ABT #3077: a |Z| rating at a non-standard frequency ─────────────────────────────────
// Wurth 742792901 states only 2900 ohm at 90 MHz (one impedancePoints sample), which no row
// reading carried. Owner 2026-12-08: read the substitute's |Z|(f) curve at that frequency
// (interpolated as the curve code reads, never extrapolated); no curve -> UNVERIFIED with a
// note naming the frequency. Every substitute here passes DCR (<= 1.3x 9 mOhm) and rated current
// (>= 0.9x 10 A), so none is rejected early and the 90 MHz row is reached: TDK
// MPZ2520SPH070AT000 (R / X sweeps to 3 GHz, about 7 ohm at 90 MHz, FAIL), Murata BLM31SN500SH1
// (|Z| sweep to 3 GHz, about 51 ohm at 90 MHz, FAIL), Wurth 742792903 (R sweep ends at 38.2 MHz:
// not extrapolated, UNVERIFIED), Bourns MH3261-300T (one sample at 100 MHz, no curve:
// UNVERIFIED), and 742792901 itself (its own rating, stated at the same frequency: PASS). No
// catalogue bead passing DCR and rated current reads >= 0.85x 2900 ohm at 90 MHz on a curve
// (public-data refresh-1203), so there is no curve-read PASS case.
TEST_CASE("ABT #3077: a |Z| rated at 90 MHz is read on the substitute's curve there",
          "[qarlos-3077][crossref][chipBead]") {
    const json rows = rows_by_mpn(
        kelvin::build_magnetic_shard(fixture("qarlos_3077_bead_spot_impedance.ndjson")));
    REQUIRE(rows.size() == 5);
    // Extraction: the single sample away from 100 MHz is carried as stated.
    const json& o_row = rows.at("742792901");
    REQUIRE(o_row.at("impedance_spot") == 2900.0);
    REQUIRE(o_row.at("impedance_spot_freq") == 90e6);
    REQUIRE(o_row.at("impedance_100mhz").is_null());
    // A sample at 100 MHz stays the 100 MHz reading, not a spot rating.
    CHECK(rows.at("MH3261-300T").at("impedance_spot").is_null());
    CHECK(rows.at("MH3261-300T").at("impedance_100mhz") == 30.0);

    const json orig = bead_spec(o_row);
    json subs = json::array();
    for (const char* m : {"MPZ2520SPH070AT000", "BLM31SN500SH1", "742792903", "MH3261-300T",
                          "742792901"})
        subs.push_back(bead_spec(rows.at(m)));
    kelvin::crossref::Options opt;
    opt.max_results = 10;
    const json r = kelvin::crossref::cross_reference("chipBead", orig, subs, opt);
    INFO(r.dump(1));
    auto v = [&](const char* m) {
        const json* c = cand(r, m);
        REQUIRE(c != nullptr);
        return verdict_of(*c, "impedance_spot");
    };
    // Premise: none is rejected early, every DCR and rated current passes.
    for (const char* m : {"MPZ2520SPH070AT000", "BLM31SN500SH1", "742792903", "MH3261-300T"}) {
        const json* c = cand(r, m);
        REQUIRE(c != nullptr);
        CHECK(verdict_of(*c, "dcr") == "pass");
        CHECK(verdict_of(*c, "rated_current") == "pass");
    }
    CHECK(v("MPZ2520SPH070AT000") == "fail");
    CHECK(v("BLM31SN500SH1") == "fail");
    CHECK(v("742792903") == "unverified");
    CHECK(v("MH3261-300T") == "unverified");
    CHECK(v("742792901") == "pass");
    CHECK(has_note(*cand(r, "BLM31SN500SH1"), "read on the substitute's |Z|(f) curve"));
    CHECK(has_note(*cand(r, "742792903"), "nothing is extrapolated"));
    CHECK(has_note(*cand(r, "MH3261-300T"), "90 MHz"));
}

// ABT #3077, a curve-read PASS (Alf 2026-12-08): Abracon ACML-0805-122-T states only 1200 ohm
// at 50 MHz (0.5 ohm, 0.2 A). Murata BLM21HE472BH1 (0.4 ohm, 0.85 A: DCR and rated current
// pass) states a 401-point |Z| sweep, which reads about 4.3 kohm at 50 MHz: PASS, read on its
// curve. Both records verbatim from public-data refresh-1203.
TEST_CASE("ABT #3077: a |Z| rated at 50 MHz passes when the substitute's curve reads above it",
          "[qarlos-3077][crossref][chipBead]") {
    const json rows = rows_by_mpn(
        kelvin::build_magnetic_shard(fixture("qarlos_3077_bead_spot_curve_pass.ndjson")));
    REQUIRE(rows.size() == 2);
    const json& o_row = rows.at("ACML-0805-122-T");
    REQUIRE(o_row.at("impedance_spot") == 1200.0);
    REQUIRE(o_row.at("impedance_spot_freq") == 50e6);
    const json r = kelvin::crossref::cross_reference(
        "chipBead", bead_spec(o_row), json::array({bead_spec(rows.at("BLM21HE472BH1"))}));
    INFO(r.dump(1));
    const json* c = cand(r, "BLM21HE472BH1");
    REQUIRE(c != nullptr);
    CHECK(verdict_of(*c, "dcr") == "pass");
    CHECK(verdict_of(*c, "rated_current") == "pass");
    CHECK(verdict_of(*c, "impedance_spot") == "pass");
    CHECK(has_note(*c, "read on the substitute's |Z|(f) curve"));
}

// ── ABT #3199: a stated-automotive bead is never replaced as 'recommended' ───────────────
// Pulse ABSY00100505481Y00 states part.automotive true. Murata BLM15BX471SN1D states false,
// Eaton MFBM1V1005-601-R states nothing, Wurth 782422331 states true. Owner 2026-12-08 (follows
// ABT #884 and #2966): the substitute STATING non-automotive FAILS automotive_grade
// (major_review); the one stating nothing is UNVERIFIED, demoted, with a note, no grade cap; the
// automotive substitute is not touched.
TEST_CASE("ABT #3199: a stated-automotive original fails a non-automotive bead, demotes an unknown",
          "[qarlos-3199][crossref][chipBead]") {
    const json rows = rows_by_mpn(
        kelvin::build_magnetic_shard(fixture("qarlos_3199_bead_automotive.ndjson")));
    REQUIRE(rows.size() == 4);
    REQUIRE(rows.at("ABSY00100505481Y00").at("automotive") == "yes");
    REQUIRE(rows.at("BLM15BX471SN1D").at("automotive") == "no");
    REQUIRE(rows.at("MFBM1V1005-601-R").at("automotive") == "");
    REQUIRE(rows.at("782422331").at("automotive") == "yes");
    const json orig = bead_spec(rows.at("ABSY00100505481Y00"));
    json subs = json::array();
    for (const char* m : {"BLM15BX471SN1D", "MFBM1V1005-601-R", "782422331"})
        subs.push_back(bead_spec(rows.at(m)));
    const json r = kelvin::crossref::cross_reference("chipBead", orig, subs);
    INFO(r.dump(1));
    auto rank = [](const std::string& g) {
        return g == "drop_in" ? 0 : g == "minor_review" ? 1 : g == "major_review" ? 2 : 3;
    };
    const json* no = cand(r, "BLM15BX471SN1D");
    REQUIRE(no != nullptr);
    CHECK(no->value("status", "") != "recommended");
    CHECK(verdict_of(*no, "automotive_grade") == "fail");
    CHECK(rank(no->value("grade", "")) >= 2);
    CHECK(has_note(*no, "states it is not an automotive part"));
    const json* unk = cand(r, "MFBM1V1005-601-R");
    REQUIRE(unk != nullptr);
    CHECK(unk->value("status", "") != "recommended");
    CHECK(verdict_of(*unk, "automotive_grade") == "unverified");
    CHECK(has_note(*unk, "does not state whether it is an automotive part"));
    const json* a = cand(r, "782422331");
    REQUIRE(a != nullptr);
    CHECK(verdict_of(*a, "automotive_grade") == "");
}

// ── ABT #3263: an unknown mount never grades better than a known one ─────────────────────
// Sumida WMC0840T150DS-6R8MC states no mount type. TDK SPM10040T-6R8M-HZR states none either;
// TDK SPM10054T-6R8M-HZR states smt. The one stating its mount was capped at minor_review for
// a mount "not established", while the one stating nothing kept drop_in. Owner 2026-12-08
// (ABT #2824 ladder): unknown never grades better than known.
TEST_CASE("ABT #3263: a stated mount against an original stating none grades no worse",
          "[qarlos-3263][crossref][magnetic]") {
    const json rows = rows_by_mpn(
        kelvin::build_magnetic_shard(fixture("qarlos_3263_magnetic_mount.ndjson")));
    REQUIRE(rows.size() == 3);
    REQUIRE(rows.at("WMC0840T150DS-6R8MC").value("mount", "").empty());
    REQUIRE(rows.at("SPM10040T-6R8M-HZR").value("mount", "").empty());
    REQUIRE(rows.at("SPM10054T-6R8M-HZR").value("mount", "") == "smt");
    const json r = kelvin::crossref::cross_reference(
        "magnetic", magnetic_spec(rows.at("WMC0840T150DS-6R8MC")),
        json::array({magnetic_spec(rows.at("SPM10040T-6R8M-HZR")),
                     magnetic_spec(rows.at("SPM10054T-6R8M-HZR"))}));
    INFO(r.dump(1));
    const json* unknown = cand(r, "SPM10040T-6R8M-HZR");
    const json* known = cand(r, "SPM10054T-6R8M-HZR");
    REQUIRE(unknown != nullptr);
    REQUIRE(known != nullptr);
    // The mount row stays, unverified, for the one stating it.
    CHECK(verdict_of(*known, "mounting") == "unverified");
    CHECK(verdict_of(*unknown, "mounting") == "");
    auto rank = [](const std::string& g) {
        return g == "drop_in" ? 0 : g == "minor_review" ? 1 : g == "major_review" ? 2 : 3;
    };
    CHECK(rank(known->value("grade", "")) <= rank(unknown->value("grade", "")));
}

// ── ABT #3353: the over-rated current note claims a bigger body only on the records ──────
// LQW2UASR22F0C (0.5 A, 2.5 x 2.0 mm) took NLCV25T-R22M-EFR (1.69 A, 2.5 x 2.0 x 1.8 mm) with
// "a bigger body, higher cost and more capacitance are likely" although the recorded length and
// width are the same. Alf 2026-12-08: the capacitor rule of #3080 extends to magnetics. Control:
// the same substitute with its recorded length and width doubled (an in-test probe) keeps it.
TEST_CASE("ABT #3353: a magnetic current over-rating note claims no bigger body the records "
          "contradict",
          "[qarlos-3353][crossref][magnetic]") {
    const json rows = rows_by_mpn(
        kelvin::build_magnetic_shard(fixture("qarlos_3353_magnetic_same_body.ndjson")));
    REQUIRE(rows.size() == 2);
    const json& o = rows.at("LQW2UASR22F0C");
    const json& s = rows.at("NLCV25T-R22M-EFR");
    REQUIRE(o.at("lengthM").get<double>() == s.at("lengthM").get<double>());
    REQUIRE(o.at("widthM").get<double>() == s.at("widthM").get<double>());
    {
        const json r = kelvin::crossref::cross_reference("magnetic", magnetic_spec(o),
                                                         json::array({magnetic_spec(s)}));
        const json* c = cand(r, "NLCV25T-R22M-EFR");
        REQUIRE(c != nullptr);
        INFO(c->dump(1));
        CHECK(has_note(*c, "far above what the original is rated for"));
        CHECK(has_note(*c, "higher cost and more capacitance are likely"));
        CHECK_FALSE(has_note(*c, "bigger body"));
    }
    {
        json big = magnetic_spec(s);
        big["mpn"] = "NLCV_PROBE_BIG";
        big["length_m"] = 2 * s.at("lengthM").get<double>();
        big["width_m"] = 2 * s.at("widthM").get<double>();
        const json r = kelvin::crossref::cross_reference("magnetic", magnetic_spec(o),
                                                         json::array({big}));
        const json* c = cand(r, "NLCV_PROBE_BIG");
        REQUIRE(c != nullptr);
        INFO(c->dump(1));
        CHECK(has_note(*c, "a bigger body, higher cost and more capacitance are likely (the "
                           "recorded body is bigger"));
    }
}
