// Qarlos r49, wave 5 (fix agent w5b): ABT #3888 (a primary-rating FAIL grows with its
// shortfall), ABT #3762 (MOSFET Coss basis when the original states no Vds), ABT #3763 (a bare
// die against a packaged part), ABT #3889 (BJT hFE on a different test-current basis caps the
// grade). Real catalogue records, copied verbatim from TAS main bb10d5a into
// tests/fixtures/qarlos_<ticket>_*.ndjson. Each is extracted into a shard, serialised and read
// back, browsed (the row the web receives), turned into the ranker spec the way
// web/src/crossref.js builds it, and ranked.
#include <cmath>
#include <stdexcept>
#include <string>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "CrossRefDimensions.hpp"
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
    s["prebiased"] = r.contains("prebiased") && r["prebiased"].is_boolean() ? r["prebiased"]
                                                                           : json(nullptr);
    s["bias_r1"] = num_at(r, "bias_r1");
    s["bias_r2"] = num_at(r, "bias_r2");
    s["bias_r2_open"] = r.value("bias_r2_open", false) == true;
    return s;
}

// web/src/crossref.js XREF analog spec().
json analog_spec(const json& r) {
    json s = base(r);
    s["subtype"] = str_or_null(r, "device_type");
    s["channels"] = num_at(r, "channels");
    s["supply_min_V"] = num_at(r, "vsupply_min");
    s["supply_max_V"] = num_at(r, "vsupply_max");
    s["gbw"] = num_at(r, "gain_bandwidth");
    s["slew_rate"] = num_at(r, "slew_rate");
    s["input_offset_voltage"] = raw(r, "input_offset_voltage");
    s["input_bias_current"] = raw(r, "input_bias_current");
    s["cmrr_db"] = num_at(r, "cmrr");
    s["resolution"] = num_at(r, "resolution");
    s["sample_rate"] = num_at(r, "sample_rate");
    s["offset_drift"] = num_at(r, "offset_drift");
    s["quiescent_current"] = num_at(r, "quiescent_current");
    s["propagation_delay"] = num_at(r, "propagation_delay");
    s["on_resistance"] = num_at(r, "on_resistance");
    for (const char* k : {"rail_to_rail_input", "rail_to_rail_output", "output_stage",
                          "architecture", "configuration"})
        s[k] = str_or_null(r, k);
    s["forward_channels"] = raw(r, "forward_channels");
    s["reverse_channels"] = raw(r, "reverse_channels");
    s["gain_min"] = num_at(r, "minimum_gain");
    s["gain_max"] = num_at(r, "maximum_gain");
    s["isolation_voltage_V"] = num_at(r, "isolation_voltage_rms");
    s["isolation_duration_s"] = num_at(r, "isolation_duration_s");
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["fixed_gain"] = num_at(r, "fixed_gain");
    s["snr_db"] = num_at(r, "snr");
    s["snr_frequency"] = raw(r, "snr_frequency");
    s["qualification"] = r.value("qualification", "");
    s["data_rate"] = num_at(r, "data_rate");
    s["bandwidth"] = num_at(r, "bandwidth");
    s["charge_injection"] = raw(r, "charge_injection");
    s["default_output_state"] = str_or_null(r, "default_output_state");
    s["shutdown_pins"] = raw(r, "shutdown_pins");
    s["sfdr_db"] = num_at(r, "sfdr");
    s["pinout_pins"] = raw(r, "pinout_pins");
    s["output_enable"] = str_or_null(r, "output_enable");
    s["isolated_power_current"] = num_at(r, "isolated_power_current");
    s["isolated_power_vout_min"] = num_at(r, "isolated_power_vout_min");
    s["isolated_power_vout_max"] = num_at(r, "isolated_power_vout_max");
    s["cmti"] = num_at(r, "cmti");
    s["output_current"] = num_at(r, "output_current");
    return s;
}

// `curves`: browse with the measured curves (needs the family's curve shard for MOSFETs, which
// these fixtures do not build; none of the MOSFET records here, nor IPDQ60T017S7, the original
// whose curve the Coss rule would read, states a Coss curve).
template <class Shard>
json rows_by_mpn(const Shard& sh, bool curves = true) {
    json m = json::object();
    const json page = kelvin::browse::browse_rows(sh, json{{"limit", 100}, {"curves", curves}});
    for (const auto& r : page.at("rows")) m[r.at("mpn").template get<std::string>()] = r;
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
json rank_all(const char* category, const json& orig, const json& subs) {
    kelvin::crossref::Options opt;
    opt.original_verified = true;
    opt.max_results = 12;
    return kelvin::crossref::cross_reference(category, orig, subs, opt);
}
json rank_in(const char* category, const json& orig, const json& sub) {
    const json r = rank_all(category, orig, json::array({sub}));
    REQUIRE(r.at("candidates").size() == 1);
    return r.at("candidates").at(0);
}
const json& cand_of(const json& r, const std::string& mpn) {
    for (const auto& c : r.at("candidates"))
        if (c.value("mpn", "") == mpn) return c;
    throw std::runtime_error("candidate missing: " + mpn);
}
size_t rank_of(const json& r, const std::string& mpn) {
    const json& cs = r.at("candidates");
    for (size_t i = 0; i < cs.size(); ++i)
        if (cs[i].value("mpn", "") == mpn) return i;
    throw std::runtime_error("candidate missing: " + mpn);
}
const kelvin::crossref::ParamSpec& spec_of(const std::string& cat, const std::string& key) {
    for (const auto& p : kelvin::crossref::params_for(cat))
        if (p.key == key) return p;
    throw std::runtime_error("no spec " + cat + "/" + key);
}
}  // namespace

