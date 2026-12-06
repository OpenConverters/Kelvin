// Property / fuzz pass over REAL catalogue fixture rows, driven the same way the
// web UI drives the engine (browse row -> flat spec -> cross_reference).
//
// Every "are you happy?" probe this session found a defect the targeted unit
// tests passed straight through — the identity-key collision that disabled the
// MOSFET current check, a no-data bead ranking first, a connector rejected on a
// blank field. Those share a shape: they only surface on a real pool run end to
// end, not on a hand-built two-row case. This test asserts the invariants that
// must hold for ANY input, over hundreds of real rows per family, so that class
// of bug fails here instead of in production.
//
// Invariants (each is a real bug class):
//   * never throws on well-formed input (the identity guard is exercised
//     separately and deliberately)
//   * every penalty is finite and non-negative — no NaN leaking from a bad ratio
//   * an EXACT COPY of the original is always offered, is never rejected, reads
//     as "equivalent" (nothing is better or worse than itself), and never needs
//     a major review or redesign. It may be OUTRANKED by a genuinely better part
//     (a smaller footprint frees board space — the intended right-sizing
//     tie-breaker), so "ranks first" is NOT asserted; "is a clean match" is.
//   * the ranking is deterministic — same question, same answer
#include <cmath>
#include <string>

#include <catch2/catch_test_macros.hpp>

#include "../src/Browse.hpp"
#include "../src/CrossRef.hpp"
#include "../src/Index.hpp"
#include "../src/Views.hpp"  // extract_bjt (ABT #2445 throw cases)

using namespace kelvin;
using namespace kelvin::crossref;
using nlohmann::json;

