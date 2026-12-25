// The r50/r51 fix wave, semiconductor batch (IGBT and varistor part, 2026-12-25). Real catalogue
// records, copied verbatim from TAS 179d9a8 into tests/fixtures/w7_<id>_*.ndjson, extracted by the
// real shard builder, read back through browse_rows (the row the web receives), turned into the
// ranker spec the way web/src/crossref.js builds it, and ranked. Where a test needs a value no
// record states yet, the record is copied in the test with ONLY that field added (named there).
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "Index.hpp"
#include "TempDir.hpp"

using nlohmann::json;

namespace {
std::string fixture(const char* f) { return std::string(KELVIN_TEST_DIR) + "/fixtures/" + f; }

json nz(const json& v) { return v.is_number() && v.get<double>() > 0 ? v : json(nullptr); }
json num_at(const json& r, const char* k) { return r.contains(k) ? nz(r[k]) : json(nullptr); }
json raw(const json& r, const char* k) {
    return r.contains(k) && !r[k].is_null() ? r[k] : json(nullptr);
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

// web/src/crossref.js XREF igbt spec().
json igbt_spec(const json& r) {
    json s = base(r);
    s["vces"] = num_at(r, "vces_rated");
    s["ic"] = num_at(r, "ic_continuous");
    s["vce_sat"] = num_at(r, "vce_sat");
    s["vce_sat_ic"] = num_at(r, "vce_sat_ic");
    s["technology"] = r.value("technology", "");
    s["rth_jc"] = num_at(r, "rth_jc");
    s["eoff"] = num_at(r, "eoff");
    s["short_circuit_time"] = num_at(r, "short_circuit_time");
    s["gate_voltage_max"] = num_at(r, "gate_voltage_max");  // ABT #4011
    s["qg"] = num_at(r, "qg");                              // ABT #4011
    s["eon"] = num_at(r, "eon");                            // ABT #4011
    s["anti_parallel_diode"] = r.value("anti_parallel_diode_stated", false)
                                   ? json(r.at("anti_parallel_diode").get<bool>())
                                   : json(nullptr);
    s["isolated_package"] = r.value("isolated_package_stated", false)  // ABT #3245
                                ? json(r.at("isolated_package").get<bool>())
                                : json(nullptr);
    s["isolation_voltage"] = num_at(r, "isolation_voltage");  // ABT #3245
    s["clamp_voltage"] = num_at(r, "clamp_voltage");  // ABT #3641
    s["ic_points_tc"] = raw(r, "ic_points_tc");
    s["ic_points_a"] = raw(r, "ic_points_a");
    s["tj_max"] = raw(r, "tj_max");
    return s;
}

// The fixture's records through the real shard builder and browse_rows. `patch` maps an MPN to a
// JSON merge patch applied to that record's datasheetInfo first (the in-test copies); an empty
// object leaves every record verbatim.
json rows(const char* file, size_t n, const json& patch = json::object()) {
    std::ifstream in(fixture(file));
    const kelvin_test::TempDir dir;
    const std::string tmp = dir.file(file);
    std::ofstream out(tmp);
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        json rec = json::parse(line);
        json& mi = rec["semiconductor"]["igbt"]["manufacturerInfo"];
        const std::string mpn = mi.at("reference");
        if (patch.contains(mpn)) mi["datasheetInfo"].merge_patch(patch[mpn]);
        out << rec.dump() << "\n";
    }
    out.close();
    json m = json::object();
    const json page =
        kelvin::browse::browse_rows(kelvin::build_igbt_shard(tmp), json{{"limit", 100}});
    for (const auto& r : page.at("rows")) m[r.at("mpn").get<std::string>()] = r;
    std::remove(tmp.c_str());
    REQUIRE(m.size() == n);
    return m;
}

json rank(const json& rs, const char* o, const char* s) {
    const json r = kelvin::crossref::cross_reference("igbt", igbt_spec(rs.at(o)),
                                                     json::array({igbt_spec(rs.at(s))}));
    REQUIRE(r.at("candidates").size() == 1);
    return r["candidates"][0];
}
// web/src/crossref.js XREF varistor spec().
json varistor_spec(const json& r) {
    json s = base(r);
    s["value_si"] = num_at(r, "varistor_voltage");
    s["clamping_voltage"] = num_at(r, "clamping_voltage");
    s["peak_surge_current"] = num_at(r, "peak_surge_current");
    s["max_continuous_dc_voltage"] = num_at(r, "max_continuous_dc_voltage");
    s["capacitance"] = num_at(r, "capacitance");
    s["max_continuous_ac_voltage"] = num_at(r, "max_continuous_ac_voltage");
    s["energy_absorption"] = num_at(r, "energy_absorption");
    s["surge_waveform"] = r.value("surge_waveform", "");
    s["clamping_current"] = num_at(r, "clamping_current");
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["technology"] = r.value("technology", "");
    return s;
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

// ABT #4011 (Qarlos r50/r51; rule R1, 2026-12-08). The three fields were never extracted, so on
// the old code each named row is missing (verdict "") and nothing is said.
TEST_CASE("ABT #4011: an IGBT's gate voltage rating, gate charge and turn-on energy are compared",
          "[w7][abt-4011][crossref][igbt]") {
    const json rs = rows("w7_4011_igbt_gate_eon.ndjson", 8);
    // Premise: the figures as the records state them.
    REQUIRE(rs.at("AOB15B65M1").at("gate_voltage_max") == 30.0);
    REQUIRE(rs.at("IXYA15N65C3D1").at("gate_voltage_max") == 20.0);
    REQUIRE(rs.at("IXYA15N65C3D1").at("eon").is_null());
    REQUIRE(rs.at("STGP20NC60V").at("gate_voltage_max").is_null());
    REQUIRE(rs.at("FGH40N60UFDTU").at("qg").is_null());
    {  // 30 V -> 20 V: WARN and a note with both; the lower Qg (19 nC against 32 nC) passes.
        const json c = rank(rs, "AOB15B65M1", "IXYA15N65C3D1");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "gate_voltage_max") == "warn");
        CHECK(verdict_of(c, "qg") == "pass");
        CHECK(verdict_of(c, "eon").empty());  // stated by neither: no row
        CHECK(has_note(c, "lower maximum gate-emitter voltage 20 V against the original's 30 V"));
        CHECK(c.at("grade") != "drop_in");
    }
    {  // 30 V -> 20 V, 104 nC -> 385 nC, Eon stated by the substitute only (2.85 mJ).
        const json c = rank(rs, "RGTV00TS65GC11", "FGH75T65UPD");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "gate_voltage_max") == "warn");
        CHECK(verdict_of(c, "qg") == "warn");
        CHECK(verdict_of(c, "eon") == "unverified");
        CHECK(has_note(c, "higher total gate charge Qg 385 nC against the original's 104 nC"));
        CHECK(has_note(c, "turn-on energy Eon stated by the substitute only (2.85 mJ)"));
        CHECK(c.at("grade") != "drop_in");
    }
    {  // 0.22 mJ -> 1.2 mJ, 100 nC -> 310 nC; far above the original's, still WARN, never FAIL.
        const json c = rank(rs, "STGP20NC60V", "IGP50N60T");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "eon") == "warn");
        CHECK(verdict_of(c, "qg") == "warn");
        CHECK(verdict_of(c, "gate_voltage_max") == "unverified");
        CHECK(has_note(c, "higher turn-on energy Eon 1.2 mJ against the original's 0.22 mJ"));
        CHECK(has_note(c, "maximum gate-emitter voltage stated by the substitute only (20 V)"));
        CHECK(c.at("grade") != "drop_in");
        const json back = rank(rs, "IGP50N60T", "STGP20NC60V");
        INFO(back.dump(1));
        CHECK(verdict_of(back, "eon") == "pass");
        CHECK(has_note(back, "maximum gate-emitter voltage stated by the original only (20 V)"));
    }
    {  // Stated by neither record: no row, no note.
        const json c = rank(rs, "STGFW35HF60W", "FGH40N60UFDTU");
        INFO(c.dump(1));
        for (const char* k : {"gate_voltage_max", "qg", "eon"})
            CHECK(verdict_of(c, k).empty());
        CHECK_FALSE(has_note(c, "gate charge"));
    }
}