// ABT #3888 (Qarlos r49 #33; decision 2026-12-22): a FAIL on a primary rating grows with
// log(shortfall) beyond the table's fail limit. AO3160E (Rds(on) 500 ohm, a 40 mA SOT23) against
// IPDQ60T017S7 (17 mOhm, 113 A) is a shortfall of ~29,000x; IPT60R028G7 (28 mOhm) one of 1.65x,
// about 10 % past the 1.5x fail limit. Both FAIL Rds(on), as before.
TEST_CASE("ABT #3888: a primary-rating FAIL is penalised by the size of its shortfall",
          "[qarlos-3888][crossref][mosfet]") {
    using kelvin::crossref::primary_fail_scale;
    const auto& rds = spec_of("mosfet", "rds_on");
    SECTION("the multiplier: 1 at the fail limit, about 1.1 for ~10 % past it, ~11 for 29,000x") {
        CHECK(primary_fail_scale(rds, 0.017, 0.017 * 1.5) == Catch::Approx(1.0));
        const double near = primary_fail_scale(rds, 0.017, 0.028);
        CHECK(near > 1.0);
        CHECK(near < 1.15);
        CHECK(primary_fail_scale(rds, 0.017, 500.0) > 10.0);
        // A higher-is-better rating, the mirror image: 0.9x tol, 1000x short.
        const auto& pd = spec_of("resistor", "power_rating");
        CHECK(primary_fail_scale(pd, 1.0, 0.9) == Catch::Approx(1.0));
        CHECK(primary_fail_scale(pd, 1.0, 0.001) > 7.0);
        // Nothing to scale on: flat.
        CHECK(primary_fail_scale(rds, std::nullopt, 0.028) == 1.0);
    }
    const json rows = rows_by_mpn(kelvin::deserialize_mosfet_shard(kelvin::serialize_shard(
        kelvin::build_mosfet_shard(fixture("qarlos_3888_mosfet_fail_scale.ndjson")))),
                                  false);
    REQUIRE(rows.size() == 4);
    const json orig = mosfet_spec(rows.at("IPDQ60T017S7"));
    const json r = rank_all("mosfet", orig,
                            json::array({mosfet_spec(rows.at("AO3160E")),
                                         mosfet_spec(rows.at("IPT60R028G7")),
                                         mosfet_spec(rows.at("SiHG018N60E"))}));
    INFO(r.dump(1));
    const json& tiny = cand_of(r, "AO3160E");
    const json& near = cand_of(r, "IPT60R028G7");
    // Verdicts and grades are what they were: a FAIL each, nothing better than major_review.
    CHECK(verdict_of(tiny, "rds_on") == "fail");
    CHECK(verdict_of(near, "rds_on") == "fail");
    CHECK(tiny.at("grade") != "drop_in");
    CHECK(tiny.at("grade") != "minor_review");
    // The 29,000x shortfall now costs ~10 flat FAILs more than the 10 % one (its Rds(on) term
    // alone ~32.6 against ~3.3), and ranks last. With the flat penalty AO3160E (~6.7 in all)
    // ranked FIRST, ahead of IPT60R028G7 (~19.2) and SiHG018N60E (~10.9).
    const double gap =
        tiny.at("penalty").get<double>() - near.at("penalty").get<double>();
    CHECK(gap > 10.0);
    CHECK(rank_of(r, "AO3160E") == r.at("candidates").size() - 1);
    CHECK(rank_of(r, "AO3160E") > rank_of(r, "IPT60R028G7"));
}