namespace {
std::string fixtures() { return std::string(KELVIN_TEST_DIR) + "/fixtures"; }

// Browse row -> flat spec, per family. This mirrors CrossRefView.vue's spec()
// builders: same field names the engine reads, `_key` carrying identity so the
// MOSFET-id-collision class of bug is exercised, not sidestepped.
json spec_for(const std::string& cat, const json& row) {
    auto num = [&](const char* k) -> json {
        auto it = row.find(k);
        if (it != row.end() && it->is_number() && it->get<double>() > 0) return *it;
        return json(nullptr);
    };
    auto s = [&](const char* k) -> std::string {
        auto it = row.find(k);
        return (it != row.end() && it->is_string()) ? it->get<std::string>() : "";
    };
    auto raw = [&](const char* k) -> json {
        auto it = row.find(k);
        return (it != row.end() && it->is_number()) ? *it : json(nullptr);
    };
    json o{{"_key", s("manufacturer") + "|" + s("mpn")}, {"mpn", s("mpn")}};
    // shared physical size + lifecycle, as base() does
    for (const char* k : {"lengthM", "widthM", "heightM"}) {
        auto it = row.find(k);
        if (it != row.end() && !it->is_null()) o[std::string(k) == "lengthM"  ? "length_m"
                                                : std::string(k) == "widthM" ? "width_m"
                                                                             : "height_m"] = *it;
    }
    if (!s("caseCode").empty()) o["case_code"] = s("caseCode");
    if (!s("mount").empty()) o["mount"] = s("mount");
    o["lifecycle_status"] = row.at("lifecycleStatus");
    // v26 (ABT #2608), as crossref.js base() projects it
    o["provenance_inferred_only"] = row.value("provenanceInferredOnly", false);

    if (cat == "mosfet") {
        o["vds"] = num("vds_rated"); o["id"] = num("id_continuous");
        o["rds_on"] = num("rds_on"); o["qg"] = num("qg_total");
        o["vgs_threshold_max"] = num("vgs_threshold_max"); o["technology"] = s("technology");
    } else if (cat == "diode") {
        o["vrrm"] = num("vrrm_rated"); o["if_avg"] = num("if_avg_rated");
        o["vf"] = num("vf_typ"); o["technology"] = s("technology");
        // owner A11 (2026-11-21): synced with crossref.js — tonight's diode fields
        o["tvs_polarity"] = s("tvs_polarity").empty() ? json(nullptr) : json(s("tvs_polarity"));
        o["vz_test_current"] = num("vz_test_current");
        // v26 (owner 2026-11-29, ABT #2609): synced with crossref.js — the surge current I_FSM
        o["surge_current"] = num("surge_current");
    } else if (cat == "capacitor") {
        o["value_si"] = num("capacitance"); o["voltage"] = num("v_rated");
        o["esr"] = num("esr"); o["technology"] = s("technology");
        o["dielectric_code"] = s("dielectric_code");
        // owner A11 (2026-11-21): synced with crossref.js — the stated maximum height (C8)
        o["height_max"] = num("height_max");
        // v26 (ABT #2676): synced with crossref.js — the rated endurance
        o["endurance_h"] = num("lifetime_endurance");
    } else if (cat == "resistor") {
        o["value_si"] = num("resistance"); o["power_rating"] = num("power_rating");
    } else if (cat == "magnetic") {
        o["value_si"] = num("inductance"); o["saturation_current"] = num("saturation_current");
        o["rated_current"] = num("rated_current"); o["dcr"] = num("dcr");
    } else if (cat == "connector") {
        o["family"] = s("family"); o["positions"] = num("positions");
        o["rated_current_A"] = num("rated_current"); o["rated_voltage_V"] = num("rated_voltage");
    } else if (cat == "analog") {
        o["subtype"] = s("device_type"); o["channels"] = num("channels");
        o["supply_max_V"] = num("vsupply_max"); o["gbw"] = num("gain_bandwidth");
        o["slew_rate"] = num("slew_rate");
        // owner A11 (2026-11-21): synced with crossref.js — tonight's analog fields (B4, B5,
        // B7, B11, B12, the switch / mux configuration); counts and temperatures raw
        o["configuration"] = s("configuration").empty() ? json(nullptr) : json(s("configuration"));
        o["forward_channels"] = raw("forward_channels");
        o["reverse_channels"] = raw("reverse_channels");
        o["gain_min"] = num("minimum_gain"); o["gain_max"] = num("maximum_gain");
        o["isolation_voltage_V"] = num("isolation_voltage_rms");
        o["isolation_duration_s"] = num("isolation_duration_s");
        o["temp_min_C"] = raw("temp_min_c"); o["temp_max_C"] = raw("temp_max_c");
        o["fixed_gain"] = num("fixed_gain");
        // v26 (ABT #2660): synced with crossref.js — the SNR and its input frequency (raw)
        o["snr_db"] = num("snr"); o["snr_frequency"] = raw("snr_frequency");
        // v27 (ABT #2933): synced with crossref.js — an isolator's maximum data rate
        o["data_rate"] = num("data_rate");
        // v27 (ABT #2977): synced with crossref.js — the -3 dB on-path bandwidth
        o["bandwidth"] = num("bandwidth");
        // v27 (ABT #2931): synced with crossref.js — the charge injection, raw (signed)
        o["charge_injection"] = raw("charge_injection");
        // v27 (ABT #2932): synced with crossref.js — an isolator's default output state
        o["default_output_state"] =
            s("default_output_state").empty() ? json(nullptr) : json(s("default_output_state"));
        // v27 (ABT #2949): synced with crossref.js — the shutdown pins of a stated pinout, raw
        o["shutdown_pins"] = raw("shutdown_pins");
    } else if (cat == "igbt") {
        // web/src/crossref.js XREF igbt (owner 2026-11-15)
        o["vces"] = num("vces_rated"); o["ic"] = num("ic_continuous");
        o["vce_sat"] = num("vce_sat"); o["vce_sat_ic"] = num("vce_sat_ic");
        o["tj_max"] = num("tj_max"); o["technology"] = s("technology");
        // owner A11 (2026-11-21): synced with crossref.js — Rth(j-c) is passed (A9)
        o["rth_jc"] = num("rth_jc");
    } else if (cat == "bjt") {
        // web/src/crossref.js XREF bjt (owner 2026-11-15)
        o["vceo"] = num("vceo_rated"); o["ic"] = num("ic_continuous");
        o["hfe_min"] = num("hfe_min"); o["hfe_ic"] = num("hfe_ic"); o["transition_frequency"] = num("transition_frequency");
        o["power_dissipation"] = num("power_dissipation");
        o["vce_sat"] = num("vce_sat"); o["vce_sat_ic"] = num("vce_sat_ic");
        o["tj_max"] = num("tj_max");
        if (!s("polarity").empty()) o["polarity"] = s("polarity");
        o["technology"] = s("technology");
        // v25 bias resistors (ABT #2445), as crossref.js projects them
        if (auto it = row.find("prebiased"); it != row.end() && it->is_boolean())
            o["prebiased"] = *it;
        o["bias_r1"] = num("bias_r1"); o["bias_r2"] = num("bias_r2");
        o["bias_r2_open"] = row.value("bias_r2_open", false);
    } else if (cat == "varistor") {
        // web/src/crossref.js XREF varistor (owner 2026-11-15)
        o["value_si"] = num("varistor_voltage"); o["clamping_voltage"] = num("clamping_voltage");
        o["peak_surge_current"] = num("peak_surge_current");
        o["max_continuous_dc_voltage"] = num("max_continuous_dc_voltage");
        o["capacitance"] = num("capacitance"); o["technology"] = s("technology");
        o["max_continuous_ac_voltage"] = num("max_continuous_ac_voltage");
        o["energy_absorption"] = num("energy_absorption");
        // owner A11 (2026-11-21): synced with crossref.js — the surge waveform, the clamping
        // test current and the operating range, raw (0 degC is a stated value; absent -> null)
        o["surge_waveform"] = s("surge_waveform"); o["clamping_current"] = num("clamping_current");
        o["temp_min_C"] = raw("temp_min_c"); o["temp_max_C"] = raw("temp_max_c");
    }
    return o;
}

template <class Row>
void fuzz_family(const std::string& cat, const Shard<Row>& shard) {
    json all = browse::browse_rows(shard, json{{"limit", 400}, {"curves", true}});
    const json& rows = all.at("rows");
    REQUIRE(rows.size() > 2);

    // a fixed, spread-out sample of originals (deterministic — no RNG in tests)
    for (size_t i = 0; i < rows.size(); i += std::max<size_t>(1, rows.size() / 40)) {
        json orig = spec_for(cat, rows[i]);

        // candidate pool: a slice of other rows, PLUS an exact copy of the original
        json pool = json::array();
        for (size_t j = 0; j < rows.size() && pool.size() < 30; ++j)
            if (j != i) pool.push_back(spec_for(cat, rows[j]));
        json self_copy = orig;
        self_copy["_key"] = "SELF_COPY";
        self_copy["mpn"] = orig.value("mpn", std::string());
        pool.push_back(self_copy);

        // max_results high enough that a perfect match is never truncated away.
        Options opt; opt.max_results = pool.size() + 1;
        json r1, r2;
        REQUIRE_NOTHROW(r1 = cross_reference(cat, orig, pool, opt));
        REQUIRE_NOTHROW(r2 = cross_reference(cat, orig, pool, opt));

        // determinism
        REQUIRE(r1.dump() == r2.dump());

        // every penalty finite and non-negative
        for (const auto& c : r1.at("candidates")) {
            double pen = c.value("penalty", -1.0);
            INFO(cat << " candidate " << c.value("mpn", std::string()) << " penalty " << pen);
            CHECK(std::isfinite(pen));
            CHECK(pen >= 0.0);
        }

        // an exact copy of the original is always a clean, equivalent match.
        const auto& cands = r1.at("candidates");
        auto self = std::find_if(cands.begin(), cands.end(), [](const json& c) {
            return c.value("_key", std::string()) == "SELF_COPY";
        });
        REQUIRE(self != cands.end());
        INFO(cat << " self-copy graded " << self->value("grade", std::string())
                 << " / " << self->value("direction", std::string()));
        CHECK(self->value("status", std::string()) != "no_substitute");
        // A magnetic whose record states no saturation current reads 'unknown', not
        // 'equivalent': Isat stated by neither record (the copy is the original) leaves the axis
        // the match turns on uncompared (owner 2026-11-13, N1c, approved this exception).
        const bool isat_absent_both =
            cat == "magnetic" && !kelvin::crossref::detail::present(orig, "saturation_current") &&
            !kelvin::crossref::detail::present(orig, "saturation_points");
        if (isat_absent_both)
            CHECK(self->value("direction", std::string()) == "unknown");
        else
            CHECK(self->value("direction", std::string()) == "equivalent");
        CHECK(self->value("grade", std::string()) != "major_review");
        CHECK(self->value("grade", std::string()) != "redesign");
    }
}
}  // namespace

