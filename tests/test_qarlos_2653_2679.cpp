// Qarlos tickets of 2026-11-30 (ABT #2653, #2656, #2665, #2672, #2679). Every case runs on real
// catalogue records, copied verbatim from the live data into tests/fixtures/qarlos_26xx_*.ndjson,
// indexed by the real shard builder, read back through browse_rows (the row the web receives),
// turned into the ranker spec the way web/src/crossref.js builds it, and ranked.
#include <string>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "CrossRefClasses.hpp"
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

template <class Shard>
json rows_by_mpn(const Shard& sh) {
    json m = json::object();
    // Held in a local: a range-for over browse_rows(...)["rows"] would dangle (the temporary
    // dies before the loop body runs).
    const json page = kelvin::browse::browse_rows(sh, json{{"limit", 100}});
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
std::string notes_of(const json& c) { return c.contains("notes") ? c["notes"].dump(1) : ""; }
}  // namespace

// ── ABT #2653: metalFilm and thinFilm are one construction ───────────────────
namespace {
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
}  // namespace

// SEI Stackpole RNMF12DTE8K87 (metalFilm, leaded, 0.5 W at 70 degC) against YAGEO
// MF0207FTE52-8K87 / MF0204FTE52-8K87 (thinFilm — YAGEO's leaded metal-film series). The
// technology row warned "a different construction class, with different TCR, noise, long-term
// stability and pulse behaviour"; a metal film IS a thin film. The real caveats (tolerance 1 %
// vs 0.5 %, TCR / max voltage unstated) keep the grade below drop_in on their own rows.
TEST_CASE("ABT #2653: metalFilm vs thinFilm is the same film construction, not a class change",
          "[qarlos-2653][crossref][resistor]") {
    const json rows =
        rows_by_mpn(kelvin::build_resistor_shard(fixture("qarlos_2653_resistor_film.ndjson")));
    REQUIRE(rows.size() == 3);
    // Premise: the rows carry the labels the records state.
    REQUIRE(rows.at("RNMF12DTE8K87").value("technology", "") == "metalFilm");
    REQUIRE(rows.at("MF0207FTE52-8K87").value("technology", "") == "thinFilm");
    REQUIRE(rows.at("MF0204FTE52-8K87").value("technology", "") == "thinFilm");

    const json r = kelvin::crossref::cross_reference(
        "resistor", resistor_spec(rows.at("RNMF12DTE8K87")),
        json::array({resistor_spec(rows.at("MF0207FTE52-8K87")),
                     resistor_spec(rows.at("MF0204FTE52-8K87"))}));
    for (const char* m : {"MF0207FTE52-8K87", "MF0204FTE52-8K87"}) {
        const json* c = cand(r, m);
        REQUIRE(c != nullptr);
        INFO(m << " " << notes_of(*c));
        CHECK(verdict_of(*c, "technology") == "pass");
        CHECK_FALSE(has_note(*c, "a different construction class"));
        CHECK(has_note(*c, "the same metal thin-film construction under two vendor labels"));
    }
    // The real caveats on MF0207 stand: tolerance warns, TCR unverified, not a drop_in.
    const json* mf0207 = cand(r, "MF0207FTE52-8K87");
    INFO(notes_of(*mf0207));
    CHECK(verdict_of(*mf0207, "tolerance_pct") == "warn");
    CHECK(verdict_of(*mf0207, "tcr") == "unverified");
    CHECK(mf0207->value("grade", "") != "drop_in");

    // The mirror (thinFilm original, metalFilm substitute) is the same construction too.
    const json back = kelvin::crossref::cross_reference(
        "resistor", resistor_spec(rows.at("MF0207FTE52-8K87")),
        json::array({resistor_spec(rows.at("RNMF12DTE8K87"))}));
    REQUIRE(back["candidates"].size() == 1);
    CHECK(verdict_of(back["candidates"][0], "technology") == "pass");
}

// ── ABT #2656: an unverified crystal load capacitance is never drop_in ───────
namespace {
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
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    return s;
}
}  // namespace

