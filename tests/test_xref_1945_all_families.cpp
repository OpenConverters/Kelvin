// ABT #1945, extended to every family (owner 2026-12-03): within the same grade, a candidate
// with an unverified primary rating sorts after one where it passes, each family on its own
// primary ratings (is_primary_rating; magnetics keep dcr, rated_current, saturation_current).
// A rating counts only when the ORIGINAL states it.
// Real records, copied verbatim from the 2026-12-03 public data into
// tests/fixtures/xref_1945_{mosfet,capacitor}_unverified_order.ndjson and
// xref_1945_varistor_unstated_rating.ndjson, indexed by the real shard builder, read back
// through browse_rows with their curves (the spec the engine ranks once it has attached the
// candidates' curves), turned into the ranker spec the way web/src/crossref.js builds it, and
// ranked with the options the web passes for each original.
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

// web/src/crossref.js XREF capacitor spec().
json capacitor_spec(const json& r) {
    json s = base(r);
    s["value_si"] = num_at(r, "capacitance");
    s["voltage"] = num_at(r, "v_rated");
    s["esr"] = num_at(r, "esr");
    s["ripple_current"] = num_at(r, "ripple_current_rms");
    s["technology"] = str_or_empty(r, "technology");
    s["dielectric_code"] = str_or_empty(r, "dielectric_code");
    s["family"] = str_or_empty(r, "family");
    s["voltage_ac"] = num_at(r, "v_rated_ac");
    s["esr_frequency"] = num_at(r, "esr_frequency");
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["ripple_current_frequency"] = num_at(r, "ripple_current_frequency");
    s["ripple_current_temperature"] = raw(r, "ripple_current_temperature");
    s["safety_class"] = str_or_null(r, "safety_class");
    for (const char* k : {"esr_curve", "impedance_curve", "capacitance_frequency_curve",
                          "esl_curve", "capacitance_bias_curve", "ripple_f_curve",
                          "ripple_t_curve", "qualified_failure_rate"})
        s[k] = raw(r, k);
    s["esr_from_curve"] = r.value("esr_from_curve", false) == true;
    s["capacitance_min"] = num_at(r, "capacitance_min");
    s["capacitance_max"] = num_at(r, "capacitance_max");
    s["lead_form"] = str_or_null(r, "lead_form");
    s["qualified_spec"] = str_or_null(r, "qualified_spec");
    s["qualified_grade"] = str_or_null(r, "qualified_grade");
    s["height_max"] = num_at(r, "height_max");
    s["endurance_h"] = num_at(r, "lifetime_endurance");
    return s;
}

// web/src/crossref.js XREF varistor spec().
json varistor_spec(const json& r) {
    json s = base(r);
    s["value_si"] = num_at(r, "varistor_voltage");
    for (const char* k : {"clamping_voltage", "peak_surge_current", "max_continuous_dc_voltage",
                          "capacitance", "max_continuous_ac_voltage", "energy_absorption",
                          "clamping_current"})
        s[k] = num_at(r, k);
    s["surge_waveform"] = str_or_empty(r, "surge_waveform");
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["technology"] = str_or_empty(r, "technology");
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
const json& cand(const json& result, const std::string& mpn) {
    return result.at("candidates").at(rank_of(result, mpn));
}
}  // namespace