TEST_CASE("fuzz: mosfet ranker holds its invariants over real rows", "[crossref][fuzz]") {
    fuzz_family("mosfet", build_mosfet_shard(fixtures() + "/mosfets.ndjson"));
}
TEST_CASE("fuzz: diode ranker holds its invariants over real rows", "[crossref][fuzz]") {
    fuzz_family("diode", build_diode_shard(fixtures() + "/diodes.ndjson"));
}
TEST_CASE("fuzz: capacitor ranker holds its invariants over real rows", "[crossref][fuzz]") {
    fuzz_family("capacitor", build_capacitor_shard(fixtures() + "/capacitors.ndjson"));
}
TEST_CASE("fuzz: resistor ranker holds its invariants over real rows", "[crossref][fuzz]") {
    fuzz_family("resistor", build_resistor_shard(fixtures() + "/resistors.ndjson"));
}
TEST_CASE("fuzz: magnetic ranker holds its invariants over real rows", "[crossref][fuzz]") {
    fuzz_family("magnetic", build_magnetic_shard(fixtures() + "/magnetics.ndjson"));
}
TEST_CASE("fuzz: connector ranker holds its invariants over real rows", "[crossref][fuzz]") {
    fuzz_family("connector", build_connector_shard(fixtures() + "/connectors.ndjson"));
}
TEST_CASE("fuzz: analog ranker holds its invariants over real rows", "[crossref][fuzz]") {
    fuzz_family("analog", build_analog_shard(fixtures() + "/analog_ics.ndjson"));
}
TEST_CASE("fuzz: igbt ranker holds its invariants over real rows", "[crossref][fuzz]") {
    fuzz_family("igbt", build_igbt_shard(fixtures() + "/igbts.ndjson"));
}
TEST_CASE("fuzz: bjt ranker holds its invariants over real rows", "[crossref][fuzz]") {
    fuzz_family("bjt", build_bjt_shard(fixtures() + "/bjts.ndjson"));
}
TEST_CASE("fuzz: varistor ranker holds its invariants over real rows", "[crossref][fuzz]") {
    fuzz_family("varistor", build_varistor_shard(fixtures() + "/varistors.ndjson"));
}

// ── IGBT / BJT / varistor guards on real records (owner 2026-11-15) ──────────────────────
// Each case takes real TAS rows through the same browse row -> spec path as the fuzz pass
// and asserts the one rule it guards, so reverting that rule fails here.
namespace {
template <class Row>
json spec_by_mpn(const std::string& cat, const Shard<Row>& shard, const std::string& mpn) {
    json all = browse::browse_rows(shard, json{{"limit", 1000}, {"curves", true}});
    for (const auto& r : all.at("rows"))
        if (r.value("mpn", std::string()) == mpn) return spec_for(cat, r);
    FAIL("fixture row " << mpn << " not found");
    return json();
}
const json& cand_by_mpn(const json& result, const std::string& mpn) {
    for (const auto& c : result.at("candidates"))
        if (c.value("mpn", std::string()) == mpn) return c;
    FAIL("candidate " << mpn << " missing from the result");
    static json none;
    return none;
}
std::string param_verdict(const json& c, const std::string& name) {
    for (const auto& p : c.at("params"))
        if (p.value("name", std::string()) == name) return p.value("verdict", std::string());
    return "";
}
}  // namespace