// ECS-196-S-23A-EN-TR (ECS, 19.6608 MHz quartz crystal) states no load capacitance; the Abracon
// ABM2- / ABM3-19.6608MHZ crystals state 18 pF. CL is a hard-gate spec of the family (crossref.js
// hardKeys; the original is reported unverified for it), yet every candidate came back
// drop_in / upgrade with only an advisory note. The unverified-hard-gate rule (zener Vz,
// one-sided hard ratings): capped at minor_review, direction not 'upgrade'.
TEST_CASE("ABT #2656: a crystal whose load capacitance is stated on one side only is not drop_in",
          "[qarlos-2656][crossref][timing]") {
    const json rows = rows_by_mpn(kelvin::build_timing_shard(fixture("qarlos_2656_crystal_cl.ndjson")));
    REQUIRE(rows.size() == 3);
    // Premise: the original's row states no CL; the substitutes state 18 pF.
    REQUIRE(rows.at("ECS-196-S-23A-EN-TR")["load_capacitance"].is_null());
    REQUIRE(rows.at("ABM2-19.6608MHZ-D4Y-T").value("load_capacitance", 0.0) == 1.8e-11);
    REQUIRE(rows.at("ABM3-19.6608MHZ-D2Y-T").value("load_capacitance", 0.0) == 1.8e-11);
    REQUIRE(kelvin::crossref::is_passive_resonator(
        rows.at("ECS-196-S-23A-EN-TR").value("technology", ""),
        rows.at("ECS-196-S-23A-EN-TR").value("device_type", "")));

    // crossref.js passes original_verified = false: a hard-gate spec (CL) is missing.
    kelvin::crossref::Options opt;
    opt.original_verified = false;
    const json r = kelvin::crossref::cross_reference(
        "timeBase", timing_spec(rows.at("ECS-196-S-23A-EN-TR")),
        json::array({timing_spec(rows.at("ABM2-19.6608MHZ-D4Y-T")),
                     timing_spec(rows.at("ABM3-19.6608MHZ-D2Y-T"))}),
        opt);
    for (const char* m : {"ABM2-19.6608MHZ-D4Y-T", "ABM3-19.6608MHZ-D2Y-T"}) {
        const json* c = cand(r, m);
        REQUIRE(c != nullptr);
        INFO(m << " " << c->dump(1));
        CHECK(c->value("status", "") != "no_substitute");
        CHECK(verdict_of(*c, "load_capacitance_pF") == "unverified");
        CHECK(c->value("grade", "") != "drop_in");
        CHECK(c->value("direction", "") != "upgrade");
        CHECK(c->value("direction", "") != "equivalent");
        CHECK(has_note(*c, "the substitute is specified at a 18 pF load capacitance; the "
                           "original's record states none — this hard-gate spec is UNVERIFIED"));
    }

    // The mirror (an 18 pF original, a substitute stating none) is capped the same way.
    const json back = kelvin::crossref::cross_reference(
        "timeBase", timing_spec(rows.at("ABM2-19.6608MHZ-D4Y-T")),
        json::array({timing_spec(rows.at("ECS-196-S-23A-EN-TR"))}));
    REQUIRE(back["candidates"].size() == 1);
    const json& b = back["candidates"][0];
    INFO(b.dump(1));
    CHECK(b.value("status", "") != "no_substitute");
    CHECK(b.value("grade", "") != "drop_in");
    CHECK(has_note(b, "the original is specified at a 18 pF load capacitance; the substitute's "
                      "record states none"));

    // Both stating 18 pF: CL is no cap (ABM3 for ABM2).
    const json same = kelvin::crossref::cross_reference(
        "timeBase", timing_spec(rows.at("ABM2-19.6608MHZ-D4Y-T")),
        json::array({timing_spec(rows.at("ABM3-19.6608MHZ-D2Y-T"))}));
    REQUIRE(same["candidates"].size() == 1);
    CHECK_FALSE(has_note(same["candidates"][0], "load capacitance"));
}