// ABT #3245 (Qarlos r40-r50). Isolated i4-PAK / ISOPLUS247 originals took TO-247 parts with only a
// land-pattern note: the flag was never extracted, so on the old code the row is missing. No
// record states isolatedPackage false yet; those copies add ONLY that field.
TEST_CASE("ABT #3245: an IGBT's isolated mounting tab is compared",
          "[w7][abt-3245][crossref][igbt]") {
    const char* file = "w7_3245_igbt_isolated.ndjson";
    {  // The two reported pairs, verbatim: the original states it, the substitute does not.
        const json rs = rows(file, 7);
        REQUIRE(rs.at("IXYF30N170CV1").at("isolated_package") == true);
        REQUIRE(rs.at("IXYF30N170CV1").at("isolation_voltage") == 2500.0);
        REQUIRE(rs.at("IXYH10N170CV1").at("isolated_package_stated") == false);
        for (const auto& [o, s] : {std::pair{"IXYF30N170CV1", "IXYH10N170CV1"},
                                   std::pair{"IXXR100N60B3H1", "IXXH60N65B4"}}) {
            const json c = rank(rs, o, s);
            INFO(c.dump(1));
            CHECK(verdict_of(c, "isolated_package") == "unverified");
            CHECK(verdict_of(c, "isolation_voltage").empty());
            CHECK(has_note(c, "isolated from the collector (2500 Vrms); the substitute's record "
                              "does not say"));
            CHECK(c.at("status") != "recommended");
            CHECK(c.at("grade") != "drop_in");
            CHECK(c.at("direction") != "upgrade");
            CHECK(c.at("direction") != "equivalent");
        }
        // The other way round: the substitute's flag alone is unverified too.
        const json back = rank(rs, "IXXH60N65B4", "IXXR100N60B3H1");
        INFO(back.dump(1));
        CHECK(verdict_of(back, "isolated_package") == "unverified");
        CHECK(has_note(back, "the original's record does not say"));
        // Neither states it: no row, no note.
        const json none = rank(rs, "IXXH60N65B4", "IXYH10N170CV1");
        INFO(none.dump(1));
        CHECK(verdict_of(none, "isolated_package").empty());
        CHECK_FALSE(has_note(none, "mounting tab"));
        // Both isolated, 4000 V -> 3000 V: WARN and a note; the other way round passes.
        const json low = rank(rs, "IXGF20N300", "IXBF32N300");
        INFO(low.dump(1));
        CHECK(verdict_of(low, "isolated_package") == "pass");
        CHECK(verdict_of(low, "isolation_voltage") == "warn");
        CHECK(has_note(low, "3000 Vrms against the original's 4000 Vrms"));
        CHECK(verdict_of(rank(rs, "IXBF32N300", "IXGF20N300"), "isolation_voltage") == "pass");
        // Both isolated, the voltage on one record only: unverified with a note.
        const json one = rank(rs, "IKA15N60T", "IXXR100N60B3H1");
        INFO(one.dump(1));
        CHECK(verdict_of(one, "isolated_package") == "pass");
        CHECK(verdict_of(one, "isolation_voltage") == "unverified");
        CHECK(has_note(one, "stated by the substitute only (2500 Vrms)"));
    }
    {  // The substitute states it is NOT isolated: FAIL, at best major_review.
        const json rs = rows(file, 7, {{"IXYH10N170CV1", {{"part", {{"isolatedPackage", false}}}}}});
        const json c = rank(rs, "IXYF30N170CV1", "IXYH10N170CV1");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "isolated_package") == "fail");
        CHECK(has_note(c, "the heatsink would sit at the collector potential"));
        CHECK(c.at("grade") != "drop_in");
        CHECK(c.at("grade") != "minor_review");
        // A non-isolated original asks for nothing: an isolated substitute passes.
        CHECK(verdict_of(rank(rs, "IXYH10N170CV1", "IXYF30N170CV1"), "isolated_package") == "pass");
    }
}