TEST_CASE("varistor: a substitute rated below the original's Vdc max is refused",
          "[crossref][5fam][varistor]") {
    // TDK B72500E0140S260 (Vdc max 18 V) and B72500E1140S260 (16 V): same 24.5 V varistor
    // voltage, clamping voltage, surge current, Vac max and 0603 case. 16 V < 18 V: the hard
    // working-voltage gate (factor 1.0) rejects it; the original's own copy passes.
    auto shard = build_varistor_shard(fixtures() + "/varistors.ndjson");
    json orig = spec_by_mpn("varistor", shard, "B72500E0140S260");
    json lower = spec_by_mpn("varistor", shard, "B72500E1140S260");
    REQUIRE(orig.at("max_continuous_dc_voltage") == 18.0);
    REQUIRE(lower.at("max_continuous_dc_voltage") == 16.0);
    json self = orig;
    self["_key"] = "SELF_COPY";
    Options opt; opt.max_results = 5;
    json r = cross_reference("varistor", orig, json::array({lower, self}), opt);
    const json& c = cand_by_mpn(r, "B72500E1140S260");
    INFO(c.dump());
    CHECK(c.value("status", std::string()) == "no_substitute");
    CHECK(param_verdict(c, "max_continuous_dc_voltage") == "fail");
}

TEST_CASE("igbt: Vce(sat) is compared only on a common collector current",
          "[crossref][5fam][igbt]") {
    // Real TAS 06fed09 rows, all 650 V / 100 A TO247. Original AOK50B65M2: 1.72 V at 50 A.
    //   AOK50B65H1       1.90 V at 50 A  -> same basis, compared (1.10x: within the 1.2x band)
    //   FGH4L50T65MQDC50 1.45 V at 50 A  -> same basis, compared (lower: pass)
    //   STGW100H65FB2-4  1.55 V at 100 A -> different current: UNVERIFIED + vce_sat_basis
    //   IKZA100N65EH7    1.40 V, no Ic   -> only one side states it: UNVERIFIED + vce_sat_basis
    auto shard = build_igbt_shard(fixtures() + "/igbts_vce_sat_basis.ndjson");
    json orig = spec_by_mpn("igbt", shard, "AOK50B65M2");
    REQUIRE(orig.at("vce_sat_ic") == 50.0);
    json pool = json::array();
    for (const char* m : {"AOK50B65H1", "FGH4L50T65MQDC50", "STGW100H65FB2-4", "IKZA100N65EH7XKSA1"})
        pool.push_back(spec_by_mpn("igbt", shard, m));
    Options opt; opt.max_results = 10;
    json r = cross_reference("igbt", orig, pool, opt);
    {
        const json& c = cand_by_mpn(r, "AOK50B65H1");
        INFO(c.dump());
        CHECK(param_verdict(c, "vce_sat") == "warn");
        CHECK(param_verdict(c, "vce_sat_basis") == "");
    }
    {
        const json& c = cand_by_mpn(r, "FGH4L50T65MQDC50");
        INFO(c.dump());
        CHECK(param_verdict(c, "vce_sat") == "pass");
        CHECK(param_verdict(c, "vce_sat_basis") == "");
    }
    for (const char* m : {"STGW100H65FB2-4", "IKZA100N65EH7XKSA1"}) {
        const json& c = cand_by_mpn(r, m);
        INFO(c.dump());
        CHECK(param_verdict(c, "vce_sat") == "unverified");
        CHECK(param_verdict(c, "vce_sat_basis") == "unverified");
    }
}

TEST_CASE("bjt: hFE is compared only on a common collector current (ABT #2615)",
          "[crossref][5fam][bjt][hfe_basis]") {
    // Verbatim prod records (2026-11-29). Original NSVPZTA92T1G: hFE >= 40, no stated current.
    //   CZTA92     hFE >= 25 at 1 mA   -> only one side states a current: UNVERIFIED + hfe_basis
    //              (it was a FAIL, 25 < 0.7 x 40: Qarlos seed 95939696)
    //   MJE15035G  hFE >= 100, no Ic   -> neither states one: compared (higher: pass)
    auto shard = build_bjt_shard(fixtures() + "/bjts_hfe_basis.ndjson");
    json orig = spec_by_mpn("bjt", shard, "NSVPZTA92T1G");
    REQUIRE(orig.at("hfe_min") == 40.0);
    REQUIRE(orig.at("hfe_ic").is_null());
    json pool = json::array({spec_by_mpn("bjt", shard, "CZTA92"), spec_by_mpn("bjt", shard, "MJE15035G")});
    REQUIRE(pool[0].at("hfe_ic") == 0.001);
    Options opt; opt.max_results = 10;
    json r = cross_reference("bjt", orig, pool, opt);
    {
        const json& c = cand_by_mpn(r, "CZTA92");
        INFO(c.dump());
        CHECK(param_verdict(c, "hfe_min") == "unverified");
        CHECK(param_verdict(c, "hfe_basis") == "unverified");
    }
    {
        const json& c = cand_by_mpn(r, "MJE15035G");
        INFO(c.dump());
        CHECK(param_verdict(c, "hfe_min") == "pass");
        CHECK(param_verdict(c, "hfe_basis") == "");
    }
}