// ABT #3762 (Qarlos r49 #36): IPDQ60T017S7 states Coss 116 pF at no Vds. SiHG018N60E states
// 336 pF at no Vds: compared as stated (the FAIL stands), now with the Qg rule's note. IPW60R019C7
// states 167 pF at 400 V: one-sided basis -> UNVERIFIED with a coss_basis row and a note.
TEST_CASE("ABT #3762: MOSFET Coss when the original states no Vds",
          "[qarlos-3762][crossref][mosfet]") {
    const json rows = rows_by_mpn(kelvin::deserialize_mosfet_shard(kelvin::serialize_shard(
        kelvin::build_mosfet_shard(fixture("qarlos_3762_mosfet_coss_basis.ndjson")))),
                                  false);
    REQUIRE(rows.size() == 3);
    REQUIRE(rows.at("IPDQ60T017S7").at("coss_vds").is_null());
    REQUIRE(rows.at("SiHG018N60E").at("coss_vds").is_null());
    REQUIRE(rows.at("IPW60R019C7").value("coss_vds", 0.0) == 400.0);
    const json orig = mosfet_spec(rows.at("IPDQ60T017S7"));
    {  // Neither states a Vds: compared as stated, with a note saying so.
        const json c = rank_in("mosfet", orig, mosfet_spec(rows.at("SiHG018N60E")));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "coss") == "fail");
        CHECK(verdict_of(c, "coss_basis").empty());
        CHECK(has_note(c, "neither record states the Vds"));
    }
    {  // Only the substitute states one: UNVERIFIED, a coss_basis row, a note with both values.
        const json c = rank_in("mosfet", orig, mosfet_spec(rows.at("IPW60R019C7")));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "coss") == "unverified");
        CHECK(verdict_of(c, "coss_basis") == "unverified");
        CHECK(has_note(c, "at no drain-source voltage"));
    }
}

// ABT #3763 (Qarlos r49 #60): TI LM311-MIL is sold as a bare die (part.package "WAFERSALE").
// Against LM311 (case "SOIC", package "PDIP"), either way round: a mount FAIL and a rejection, as a
// stated SMD <-> through-hole change. Against MAX40002, whose record states no package, case or
// mount: a WARN on the mount row, capped at major_review (was minor_review).
TEST_CASE("ABT #3763: a bare die is not a substitute for a packaged part",
          "[qarlos-3763][crossref][analog]") {
    CHECK(kelvin::crossref::is_bare_die_package("WAFERSALE"));
    CHECK(kelvin::crossref::is_bare_die_package("DIESALE (KGD)"));
    CHECK_FALSE(kelvin::crossref::is_bare_die_package("SOIC"));
    CHECK_FALSE(kelvin::crossref::is_bare_die_package(""));
    const json rows = rows_by_mpn(kelvin::deserialize_analog_shard(kelvin::serialize_shard(
        kelvin::build_analog_shard(fixture("qarlos_3763_analog_bare_die.ndjson")))));
    REQUIRE(rows.size() == 3);
    REQUIRE(rows.at("LM311-MIL").value("caseCode", "") == "WAFERSALE");
    {  // A die for a packaged original: rejected on the mount.
        const json c =
            rank_in("analog", analog_spec(rows.at("LM311")), analog_spec(rows.at("LM311-MIL")));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "mounting") == "fail");
        CHECK(c.at("status") == "no_substitute");
        CHECK(has_note(c, "bare die"));
    }
    {  // A packaged part for a die original: the same.
        const json c =
            rank_in("analog", analog_spec(rows.at("LM311-MIL")), analog_spec(rows.at("LM311")));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "mounting") == "fail");
        CHECK(c.at("status") == "no_substitute");
    }
    {  // The r49 pair: the original states no package: WARN, never minor_review or better.
        const json c = rank_in("analog", analog_spec(rows.at("MAX40002")),
                               analog_spec(rows.at("LM311-MIL")));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "mounting") == "warn");
        CHECK(c.at("status") != "no_substitute");
        CHECK(c.at("grade") != "drop_in");
        CHECK(c.at("grade") != "minor_review");
        CHECK(has_note(c, "unpackaged die"));
    }
}

// ABT #3889 (Qarlos r49 #48; decision 2026-12-22): BUL742C states hFE >= 25 at 0.8 A, MJE18004G
// hFE >= 14 at 0.3 A: a different test-current basis -> UNVERIFIED, a note naming both, capped at
// minor_review (it was drop_in at rank 1). FJP5555TU (hFE >= 20 at 0.8 A) is on the same basis
// and keeps its table verdict.
TEST_CASE("ABT #3889: BJT hFE on a different test-current basis caps the grade",
          "[qarlos-3889][crossref][bjt]") {
    const json rows = rows_by_mpn(kelvin::deserialize_bjt_shard(kelvin::serialize_shard(
        kelvin::build_bjt_shard(fixture("qarlos_3889_bjt_hfe_basis.ndjson")))));
    REQUIRE(rows.size() == 3);
    const json orig = bjt_spec(rows.at("BUL742C"));
    {
        const json c = rank_in("bjt", orig, bjt_spec(rows.at("MJE18004G")));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "hfe_min") == "unverified");
        CHECK(verdict_of(c, "hfe_basis") == "unverified");
        CHECK(has_note(c, "0.8 A"));
        CHECK(has_note(c, "0.3 A"));
        CHECK(c.at("grade") != "drop_in");
    }
    {  // Same basis: the hFE row is a real comparison and no basis row is added.
        const json c = rank_in("bjt", orig, bjt_spec(rows.at("FJP5555TU")));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "hfe_basis").empty());
        CHECK(verdict_of(c, "hfe_min") != "unverified");
    }
}
