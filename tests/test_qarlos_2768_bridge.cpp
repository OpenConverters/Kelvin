// ABT #2768 (owner decision 2026-12-03): a bridge rectifier's rated output current. TAS 533b921
// (ABT #2709, SAS fc2d13a) tagged 729 bridge records part.internalConnection 'bridge' and moved
// their printed current from electrical.forwardCurrent to electrical.rectifiedOutputCurrent (the
// whole bridge's average OUTPUT current, not per diode), so extract_diode, which required a
// forwardCurrent of every rectifier, read none of them. Owner: "Kelvin reads
// rectifiedOutputCurrent as a bridge's current rating, graded bridge-vs-bridge only (a bridge
// never compared per-diode to a single diode)."
//
// Real catalogue records, copied verbatim from the live data (TAS b0a1833 public diodes.ndjson)
// into tests/fixtures/qarlos_bridge_rectifier.ndjson: Vishay GBU6K (800 V, 6 A bridge), GBU8K
// (800 V, 8 A), GBU4K (800 V, 4 A) and the single 800 V 8 A rectifier VS-8EWS08S-M3. Each is
// extracted into a shard, written and read back (the shard format), browsed (the row the web
// receives), turned into the ranker spec the way web/src/crossref.js builds it, and ranked.
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>

#include <unistd.h>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "Index.hpp"
#include "Views.hpp"

using nlohmann::json;

namespace {
std::string fixture_path(const char* f) { return std::string(KELVIN_TEST_DIR) + "/fixtures/" + f; }
std::string tmp_path(const char* f) {
    return (std::filesystem::temp_directory_path() /
            (std::to_string(static_cast<long>(::getpid())) + "_" + f))
        .string();
}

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

// web/src/crossref.js XREF diode spec().
json diode_spec(const json& r) {
    json s = base(r);
    s["vrrm"] = num_at(r, "vrrm_rated");
    s["if_avg"] = num_at(r, "if_avg_rated");
    s["vf"] = num_at(r, "vf_typ");
    s["power_dissipation"] = num_at(r, "power_dissipation");
    s["qrr"] = raw(r, "qrr");
    s["trr"] = raw(r, "trr");
    s["technology"] = r.value("technology", "");
    s["die_configuration"] = str_or_null(r, "die_configuration");
    s["internal_connection"] = str_or_null(r, "internal_connection");
    s["number_of_elements"] = num_at(r, "number_of_elements");
    s["vz_min_V"] = num_at(r, "vz_min");
    s["vz_max_V"] = num_at(r, "vz_max");
    s["vz_tolerance_pct"] = r.contains("vz_tolerance") && r["vz_tolerance"].is_number()
                                ? json(r["vz_tolerance"].get<double>() * 100)
                                : json(nullptr);
    for (const char* k : {"clamping_voltage", "clamping_current", "peak_pulse_power",
                          "peak_pulse_current", "junction_capacitance"})
        s[k] = num_at(r, k);
    s["junction_capacitance_vr"] = raw(r, "junction_capacitance_vr");
    s["vf_test_current"] = num_at(r, "vf_test_current");
    for (const char* k : {"vf_curve", "ir_curve", "cj_curve"}) s[k] = raw(r, k);
    for (const char* k : {"clamping_waveform", "peak_pulse_power_waveform",
                          "peak_pulse_current_waveform"})
        s[k] = r.value(k, "");
    s["tvs_polarity"] = str_or_null(r, "tvs_polarity");
    s["vz_test_current"] = num_at(r, "vz_test_current");
    s["surge_current"] = num_at(r, "surge_current");
    s["rectified_output_current"] = num_at(r, "rectified_output_current");  // v27
    s["tj_max"] = raw(r, "tj_max");
    s["qualification"] = r.value("qualification", "");
    return s;
}

// mpn -> browse row, from a shard written to disk and read back.
const std::map<std::string, json>& bridge_rows() {
    static const std::map<std::string, json> rows = [] {
        const std::string out = tmp_path("kelvin_test_2768_bridge.kidx");
        kelvin::write_shard(out, kelvin::build_diode_shard(
                                     fixture_path("qarlos_bridge_rectifier.ndjson")));
        const auto sh = kelvin::read_diode_shard(out);
        std::map<std::string, json> m;
        const json b = kelvin::browse::browse_rows(sh, json{{"limit", 100}, {"curves", true}});
        for (const auto& r : b.at("rows")) m[r.at("mpn").get<std::string>()] = r;
        return m;
    }();
    return rows;
}

// The fixture line whose manufacturerInfo.reference is `mpn`, parsed.
json fixture_record(const std::string& mpn) {
    std::ifstream f(fixture_path("qarlos_bridge_rectifier.ndjson"));
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty()) continue;
        json j = json::parse(line);
        if (j["semiconductor"]["diode"]["manufacturerInfo"]["reference"] == mpn) return j;
    }
    throw std::runtime_error("fixture has no record " + mpn);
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