TEST_CASE("bjt: an NPN is never a PNP's substitute", "[crossref][5fam][bjt]") {
    // onsemi MJ15003G (NPN) and its complement MJ15004G (PNP): identical 140 V / 20 A / 250 W
    // ratings, gain and fT in the same TO-204 case. Only the polarity differs, and it rejects.
    auto shard = build_bjt_shard(fixtures() + "/bjts.ndjson");
    json npn = spec_by_mpn("bjt", shard, "MJ15003G");
    json pnp = spec_by_mpn("bjt", shard, "MJ15004G");
    REQUIRE(npn.at("polarity") == "npn");
    REQUIRE(pnp.at("polarity") == "pnp");
    json self = npn;
    self["_key"] = "SELF_COPY";
    Options opt; opt.max_results = 5;
    json r = cross_reference("bjt", npn, json::array({pnp, self}), opt);
    const json& c = cand_by_mpn(r, "MJ15004G");
    INFO(c.dump());
    CHECK(c.value("status", std::string()) == "no_substitute");
    CHECK(param_verdict(c, "polarity") == "fail");
}

TEST_CASE("bjt: package aliases with identical pads are one land pattern (Qarlos 2026-11-15)",
          "[crossref][5fam][bjt][case-alias]") {
    // Real TAS rows (tests/fixtures/qarlos_1115_bjt_case_aliases.ndjson, verbatim):
    //   TIP42C-S (Bourns, 'TO-220')  -> TIP42CG (onsemi, 'TO-220-3'): the 3-lead TO-220 under
    //     its pin-count suffix, one land pattern;
    //   BC817-Q (Nexperia, 'SOT23')  -> MMBT100 (onsemi, 'SOT-23 (TO-236) 2.90x1.30x1.00,
    //     1.90P'): SOT-23 is JEDEC TO-236AB, the same pads;
    //   negative: TIP42CG ('TO-220-3') -> MJF127G ('TO-220-3 FullPak'): the fully isolated
    //     TO-220 is a different outline and must stay a different case.
    auto shard = build_bjt_shard(fixtures() + "/qarlos_1115_bjt_case_aliases.ndjson");
    auto footprint = [&](const char* o, const char* s) {
        json orig = spec_by_mpn("bjt", shard, o);
        json sub = spec_by_mpn("bjt", shard, s);
        Options opt; opt.max_results = 5;
        json r = cross_reference("bjt", orig, json::array({sub}), opt);
        const json& c = cand_by_mpn(r, s);
        INFO(o << " -> " << s << ": " << c.dump());
        return c.value("footprint", std::string());
    };
    CHECK(footprint("TIP42C-S", "TIP42CG") != "different_case");
    CHECK(footprint("BC817-Q", "MMBT100") != "different_case");
    CHECK(footprint("TIP42CG", "MJF127G") == "different_case");
}

TEST_CASE("a hard rating the substitute does not state caps the grade below drop_in",
          "[crossref][5fam][varistor][hard-unverified]") {
    // Qarlos 2026-11-15: YAGEO 471KD20-P7.5 (Vdc max 385 V, 350 J) -> Littelfuse V300LA20CP,
    // whose record states no Vdc max and no energy rating, came back drop_in with no note.
    // Real TAS rows, verbatim (tests/fixtures/qarlos_1115_varistor_unverified_hard.ndjson).
    auto shard = build_varistor_shard(fixtures() + "/qarlos_1115_varistor_unverified_hard.ndjson");
    json orig = spec_by_mpn("varistor", shard, "471KD20-P7.5");
    json sub = spec_by_mpn("varistor", shard, "V300LA20CP");
    REQUIRE(orig.at("max_continuous_dc_voltage") == 385.0);
    REQUIRE(sub.at("max_continuous_dc_voltage").is_null());
    Options opt; opt.max_results = 5;
    json r = cross_reference("varistor", orig, json::array({sub}), opt);
    const json& c = cand_by_mpn(r, "V300LA20CP");
    INFO(c.dump());
    CHECK(param_verdict(c, "max_continuous_dc_voltage") == "unverified");
    CHECK(c.value("grade", std::string()) == "minor_review");
    bool named = false;
    for (const auto& n : c.value("notes", json::array()))
        if (n.get<std::string>().find("maximum continuous DC voltage") != std::string::npos)
            named = true;
    CHECK(named);
}

// ── ABT #2445: a pre-biased ("digital") BJT carries an identity, its bias resistors ─────────
// Real TAS rows, verbatim (tests/fixtures/qarlos_1120_bjt_bias_resistors.ndjson, TAS bf7fd94):
//   PDTC114ET  (Nexperia, SOT23)   R1 10k, R2 10k
//   PDTC124ET  (Nexperia, SOT23)   R1 22k, R2 22k
//   PDTC114TT  (Nexperia, SOT23)   R1 10k, R2 omitted = open (R1-only type)
//   BC847BLT1G (onsemi, SOT-23)    plain BJT, no biasResistors block
//   DDTC114GCA (Diodes, SOT23)     R2 10k only; the record states no R1
TEST_CASE("bjt: the extractor reads the bias-resistor block (ABT #2445)",
          "[crossref][5fam][bjt][bias-resistors]") {
    auto shard = build_bjt_shard(fixtures() + "/qarlos_1120_bjt_bias_resistors.ndjson");
    REQUIRE(shard.rows.size() == 5);
    auto row = [&](const char* mpn) -> const BjtRow& {
        for (const auto& r : shard.rows)
            if (r.mpn == mpn) return r;
        FAIL("row " << mpn << " missing");
        return shard.rows.front();
    };
    const BjtRow& e = row("PDTC114ET");
    CHECK(e.prebiased);
    CHECK(e.bias_r1 == 10000.0);
    CHECK(e.bias_r2 == 10000.0);
    CHECK_FALSE(e.bias_r2_open);
    const BjtRow& t = row("PDTC114TT");
    CHECK(t.prebiased);
    CHECK(t.bias_r1 == 10000.0);
    CHECK(std::isnan(t.bias_r2));
    CHECK(t.bias_r2_open);
    const BjtRow& g = row("DDTC114GCA");
    CHECK(g.prebiased);
    CHECK(std::isnan(g.bias_r1));
    CHECK(g.bias_r2 == 10000.0);
    const BjtRow& plain = row("BC847BLT1G");
    CHECK_FALSE(plain.prebiased);
    CHECK(std::isnan(plain.bias_r1));
    CHECK(std::isnan(plain.bias_r2));
    CHECK_FALSE(plain.bias_r2_open);
}

