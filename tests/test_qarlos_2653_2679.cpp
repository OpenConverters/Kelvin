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