TEST_CASE("ABT #2768: a bridge is read with its rectified output current, never as If(AV)",
          "[qarlos-2768][index][diode]") {
    // Every fixture record is readable: the three bridges state no forwardCurrent.
    const auto sh = kelvin::build_diode_shard(fixture_path("qarlos_bridge_rectifier.ndjson"));
    CHECK(sh.meta.unreadable_row_count == 0);
    REQUIRE(sh.rows.size() == 4);

    const auto& rows = bridge_rows();
    REQUIRE(rows.size() == 4);
    const std::map<std::string, double> io = {{"GBU6K", 6.0}, {"GBU8K", 8.0}, {"GBU4K", 4.0}};
    for (const auto& [mpn, amps] : io) {
        INFO(mpn);
        const json& r = rows.at(mpn);
        CHECK(r.value("internal_connection", "") == "bridge");
        CHECK(r.value("die_configuration", "") == "array");
        CHECK(r.value("number_of_elements", json()) == json(4.0));
        CHECK(r.value("rectified_output_current", json()) == json(amps));
        // The output current is not copied into the per-diode If(AV): the record states none.
        REQUIRE(r.contains("if_avg_rated"));
        CHECK(r["if_avg_rated"].is_null());
        CHECK(r.value("vf_typ", json()) == json(1.0));
    }
    // A single rectifier carries its If(AV) and no bridge output current.
    const json& single = rows.at("VS-8EWS08S-M3");
    CHECK(single.value("if_avg_rated", json()) == json(8.0));
    REQUIRE(single.contains("rectified_output_current"));
    CHECK(single["rectified_output_current"].is_null());
}