// ABT #3641 (Qarlos r45-r50). The clamp voltage was never extracted. No TAS record states it yet
// (0 of 2,200 on 179d9a8), so the verbatim pair must stay silent on it; the in-test copies add
// ONLY electrical.collectorEmitterClampVoltage. 390 V is the typical clamp the ticket quotes for
// STGB18N40LZ; the substitute's 390 / 430 V are in-test probes, not datasheet values.
TEST_CASE("ABT #3641: an ignition IGBT's built-in clamp is compared",
          "[w7][abt-3641][crossref][igbt]") {
    const char* file = "w7_3641_igbt_clamp.ndjson";
    const char *o = "STGB18N40LZ-1", *s = "AUIRGSL30B60K";
    auto clamp = [](double v) {
        return json{{"electrical", {{"collectorEmitterClampVoltage", v}}}};
    };
    {  // Verbatim: stated by neither.
        const json rs = rows(file, 2);
        REQUIRE(rs.at(o).at("clamp_voltage").is_null());
        const json c = rank(rs, o, s);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "clamp_voltage").empty());
        CHECK_FALSE(has_note(c, "built-in clamp"));
    }
    {  // The original clamped, the substitute states no clamp: never a drop-in.
        const json rs = rows(file, 2, {{o, clamp(390.0)}});
        REQUIRE(rs.at(o).at("clamp_voltage") == 390.0);
        const json c = rank(rs, o, s);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "clamp_voltage") == "unverified");
        CHECK(has_note(c, "the substitute's record states no built-in clamp"));
        CHECK(c.at("status") != "recommended");
        CHECK(c.at("grade") != "drop_in");
        CHECK(c.at("direction") != "upgrade");
        CHECK(c.at("direction") != "equivalent");
    }
    {  // The substitute only: unverified with a note.
        const json c = rank(rows(file, 2, {{s, clamp(390.0)}}), o, s);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "clamp_voltage") == "unverified");
        CHECK(has_note(c, "the original's record states no built-in clamp"));
    }
    {  // Both clamped: the same voltage passes in silence, another one WARNs with both values.
        const json same = rank(rows(file, 2, {{o, clamp(390.0)}, {s, clamp(390.0)}}), o, s);
        INFO(same.dump(1));
        CHECK(verdict_of(same, "clamp_voltage") == "pass");
        const json diff = rank(rows(file, 2, {{o, clamp(390.0)}, {s, clamp(430.0)}}), o, s);
        INFO(diff.dump(1));
        CHECK(verdict_of(diff, "clamp_voltage") == "warn");
        CHECK(has_note(diff, "clamp at 430 V against the original's 390 V"));
    }
}

