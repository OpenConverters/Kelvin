// Qarlos rounds 40-42, MOSFET batch (Kelvin v27 49e5758). Real catalogue records, copied verbatim
// from the live data (tools/qarlos/bench/refresh-1203/public-data/mosfets.ndjson) into
// tests/fixtures/qarlos_3*.ndjson. Each is extracted into a shard, browsed (the row the web
// receives), turned into the ranker spec the way web/src/crossref.js builds it, and ranked.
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
    return s;
}

template <class Shard>
json rows_by_mpn(const Shard& sh) {
    json m = json::object();
    const json b = kelvin::browse::browse_rows(sh, json{{"limit", 100}});
    for (const auto& r : b.at("rows")) m[r.at("mpn").get<std::string>()] = r;
    return m;
}

const json& candidate(const json& result, const std::string& mpn) {
    for (const auto& c : result.at("candidates"))
        if (c.value("mpn", "") == mpn) return c;
    throw std::runtime_error("candidate not ranked: " + mpn);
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

// ABT #3069 / #3190. The MOSFET row carried Rth(j-c) but no ranker row compared it: IXFT86N30T
// (0.145 K/W) took IPDQ60R025CFD7 (0.28 K/W, 1.9x) with no verdict or note, and FQA11N90-F109
// (no Rth(j-c) on record) took the isolated TO-220FP IXFP14N85XM (3.3 K/W) with no thermal word.
// Lead rule R1 (2026-12-08): a stated secondary field is compared in its natural direction —
// worse = WARN with a note naming both values, one side stated = UNVERIFIED with a note.
TEST_CASE("ABT #3069 / #3190: MOSFET Rth(j-c) is compared, higher WARNs, one side unverified",
          "[qarlos-3069][crossref][mosfet]") {
    const json rows = rows_by_mpn(kelvin::build_mosfet_shard(fixture("qarlos_3069_rth_jc.ndjson")));
    REQUIRE(rows.size() == 4);
    REQUIRE(rows.at("IXFT86N30T").at("rth_jc").get<double>() == 0.145);
    REQUIRE(rows.at("IPDQ60R025CFD7").at("rth_jc").get<double>() == 0.28);
    REQUIRE(rows.at("FQA11N90-F109").at("rth_jc").is_null());
    REQUIRE(rows.at("IXFP14N85XM").at("rth_jc").get<double>() == 3.3);

    SECTION("both stated, the substitute's higher: WARN with both values") {
        const json r = kelvin::crossref::cross_reference(
            "mosfet", mosfet_spec(rows.at("IXFT86N30T")),
            json::array({mosfet_spec(rows.at("IPDQ60R025CFD7"))}));
        const json& c = candidate(r, "IPDQ60R025CFD7");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "rth_jc") == "warn");
        CHECK(has_note(c, "Rth(j-c) 0.28 K/W against the original's 0.145 K/W"));
        CHECK(c.value("direction", "") != "upgrade");
    }
    SECTION("the reverse swap (lower Rth(j-c)) passes with no note") {
        const json r = kelvin::crossref::cross_reference(
            "mosfet", mosfet_spec(rows.at("IPDQ60R025CFD7")),
            json::array({mosfet_spec(rows.at("IXFT86N30T"))}));
        const json& c = candidate(r, "IXFT86N30T");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "rth_jc") == "pass");
        CHECK_FALSE(has_note(c, "Rth(j-c)"));
    }
    SECTION("stated by the substitute only: UNVERIFIED, the note names its value") {
        const json r = kelvin::crossref::cross_reference(
            "mosfet", mosfet_spec(rows.at("FQA11N90-F109")),
            json::array({mosfet_spec(rows.at("IXFP14N85XM"))}));
        const json& c = candidate(r, "IXFP14N85XM");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "rth_jc") == "unverified");
        CHECK(has_note(c, "stated by the substitute only (3.3 K/W)"));
    }
}

// ABT #3100 / #3221. Qg grows with the gate voltage it is charged to, and the row carries the Vgs
// a record states its Qg at (qg_vgs, electrical.totalGateChargeVgs). TK100E06N1 (140 nC, no Vgs
// on record) passed IRLB3036's 91 nC, a 4.5 V figure (#3100); IRF7749L1 (183 nC at 10 V) passed
// SiDR626LDP's 41 nC, stated at no Vgs (#3221). Lead rule 2026-12-08: unverified when the bases
// differ or one is unstated; both unstated keeps the as-stated compare.
TEST_CASE("ABT #3100 / #3221: Qg is compared only on a common gate-voltage basis",
          "[qarlos-3100][crossref][mosfet]") {
    const json rows =
        rows_by_mpn(kelvin::build_mosfet_shard(fixture("qarlos_3100_qg_basis.ndjson")));
    REQUIRE(rows.size() == 5);
    REQUIRE(rows.at("TK100E06N1").at("qg_vgs").is_null());
    REQUIRE(rows.at("IRLB3036").at("qg_vgs").get<double>() == 4.5);
    REQUIRE(rows.at("IRF7749L1").at("qg_vgs").get<double>() == 10.0);
    REQUIRE(rows.at("SiDR626LDP").at("qg_vgs").is_null());
    REQUIRE(rows.at("IAUC120N06S5N015").at("qg_vgs").get<double>() == 10.0);
    auto rank = [&](const char* o, const char* s) {
        const json r = kelvin::crossref::cross_reference(
            "mosfet", mosfet_spec(rows.at(o)), json::array({mosfet_spec(rows.at(s))}));
        return candidate(r, s);
    };

    SECTION("#3100: original at no stated Vgs, substitute at 4.5 V -> unverified") {
        const json c = rank("TK100E06N1", "IRLB3036");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "qg") == "unverified");
        CHECK(verdict_of(c, "qg_basis") == "unverified");
        CHECK(has_note(c, "original 140 nC at no stated Vgs, substitute 91 nC at Vgs 4.5 V"));
    }
    SECTION("#3221: original at 10 V, substitute at no stated Vgs -> unverified") {
        const json c = rank("IRF7749L1", "SiDR626LDP");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "qg") == "unverified");
        CHECK(verdict_of(c, "qg_basis") == "unverified");
        CHECK(has_note(c, "original 183 nC at Vgs 10 V, substitute 41 nC at no stated Vgs"));
    }
    SECTION("both at 10 V: compared as stated, no basis row") {
        const json c = rank("IRF7749L1", "IAUC120N06S5N015");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "qg") == "pass");
        CHECK(verdict_of(c, "qg_basis") == "");
    }
    SECTION("neither states a Vgs: compared as stated, as before") {
        const json c = rank("TK100E06N1", "SiDR626LDP");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "qg") == "pass");
        CHECK(verdict_of(c, "qg_basis") == "");
    }
}

