// ABT #4040 and #2779 (Alf 2026-12-24), magnetic cross-reference.
//
// #4040: when the ORIGINAL's L(I) curve ends before the drop criterion, its last measured current
// is a lower bound of its current there. It can only prove a shortfall (substitute below 0.9 x the
// bound: FAIL); otherwise the criterion stays UNVERIFIED. Never a pass, nothing extrapolated.
// #2779: DCR is compared maximum with maximum, else typical with typical; with no shared kind the
// figures are compared as before and a note names both kinds.
//
// Every record in fixtures/w7_isat_magnetic.ndjson is copied verbatim from TAS (origin/main
// 179d9a8) data/magnetics.ndjson, extracted into a shard, browsed with its curves (the row the
// web receives), turned into the ranker spec the way web/src/crossref.js builds it, and ranked.
// The "before" verdicts below were read off the released v33 engine on the same parts.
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

json rank_specs(const json& o, const json& s) {
    const json r = kelvin::crossref::cross_reference("magnetic", o, json::array({s}));
    const json* c = cand(r, s.at("mpn").get<std::string>());
    REQUIRE(c != nullptr);
    return *c;
}
json rank_pair(const json& rows, const char* orig, const char* sub) {
    return rank_specs(magnetic_spec(rows.at(orig)), magnetic_spec(rows.at(sub)));
}

json load_rows() {
    const json rows =
        rows_by_mpn(kelvin::build_magnetic_shard(fixture("w7_isat_magnetic.ndjson")));
    REQUIRE(rows.size() == 15);
    return rows;
}
}  // namespace

namespace isat = kelvin::crossref::isat;
namespace dcr = kelvin::crossref::dcr;

// ── ABT #4040 ────────────────────────────────────────────────────────────────

// Before: warn, "2.75 A at no stated criterion ... 2.8 A at 30 % drop ... not directly comparable".
TEST_CASE("ABT #4040: the end of the original's L(I) curve proves a stated Isat short",
          "[w7-isat][abt4040][crossref][magnetic]") {
    const json rows = load_rows();
    // The premise: the 20 degC curve stops at 3.314 A, just above 70 % of L(0).
    const auto curve = isat::bias_curve(magnetic_spec(rows.at("B82464D6333M000")));
    REQUIRE(curve.has_value());
    REQUIRE(curve->current.back() == 3.314);
    REQUIRE(curve->ratio.back() > 0.70);
    REQUIRE_FALSE(isat::curve_current_at_drop(*curve, 30.0).has_value());

    const json c = rank_pair(rows, "B82464D6333M000", "SRN1060-330M");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "saturation_current") == "fail");  // 2.8 A < 0.9 x 3.314 A = 2.98 A
    CHECK(c.at("status") == "no_substitute");
    CHECK(has_note(c, "30 % drop 2.8 A vs at least 3.31 A"));
    CHECK_FALSE(has_note(c, "not directly comparable"));
}

TEST_CASE("ABT #4040: the lower bound never passes a substitute",
          "[w7-isat][abt4040][crossref][magnetic]") {
    const json rows = load_rows();
    const json orig = magnetic_spec(rows.at("B82464D6333M000"));
    // The same substitute stating 3.0 A (inside 10 % of the bound), then 30 A: neither is a
    // shortfall, and neither says anything about the original's own current at 30 %.
    for (const double stated : {3.0, 30.0}) {
        json sub = magnetic_spec(rows.at("SRN1060-330M"));
        sub["saturation_current"] = stated;
        REQUIRE(sub["saturation_points"].size() == 1);
        sub["saturation_points"][0]["current"] = stated;
        const auto one = isat::compare_one_curve(orig, sub, 0.9);
        CHECK_FALSE(one.applies);  // no criterion read: the stated figures, as before
        REQUIRE(one.rows.size() == 1);
        CHECK(std::string(one.rows[0].verdict) == "unverified");
        CHECK_FALSE(one.rows[0].orig_at.has_value());
        CHECK_FALSE(one.rows[0].orig_at_least);
        const json c = rank_specs(orig, sub);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "saturation_current") != "fail");
        CHECK(verdict_of(c, "saturation_current") != "pass");
        CHECK_FALSE(has_note(c, "at least"));
    }
}

// Before: unverified on all three drops ("not reached").
TEST_CASE("ABT #4040: the same on two L(I) curves", "[w7-isat][abt4040][crossref][magnetic]") {
    const json rows = load_rows();
    // The original's curve stops at 2.4 A, 9.3 % down: no drop criterion is reached. The
    // substitute is 30 % down at 1.11 A.
    const json c = rank_pair(rows, "MDH7045C-100MA=P3", "VLS4012CX-100M-1");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "saturation_current") == "fail");
    CHECK(c.at("status") == "no_substitute");
    CHECK(has_note(c, "saturation compared on both L(I) curves"));
    CHECK(has_note(c, "30 % drop 1.11 A vs at least 2.4 A"));

    // A substitute above the bound at every drop stays unverified, and says 'not reached'.
    const json u = rank_pair(rows, "MDH7045C-100MA=P3", "SPM6550T-100M-HZR");
    INFO(u.dump(1));
    CHECK(verdict_of(u, "saturation_current") == "unverified");
    CHECK(has_note(u, "vs not reached"));
    CHECK_FALSE(has_note(u, "at least"));
}

