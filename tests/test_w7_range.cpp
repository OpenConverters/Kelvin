// ABT #3652 (fix agent w7-range): two stated fields that never reached the comparison: an
// oscillator's pull range and a connector's wire range. Real catalogue records, copied verbatim
// from TAS 179d9a8 into tests/fixtures/qarlos_3652_*.ndjson. Each is extracted into a shard,
// serialised and read back, browsed (the row the web receives), turned into the ranker spec the
// way web/src/crossref.js builds it, and ranked.
#include <stdexcept>
#include <string>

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

// web/src/crossref.js XREF connector spec().
json connector_spec(const json& r) {
    json s = base(r);
    s["family"] = r.value("family", "");
    s["positions"] = num_at(r, "positions");
    s["polarity"] = str_or_null(r, "polarity");
    s["interface_standard"] = str_or_null(r, "interface_standard");
    s["pitch_mm"] = r.contains("pitch") && r["pitch"].is_number() && r["pitch"].get<double>() > 0
                        ? json(r["pitch"].get<double>() * 1e3)
                        : json(nullptr);
    s["rows"] = num_at(r, "rows");
    s["rated_current_A"] = num_at(r, "rated_current");
    s["rated_voltage_V"] = num_at(r, "rated_voltage");
    s["current_ambient_curve"] = raw(r, "current_ambient_curve");
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["contact_plating"] = str_or_null(r, "contact_plating");
    s["termination"] = str_or_null(r, "termination");
    s["mounting"] = str_or_null(r, "mount");
    s["orientation"] = str_or_null(r, "orientation");
    const std::string pl = r.value("pluggable", "");
    s["pluggable"] = pl == "true" ? json(true) : pl == "false" ? json(false) : json(nullptr);
    for (const char* k : {"actuator_type", "shell_size", "coding", "coupling_type"})
        s[k] = str_or_null(r, k);
    s["mating_cycles"] = num_at(r, "mating_cycles");
    s["tail_length_m"] = num_at(r, "tail_length");
    s["dielectric_withstanding_V"] = num_at(r, "dielectric_withstanding_voltage");
    s["levels"] = num_at(r, "levels");
    s["stack_height_m"] = num_at(r, "stack_height");
    s["mated_heights_m"] = raw(r, "mated_heights");
    s["wire_area_min"] = num_at(r, "wire_area_min");
    s["wire_area_max"] = num_at(r, "wire_area_max");
    s["wire_awg_min"] = raw(r, "wire_awg_min");
    s["wire_awg_max"] = raw(r, "wire_awg_max");
    s["wire_area_unusable"] = r.value("wire_area_unusable", false) == true;
    s["wire_awg_unusable"] = r.value("wire_awg_unusable", false) == true;
    return s;
}

// web/src/crossref.js XREF timing spec().
json timing_spec(const json& r) {
    json s = base(r);
    const auto scaled = [&](const char* k, double f) {
        const json v = raw(r, k);
        return v.is_null() ? v : json(v.get<double>() * f);
    };
    s["subtype"] = r.value("device_type", "");
    s["technology"] = r.value("technology", "");
    s["device_type"] = r.value("device_type", "");
    s["frequency"] = num_at(r, "frequency");
    s["frequency_range_min"] = num_at(r, "frequency_min");
    s["frequency_range_max"] = num_at(r, "frequency_max");
    s["load_capacitance"] = num_at(r, "load_capacitance");
    s["load_capacitance_pF"] = scaled("load_capacitance", 1e12);
    s["built_in_capacitance"] = num_at(r, "built_in_capacitance");
    s["esr"] = num_at(r, "esr");
    s["resonant_impedance"] = num_at(r, "resonant_impedance");
    s["output_type"] = str_or_null(r, "output_type");
    s["mode"] = str_or_null(r, "mode");
    s["enable_function"] = str_or_null(r, "enable_function");
    s["supply_min_V"] = num_at(r, "vsupply_min");
    s["supply_max_V"] = num_at(r, "vsupply_max");
    s["current_consumption"] = num_at(r, "current_consumption");
    s["tolerance_ppm"] = scaled("frequency_tolerance", 1e6);
    s["stability_ppm"] = scaled("frequency_stability", 1e6);
    s["rms_phase_jitter"] = num_at(r, "rms_phase_jitter");
    s["pull_range"] = num_at(r, "pull_range");
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    return s;
}

template <class Shard>
json rows_by_mpn(const Shard& sh) {
    json m = json::object();
    const json page = kelvin::browse::browse_rows(sh, json{{"limit", 100}, {"curves", true}});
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
// The original ranked against each substitute on its own, as the web passes it.
json rank_in(const char* category, const json& orig, const json& sub) {
    kelvin::crossref::Options opt;
    opt.original_verified = true;
    opt.max_results = 12;
    const json r = kelvin::crossref::cross_reference(category, orig, json::array({sub}), opt);
    REQUIRE(r.at("candidates").size() == 1);
    return r.at("candidates").at(0);
}
}  // namespace