// ── ABT #2665: a non-mount assemblyType ("Shielded") is not read as the mount ──
// Vanguard XT34054-NT states mechanical.assemblyType "Shielded" — a shielding fact filed in the
// mount field (732 magnetic records do). The extractor stored it as the mount, and the ranker
// then reported a mount "not classifiable as SMD or through-hole". Only a board attach (the PEAS
// connectionType enum, case-insensitive, or a spelling normalize_mount classifies) is a mount;
// anything else leaves the mount unstated and is not reinterpreted. Vanguard XT710680 ("SMT")
// and HFBM075100S ("Chassis") keep theirs; Bourns SDR0503-332J states none.
TEST_CASE("ABT #2665: assemblyType 'Shielded' is not extracted as a mount",
          "[qarlos-2665][extract][magnetic]") {
    using kelvin::crossref::names_mount;
    CHECK_FALSE(names_mount("Shielded"));
    CHECK_FALSE(names_mount("Unshielded"));
    CHECK_FALSE(names_mount(""));
    for (const char* m : {"smt", "SMT", "tht", "THT", "SMD", "chassis", "Chassis", "pin", "screw",
                          "flyingLead", "pcbPad"})
        CHECK(names_mount(m));

    const json rows =
        rows_by_mpn(kelvin::build_magnetic_shard(fixture("qarlos_2665_magnetic_mount.ndjson")));
    REQUIRE(rows.size() == 4);
    CHECK(rows.at("XT34054-NT").value("mount", "") == "");
    CHECK(rows.at("SDR0503-332J").value("mount", "") == "");
    CHECK(rows.at("XT710680").value("mount", "") == "SMT");
    CHECK(rows.at("HFBM075100S").value("mount", "") == "Chassis");
}

// ── ABT #2679: a MOSFET's maximum junction temperature is graded ─────────────
namespace {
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
    s["technology"] = r.value("technology", "");
    s["qualification"] = r.value("qualification", "");
    s["channel"] = str_or_null(r, "channel");
    s["die_configuration"] = str_or_null(r, "die_configuration");
    s["internal_connection"] = str_or_null(r, "internal_connection");
    for (const char* k : {"ciss_curve", "coss_curve", "crss_curve", "rds_on_id_curve",
                          "rds_on_tj_curve", "qg_curve", "id_ambient_curves"})
        s[k] = raw(r, k);
    s["tj_max"] = raw(r, "tj_max");
    return s;
}
}  // namespace

// Infineon IQE022N06LM5CG (Tj max 175 degC) against onsemi NTMFS5C628NL (150 degC) and Vishay
// SiR580LDP (none stated). The MOSFET table never compared Tj max, so NTMFS5C628NL came back
// minor_review with no word about a 25 degC lower absolute-maximum rating. The diode / IGBT /
// BJT rule: lower = FAIL with both temperatures named, absent = UNVERIFIED and noted.
TEST_CASE("ABT #2679: a lower MOSFET Tj max fails and is named; an unstated one is unverified",
          "[qarlos-2679][crossref][mosfet]") {
    const json rows = rows_by_mpn(kelvin::build_mosfet_shard(fixture("qarlos_2679_mosfet_tj.ndjson")));
    REQUIRE(rows.size() == 3);
    // Premise: the rows carry the records' Tj max.
    REQUIRE(rows.at("IQE022N06LM5CG").value("tj_max", 0.0) == 175.0);
    REQUIRE(rows.at("NTMFS5C628NL").value("tj_max", 0.0) == 150.0);
    REQUIRE(rows.at("SiR580LDP")["tj_max"].is_null());

    const json r = kelvin::crossref::cross_reference(
        "mosfet", mosfet_spec(rows.at("IQE022N06LM5CG")),
        json::array({mosfet_spec(rows.at("NTMFS5C628NL")), mosfet_spec(rows.at("SiR580LDP"))}));
    const json* nt = cand(r, "NTMFS5C628NL");
    REQUIRE(nt != nullptr);
    {
        INFO(nt->dump(1));
        CHECK(verdict_of(*nt, "tj_max") == "fail");
        CHECK(has_note(*nt, "lower maximum junction temperature: the substitute is rated to +150 "
                            "degC against the original's +175 degC"));
        CHECK(nt->value("grade", "") != "drop_in");
        CHECK(nt->value("grade", "") != "minor_review");
        CHECK(nt->value("direction", "") != "upgrade");
    }
    const json* sir = cand(r, "SiR580LDP");
    REQUIRE(sir != nullptr);
    {
        INFO(sir->dump(1));
        CHECK(verdict_of(*sir, "tj_max") == "unverified");
        CHECK(has_note(*sir, "the original's maximum junction temperature is +175 degC; the "
                             "substitute's record states none"));
    }
    // The mirror: a 175 degC substitute for the 150 degC original passes the row.
    const json back = kelvin::crossref::cross_reference(
        "mosfet", mosfet_spec(rows.at("NTMFS5C628NL")),
        json::array({mosfet_spec(rows.at("IQE022N06LM5CG"))}));
    REQUIRE(back["candidates"].size() == 1);
    CHECK(verdict_of(back["candidates"][0], "tj_max") == "pass");
}