TEST_CASE("bjt: a malformed bias-resistor block throws, it is never read as a plain part",
          "[crossref][5fam][bjt][bias-resistors]") {
    auto rec = [](const json& br) {
        json el = {{"collectorEmitterVoltage", 50.0}, {"collectorCurrent", 0.1}};
        if (!br.is_null()) el["biasResistors"] = br;
        json di = {{"part", {{"subType", "npn"}}}, {"electrical", el}};
        json mi = {{"name", "X"}, {"reference", "X1"}, {"datasheetInfo", di}};
        return json{{"semiconductor", {{"bjt", {{"manufacturerInfo", mi}}}}}};
    };
    CHECK_THROWS(extract_bjt(rec(json::object())));  // neither R1 nor R2
    CHECK_THROWS(extract_bjt(rec(json{{"baseResistance", json::object()}})));  // unresolvable
    CHECK_THROWS(extract_bjt(rec(json{{"baseResistance", {{"nominal", 0.0}}}})));
    CHECK_THROWS(extract_bjt(rec(json::array())));
    CHECK_NOTHROW(extract_bjt(rec(json(nullptr))));
}

TEST_CASE("bjt: a plain BJT is not a drop-in for a pre-biased one, nor the reverse",
          "[crossref][5fam][bjt][bias-resistors]") {
    auto shard = build_bjt_shard(fixtures() + "/qarlos_1120_bjt_bias_resistors.ndjson");
    const json dtc = spec_by_mpn("bjt", shard, "PDTC114ET");
    const json plain = spec_by_mpn("bjt", shard, "BC847BLT1G");
    REQUIRE(dtc.at("prebiased") == true);
    REQUIRE(plain.at("prebiased") == false);
    Options opt;
    opt.max_results = 5;
    {
        const json c =
            cand_by_mpn(cross_reference("bjt", dtc, json::array({plain}), opt), "BC847BLT1G");
        INFO(c.dump());
        CHECK(param_verdict(c, "configuration") == "fail");
        CHECK(c.value("grade", std::string()) == "major_review");
        CHECK(c.dump().find("the substitute is a plain BJT") != std::string::npos);
    }
    {
        const json c =
            cand_by_mpn(cross_reference("bjt", plain, json::array({dtc}), opt), "PDTC114ET");
        INFO(c.dump());
        CHECK(param_verdict(c, "configuration") == "fail");
        CHECK(c.value("grade", std::string()) == "major_review");
        CHECK(c.dump().find("the substitute is a pre-biased") != std::string::npos);
    }
}

TEST_CASE("bjt: two pre-biased BJTs must carry the same R1 and R2",
          "[crossref][5fam][bjt][bias-resistors]") {
    auto shard = build_bjt_shard(fixtures() + "/qarlos_1120_bjt_bias_resistors.ndjson");
    const json orig = spec_by_mpn("bjt", shard, "PDTC114ET");
    Options opt;
    opt.max_results = 5;
    auto against = [&](const char* mpn) {
        return cand_by_mpn(
            cross_reference("bjt", orig, json::array({spec_by_mpn("bjt", shard, mpn)}), opt), mpn);
    };
    // 10k / 10k -> 22k / 22k: both resistors differ.
    const json r124 = against("PDTC124ET");
    INFO(r124.dump());
    CHECK(param_verdict(r124, "bias_r1") == "fail");
    CHECK(param_verdict(r124, "bias_r2") == "fail");
    CHECK(r124.value("grade", std::string()) == "major_review");
    CHECK(r124.dump().find("R1 differs: the original's is 10 kOhm, the substitute's 22 kOhm") !=
          std::string::npos);
    // 10k / 10k -> 10k / open: R1 the same, R2 open is a different network.
    const json rT = against("PDTC114TT");
    INFO(rT.dump());
    CHECK(param_verdict(rT, "bias_r1") == "pass");
    CHECK(param_verdict(rT, "bias_r2") == "fail");
    CHECK(rT.value("grade", std::string()) == "major_review");
    CHECK(rT.dump().find("the substitute's open") != std::string::npos);
    // 10k / 10k -> R1 unstated / 10k: R1 UNVERIFIED with a note, capped below drop_in.
    const json rG = against("DDTC114GCA");
    INFO(rG.dump());
    CHECK(param_verdict(rG, "bias_r1") == "unverified");
    CHECK(param_verdict(rG, "bias_r2") == "pass");
    CHECK(rG.value("grade", std::string()) != "drop_in");
    CHECK(rG.dump().find("the substitute's record states no R1") != std::string::npos);
    // Its own copy: both resistors pass, nothing about the network is flagged.
    json self = orig;
    self["_key"] = "SELF_COPY";
    const json s = cross_reference("bjt", orig, json::array({self}), opt).at("candidates").at(0);
    INFO(s.dump());
    CHECK(param_verdict(s, "bias_r1") == "pass");
    CHECK(param_verdict(s, "bias_r2") == "pass");
    CHECK(param_verdict(s, "configuration") == "");
    CHECK(s.value("grade", std::string()) == "drop_in");
}

