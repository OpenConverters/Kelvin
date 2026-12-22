// ABT #3649, magnetics item (owner decisions 2026-12-21): the stated application of a magnetic
// (MAS magneticDatasheetPart.application: power / signalProcessing / interferenceSuppression,
// MAS 41f5ddc) and its self-resonant frequency. Every case runs on REAL catalogue records copied
// verbatim from TAS 52e4834 data/magnetics.ndjson into tests/fixtures (19 lines), extracted into a shard,
// browsed with its curves (the row the web receives), turned into the ranker spec the way
// web/src/crossref.js builds it, and ranked. The two data-error cases use in-test copies with only
// part.application changed.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "Index.hpp"
#include "TempDir.hpp"

using nlohmann::json;

namespace {
const char* kFixture = "qarlos_3649_magnetic_application.ndjson";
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

// web/src/crossref.js XREF magnetic spec(), application included (v32).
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
    s["application"] = raw(r, "application");
    for (const char* k : {"impedance_curve", "resistance_curve", "reactance_curve",
                          "dm_impedance_curve", "cm_insertion_loss_curve",
                          "dm_insertion_loss_curve"})
        s[k] = raw(r, k);
    s["impedance_spot"] = num_at(r, "impedance_spot");
    s["impedance_spot_freq"] = num_at(r, "impedance_spot_freq");
    return s;
}

// The fixture's records through the real shard builder and browse_rows. `patch` maps an MPN to a
// JSON merge patch applied to that record's datasheetInfo first (the in-test copies); an empty
// object leaves every record verbatim.
json rows(const json& patch = json::object()) {
    std::ifstream in(fixture(kFixture));
    const kelvin_test::TempDir dir;
    const std::string tmp = dir.file("qarlos_3649_magnetic.ndjson");
    std::ofstream out(tmp);
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        if (patch.empty()) {
            out << line << "\n";
            continue;
        }
        json rec = json::parse(line);
        json& mi = rec["magnetic"]["manufacturerInfo"];
        const std::string mpn = mi.at("reference");
        if (patch.contains(mpn)) mi["datasheetInfo"].merge_patch(patch[mpn]);
        out << rec.dump() << "\n";
    }
    out.close();
    json m = json::object();
    try {
        const json page = kelvin::browse::browse_rows(kelvin::build_magnetic_shard(tmp),
                                                      json{{"limit", 100}, {"curves", true}});
        for (const auto& r : page.at("rows")) m[r.at("mpn").get<std::string>()] = r;
    } catch (...) {
        std::remove(tmp.c_str());
        throw;
    }
    std::remove(tmp.c_str());
    return m;
}

json rank_specs(const json& o, const json& s) {
    const json r = kelvin::crossref::cross_reference("magnetic", o, json::array({s}));
    REQUIRE(r.at("candidates").size() == 1);
    return r["candidates"][0];
}
json rank(const json& rs, const char* o, const char* s) {
    return rank_specs(magnetic_spec(rs.at(o)), magnetic_spec(rs.at(s)));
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

TEST_CASE("ABT #3649: the row carries the stated application as the schema's enum",
          "[qarlos-3649][crossref][magnetic]") {
    const json rs = rows();
    REQUIRE(rs.size() == 19);
    CHECK(rs.at("LPS5010-471MRC").at("application") == "power");
    CHECK(rs.at("BWQC00322516100MH1").at("application") == "signalProcessing");
    // Vanguard states none: null, never one of the three.
    REQUIRE(rs.at("WW0805-470RKS").contains("application"));
    CHECK(rs.at("WW0805-470RKS").at("application").is_null());
}

TEST_CASE("ABT #3649: two different stated applications are major_review, not a gate",
          "[qarlos-3649][crossref][magnetic]") {
    const json rs = rows();
    // 10 uH: Murata LQH32CN100K53K (power, 1210) -> Pulse BWQC00322516100MH1 (signalProcessing,
    // 1210); Pulse BSCL00160808100K00 (signalProcessing, 0603) -> Murata LQM18FN100M00J (power,
    // 0603).
    for (const auto& [o, s] : {std::pair{"LQH32CN100K53K", "BWQC00322516100MH1"},
                               std::pair{"BSCL00160808100K00", "LQM18FN100M00J"}}) {
        const json c = rank(rs, o, s);
        INFO(o << " -> " << s << "\n" << c.dump(1));
        CHECK(c.at("status") != "no_substitute");
        CHECK(verdict_of(c, "application") == "warn");
        CHECK(c.at("grade") == "major_review");
        CHECK(c.at("status") != "recommended");
        CHECK(has_note(c, "application differs"));
    }
}

TEST_CASE("ABT #3649: an application stated by one record only is at most partial",
          "[qarlos-3649][crossref][magnetic]") {
    const json rs = rows();
    // The ticket pair: Vanguard WW0805-470RKS (no application) -> Coilcraft LPS5010-471MRC
    // (power); TDK NLV32T-101J-EF (none) -> Pulse BWQC00322520101K00 (signalProcessing), both
    // 100 uH 1210; and the original stating it, the substitute not: Wurth 7447840030
    // (signalProcessing) -> TDK MHQ1005P3N0CTD25 (none), both 3 nH 0402.
    for (const auto& [o, s] : {std::pair{"WW0805-470RKS", "LPS5010-471MRC"},
                               std::pair{"NLV32T-101J-EF", "BWQC00322520101K00"},
                               std::pair{"7447840030", "MHQ1005P3N0CTD25"}}) {
        const json c = rank(rs, o, s);
        INFO(o << " -> " << s << "\n" << c.dump(1));
        CHECK(verdict_of(c, "application") == "unverified");
        CHECK(c.at("status") != "recommended");
        CHECK(c.at("grade") != "drop_in");
        CHECK(c.at("direction") != "upgrade");
        CHECK(c.at("direction") != "equivalent");
        CHECK(has_note(c, "application stated by one record only"));
    }
}

TEST_CASE("ABT #3649: a drop-in pair loses drop_in when only one record states the application",
          "[qarlos-3649][crossref][magnetic]") {
    const json rs = rows();
    // Wurth 744383220047 (power) and 784383220047 (no application): 0.47 uH, the same size, level
    // on every other stated axis. Before ABT #3649 each was 'recommended' / drop_in / equivalent
    // for the other; the one-sided application holds both directions at partial / minor_review
    // with the direction unknown.
    for (const auto& [o, s] : {std::pair{"744383220047", "784383220047"},
                               std::pair{"784383220047", "744383220047"}}) {
        const json c = rank(rs, o, s);
        INFO(o << " -> " << s << "\n" << c.dump(1));
        CHECK(verdict_of(c, "application") == "unverified");
        CHECK(c.at("status") == "partial");
        CHECK(c.at("grade") == "minor_review");
        CHECK(c.at("direction") == "unknown");
        CHECK(has_note(c, "application stated by one record only"));
    }
}

TEST_CASE("ABT #3649: the same stated application changes nothing but a PASS row",
          "[qarlos-3649][crossref][magnetic]") {
    const json rs = rows();
    // Wurth 744760147A -> 744760147GA and Pulse BWQV00322520101J00 -> BWQC00322520101K00, each
    // pair signalProcessing on both records.
    for (const auto& [o, s] : {std::pair{"744760147A", "744760147GA"},
                               std::pair{"BWQV00322520101J00", "BWQC00322520101K00"}}) {
        json os = magnetic_spec(rs.at(o)), ss = magnetic_spec(rs.at(s));
        const json with = rank_specs(os, ss);
        os["application"] = nullptr;
        ss["application"] = nullptr;
        const json without = rank_specs(os, ss);
        INFO(o << " -> " << s << "\n" << with.dump(1));
        CHECK(verdict_of(with, "application") == "pass");
        CHECK(verdict_of(without, "application") == "");
        CHECK(with.at("status") == without.at("status"));
        CHECK(with.at("grade") == without.at("grade"));
        CHECK(with.at("direction") == without.at("direction"));
        CHECK(with.at("penalty") == without.at("penalty"));
    }
}

TEST_CASE("ABT #3649: an SRF stated by the substitute only is noted as unverified",
          "[qarlos-3649][crossref][magnetic]") {
    const json rs = rows();
    // Pulse BWQV00322520101J00 states no SRF; BWQC00322520101K00 states 10 MHz (both
    // signalProcessing, 100 uH 1210).
    const json c = rank(rs, "BWQV00322520101J00", "BWQC00322520101K00");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "srf") == "unverified");
    CHECK(has_note(c, "self-resonant frequency stated by one record only"));
}