// ── ABT #1945 (Alf 2026-12-30): the criteria both curves reach decide ───────────────────────
// Before: 74404042100 "unverified" (20 and 30 % lie past the original's curve) and so below
// 744045008, compared at one point only. Records verbatim from TAS 675f7e1.
TEST_CASE("ABT #1945: Isat passes on the drops both curves reach, and names the others",
          "[w7-isat][abt1945][crossref][magnetic]") {
    const json rows =
        rows_by_mpn(kelvin::build_magnetic_shard(fixture("isat_1945_magnetic.ndjson")));
    REQUIRE(rows.size() == 3);
    const json orig = magnetic_spec(rows.at("LPS4018-103MRC"));
    const json sub = magnetic_spec(rows.at("74404042100"));
    const auto two = isat::compare_curves(orig, sub, 0.9);
    REQUIRE(two.applies);
    REQUIRE(two.rows.size() == 3);
    CHECK(std::string(two.rows[0].verdict) == "pass");
    CHECK(std::string(two.rows[1].verdict) == "unverified");
    CHECK(std::string(two.rows[2].verdict) == "unverified");
    CHECK(std::string(two.verdict) == "pass");

    const json r = kelvin::crossref::cross_reference(
        "magnetic", orig, json::array({magnetic_spec(rows.at("744045008")), sub}));
    INFO(r.dump(1));
    CHECK(r.at("candidates").at(0).at("mpn") == "74404042100");
    const json& c = *cand(r, "74404042100");
    CHECK(verdict_of(c, "saturation_current") == "pass");
    CHECK(has_note(c, "not compared at 20, 30 % drop"));

    // A drop both reach and the substitute misses still fails, whatever the unread ones.
    std::vector<isat::CurveCriterion> fails = two.rows;
    fails[0].verdict = "fail";
    CHECK(std::string(isat::criteria_verdict(fails)) == "fail");
    CHECK(isat::uncompared_criteria(fails).empty());
}

// The other way round the bound is the SUBSTITUTE's, which proves nothing the rule allows.
TEST_CASE("ABT #4040: a substitute's curve that ends early gives no bound",
          "[w7-isat][abt4040][crossref][magnetic]") {
    const json rows = load_rows();
    const auto two = isat::compare_curves(magnetic_spec(rows.at("VLS4012CX-100M-1")),
                                          magnetic_spec(rows.at("MDH7045C-100MA=P3")), 0.9);
    REQUIRE(two.applies);
    for (const auto& row : two.rows) {
        CHECK(std::string(row.verdict) == "unverified");
        CHECK_FALSE(row.sub_at.has_value());
        CHECK_FALSE(row.orig_at_least);
    }
}

TEST_CASE("ABT #4040: only a curve that really ends above the threshold gives a bound",
          "[w7-isat][abt4040]") {
    auto bound = [](std::vector<double> amps, std::vector<double> ratio) {
        isat::BiasCurve c;
        c.current = std::move(amps);
        c.ratio = std::move(ratio);
        return isat::curve_current_at_least(c, 30.0);
    };
    CHECK(bound({0, 1, 2}, {1, 0.9, 0.8}) == 2.0);
    CHECK_FALSE(bound({0, 1, 2}, {1, 0.9, 0.7}).has_value());        // reached at the last sample
    CHECK_FALSE(bound({0, 1, 2, 3}, {1, 0.6, 0.8, 0.8}).has_value());  // reached, then recovers
    // curve_current_at_drop returns nothing for these two as well, but they are undecidable.
    CHECK_FALSE(bound({0, 1, 1}, {1, 0.9, 0.8}).has_value());  // two inductances at one current
    CHECK_FALSE(bound({0, 2, 1}, {1, 0.9, 0.8}).has_value());  // currents not ascending
}

TEST_CASE("ABT #4040: an original stating no Isat is weighed by its curve's end, not blind",
          "[w7-isat][abt4040][crossref][magnetic]") {
    const json rows = load_rows();
    json orig = magnetic_spec(rows.at("MDH7045C-100MA=P3"));
    orig["saturation_current"] = nullptr;  // the curve is all that is left
    orig["saturation_points"] = nullptr;
    const json c = rank_specs(orig, magnetic_spec(rows.at("VLS4012CX-100M-1")));
    INFO(c.dump(1));
    CHECK(verdict_of(c, "saturation_current") == "fail");
    CHECK(has_note(c, "vs at least 2.4 A"));
    CHECK(c.at("direction") == "downgrade");
    CHECK_FALSE(has_note(c, "saturation current, so the substitute's could not be weighed"));
    CHECK_FALSE(has_note(c, "nothing holds it to the original's requirement"));
}

// ── ABT #2779 ────────────────────────────────────────────────────────────────