TEST_CASE("bjt: a spec that does not say whether it is pre-biased is unverified, never plain",
          "[crossref][5fam][bjt][bias-resistors]") {
    auto shard = build_bjt_shard(fixtures() + "/qarlos_1120_bjt_bias_resistors.ndjson");
    const json orig = spec_by_mpn("bjt", shard, "PDTC114ET");
    json sub = orig;
    sub["_key"] = "NO_V25_FIELDS";
    sub["mpn"] = "NO_V25_FIELDS";
    for (const char* k : {"prebiased", "bias_r1", "bias_r2", "bias_r2_open"}) sub.erase(k);
    Options opt;
    opt.max_results = 5;
    const json c =
        cand_by_mpn(cross_reference("bjt", orig, json::array({sub}), opt), "NO_V25_FIELDS");
    INFO(c.dump());
    CHECK(param_verdict(c, "configuration") == "unverified");
    CHECK(c.value("grade", std::string()) != "drop_in");
}

// ── ABT #2616: an obsolete substitute FAILS lifecycle; NRND warns and says so ───────────────
// Real TAS rows, verbatim from the live catalogue (tests/fixtures/qarlos_2616_bjt_lifecycle_smd.ndjson):
//   MMBTA06LT1G        (onsemi, production, SOT-23)          the original
//   SMBTA06 / MMBTA06  (Infineon, obsolete, SOT-23)          an obsolete part must FAIL lifecycle
//   BDP953             (Infineon, obsolete, P-SOT223-4-10)   same
//   SSTA06HZGT116      (ROHM, nrnd, SOT-23)                  NRND warns and says NRND
//   PMBTA06            (Nexperia, production, SOT23)         no lifecycle row
// The parts Qarlos probed (PBHV8540X against BU426A / BUV47 / TTC014 / MJB5742T4G) were
// replaced by these with the owner's approval (2026-12-05, logged on ABT #2936): reading
// SOT-93 / SOT-32 as through-hole (ABT #2936) took away that test's premise. Only the parts
// changed; the assertions are the original ones.
// Owner 2026-11-29: a stated 'obsolete' is a FAIL (never minor_review / drop_in) and its note
// names the status; NRND keeps the WARN, its note names NRND.
TEST_CASE("bjt: an obsolete substitute fails lifecycle and is never minor_review (ABT #2616)",
          "[crossref][5fam][bjt][lifecycle][abt2616]") {
    auto shard = build_bjt_shard(fixtures() + "/qarlos_2616_bjt_lifecycle_smd.ndjson");
    REQUIRE(shard.rows.size() == 5);
    const json orig = spec_by_mpn("bjt", shard, "MMBTA06LT1G");
    // Premise: the statuses reach the spec as the records state them.
    REQUIRE(orig.at("lifecycle_status") == "production");
    json pool = json::array();
    for (const char* m : {"SMBTA06 / MMBTA06", "BDP953", "SSTA06HZGT116", "PMBTA06"})
        pool.push_back(spec_by_mpn("bjt", shard, m));
    REQUIRE(pool[0].at("lifecycle_status") == "obsolete");
    REQUIRE(pool[1].at("lifecycle_status") == "obsolete");
    REQUIRE(pool[2].at("lifecycle_status") == "nrnd");
    REQUIRE(pool[3].at("lifecycle_status") == "production");
    Options opt;
    opt.max_results = 10;
    const json r = cross_reference("bjt", orig, pool, opt);
    auto note_names = [](const json& c, const char* word) {
        for (const auto& n : c.value("notes", json::array()))
            if (n.get<std::string>().find(word) != std::string::npos) return true;
        return false;
    };
    for (const char* m : {"SMBTA06 / MMBTA06", "BDP953"}) {
        const json& c = cand_by_mpn(r, m);
        INFO(c.dump());
        CHECK(param_verdict(c, "lifecycle") == "fail");
        const std::string g = c.value("grade", std::string());
        CHECK(g != "drop_in");
        CHECK(g != "minor_review");
        CHECK(note_names(c, "obsolete"));
    }
    {
        const json& c = cand_by_mpn(r, "SSTA06HZGT116");
        INFO(c.dump());
        CHECK(param_verdict(c, "lifecycle") == "warn");
        CHECK(note_names(c, "NRND"));
        CHECK_FALSE(note_names(c, "obsolete"));
    }
    {
        const json& c = cand_by_mpn(r, "PMBTA06");
        INFO(c.dump());
        CHECK(param_verdict(c, "lifecycle") == "");
    }
}