// ── ABT #2672: a module original against a configuration-unknown case ────────
namespace {
// web/src/crossref.js XREF igbt spec().
json igbt_spec(const json& r) {
    json s = base(r);
    s["vces"] = num_at(r, "vces_rated");
    s["ic"] = num_at(r, "ic_continuous");
    s["vce_sat"] = num_at(r, "vce_sat");
    s["vce_sat_ic"] = num_at(r, "vce_sat_ic");
    s["technology"] = r.value("technology", "");
    s["rth_jc"] = num_at(r, "rth_jc");
    s["tj_max"] = raw(r, "tj_max");
    return s;
}
}  // namespace

// Infineon BSM150GB170DLCHOSA1 states part.case / mechanical.case "Module" (1700 V / 150 A).
// Littelfuse IXGN100N170 ("SOT-227") and IXYS IXGN200N170 ("SOT227") came back recommended /
// drop_in with only a footprint note. A SOT-227 carries one IGBT die as often as not, so its case
// declares neither a module nor a discrete (declares_igbt_discrete) and no conflict can be
// established — but nothing establishes the module's switch configuration either. The decision
// rests on the two case fields only: configuration UNVERIFIED, noted, capped below drop_in.
TEST_CASE("ABT #2672: a module original against a SOT-227 IGBT is configuration-unverified",
          "[qarlos-2672][crossref][igbt]") {
    const json rows = rows_by_mpn(kelvin::build_igbt_shard(fixture("qarlos_2672_igbt_module.ndjson")));
    REQUIRE(rows.size() == 3);
    // Premise: the cases are the records' own.
    REQUIRE(rows.at("BSM150GB170DLCHOSA1").value("caseCode", "") == "Module");
    REQUIRE(rows.at("IXGN100N170").value("caseCode", "") == "SOT-227");
    REQUIRE(rows.at("IXGN200N170").value("caseCode", "") == "SOT227");
    REQUIRE(kelvin::crossref::declares_igbt_module("Module"));
    REQUIRE_FALSE(kelvin::crossref::declares_igbt_module("SOT-227"));
    REQUIRE_FALSE(kelvin::crossref::declares_igbt_discrete("SOT-227"));

    const json r = kelvin::crossref::cross_reference(
        "igbt", igbt_spec(rows.at("BSM150GB170DLCHOSA1")),
        json::array({igbt_spec(rows.at("IXGN100N170")), igbt_spec(rows.at("IXGN200N170"))}));
    for (const char* m : {"IXGN100N170", "IXGN200N170"}) {
        const json* c = cand(r, m);
        REQUIRE(c != nullptr);
        INFO(m << " " << c->dump(1));
        CHECK(verdict_of(*c, "configuration") == "unverified");
        CHECK(c->value("grade", "") != "drop_in");
        CHECK(c->value("status", "") != "recommended");
        CHECK(has_note(*c, "the original is a multi-chip IGBT POWER MODULE (case 'Module'); the "
                           "substitute's case '"));
        CHECK(has_note(*c, "does not establish its switch configuration"));
    }
    // The mirror: a SOT-227 original against the module.
    const json back = kelvin::crossref::cross_reference(
        "igbt", igbt_spec(rows.at("IXGN100N170")),
        json::array({igbt_spec(rows.at("BSM150GB170DLCHOSA1"))}));
    REQUIRE(back["candidates"].size() == 1);
    const json& b = back["candidates"][0];
    INFO(b.dump(1));
    CHECK(verdict_of(b, "configuration") == "unverified");
    CHECK(b.value("grade", "") != "drop_in");
    // Two SOT-227 parts: neither declares a module, so the configuration row stays silent.
    const json two = kelvin::crossref::cross_reference(
        "igbt", igbt_spec(rows.at("IXGN100N170")), json::array({igbt_spec(rows.at("IXGN200N170"))}));
    REQUIRE(two["candidates"].size() == 1);
    CHECK(verdict_of(two["candidates"][0], "configuration") == "");
}

