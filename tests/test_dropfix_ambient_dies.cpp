// Two extractor defects that dropped schema-valid TAS parts (reported by the TAS session, Alf
// approved the fixes 2026-12-09). Real catalogue records, copied verbatim from TAS a39e2f4
// (data/mosfets.ndjson lines 2443, 14189, 8012, 10036, 2198; data/bjts.ndjson lines 2977, 2978,
// 2944, 1237, 1228) into tests/fixtures/mosfet_ambient_id.ndjson and bjt_dual_dies.ndjson. Each
// is extracted into a shard by the real shard builder, read back through browse_rows (the row the
// web receives), turned into the ranker spec the way web/src/crossref.js builds it, and ranked.
//  1. A MOSFET whose datasheet rates its drain current only at an ambient temperature (SAS:
//     electrical.ambientRatings[].points[], never continuousDrainCurrent) was unreadable: 1,142
//     records, the Infineon and Central 2N7002 among them.
//  2. A BJT stored as dies[] (a dual) was unreadable: extract_bjt had no dies path.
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

// web/src/crossref.js XREF mosfet spec().
json mosfet_spec(const json& r) {
    json s = base(r);
    s["vds"] = num_at(r, "vds_rated");
    s["id"] = num_at(r, "id_continuous");
    s["rds_on"] = num_at(r, "rds_on");
    s["qg"] = num_at(r, "qg_total");
    s["qg_vgs"] = num_at(r, "qg_vgs");
    s["coss"] = num_at(r, "coss");
    s["coss_vds"] = num_at(r, "coss_vds");
    s["vgs_threshold_max"] = num_at(r, "vgs_threshold_max");
    s["vgs_threshold_typ"] = num_at(r, "vgs_threshold_typ");
    s["rds_on_vgs"] = num_at(r, "rds_on_vgs");
    s["vgs_max"] = num_at(r, "vgs_max");
    s["technology"] = r.value("technology", "");
    s["qualification"] = r.value("qualification", "");
    s["channel"] = str_or_null(r, "channel");
    s["die_configuration"] = str_or_null(r, "die_configuration");
    s["internal_connection"] = str_or_null(r, "internal_connection");
    for (const char* k : {"ciss_curve", "coss_curve", "crss_curve", "rds_on_id_curve",
                          "rds_on_tj_curve", "qg_curve", "id_ambient_curves"})
        s[k] = raw(r, k);
    s["tj_max"] = raw(r, "tj_max");
    s["power_dissipation"] = num_at(r, "power_dissipation");
    s["rth_jc"] = num_at(r, "rth_jc");
    s["qrr"] = raw(r, "qrr");
    s["trr"] = raw(r, "trr");
    s["id_ambient_ta"] = raw(r, "id_ambient_ta");
    s["id_ambient_a"] = raw(r, "id_ambient_a");
    return s;
}

// web/src/crossref.js XREF bjt spec().
json bjt_spec(const json& r) {
    json s = base(r);
    s["vceo"] = num_at(r, "vceo_rated");
    s["ic"] = num_at(r, "ic_continuous");
    s["hfe_min"] = num_at(r, "hfe_min");
    s["hfe_ic"] = num_at(r, "hfe_ic");
    s["transition_frequency"] = num_at(r, "transition_frequency");
    s["power_dissipation"] = num_at(r, "power_dissipation");
    s["polarity"] = str_or_null(r, "polarity");
    s["vce_sat"] = num_at(r, "vce_sat");
    s["vce_sat_ic"] = num_at(r, "vce_sat_ic");
    s["tj_max"] = raw(r, "tj_max");
    s["technology"] = r.value("technology", "");
    s["qualification"] = r.value("qualification", "");
    s["prebiased"] = r.contains("prebiased") && r["prebiased"].is_boolean() ? r["prebiased"]
                                                                            : json(nullptr);
    s["bias_r1"] = num_at(r, "bias_r1");
    s["bias_r2"] = num_at(r, "bias_r2");
    s["bias_r2_open"] = r.value("bias_r2_open", false);
    s["vcbo"] = num_at(r, "vcbo_rated");
    s["hfe_max"] = num_at(r, "hfe_max");
    s["die_configuration"] = str_or_null(r, "die_configuration");
    s["internal_connection"] = str_or_null(r, "internal_connection");
    return s;
}

// Rows keyed "manufacturer|mpn": the fixture holds two 2N7002s.
template <class Shard>
json rows_by_key(const Shard& sh) {
    json m = json::object();
    const json page = kelvin::browse::browse_rows(sh, json{{"limit", 100}, {"curves", true}});
    for (const auto& r : page.at("rows"))
        m[r.at("manufacturer").template get<std::string>() + "|" +
          r.at("mpn").template get<std::string>()] = r;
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
json rank(const char* cat, const json& o, const json& s) {
    const json r = kelvin::crossref::cross_reference(cat, o, json::array({s}));
    REQUIRE(r.at("candidates").size() == 1);
    return r["candidates"][0];
}
std::vector<double> vec(const json& r, const char* k) {
    REQUIRE(r.contains(k));
    REQUIRE(r[k].is_array());
    return r[k].get<std::vector<double>>();
}
}  // namespace