// ABT #4028, clamping voltage (decision 2026-12-24, option 1). On the old code every pair with
// different test currents was unverified, whatever the two stated points prove.
TEST_CASE("ABT #4028: two varistor clamping points that settle the comparison are graded",
          "[w7][abt-4028][crossref][varistor]") {
    json rs = json::object();
    const json page = kelvin::browse::browse_rows(
        kelvin::build_varistor_shard(fixture("w7_4028_varistor_clamp.ndjson")),
        json{{"limit", 100}});
    for (const auto& r : page.at("rows")) rs[r.at("mpn").get<std::string>()] = r;
    REQUIRE(rs.size() == 4);
    auto rank_v = [&](const char* o, const char* s) {
        const json r = kelvin::crossref::cross_reference(
            "varistor", varistor_spec(rs.at(o)), json::array({varistor_spec(rs.at(s))}));
        REQUIRE(r.at("candidates").size() == 1);
        return r["candidates"][0];
    };
    {  // 175 V at 5 A -> 165 V at 10 A: lower at a higher current, proven no worse.
        const json c = rank_v("820556001", "ERZV07D101");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "clamping_voltage") == "pass");
        CHECK(verdict_of(c, "clamping_voltage_basis").empty());
        CHECK(has_note(c, "175 V at 5 A on the original, 165 V at 10 A on the substitute"));
        CHECK_FALSE(has_note(c, "not comparable"));
    }
    {  // 165 V at 10 A -> 175 V at 5 A: higher at a lower current. WARN, not the table's FAIL
       // beyond 1.05x, because the size of the gap at 10 A is not on record.
        const json c = rank_v("ERZV07D101", "820556001");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "clamping_voltage") == "warn");
        CHECK(verdict_of(c, "clamping_voltage_basis").empty());
        CHECK(has_note(c, "already higher at a lower current"));
        CHECK(c.at("direction") != "upgrade");
        CHECK(c.at("direction") != "equivalent");
        CHECK(c.at("grade") != "drop_in");
    }
    {  // The same voltage at a higher current is proven no worse too: 1120 V at 5 A -> at 300 A.
        const json c = rank_v("V680ZA05PX2855", "ZOVS420K40E");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "clamping_voltage") == "pass");
    }
}