// ── ABT #2608: a substitute whose every provenance entry is 'inferredNotVerified' ────────────
// Real TAS rows, verbatim from the live catalogue (tests/fixtures/qarlos_2608_mosfet_inferred_only.ndjson):
//   SQJ114ELP    (Vishay)   the original Qarlos probed; partNamed / valuesReadFromSource entries
//   BSC025N10NS6 (Infineon) one entry, manufacturerParametric, verification inferredNotVerified
//   BSC060N10NS6 (Infineon) the same
//   BSC070N10NS5 (Infineon) partNamed / valuesReadFromSource / digitizedFromGraph entries
// Owner 2026-11-29: such a candidate gets a caveat note and no clean drop_in; every entry counts,
// retracted or not.
TEST_CASE("provenance: every entry 'inferredNotVerified' is stamped on the row, retracted or not",
          "[crossref][provenance][abt2608]") {
    auto shard = build_mosfet_shard(fixtures() + "/qarlos_2608_mosfet_inferred_only.ndjson");
    REQUIRE(shard.rows.size() == 4);
    auto row = [&](const char* mpn) -> const MosfetRow& {
        for (const auto& r : shard.rows)
            if (r.mpn == mpn) return r;
        FAIL("row " << mpn << " missing");
        return shard.rows.front();
    };
    CHECK(row("BSC025N10NS6").provenance_inferred_only);
    CHECK(row("BSC060N10NS6").provenance_inferred_only);
    CHECK_FALSE(row("BSC070N10NS5").provenance_inferred_only);
    CHECK_FALSE(row("SQJ114ELP").provenance_inferred_only);
    // The flag survives the v26 shard round trip.
    const auto back = deserialize_mosfet_shard(serialize_shard(shard));
    for (size_t i = 0; i < shard.rows.size(); ++i)
        CHECK(back.rows[i].provenance_inferred_only == shard.rows[i].provenance_inferred_only);
    // Every entry counts, retracted or not (owner 2026-11-29); no provenance is not this gap.
    auto env = [](const json& pv) {
        json di = {{"part", {{"partNumber", "X1"}}}};
        if (!pv.is_null()) di["provenance"] = pv;
        return json{{"semiconductor", {{"mosfet", {{"manufacturerInfo",
                    {{"name", "X"}, {"reference", "X1"}, {"datasheetInfo", di}}}}}}}};
    };
    const json inf = {{"source", "manufacturerParametric"}, {"verification", "inferredNotVerified"}};
    json inf_retracted = inf;
    inf_retracted["retracted"] = true;
    const json read = {{"source", "manufacturerDatasheet"}, {"verification", "valuesReadFromSource"}};
    const json none = {{"source", "manufacturerParametric"}};
    CHECK(all_provenance_inferred_not_verified(env(json::array({inf, inf_retracted}))));
    CHECK_FALSE(all_provenance_inferred_not_verified(env(json::array({inf, read}))));
    CHECK_FALSE(all_provenance_inferred_not_verified(env(json::array({inf, none}))));
    CHECK_FALSE(all_provenance_inferred_not_verified(env(json::array())));
    CHECK_FALSE(all_provenance_inferred_not_verified(env(json(nullptr))));
}

TEST_CASE("crossref: an inferred-only substitute gets a caveat and no clean drop_in (ABT #2608)",
          "[crossref][provenance][abt2608]") {
    auto shard = build_mosfet_shard(fixtures() + "/qarlos_2608_mosfet_inferred_only.ndjson");
    const json orig = spec_by_mpn("mosfet", shard, "SQJ114ELP");
    const json inferred25 = spec_by_mpn("mosfet", shard, "BSC025N10NS6");
    const json inferred60 = spec_by_mpn("mosfet", shard, "BSC060N10NS6");
    const json verified = spec_by_mpn("mosfet", shard, "BSC070N10NS5");
    // Premise: the flag reaches the spec as crossref.js projects the browse row.
    REQUIRE(inferred25.at("provenance_inferred_only") == true);
    REQUIRE(inferred60.at("provenance_inferred_only") == true);
    REQUIRE(verified.at("provenance_inferred_only") == false);
    Options opt;
    opt.max_results = 10;
    const json r = cross_reference("mosfet", orig, json::array({inferred25, inferred60, verified}), opt);
    auto has_caveat = [](const json& c) {
        for (const auto& n : c.value("notes", json::array()))
            if (n.get<std::string>().find("inferred, not verified") != std::string::npos)
                return true;
        return false;
    };
    for (const char* m : {"BSC025N10NS6", "BSC060N10NS6"}) {
        const json& c = cand_by_mpn(r, m);
        INFO(c.dump());
        CHECK(param_verdict(c, "provenance") == "unverified");
        CHECK(c.value("grade", std::string()) != "drop_in");
        CHECK(c.value("status", std::string()) != "recommended");
        CHECK(has_caveat(c));
    }
    {
        const json& c = cand_by_mpn(r, "BSC070N10NS5");
        INFO(c.dump());
        CHECK(param_verdict(c, "provenance") == "");
        CHECK_FALSE(has_caveat(c));
    }
    // The cap itself: the inferred-only record as a candidate for an exact copy of itself. The
    // copy with the flag cleared is a clean drop_in (premise); with the flag it is not.
    json same = inferred25;
    same["_key"] = "COPY";
    same["mpn"] = "COPY";
    same["provenance_inferred_only"] = false;
    const json clean = cand_by_mpn(cross_reference("mosfet", inferred25, json::array({same}), opt), "COPY");
    INFO(clean.dump());
    REQUIRE(clean.value("grade", std::string()) == "drop_in");
    same["provenance_inferred_only"] = true;
    const json capped = cand_by_mpn(cross_reference("mosfet", inferred25, json::array({same}), opt), "COPY");
    INFO(capped.dump());
    CHECK(capped.value("grade", std::string()) == "minor_review");
    CHECK(param_verdict(capped, "provenance") == "unverified");
    CHECK(has_caveat(capped));
}


