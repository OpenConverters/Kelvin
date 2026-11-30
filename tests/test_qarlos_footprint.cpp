// Footprint / package / dimension fixes from the Qarlos audit of 2026-11-30 (ABT #2651, #2667,
// #2673, #2677, #2680, #2682). Every case runs on REAL catalogue records, copied verbatim from
// the live data into tests/fixtures/qarlos_26xx_*.ndjson: extracted into a shard, written and
// read back (the shard format), browsed (the row the web receives), turned into the ranker spec
// the way web/src/crossref.js builds it, and ranked.
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <string>

#include <unistd.h>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "Index.hpp"

using nlohmann::json;

namespace {
std::string fixture_path(const std::string& f) {
    return std::string(KELVIN_TEST_DIR) + "/fixtures/" + f;
}
std::string tmp_path(const std::string& f) {
    return (std::filesystem::temp_directory_path() /
            (std::to_string(static_cast<long>(::getpid())) + "_" + f))
        .string();
}

json nz(const json& v) { return v.is_number() && v.get<double>() > 0 ? v : json(nullptr); }
json raw(const json& r, const char* k) {
    return r.contains(k) && !r[k].is_null() ? r[k] : json(nullptr);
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
    s["srf"] = num_at(r, "srf");
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["tolerance_minus_pct"] = raw(r, "inductance_tol_minus_pct");
    s["tolerance_plus_pct"] = raw(r, "inductance_tol_plus_pct");
    return s;
}

// mpn -> browse row, from a shard written to disk and read back.
template <class Build, class Read>
std::map<std::string, json> rows_of(const std::string& fixture, Build build, Read read) {
    const std::string out = tmp_path("kelvin_test_fp_" + fixture + ".kidx");
    kelvin::write_shard(out, build(fixture_path(fixture)));
    const auto sh = read(out);
    std::map<std::string, json> m;
    const json b = kelvin::browse::browse_rows(sh, json{{"limit", 200}, {"curves", true}});
    for (const auto& r : b.at("rows")) m[r.at("mpn").get<std::string>()] = r;
    return m;
}
const json& row(const std::map<std::string, json>& rows, const std::string& mpn) {
    auto it = rows.find(mpn);
    if (it == rows.end()) throw std::runtime_error("fixture row missing: " + mpn);
    return it->second;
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
bool near(const json& v, double x) { return v.is_number() && std::fabs(v.get<double>() - x) < 1e-9; }
}  // namespace

// ABT #2651: an axial magnetic body (a stated diameter and length, no height, the length the
// longer) lies on the board — the #2032 resistor rule, which the magnetic extractor never
// applied. Verbatim records: tests/fixtures/qarlos_2651_magnetic_axial.ndjson.
TEST_CASE("ABT #2651: an axial magnetic's length is its land length, its diameter W and H",
          "[qarlos][views][magnetic][footprint][abt2651]") {
    const auto rows = rows_of("qarlos_2651_magnetic_axial.ndjson",
                              [](const std::string& p) { return kelvin::build_magnetic_shard(p); },
                              [](const std::string& p) { return kelvin::read_magnetic_shard(p); });
    // The three TDK B82144 axial chokes: diameter 6.5 mm, length 9.2 mm, no height on record.
    for (const char* mpn : {"B82144B1685J000", "B82144F1685J000", "B82144F1685J009"}) {
        INFO(mpn);
        const json& r = row(rows, mpn);
        CHECK(near(r["lengthM"], 0.0092));
        CHECK(near(r["widthM"], 0.0065));
        CHECK(near(r["heightM"], 0.0065));
    }
    // Upright bodies keep the can fold: a ring core shorter than it is wide (KEMET ESD-SR-S47M,
    // diameter 53, length 19 mm) rests on its face, and a body stating its height (Würth
    // 7447462010, diameter 6, height 8.5 mm) stands as stated.
    {
        const json& ring = row(rows, "ESD-SR-S47M");
        CHECK(near(ring["lengthM"], 0.053));
        CHECK(near(ring["widthM"], 0.053));
        CHECK(near(ring["heightM"], 0.019));
        const json& drum = row(rows, "7447462010");
        CHECK(near(drum["lengthM"], 0.006));
        CHECK(near(drum["widthM"], 0.006));
        CHECK(near(drum["heightM"], 0.0085));
    }
    // The reported row: XT34058 (no land on record) against B82144B1685J000 — the note names
    // the substitute's real 9.2 x 6.5 mm land, not the end face.
    const json orig = magnetic_spec(row(rows, "XT34058"));
    const json sub = magnetic_spec(row(rows, "B82144B1685J000"));
    const json r = kelvin::crossref::cross_reference("magnetic", orig, json::array({sub}));
    const json* c = cand(r, "B82144B1685J000");
    REQUIRE(c != nullptr);
    CHECK(has_note(*c, "this substitute is 9.2 x 6.5 mm"));
    CHECK_FALSE(has_note(*c, "6.5 x 6.5 mm"));
}