// Defect 1, extraction. Every record of the fixture is schema-valid; four state no
// case-referred Id. Rule (Alf 2026-12-09): the ambient figures are read into id_ambient_ta /
// id_ambient_a, never into id_continuous; per ambient temperature the smallest |Id| over the
// non-transient conditions at full gate drive; a transient (t <= 10 s) rating is not read.
TEST_CASE("MOSFET: a record rating its Id only at an ambient temperature is read, never as a "
          "case-referred Id",
          "[mosfet-ambient-id][extract][mosfet]") {
    const json rows = rows_by_key(kelvin::build_mosfet_shard(fixture("mosfet_ambient_id.ndjson")));
    REQUIRE(rows.size() == 5);

    // Infineon 2N7002: one condition, 0.3 A at 25 degC and 0.24 A at 70 degC ambient.
    const json& inf = rows.at("Infineon|2N7002");
    CHECK(inf.at("id_continuous").is_null());
    CHECK(vec(inf, "id_ambient_ta") == std::vector<double>{25.0, 70.0});
    CHECK(vec(inf, "id_ambient_a") == std::vector<double>{0.3, 0.24});
    CHECK(inf.at("vds_rated") == 60.0);

    // Central 2N7002: 0.115 A at 25 degC ambient only.
    const json& cen = rows.at("Central Semiconductor|2N7002");
    CHECK(cen.at("id_continuous").is_null());
    CHECK(vec(cen, "id_ambient_ta") == std::vector<double>{25.0});
    CHECK(vec(cen, "id_ambient_a") == std::vector<double>{0.115});

    // Nexperia 2N7002AKQB-Q states a case-referred (T_sp) Id: read as before, no ambient figure.
    const json& nex = rows.at("Nexperia|2N7002AKQB-Q");
    CHECK(nex.at("id_continuous") == 0.34);
    CHECK(nex.at("id_ambient_ta").is_null());
    CHECK(nex.at("id_ambient_a").is_null());

    // Diodes DMN3404L: two mountings (minimum pad 4.2 A, 1 in^2 copper 5.8 A at 25 degC, both at
    // Vgs 10 V) and two lower gate drives (4.5 V, 3 V) on the copper board. Full drive is 10 V;
    // the smaller mounting figure is the guaranteed one: 4.6 / 4.2 / 3.0 A at -40 / 25 / 85 degC.
    const json& dmn = rows.at("Diodes Inc.|DMN3404L");
    CHECK(dmn.at("id_continuous").is_null());
    CHECK(vec(dmn, "id_ambient_ta") == std::vector<double>{-40.0, 25.0, 85.0});
    CHECK(vec(dmn, "id_ambient_a") == std::vector<double>{4.6, 4.2, 3.0});

    // Infineon IRF5801 rates Id only for t < 10 s: read, with no continuous Id of either kind.
    const json& irf = rows.at("Infineon|IRF5801");
    CHECK(irf.at("id_continuous").is_null());
    CHECK(irf.at("id_ambient_ta").is_null());
    CHECK(irf.at("id_ambient_a").is_null());
}

