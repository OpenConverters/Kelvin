// Qarlos rounds 45-47, MOSFET / diode batch (wave 3). Real catalogue records, copied verbatim from
// the live data (TAS 53b1116, Kelvin public-data) into tests/fixtures/qarlos_3637_*.ndjson. Each is
// extracted into a shard, browsed (the row the web receives), turned into the ranker spec the way
// web/src/crossref.js builds it, and ranked.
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

// Rows keyed by MPN (each MPN appears once in the fixture).
template <class Shard>
json rows_by_mpn(const Shard& sh) {
    json m = json::object();
    const json b = kelvin::browse::browse_rows(sh, json{{"limit", 100}});
    for (const auto& r : b.at("rows")) m[r.at("mpn").get<std::string>()] = r;
    return m;
}

json only_candidate(const json& r) {
    REQUIRE(r.at("candidates").size() == 1);
    return r.at("candidates").at(0);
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

// ABT #3637. The gate drive when the ORIGINAL's record states no maximum Vgs(th) or no Vgs rating.
//   * BSZ0703LS states only a TYPICAL Vgs(th) of 1.7 V. NVMYS4D6N06CTWG (max 4 V) and
//     SUP90N06-6m0P (max 4.5 V) came back with vgs_threshold_max 'unverified' and no word.
//     A maximum above the original's typical proves nothing against its unstated maximum, so the
//     row stays UNVERIFIED; the note (lead rule R1) is what was missing.
//   * SiSS76LDN (max 1.6 V) for BSZ0703LS and NTD5C632NLT4G (max 2.1 V) for IPD100N06S4-03
//     (typical 3 V): a maximum below the original's typical is below its maximum too, an
//     established lower threshold: PASS, with the lower-threshold note.
//   * SiSS76LDN's gate is rated 12 V; BSZ0703LS states no rating. No row, no word before:
//     UNVERIFIED with a note naming the 12 V (R1).
//   * STB60NF06LT4 (max 2.5 V, Rds(on) stated at 10 V only) -> IPB029N06NF2S (max 3.3 V): the
//     gate_drive WARN stands; its note no longer calls 10 V "the original's own drive" (R4).
TEST_CASE("ABT #3637: gate threshold and gate rating stated by the substitute only",
          "[qarlos-3637][crossref][mosfet]") {
    const json rows =
        rows_by_mpn(kelvin::build_mosfet_shard(fixture("qarlos_3637_gate_drive.ndjson")));
    REQUIRE(rows.size() == 8);
    auto rank = [&](const char* o, const char* s) {
        return only_candidate(kelvin::crossref::cross_reference(
            "mosfet", mosfet_spec(rows.at(o)), json::array({mosfet_spec(rows.at(s))})));
    };
    // The premises, as the records state them.
    REQUIRE(rows.at("BSZ0703LS").at("vgs_threshold_max").is_null());
    REQUIRE(rows.at("BSZ0703LS").at("vgs_threshold_typ") == 1.7);
    REQUIRE(rows.at("BSZ0703LS").at("vgs_max").is_null());
    REQUIRE(rows.at("IPD100N06S4-03").at("vgs_threshold_max").is_null());
    REQUIRE(rows.at("IPD100N06S4-03").at("vgs_threshold_typ") == 3.0);
    REQUIRE(rows.at("NVMYS4D6N06CTWG").at("vgs_threshold_max") == 4.0);
    REQUIRE(rows.at("SUP90N06-6m0P").at("vgs_threshold_max") == 4.5);
    REQUIRE(rows.at("SiSS76LDN").at("vgs_threshold_max") == 1.6);
    REQUIRE(rows.at("SiSS76LDN").at("vgs_max") == 12.0);
    REQUIRE(rows.at("NTD5C632NLT4G").at("vgs_threshold_max") == 2.1);
    REQUIRE(rows.at("STB60NF06LT4").at("vgs_threshold_max") == 2.5);
    REQUIRE(rows.at("STB60NF06LT4").at("rds_on_vgs") == 10.0);
    REQUIRE(rows.at("IPB029N06NF2S").at("vgs_threshold_max") == 3.3);
    REQUIRE(rows.at("IPB029N06NF2S").at("rds_on_vgs") == 10.0);

    for (const char* sub : {"NVMYS4D6N06CTWG", "SUP90N06-6m0P"}) {
        const json c = rank("BSZ0703LS", sub);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "vgs_threshold_max") == "unverified");
        CHECK(has_note(c, "only a typical Vgs(th) of 1.7 V"));
    }
    {
        const json c = rank("BSZ0703LS", "SiSS76LDN");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "vgs_threshold_max") == "pass");
        CHECK(has_note(c, "lower gate threshold than the original"));
        CHECK(verdict_of(c, "vgs_max") == "unverified");
        CHECK(has_note(c, "maximum gate-source voltage is 12 V"));
    }
    {
        const json c = rank("IPD100N06S4-03", "NTD5C632NLT4G");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "vgs_threshold_max") == "pass");
        CHECK(has_note(c, "lower gate threshold than the original"));
    }
    {
        const json c = rank("STB60NF06LT4", "IPB029N06NF2S");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "gate_drive") == "warn");
        CHECK(has_note(c, "enhancement is not established"));
        CHECK_FALSE(has_note(c, "the original's own"));
    }
}
