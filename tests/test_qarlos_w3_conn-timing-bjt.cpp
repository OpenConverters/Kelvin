// Qarlos rounds 45-47, wave 3, the connector / timing / BJT batch: ABT #3639 (a timing body match
// with the pad count on one record only), ABT #2857 (a connector's rated voltage stated by the
// original only). Real catalogue records, copied verbatim from the v30 public data (TAS 53b1116)
// into tests/fixtures/qarlos_<ticket>_*.ndjson. Each is extracted into a shard, serialised and read
// back, browsed (the row the web receives), turned into the ranker spec the way web/src/crossref.js
// builds it, and ranked.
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
    return s;
}

json connector_rows_by_mpn(const char* f) {
    const auto built = kelvin::build_connector_shard(fixture(f));
    auto sh = kelvin::deserialize_connector_shard(kelvin::serialize_shard(built));
    kelvin::attach_curve_shard(sh, kelvin::serialize_curve_shard(built));
    json m = json::object();
    const json page = kelvin::browse::browse_rows(sh, json{{"limit", 100}, {"curves", true}});
    for (const auto& r : page.at("rows")) m[r.at("mpn").get<std::string>()] = r;
    return m;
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
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    return s;
}
json timing_rows_by_mpn(const char* f) {
    const auto sh = kelvin::deserialize_timing_shard(
        kelvin::serialize_shard(kelvin::build_timing_shard(fixture(f))));
    json m = json::object();
    const json page = kelvin::browse::browse_rows(sh, json{{"limit", 100}});
    for (const auto& r : page.at("rows")) m[r.at("mpn").get<std::string>()] = r;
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

// ABT #3639 (seen again, Qarlos r45-47 seed 42673115): Suntsu SXT2148BA27-16.000M states a 2.0 x
// 1.6 mm body, no case string and so no pad count; Abracon ABM11AAIG-16.000MHz-2Z-T3 is "2016
// 2-SMD". The same body was graded footprint 'fits' / drop_in while the same-body note said the
// pad layout was not established. Rule R1: the pad count on one record only is UNVERIFIED with a
// note, capped like any unverified land.
// The two control copies set only the original's case_code in the ranker spec (an in-test edit of
// the verbatim row): both records stating 2 pads keep the fit; 4 pads against 2 is ABT #2680's
// different case.
TEST_CASE("ABT #3639: a timing body match with the pad count on one record only is unverified",
          "[qarlos-3639][crossref][timing][footprint]") {
    const json rows = timing_rows_by_mpn("qarlos_3639_timing_pad_count.ndjson");
    REQUIRE(rows.size() == 2);
    const json orig = timing_spec(rows.at("SXT2148BA27-16.000M"));
    const json sub = timing_spec(rows.at("ABM11AAIG-16.000MHz-2Z-T3"));
    // Premise: the original states its body and no case; the substitute's case states 2 pads.
    REQUIRE(orig.at("case_code") == "");
    REQUIRE(orig.at("length_m") == 0.002);
    REQUIRE(orig.at("width_m") == 0.0016);
    REQUIRE(sub.at("case_code") == "2016 2-SMD");

    const json c = rank_in("timeBase", orig, sub);
    INFO(c.dump(1));
    CHECK(c.at("footprint") == "unknown");
    CHECK(verdict_of(c, "footprint") == "unverified");
    CHECK(c.at("status") != "recommended");
    CHECK(c.at("grade") != "drop_in");
    CHECK(has_note(c, "pad count"));

    json both2 = orig;
    both2["case_code"] = "2016 2-SMD";
    const json k = rank_in("timeBase", both2, sub);
    INFO(k.dump(1));
    CHECK(verdict_of(k, "footprint") == "pass");

    json four = orig;
    four["case_code"] = "2016 4-SMD";
    const json d = rank_in("timeBase", four, sub);
    INFO(d.dump(1));
    CHECK(d.at("footprint") == "different_case");
}

// ABT #2857: Samtec TW-32-09-F-S-235-090 is rated 350 V; TE 6600330-9's record states no rated
// voltage. The voltage row was UNVERIFIED with no note, and the swap read 'upgrade' off the 10.8x
// current. Rule R1: one side unstated is unverified with a note; R4: a direction drawn while a
// primary rating went unweighed reads 'unknown'.
TEST_CASE("ABT #2857: a connector's rated voltage stated by the original only is noted and blinds "
          "the direction",
          "[qarlos-2857][crossref][connector]") {
    const json rows = connector_rows_by_mpn("qarlos_2857_connector_voltage.ndjson");
    REQUIRE(rows.size() == 2);
    const json orig = connector_spec(rows.at("TW-32-09-F-S-235-090"));
    const json sub = connector_spec(rows.at("6600330-9"));
    REQUIRE(orig.at("rated_voltage_V") == 350.0);
    REQUIRE(sub.at("rated_voltage_V").is_null());

    const json c = rank_in("connector", orig, sub);
    INFO(c.dump(1));
    CHECK(verdict_of(c, "rated_voltage_V") == "unverified");
    CHECK(has_note(c, "350 V"));
    CHECK(c.at("direction") == "unknown");
    CHECK(c.at("status") != "recommended");
    CHECK(c.at("grade") != "drop_in");
}