// Nexperia PSMN3R8-100BS (100 V, 3.9 mOhm, D2PAK) against two Infineon parts from its live pool.
// Every source of IPB047N10N5's record is retracted, so its Vds and Rds(on) rows are UNVERIFIED
// although the original states both; by penalty alone it ranked first of the major_review group
// of the live pool (#112, penalty 3.067), above IRFPW4468PBF (#157, 5.580), whose Vds and
// Rds(on) pass. Within the grade it now sorts after it.
TEST_CASE("ABT #1945 all families: a MOSFET with unverified Vds / Rds(on) sorts after a passing "
          "one in its grade",
          "[abt-1945][crossref][mosfet][ranking]") {
    const json rows = rows_by_mpn(
        kelvin::build_mosfet_shard(fixture("xref_1945_mosfet_unverified_order.ndjson")));
    REQUIRE(rows.size() == 3);
    const json orig = mosfet_spec(rows.at("PSMN3R8-100BS"));
    // Premise: the original states both primary ratings.
    REQUIRE(orig.at("vds").is_number());
    REQUIRE(orig.at("rds_on").is_number());
    json pool = json::array();
    for (const char* m : {"IPB047N10N5", "IRFPW4468PBF"}) pool.push_back(mosfet_spec(rows.at(m)));
    // Premise: every source of IPB047N10N5's record is retracted.
    REQUIRE(pool[0].at("provenance_retracted") == true);
    REQUIRE(pool[1].at("provenance_retracted") == false);
    kelvin::crossref::Options opt;
    opt.original_verified = true;  // what the web passes for this original (origVerified)
    opt.max_results = 12;
    const json r = kelvin::crossref::cross_reference("mosfet", orig, pool, opt);
    INFO(r.dump(1));
    REQUIRE(r.at("candidates").size() == 2);

    const json& ret = cand(r, "IPB047N10N5");
    const json& ok = cand(r, "IRFPW4468PBF");
    // Premise: one grade, the verdicts the case is about, and the penalty that put the
    // unverified candidate ahead before the rule.
    REQUIRE(ret.at("grade") == "major_review");
    REQUIRE(ok.at("grade") == "major_review");
    REQUIRE(ret.at("status") == ok.at("status"));
    REQUIRE(ret.value("value_differs", false) == ok.value("value_differs", false));
    REQUIRE(verdict_of(ret, "vds") == "unverified");
    REQUIRE(verdict_of(ret, "rds_on") == "unverified");
    REQUIRE(verdict_of(ok, "vds") == "pass");
    REQUIRE(verdict_of(ok, "rds_on") == "pass");
    REQUIRE(ret.at("penalty").get<double>() < ok.at("penalty").get<double>());

    // The rule: the passing candidate ranks above the unverified one.
    CHECK(rank_of(r, "IRFPW4468PBF") < rank_of(r, "IPB047N10N5"));
}

// KEMET T540B226M010DH85107610 (22 uF 10 V tantalum polymer, ripple 1.26 A) against two of its
// live candidates. Panasonic 20TDC22MB2's ripple rating cannot be put on the original's basis
// (ripple_current UNVERIFIED although the original states one); by penalty alone (1.144) it
// ranked third of the live result and first of its minor_review group, above Vishay
// T55Z226M035C0070 (2.770), whose rated voltage and ripple current pass. Within the grade it
// now sorts after it.
TEST_CASE("ABT #1945 all families: a capacitor with an unverified ripple current sorts after a "
          "passing one in its grade",
          "[abt-1945][crossref][capacitor][ranking]") {
    const json rows = rows_by_mpn(
        kelvin::build_capacitor_shard(fixture("xref_1945_capacitor_unverified_order.ndjson")));
    REQUIRE(rows.size() == 3);
    const json orig = capacitor_spec(rows.at("T540B226M010DH85107610"));
    // Premise: the original states both primary ratings.
    REQUIRE(orig.at("voltage").is_number());
    REQUIRE(orig.at("ripple_current").is_number());
    json pool = json::array();
    for (const char* m : {"20TDC22MB2", "T55Z226M035C0070"})
        pool.push_back(capacitor_spec(rows.at(m)));
    kelvin::crossref::Options opt;
    opt.original_verified = true;  // what the web passes for this original (origVerified)
    opt.max_results = 12;
    const json r = kelvin::crossref::cross_reference("capacitor", orig, pool, opt);
    INFO(r.dump(1));
    REQUIRE(r.at("candidates").size() == 2);

    const json& pan = cand(r, "20TDC22MB2");
    const json& vis = cand(r, "T55Z226M035C0070");
    REQUIRE(pan.at("grade") == "minor_review");
    REQUIRE(vis.at("grade") == "minor_review");
    REQUIRE(pan.at("status") == vis.at("status"));
    REQUIRE(pan.value("value_differs", false) == vis.value("value_differs", false));
    REQUIRE(verdict_of(pan, "ripple_current") == "unverified");
    REQUIRE(verdict_of(pan, "voltage") == "pass");
    REQUIRE(verdict_of(vis, "ripple_current") == "pass");
    REQUIRE(verdict_of(vis, "voltage") == "pass");
    REQUIRE(pan.at("penalty").get<double>() < vis.at("penalty").get<double>());

    CHECK(rank_of(r, "T55Z226M035C0070") < rank_of(r, "20TDC22MB2"));
}