// ── IGBT / BJT Tj max notes (dead note, found during ABT #2679) ──────────────
namespace {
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
}  // namespace

// kIgbt and kBjt grade tj_max like kDiode (lower = FAIL, absent = UNVERIFIED), and the note that
// names both temperatures (or the gap) listed igbt and bjt — but sat inside a block that admitted
// only resistor / magnetic / chipBead / diode / varistor / analog / mosfet, so for an IGBT or a
// BJT the verdict came back with no word. Vishay VS-GT50LA65UF (175 degC) against GeneSiC
// GB100XCP12-227 (150 degC) and IXYS IXBN75N170 (none stated), all SOT-227; Central CM5160
// (200 degC) against onsemi MJE2955TG (150 degC) and NSV40200UW6T1G (none stated), all PNP.
TEST_CASE("IGBT and BJT Tj max: a lower or unstated rating is named in a note",
          "[tj-note-igbt-bjt][crossref][igbt][bjt]") {
    {
        const json rows =
            rows_by_mpn(kelvin::build_igbt_shard(fixture("qarlos_tjnote_igbt.ndjson")));
        REQUIRE(rows.size() == 3);
        REQUIRE(rows.at("VS-GT50LA65UF").value("tj_max", 0.0) == 175.0);
        REQUIRE(rows.at("GB100XCP12-227").value("tj_max", 0.0) == 150.0);
        REQUIRE(rows.at("IXBN75N170")["tj_max"].is_null());
        const json r = kelvin::crossref::cross_reference(
            "igbt", igbt_spec(rows.at("VS-GT50LA65UF")),
            json::array({igbt_spec(rows.at("GB100XCP12-227")), igbt_spec(rows.at("IXBN75N170"))}));
        const json* lo = cand(r, "GB100XCP12-227");
        REQUIRE(lo != nullptr);
        INFO(lo->dump(1));
        CHECK(verdict_of(*lo, "tj_max") == "fail");
        CHECK(has_note(*lo, "lower maximum junction temperature: the substitute is rated to +150 "
                            "degC against the original's +175 degC"));
        const json* none = cand(r, "IXBN75N170");
        REQUIRE(none != nullptr);
        INFO(none->dump(1));
        CHECK(verdict_of(*none, "tj_max") == "unverified");
        CHECK(has_note(*none, "the original's maximum junction temperature is +175 degC; the "
                              "substitute's record states none"));
    }
    {
        const json rows = rows_by_mpn(kelvin::build_bjt_shard(fixture("qarlos_tjnote_bjt.ndjson")));
        REQUIRE(rows.size() == 3);
        REQUIRE(rows.at("CM5160").value("tj_max", 0.0) == 200.0);
        REQUIRE(rows.at("MJE2955TG").value("tj_max", 0.0) == 150.0);
        REQUIRE(rows.at("NSV40200UW6T1G")["tj_max"].is_null());
        const json r = kelvin::crossref::cross_reference(
            "bjt", bjt_spec(rows.at("CM5160")),
            json::array({bjt_spec(rows.at("MJE2955TG")), bjt_spec(rows.at("NSV40200UW6T1G"))}));
        const json* lo = cand(r, "MJE2955TG");
        REQUIRE(lo != nullptr);
        INFO(lo->dump(1));
        CHECK(verdict_of(*lo, "tj_max") == "fail");
        CHECK(has_note(*lo, "lower maximum junction temperature: the substitute is rated to +150 "
                            "degC against the original's +200 degC"));
        const json* none = cand(r, "NSV40200UW6T1G");
        REQUIRE(none != nullptr);
        INFO(none->dump(1));
        CHECK(verdict_of(*none, "tj_max") == "unverified");
        CHECK(has_note(*none, "the original's maximum junction temperature is +200 degC; the "
                              "substitute's record states none"));
    }
}