TEST_CASE("ABT #2779: a row carries which kinds of DCR its record states",
          "[w7-isat][abt2779][views]") {
    const json rows = load_rows();
    const json& both = rows.at("TFM322512ALVA2R2MTAA");
    CHECK(both.at("dcr") == 0.077);  // unchanged: the worst case stated
    CHECK(both.at("dcr_maximum") == 0.077);
    CHECK(both.at("dcr_typical") == 0.064);
    const json& typical = rows.at("AEBE003225122R2MA1");
    CHECK(typical.at("dcr") == 0.075);
    CHECK(typical.at("dcr_maximum").is_null());
    CHECK(typical.at("dcr_typical") == 0.075);
    const json& maximum = rows.at("F1C1-141208-R33M");
    CHECK(maximum.at("dcr") == 0.028);
    CHECK(maximum.at("dcr_maximum") == 0.028);
    CHECK(maximum.at("dcr_typical").is_null());
    // It survives the shard bytes.
    auto shard = kelvin::build_magnetic_shard(fixture("w7_isat_magnetic.ndjson"));
    const auto back = kelvin::deserialize_magnetic_shard(kelvin::serialize_shard(shard));
    REQUIRE(back.rows.size() == shard.rows.size());
    for (size_t i = 0; i < back.rows.size(); ++i) {
        INFO(back.rows[i].mpn);
        CHECK(kelvin::present(back.rows[i].dcr_typical) ==
              kelvin::present(shard.rows[i].dcr_typical));
        if (kelvin::present(shard.rows[i].dcr_typical))
            CHECK(back.rows[i].dcr_typical == shard.rows[i].dcr_typical);
        CHECK(back.rows[i].is_production == shard.rows[i].is_production);
    }
}

TEST_CASE("ABT #2779: DCR is compared typical with typical when no maximum is shared",
          "[w7-isat][abt2779][crossref][magnetic]") {
    const json rows = load_rows();
    {
        // Before: warn, 0.077 (maximum) against 0.075 (typical).
        const json c = rank_pair(rows, "AEBE003225122R2MA1", "TFM322512ALVA2R2MTAA");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "dcr") == "pass");  // 0.064 against 0.075
        CHECK_FALSE(has_note(c, "different kinds of value"));
    }
    {
        // Before: pass, 5.0 (typical) against 5.88 (maximum) mOhm.
        const json c = rank_pair(rows, "LMRNJ10145GL1R0NN", "PA5007.102NLT");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "dcr") == "warn");  // 5.0 against 4.9
        // The direction reads the same pair: behind on DCR.
        CHECK(c.at("direction") != "upgrade");
        CHECK(c.at("direction") != "equivalent");
    }
    {
        // Before: pass, 1.6 (typical) against 1.6 (maximum) mOhm.
        const json c = rank_pair(rows, "IHLP5050FDERR68MA1", "AMMA00131364R68MV1");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "dcr") == "warn");  // 1.6 against 1.4
    }
}

TEST_CASE("ABT #2779: maximum with maximum comes first", "[w7-isat][abt2779]") {
    const json rows = load_rows();
    const auto p = dcr::like_for_like(magnetic_spec(rows.at("LMRNJ10145GL1R0NN")),
                                      magnetic_spec(rows.at("IHLP5050FDERR68MA1")));
    CHECK(p.basis == dcr::Basis::AsStated);
    CHECK(p.orig == 0.00588);
    CHECK(p.sub == 0.0016);
}

// Before: the same pass with no word on the two kinds.
TEST_CASE("ABT #2779: with no shared kind the comparison stands and a note names both kinds",
          "[w7-isat][abt2779][crossref][magnetic]") {
    const json rows = load_rows();
    const json c = rank_pair(rows, "F1C1-141208-R33M", "BDQQ00141208R33MCA");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "dcr") == "pass");  // 0.025 against 0.028, as before
    CHECK(has_note(c, "the substitute's typical (0.025 ohm) against the original's maximum "
                      "(0.028 ohm)"));
    const auto mirror = dcr::like_for_like(magnetic_spec(rows.at("BDQQ00141208R33MCA")),
                                           magnetic_spec(rows.at("F1C1-141208-R33M")));
    REQUIRE(mirror.basis == dcr::Basis::Different);
    CHECK(dcr::different_basis_note(mirror).find(
              "the substitute's maximum (0.028 ohm) against the original's typical (0.025 ohm)") !=
          std::string::npos);
}

// Before: dcr pass (0.299 typical against 0.307 maximum) and no 'also behind' note.
TEST_CASE("ABT #2779: the 'also behind' note of a rejection reads the same pair",
          "[w7-isat][abt2779][crossref][magnetic]") {
    const json rows = load_rows();
    const json c = rank_pair(rows, "74457218", "CDRH127/LDNP-181MC");
    INFO(c.dump(1));
    CHECK(c.at("status") == "no_substitute");  // the substitute states no Isat: unchanged
    CHECK(verdict_of(c, "dcr") == "warn");
    CHECK(has_note(c, "also behind the original on what both records state"));
    CHECK(has_note(c, "(0.299 ohm against 0.256 ohm)"));
}