// XLH73V025.000000X's 50 ppm pull range was read by nothing. A lower one WARNs with a note naming
// both, equal or higher passes, one side only is UNVERIFIED with a note (the rms_phase_jitter
// rule). On the old code there is no pull_range field in the row and no such row in the result.
TEST_CASE("ABT #3652: an oscillator's pull range is extracted and compared",
          "[qarlos-3652][crossref][timing]") {
    const json rows = rows_by_mpn(kelvin::deserialize_timing_shard(kelvin::serialize_shard(
        kelvin::build_timing_shard(fixture("qarlos_3652_timing_pull_range.ndjson")))));
    REQUIRE(rows.size() == 5);
    const json wide = timing_spec(rows.at("ABLJO-V-100.000MHZ"));
    const json same = timing_spec(rows.at("AB-A32APTAZ20-R-100.000MHZ"));
    const json narrow = timing_spec(rows.at("ABLNO-V-100.000MHZ"));
    const json stated = timing_spec(rows.at("O-CI5-FLS17ISL-R-100.000MHZ"));
    const json silent = timing_spec(rows.at("AOCJY7TQ-V-100.000MHZ-2"));
    REQUIRE(kelvin::crossref::same_stated_value(wide.at("pull_range").get<double>(), 20e-6));
    REQUIRE(kelvin::crossref::same_stated_value(same.at("pull_range").get<double>(), 20e-6));
    REQUIRE(kelvin::crossref::same_stated_value(narrow.at("pull_range").get<double>(), 10e-6));
    REQUIRE(stated.at("pull_range") == 5e-7);
    REQUIRE(silent.at("pull_range").is_null());

    {  // Lower: WARN, behind, both figures named.
        const json c = rank_in("timeBase", wide, narrow);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "pull_range") == "warn");
        CHECK(has_note(c, "the substitute's +/-10 ppm against the original's +/-20 ppm"));
        CHECK(c.at("grade") != "drop_in");
        CHECK(c.at("direction") != "upgrade");
        CHECK(c.at("direction") != "equivalent");
    }
    {  // Equal, and higher: PASS, no note.
        const json eq = rank_in("timeBase", wide, same);
        const json up = rank_in("timeBase", narrow, wide);
        INFO(eq.dump(1) << up.dump(1));
        CHECK(verdict_of(eq, "pull_range") == "pass");
        CHECK(verdict_of(up, "pull_range") == "pass");
        CHECK_FALSE(has_note(eq, "pull range"));
        CHECK_FALSE(has_note(up, "pull range"));
    }
    {  // The original only: UNVERIFIED, noted, and the direction cannot reassure.
        const json c = rank_in("timeBase", stated, silent);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "pull_range") == "unverified");
        CHECK(has_note(c, "the original's pull range is +/-0.5 ppm; the substitute's record "
                          "states none"));
        CHECK(c.at("direction") != "upgrade");
        CHECK(c.at("direction") != "equivalent");
    }
    {  // The substitute only: UNVERIFIED, noted.
        const json c = rank_in("timeBase", silent, stated);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "pull_range") == "unverified");
        CHECK(has_note(c, "the substitute's pull range is +/-0.5 ppm; the original's record "
                          "states none"));
    }
}

// The rows of a connector fixture as the server holds them: base shard plus its curve shard.
json connector_rows(const char* f) {
    const auto built = kelvin::build_connector_shard(fixture(f));
    auto sh = kelvin::deserialize_connector_shard(kelvin::serialize_shard(built));
    kelvin::attach_curve_shard(sh, kelvin::serialize_curve_shard(built));
    return rows_by_mpn(sh);
}