// Defect 1, cross-reference. A case-referred Id and an ambient-referred one are different
// ratings and are never compared as one; two ambient ratings are compared at the highest ambient
// temperature both state; with none in common the Id is UNVERIFIED, the note naming both.
TEST_CASE("MOSFET cross-reference: a case-referred Id is never compared against an "
          "ambient-referred one",
          "[mosfet-ambient-id][crossref][mosfet]") {
    const json rows = rows_by_key(kelvin::build_mosfet_shard(fixture("mosfet_ambient_id.ndjson")));
    REQUIRE(rows.size() == 5);
    const json inf = mosfet_spec(rows.at("Infineon|2N7002"));
    const json cen = mosfet_spec(rows.at("Central Semiconductor|2N7002"));
    const json nex = mosfet_spec(rows.at("Nexperia|2N7002AKQB-Q"));
    const json dmn = mosfet_spec(rows.at("Diodes Inc.|DMN3404L"));

    SECTION("case-referred original, ambient-only substitute: UNVERIFIED, both figures named") {
        const json c = rank("mosfet", nex, inf);
        CHECK(verdict_of(c, "id") == "unverified");
        CHECK(has_note(c, "the original states a continuous drain current (Id) of 0.34 A"));
        CHECK(has_note(c, "it states only ambient-referred ratings, 0.3 A at 25 degC, 0.24 A at "
                          "70 degC ambient"));
        CHECK(c.value("grade", "") != "drop_in");
    }
    SECTION("ambient-only original, case-referred substitute: UNVERIFIED, both figures named") {
        const json c = rank("mosfet", inf, nex);
        CHECK(verdict_of(c, "id") == "unverified");
        CHECK(has_note(c, "the substitute states a continuous drain current (Id) of 0.34 A"));
        CHECK(has_note(c, "it states only ambient-referred ratings, 0.3 A at 25 degC, 0.24 A at "
                          "70 degC ambient"));
        CHECK(c.value("grade", "") != "drop_in");
    }
    SECTION("both ambient-only, a common temperature: compared there") {
        // Central's 0.115 A against Infineon's 0.3 A, both at 25 degC: 0.38x, below the gate.
        const json c = rank("mosfet", inf, cen);
        CHECK(verdict_of(c, "id") == "fail");
        CHECK(has_note(c, "compared on the ambient-referred ratings both records state, at "
                          "T_A = 25 degC"));
        // The other way the 0.3 A part carries the 0.115 A one.
        const json r = rank("mosfet", cen, inf);
        CHECK(verdict_of(r, "id") == "pass");
        // DMN3404L (-40 / 25 / 85 degC) original, Infineon (25 / 70 degC) substitute: 25 degC is
        // the only common temperature; 0.3 A against 4.2 A fails. (This direction: the other way
        // the 30 V DMN3404L is rejected on Vds against the 60 V 2N7002 before Id is graded.)
        const json d = rank("mosfet", dmn, inf);
        CHECK(verdict_of(d, "id") == "fail");
        CHECK(has_note(d, "at T_A = 25 degC (the highest ambient temperature both state"));
    }
    SECTION("both ambient-only, no common temperature: UNVERIFIED, both named") {
        // In-test probe: Central's rating moved to 100 degC, which Infineon does not state.
        json cen100 = cen;
        cen100["id_ambient_ta"] = json::array({100.0});
        const json c = rank("mosfet", inf, cen100);
        CHECK(verdict_of(c, "id") == "unverified");
        CHECK(has_note(c, "the original states only ambient-referred ratings, 0.3 A at 25 degC, "
                          "0.24 A at 70 degC ambient; the substitute states only "
                          "ambient-referred ratings, 0.115 A at 100 degC ambient"));
        CHECK(c.value("grade", "") != "drop_in");
    }
}

// Defect 2. 375 BJT records are duals / complementary pairs stored as dies[]; extract_bjt read
// none of them. Rule (Alf 2026-12-09): as extract_mosfet reads MOSFET dies — identical dies
// (subType and electrical block) give the part their per-transistor values. A complementary
// NPN + PNP pair keeps the values of both (owner 2027-01-01, ABT #2453). The configuration and internal connection
// are carried and graded as identities, as for the MOSFET.
TEST_CASE("BJT: a dual stored as identical dies is read, per transistor; a complementary pair "
          "with both",
          "[bjt-dies][extract][crossref][bjt]") {
    const json rows = rows_by_key(kelvin::build_bjt_shard(fixture("bjt_dual_dies.ndjson")));
    REQUIRE(rows.size() == 5);
    const json& pair = rows.at("onsemi|NSVEMC2DXV5T1G");  // complementary: one PNP, one NPN die
    CHECK(pair.at("polarity") == "npn");
    CHECK(pair.at("vceo_rated") == 50.0);
    CHECK(pair.at("ic_continuous") == 0.1);
    CHECK(pair.at("other_die").at("polarity") == "pnp");
    CHECK(pair.at("other_die").at("vceo_rated") == 50.0);
    CHECK(pair.at("other_die").at("ic_continuous") == 0.1);

    const json& h1 = rows.at("Nexperia|NHUMH1");
    CHECK(h1.at("vceo_rated") == 80.0);
    CHECK(h1.at("ic_continuous") == 0.1);
    CHECK(h1.at("polarity") == "npn");
    CHECK(h1.at("power_dissipation") == 0.235);  // the per-transistor figure, not the package's
    CHECK(h1.at("prebiased") == true);
    CHECK(h1.at("die_configuration") == "dual");
    CHECK(h1.at("internal_connection") == "independent");
    const json& emg = rows.at("onsemi|EMG2DXV5T1G");
    CHECK(emg.at("vceo_rated") == 50.0);
    CHECK(emg.at("internal_connection") == "commonEmitter");
    // A single-die record states no configuration.
    CHECK(rows.at("Nexperia|NHDTC124ET").value("die_configuration", "") == "");

    // Two identical duals: the topology rows pass.
    const json same = rank("bjt", bjt_spec(h1), bjt_spec(rows.at("Nexperia|NHUMH1-Q")));
    CHECK(verdict_of(same, "die_configuration") == "pass");
    CHECK(verdict_of(same, "internal_connection") == "pass");
    // A single transistor for the dual: its topology is unverified and the grade is no drop-in.
    const json single = rank("bjt", bjt_spec(h1), bjt_spec(rows.at("Nexperia|NHDTC124ET")));
    CHECK(verdict_of(single, "die_configuration") == "unverified");
    CHECK(single.value("grade", "") != "drop_in");
}