// Bourns PV175K4032R2 (175 V AC varistor) states no energy rating. Panasonic ERZE05A271's
// energy row is UNVERIFIED and Eaton MOV07V175Y's record states none either; both are
// minor_review with every primary rating the original states passing. A rating the original
// does not state is unverified for every candidate alike and must not reorder them: each keeps
// its penalty order (ERZE05A271 3.25 above MOV07V175Y 3.28), and Littelfuse V270RA8X2749
// (2.82, energy not stated) stays first.
TEST_CASE("ABT #1945 all families: a rating the original does not state reorders nothing",
          "[abt-1945][crossref][varistor][ranking]") {
    const json rows = rows_by_mpn(
        kelvin::build_varistor_shard(fixture("xref_1945_varistor_unstated_rating.ndjson")));
    REQUIRE(rows.size() == 4);
    const json orig = varistor_spec(rows.at("PV175K4032R2"));
    // Premise: the original states no energy rating, and states the other primary ratings.
    REQUIRE(orig.at("energy_absorption").is_null());
    for (const char* k : {"clamping_voltage", "peak_surge_current", "max_continuous_dc_voltage",
                          "max_continuous_ac_voltage"})
        REQUIRE(orig.at(k).is_number());
    json pool = json::array();
    for (const char* m : {"V270RA8X2749", "ERZE05A271", "MOV07V175Y"})
        pool.push_back(varistor_spec(rows.at(m)));
    kelvin::crossref::Options opt;
    opt.original_verified = false;  // what the web passes for this original (origVerified)
    opt.max_results = 12;
    const json r = kelvin::crossref::cross_reference("varistor", orig, pool, opt);
    INFO(r.dump(1));
    REQUIRE(r.at("candidates").size() == 3);

    const json& lf = cand(r, "V270RA8X2749");
    const json& erz = cand(r, "ERZE05A271");
    const json& mov = cand(r, "MOV07V175Y");
    for (const json* c : {&lf, &erz, &mov}) {
        REQUIRE(c->at("grade") == "minor_review");
        REQUIRE(c->at("status") == lf.at("status"));
        REQUIRE(c->value("value_differs", false) == lf.value("value_differs", false));
        for (const char* k : {"clamping_voltage", "peak_surge_current", "max_continuous_dc_voltage",
                              "max_continuous_ac_voltage"})
            REQUIRE(verdict_of(*c, k) == "pass");
    }
    REQUIRE(verdict_of(erz, "energy_absorption") == "unverified");
    // The guard is what keeps ERZE05A271 in place: the candidates after it carry no
    // unverified energy row.
    REQUIRE(verdict_of(mov, "energy_absorption") != "unverified");
    REQUIRE(verdict_of(lf, "energy_absorption") != "unverified");
    REQUIRE(lf.at("penalty").get<double>() < erz.at("penalty").get<double>());
    REQUIRE(erz.at("penalty").get<double>() < mov.at("penalty").get<double>());

    // Penalty order, untouched.
    CHECK(rank_of(r, "V270RA8X2749") == 0);
    CHECK(rank_of(r, "ERZE05A271") == 1);
    CHECK(rank_of(r, "MOV07V175Y") == 2);
}