// Item 3's other halves were already the rule before ABT #3649 (srf spec in CrossRefParams.hpp,
// owner 2026-11-09 / 2026-11-12: below 0.95x of the original warns, below 0.8x fails, counted as
// a worse axis; the original-only case is the magnetic_unweighed note). Guarded here on the
// owner's pairs; these checks pass with the #3649 change reverted, by design.
TEST_CASE("ABT #3649: an SRF below the original's is a worse axis; original-only is unverified",
          "[qarlos-3649-srf][crossref][magnetic]") {
    const json rs = rows();
    // Wurth 744765210A (1.3 GHz) -> 7447840210 (600 MHz, 0.46x): FAIL, counted behind.
    const json c = rank(rs, "744765210A", "7447840210");
    INFO(c.dump(1));
    CHECK(c.at("status") != "no_substitute");
    CHECK(verdict_of(c, "srf") == "fail");
    CHECK(c.at("grade") == "major_review");
    CHECK((c.at("direction") == "downgrade" || c.at("direction") == "mixed"));
    CHECK(has_note(c, "self-resonant frequency 600 MHz vs the original's 1300 MHz"));
    // Bourns SRR1210A-101M states 3 MHz, Pulse BPCI00121210101MA0 none (both 100 uH 12x12 mm,
    // no application on either; the substitute is level or better on every other stated axis,
    // so the pair survives and the SRF row is reached).
    const json u = rank(rs, "SRR1210A-101M", "BPCI00121210101MA0");
    INFO(u.dump(1));
    CHECK(u.at("status") != "no_substitute");
    CHECK(verdict_of(u, "srf") == "unverified");
    CHECK(verdict_of(u, "application") == "");
    CHECK(u.at("direction") == "unknown");
    CHECK(has_note(u, "the original states its srf"));
}

TEST_CASE("ABT #3649: an application outside the schema's enum is a data error",
          "[qarlos-3649][crossref][magnetic]") {
    // The extractor: an in-test copy of LPS5010-471MRC with part.application "rf" stops the
    // build; it is never mapped to one of the three.
    CHECK_THROWS(rows(json{{"LPS5010-471MRC", {{"part", {{"application", "rf"}}}}}}));
    CHECK_THROWS(rows(json{{"LPS5010-471MRC", {{"part", {{"application", true}}}}}}));
    // The ranker: a spec carrying a string outside the enum throws the same way.
    const json rs = rows();
    json o = magnetic_spec(rs.at("LQH32CN100K53K"));
    o["application"] = "rf";
    CHECK_THROWS_AS(rank_specs(o, magnetic_spec(rs.at("BWQC00322516100MH1"))),
                    std::invalid_argument);
}