TEST_CASE("ABT #2768: a bridge stating neither current stays unreadable",
          "[qarlos-2768][index][diode]") {
    json rec = fixture_record("GBU6K");
    // Premise: the live record is readable as it stands.
    REQUIRE(kelvin::extract_diode(rec).has_value());
    json& elec = rec["semiconductor"]["diode"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
    REQUIRE(elec.contains("rectifiedOutputCurrent"));
    REQUIRE_FALSE(elec.contains("forwardCurrent"));
    elec.erase("rectifiedOutputCurrent");
    // No forwardCurrent and no rectifiedOutputCurrent: no current rating at all, so unreadable —
    // not a row with an invented current.
    CHECK_FALSE(kelvin::extract_diode(rec).has_value());

    // A non-bridge rectifier stating only a rectifiedOutputCurrent (schema-invalid: SAS allows
    // it on bridges only) does not borrow it as its rating: unreadable as before.
    json single = fixture_record("VS-8EWS08S-M3");
    json& se = single["semiconductor"]["diode"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
    REQUIRE(se.contains("forwardCurrent"));
    se["rectifiedOutputCurrent"] = se["forwardCurrent"];
    se.erase("forwardCurrent");
    CHECK_FALSE(kelvin::extract_diode(single).has_value());
}

TEST_CASE("ABT #2768: bridge vs bridge grades the rectified output current",
          "[qarlos-2768][crossref][diode]") {
    const auto& rows = bridge_rows();
    const json r = kelvin::crossref::cross_reference(
        "diode", diode_spec(rows.at("GBU6K")),
        json::array({diode_spec(rows.at("GBU8K")), diode_spec(rows.at("GBU4K"))}));

    // GBU8K: 8 A against 6 A, same 800 V, same GBU outline — the current passes.
    const json* up = cand(r, "GBU8K");
    REQUIRE(up != nullptr);
    INFO("GBU8K " << notes_of(*up));
    CHECK(up->value("status", "") != "no_substitute");
    CHECK(verdict_of(*up, "rectified_output_current") == "pass");
    CHECK(verdict_of(*up, "vrrm") == "pass");
    // The bridge pair is not graded on a per-diode If(AV) neither states, nor capped for it.
    CHECK(verdict_of(*up, "if_avg").empty());
    CHECK_FALSE(has_note(*up, "average forward current (If(AV))"));
    CHECK_FALSE(has_note(*up, "bridge rectified output current (Io)"));
    // Two stated bridges are not a module/discrete conflict.
    CHECK(verdict_of(*up, "configuration").empty());
    CHECK(verdict_of(*up, "internal_connection") == "pass");
    CHECK(verdict_of(*up, "number_of_elements") == "pass");

    // GBU4K: 4 A against 6 A (0.67x, below the 0.7x gate) — the current FAILs and is named.
    const json* low = cand(r, "GBU4K");
    REQUIRE(low != nullptr);
    INFO("GBU4K " << notes_of(*low));
    CHECK(verdict_of(*low, "rectified_output_current") == "fail");
    CHECK(low->value("direction", "") != "upgrade");
    CHECK(low->value("direction", "") != "equivalent");
    CHECK(low->value("grade", "") != "drop_in");
    CHECK(has_note(*low, "bridge rectified output current rating 4 A against the original's 6 A"));
    // The 4 A bridge ranks below the 8 A one.
    CHECK(low->value("penalty", 0.0) > up->value("penalty", 0.0));
}

TEST_CASE("ABT #2768: a bridge and a single diode are never substitutes, either way round",
          "[qarlos-2768][crossref][diode]") {
    const auto& rows = bridge_rows();
    // A bridge original: the single 8 A rectifier is rejected, never graded per diode.
    const json r = kelvin::crossref::cross_reference(
        "diode", diode_spec(rows.at("GBU6K")), json::array({diode_spec(rows.at("VS-8EWS08S-M3"))}));
    const json* c = cand(r, "VS-8EWS08S-M3");
    REQUIRE(c != nullptr);
    INFO(notes_of(*c));
    CHECK(c->value("status", "") == "no_substitute");
    CHECK(verdict_of(*c, "configuration") == "fail");
    CHECK(verdict_of(*c, "if_avg").empty());
    CHECK(verdict_of(*c, "rectified_output_current").empty());
    CHECK(has_note(*c, "the original is a single-phase BRIDGE RECTIFIER"));

    // A single-diode original: the bridge is rejected the same way.
    const json back = kelvin::crossref::cross_reference(
        "diode", diode_spec(rows.at("VS-8EWS08S-M3")), json::array({diode_spec(rows.at("GBU8K"))}));
    const json* b = cand(back, "GBU8K");
    REQUIRE(b != nullptr);
    INFO(notes_of(*b));
    CHECK(b->value("status", "") == "no_substitute");
    CHECK(verdict_of(*b, "configuration") == "fail");
    CHECK(verdict_of(*b, "if_avg").empty());
    CHECK(has_note(*b, "this is a single-phase BRIDGE RECTIFIER"));
}