// WAGO 2636-1355 (0.75-16 mm2) took Molex 399200305 (10-35 mm2) with nothing said about the thin
// wires it cannot clamp: familyDetails.wireGaugeRange was read by nothing. On the old code there
// is no wire field in the row, no wire_range row and no note.
TEST_CASE("ABT #3652: a connector's wire range is extracted and compared",
          "[qarlos-3652][crossref][connector]") {
    using kelvin::crossref::same_stated_value;
    const json rows = connector_rows("qarlos_3652_connector_wire_range.ndjson");
    REQUIRE(rows.size() == 11);
    const auto spec = [&](const char* mpn) { return connector_spec(rows.at(mpn)); };

    {  // The ticket's pair: the thin end is not covered. WARN, behind, both ranges named.
        REQUIRE(same_stated_value(spec("2636-1355").at("wire_area_min").get<double>(), 0.75e-6));
        REQUIRE(same_stated_value(spec("399200305").at("wire_area_max").get<double>(), 35e-6));
        const json c = rank_in("connector", spec("2636-1355"), spec("399200305"));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "wire_range") == "warn");
        CHECK(has_note(c, "0.75 to 16 mm2 -> 10 to 35 mm2"));
        CHECK(c.at("grade") != "drop_in");
        CHECK(c.at("direction") != "upgrade");
        CHECK(c.at("direction") != "equivalent");
    }
    {  // Areas, the thick end: 0.2-6 mm2 is not covered by 0.2-4 mm2; the other way it is.
        const json c = rank_in("connector", spec("2624-1105/000-004"), spec("2604-1105"));
        const json up = rank_in("connector", spec("2604-1105"), spec("2624-1105/000-004"));
        INFO(c.dump(1) << up.dump(1));
        CHECK(verdict_of(c, "wire_range") == "warn");
        CHECK(verdict_of(up, "wire_range") == "pass");
        CHECK_FALSE(has_note(up, "wire range"));
    }
    {  // AWG with AWG: 14-26 is not covered by 14-24; the other way it is.
        const json c = rank_in("connector", spec("TB0014-500-05BE"), spec("TB0013-500-P05BE"));
        const json up = rank_in("connector", spec("TB0013-500-P05BE"), spec("TB0014-500-05BE"));
        INFO(c.dump(1) << up.dump(1));
        CHECK(verdict_of(c, "wire_range") == "warn");
        CHECK(has_note(c, "AWG 14 to 26 -> AWG 14 to 24"));
        CHECK(verdict_of(up, "wire_range") == "pass");
        CHECK_FALSE(has_note(up, "wire range"));
    }
    {  // An area against an AWG range: never converted, UNVERIFIED, both named.
        const json c = rank_in("connector", spec("2604-1105"), spec("TB0014-500-05BE"));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "wire_range") == "unverified");
        CHECK(has_note(c, "(original: 0.2 to 4 mm2, substitute: AWG 14 to 26)"));
    }
    {  // One record only, either side: UNVERIFIED, noted.
        const json c = rank_in("connector", spec("2604-1105"), spec("691126710005B"));
        const json d = rank_in("connector", spec("691126710005B"), spec("2604-1105"));
        INFO(c.dump(1) << d.dump(1));
        CHECK(verdict_of(c, "wire_range") == "unverified");
        CHECK(has_note(c, "(original: 0.2 to 4 mm2, substitute: not stated)"));
        CHECK(verdict_of(d, "wire_range") == "unverified");
        CHECK(has_note(d, "(original: not stated, substitute: 0.2 to 4 mm2)"));
    }
}

// Records whose AWG range is reversed (Hirose DF63W, 22 to 16) or impossible (Harwin, 24 to 2178)
// are read as stating none, and the note says so.
TEST_CASE("ABT #3652: a reversed or impossible AWG range is unstated, with a note",
          "[qarlos-3652][crossref][connector]") {
    const json rows = connector_rows("qarlos_3652_connector_wire_range.ndjson");
    for (const char* mpn : {"DF63W-2S-3.96C", "DF63WA-2S-3.96C", "M80-4C10405F1-04-308-00-000"}) {
        INFO(mpn);
        CHECK(rows.at(mpn).at("wire_awg_min").is_null());
        CHECK(rows.at(mpn).at("wire_awg_max").is_null());
        CHECK(rows.at(mpn).at("wire_awg_unusable") == true);
    }
    const json good = connector_spec(rows.at("M80-4C10405F1-04-325-00-000"));
    CHECK(good.at("wire_awg_min") == 12.0);
    CHECK(good.at("wire_awg_max") == 28.0);
    CHECK(good.at("wire_awg_unusable") == false);
    {  // Impossible against a good range: UNVERIFIED, and whose record is wrong is said.
        const json bad = connector_spec(rows.at("M80-4C10405F1-04-308-00-000"));
        const json c = rank_in("connector", bad, good);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "wire_range") == "unverified");
        CHECK(has_note(c, "the original's record states an AWG wire range that is reversed or "
                          "impossible"));
        CHECK_FALSE(has_note(c, "the substitute's record states an AWG"));
    }
    {  // Reversed on both: nothing to compare, no row; both records are named.
        const json c = rank_in("connector", connector_spec(rows.at("DF63W-2S-3.96C")),
                               connector_spec(rows.at("DF63WA-2S-3.96C")));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "wire_range").empty());
        CHECK(has_note(c, "the original's record states an AWG wire range"));
        CHECK(has_note(c, "the substitute's record states an AWG wire range"));
    }
    CHECK(kelvin::is_awg_size(0));
    CHECK(kelvin::is_awg_size(-3));
    CHECK_FALSE(kelvin::is_awg_size(-4));
    CHECK_FALSE(kelvin::is_awg_size(2.7174179316));
}