// ABT #3133 / #3250. Body-diode reverse recovery: 2,022 MOSFET records state Qrr
// (electrical.reverseRecoveryCharge) and 1,616 trr, but no row carried them, so a fast-body-diode
// original (IPP65R060CFD7, CFD7, Qrr 520 nC) took a standard superjunction part (IPP60R060C7,
// Qrr 5.3 uC) with no word. Lead rule R1 (2026-12-08): compared in its natural direction, a
// higher value WARNs with both values, one side stated -> UNVERIFIED with a note, neither side ->
// no row. A GaN part's stated Qrr of 0 is a value, not an absence. The ticket pairs themselves
// (STB37N60DM2AG -> IPB60R099CPA, IPB65R230CFD7A -> FCB199N65S3) state no recovery figure on
// either side: no row, by R1 — that gap is the catalogue's (R6).
TEST_CASE("ABT #3133 / #3250: MOSFET body-diode Qrr / trr are compared when stated",
          "[qarlos-3133][crossref][mosfet]") {
    const json rows =
        rows_by_mpn(kelvin::build_mosfet_shard(fixture("qarlos_3133_body_diode.ndjson")));
    REQUIRE(rows.size() == 10);
    REQUIRE(rows.at("IPP65R060CFD7").at("qrr").get<double>() == 5.2e-07);
    REQUIRE(rows.at("IPP60R060C7").at("qrr").get<double>() == 5.3e-06);
    REQUIRE(rows.at("IGT60R070D1").at("qrr").get<double>() == 0.0);
    REQUIRE(rows.at("IMW65R048M1H").at("trr").get<double>() == 2.2e-08);
    REQUIRE(rows.at("STB37N60DM2AG").at("qrr").is_null());
    auto rank = [&](const char* o, const char* s) {
        const json r = kelvin::crossref::cross_reference(
            "mosfet", mosfet_spec(rows.at(o)), json::array({mosfet_spec(rows.at(s))}));
        return candidate(r, s);
    };

    SECTION("fast-diode original, standard-diode substitute: Qrr WARN with both values") {
        const json c = rank("IPP65R060CFD7", "IPP60R060C7");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "qrr") == "warn");
        CHECK(has_note(c, "reverse-recovery charge Qrr 5300 nC against the original's 520 nC"));
        CHECK(c.value("direction", "") != "upgrade");
    }
    SECTION("a GaN original's stated Qrr of 0 is compared, not dropped") {
        const json c = rank("IGT60R070D1", "IPW65R019CFD7");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "qrr") == "warn");
        CHECK(has_note(c, "Qrr 1400 nC against the original's 0 nC"));
    }
    SECTION("trr: a slower substitute WARNs") {
        const json c = rank("IMW65R048M1H", "SCTW35N65G2V");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "trr") == "warn");
        CHECK(has_note(c, "reverse-recovery time trr 28 ns against the original's 22 ns"));
    }
    SECTION("the reverse swap passes with no recovery note") {
        const json c = rank("IPP60R060C7", "IPP65R060CFD7");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "qrr") == "pass");
        CHECK_FALSE(has_note(c, "reverse-recovery"));
    }
    SECTION("stated by the original only: UNVERIFIED with the original's value") {
        const json c = rank("IPP65R060CFD7", "FCB199N65S3");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "qrr") == "unverified");
        CHECK(has_note(c, "Qrr stated by the original only (520 nC)"));
    }
    SECTION("the ticket pairs state no recovery figure on either side: no row") {
        for (const auto& [o, s] : {std::pair<const char*, const char*>{"STB37N60DM2AG",
                                                                      "IPB60R099CPA"},
                                   {"IPB65R230CFD7A", "FCB199N65S3"}}) {
            const json c = rank(o, s);
            INFO(c.dump(1));
            CHECK(verdict_of(c, "qrr") == "");
            CHECK(verdict_of(c, "trr") == "");
        }
    }
}

