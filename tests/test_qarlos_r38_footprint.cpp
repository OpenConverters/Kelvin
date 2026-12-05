// Footprint, case and package fixes from Qarlos round 38 (Kelvin v27 e20d913; ABT #2922 / #2923).
// Every case runs on REAL catalogue records, copied verbatim from the
// 2026-12-05 public data into tests/fixtures/qarlos_29xx_*.ndjson, indexed by the real shard
// builder, read back through browse_rows (the row the web receives), turned into the ranker
// spec the way web/src/crossref.js builds it, and ranked.
#include <cmath>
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

// web/src/crossref.js XREF timing spec().
json timing_spec(const json& r) {
    json s = base(r);
    s["subtype"] = r.value("device_type", "");
    s["technology"] = r.value("technology", "");
    s["device_type"] = r.value("device_type", "");
    s["frequency"] = num_at(r, "frequency");
    s["frequency_range_min"] = num_at(r, "frequency_min");
    s["frequency_range_max"] = num_at(r, "frequency_max");
    s["load_capacitance"] = num_at(r, "load_capacitance");
    s["load_capacitance_pF"] = r.contains("load_capacitance") && r["load_capacitance"].is_number()
                                   ? json(r["load_capacitance"].get<double>() * 1e12)
                                   : json(nullptr);
    s["built_in_capacitance"] = num_at(r, "built_in_capacitance");
    s["esr"] = num_at(r, "esr");
    s["output_type"] = str_or_null(r, "output_type");
    s["mode"] = str_or_null(r, "mode");
    s["enable_function"] = str_or_null(r, "enable_function");
    s["supply_min_V"] = num_at(r, "vsupply_min");
    s["supply_max_V"] = num_at(r, "vsupply_max");
    s["current_consumption"] = num_at(r, "current_consumption");
    s["tolerance_ppm"] = r.contains("frequency_tolerance") && r["frequency_tolerance"].is_number()
                             ? json(r["frequency_tolerance"].get<double>() * 1e6)
                             : json(nullptr);
    s["stability_ppm"] = r.contains("frequency_stability") && r["frequency_stability"].is_number()
                             ? json(r["frequency_stability"].get<double>() * 1e6)
                             : json(nullptr);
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

const json& only_cand(const json& result, const std::string& mpn) {
    for (const auto& c : result.at("candidates"))
        if (c.value("mpn", "") == mpn) return c;
    throw std::runtime_error("candidate missing: " + mpn);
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

// ABT #2922 / #2923: Suntsu SXT21410FD48-16.000M and SAX21410AX4A-26.000M state no case string,
// only a 2.0 x 1.6 mm body. Abracon ABM10AIG-16.000MHZ-4Z-T / -26.000MHZ-4Z-T3 state "2520
// 4-SMD" and no dimensions: the case names the 2.5 x 2.0 mm body, which the original's stated
// dimensions contradict (the r34 rule), yet both came back footprint 'unknown', "dimensions
// unavailable", because the case gate required a case string on both sides.
TEST_CASE("ABT #2922: a 2520 case against an original stating only a 2.0 x 1.6 mm body is a "
          "different case",
          "[qarlos][crossref][timing][footprint][abt2922]") {
    const json rows =
        rows_by_mpn(kelvin::build_timing_shard(fixture("qarlos_2922_timing_dims_vs_case_body.ndjson")));
    REQUIRE(rows.size() == 5);
    for (const char* o : {"SXT21410FD48-16.000M", "SAX21410AX4A-26.000M"}) {
        // Premise: no case string, a stated 2.0 x 1.6 mm body.
        REQUIRE(rows.at(o).value("caseCode", "") == "");
        REQUIRE(rows.at(o).value("lengthM", 0.0) == 0.002);
        REQUIRE(rows.at(o).value("widthM", 0.0) == 0.0016);
    }
    for (const char* s : {"ABM10AIG-16.000MHZ-4Z-T", "ABM10AIG-26.000MHZ-4Z-T3"}) {
        REQUIRE(rows.at(s).value("caseCode", "") == "2520 4-SMD");
        REQUIRE(rows.at(s)["lengthM"].is_null());
    }
    const std::pair<const char*, const char*> pairs[] = {
        {"SXT21410FD48-16.000M", "ABM10AIG-16.000MHZ-4Z-T"},
        {"SAX21410AX4A-26.000M", "ABM10AIG-26.000MHZ-4Z-T3"}};
    for (const auto& [o, s] : pairs) {
        const json r = kelvin::crossref::cross_reference(
            "timeBase", timing_spec(rows.at(o)), json::array({timing_spec(rows.at(s))}));
        const json& c = only_cand(r, s);
        INFO(o << " -> " << s << " " << notes_of(c));
        CHECK(c.value("footprint", "") == "different_case");
        CHECK(verdict_of(c, "footprint") == "warn");
        CHECK(has_note(c, "different package/case (no case stated -> 2520 4-SMD)"));
        CHECK(has_note(c, "the substitute's case names the 2520 body; the original's record "
                          "states 2 x 1.6 mm"));
        CHECK_FALSE(has_note(c, "mechanical dimensions unavailable"));
    }
    // Control: a "2016 4-SMD" case the stated body agrees with is still the same body.
    const json same = kelvin::crossref::cross_reference(
        "timeBase", timing_spec(rows.at("SXT21410FD48-16.000M")),
        json::array({timing_spec(rows.at("ABM11N-16.0000MHZ-10-D1X-T3"))}));
    const json& c = only_cand(same, "ABM11N-16.0000MHZ-10-D1X-T3");
    INFO(notes_of(c));
    CHECK(c.value("footprint", "") != "different_case");
    CHECK(has_note(c, "names the 2016 body and the original's record states that body"));
}