// ── Magnetic shielding (ABT #2665 follow-up) ─────────────────────────────────
namespace {
// web/src/crossref.js XREF magnetic spec(), the fields this case reads.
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
    s["shielded"] = str_or_null(r, "shielded");
    return s;
}
}  // namespace

// MAS states shielding as part.shielded (a boolean); the row now carries it tri-state and the
// ranker grades it. Bourns SRR4018-1R0M (shielded: true) against Bourns SDE6603-1R0M (shielded:
// false) and TDK VLS4012ET-1R0M (no part.shielded), all 1 uH inductors.
TEST_CASE("Magnetic shielding: a shielded original against an unshielded substitute warns",
          "[magnetic-shielded][crossref][magnetic]") {
    const json rows =
        rows_by_mpn(kelvin::build_magnetic_shard(fixture("qarlos_shielded_magnetic.ndjson")));
    REQUIRE(rows.size() == 4);
    // The row carries the record's statement, and unstated is not "no".
    REQUIRE(rows.at("SRR4018-1R0M").value("shielded", "") == "yes");
    REQUIRE(rows.at("SDE6603-1R0M").value("shielded", "") == "no");
    REQUIRE(rows.at("VLS4012ET-1R0M").value("shielded", "") == "");

    const json r = kelvin::crossref::cross_reference(
        "magnetic", magnetic_spec(rows.at("SRR4018-1R0M")),
        json::array({magnetic_spec(rows.at("SDE6603-1R0M")),
                     magnetic_spec(rows.at("VLS4012ET-1R0M"))}));
    const json* open = cand(r, "SDE6603-1R0M");
    REQUIRE(open != nullptr);
    {
        INFO(open->dump(1));
        CHECK(verdict_of(*open, "shielded") == "warn");
        CHECK(has_note(*open, "the original is a SHIELDED magnetic and the substitute's record "
                              "states it is unshielded"));
        CHECK(open->value("grade", "") != "drop_in");
    }
    const json* unstated = cand(r, "VLS4012ET-1R0M");
    REQUIRE(unstated != nullptr);
    {
        INFO(unstated->dump(1));
        CHECK(verdict_of(*unstated, "shielded") == "");
        CHECK_FALSE(has_note(*unstated, "SHIELDED"));
    }
    // The mirror: a shielded substitute for an unshielded original passes the row. The
    // original is rated below the substitute (Taiyo Yuden LSQPA251818T1R0M, 1.0 A against
    // SRR4018-1R0M's 1.4 A / 1.2 A) so the substitute reaches the shielding comparison.
    REQUIRE(rows.at("LSQPA251818T1R0M").value("shielded", "") == "no");
    const json back = kelvin::crossref::cross_reference(
        "magnetic", magnetic_spec(rows.at("LSQPA251818T1R0M")),
        json::array({magnetic_spec(rows.at("SRR4018-1R0M"))}));
    REQUIRE(back["candidates"].size() == 1);
    INFO(back.dump(1));
    CHECK(verdict_of(back["candidates"][0], "shielded") == "pass");
    CHECK_FALSE(has_note(back["candidates"][0], "SHIELDED"));
}
