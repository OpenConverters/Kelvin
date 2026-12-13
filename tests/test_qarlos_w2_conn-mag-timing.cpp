// Qarlos rounds 42-44, wave 2, the connector / timing / magnetic batch: ABT #3342 + #3462 (pitch note
// row count), #3426 (ceramic resonator resonant impedance), #3284 (board-to-board mated height),
// #3379 (magnetic rows after an unstated Isat), #3452 (dual metric / imperial chip codes). Real
// catalogue records, copied verbatim from the v29 public data into
// tests/fixtures/qarlos_<ticket>_*.ndjson. Each is extracted into a shard, serialised and read back,
// browsed (the row the web receives), turned into the ranker spec the way web/src/crossref.js builds
// it, and ranked.
#include <set>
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

// mpn -> browse row, from a connector shard serialised and read back.
json rows_by_mpn(const char* f) {
    // The base shard and its curve shard, both read back, as the web loads them (a connector
    // row's curve slot is detached until its curve shard is attached).
    const auto built = kelvin::build_connector_shard(fixture(f));
    auto sh = kelvin::deserialize_connector_shard(kelvin::serialize_shard(built));
    kelvin::attach_curve_shard(sh, kelvin::serialize_curve_shard(built));
    json m = json::object();
    const json page = kelvin::browse::browse_rows(sh, json{{"limit", 100}, {"curves", true}});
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
json rank_one(const json& orig, const json& sub) { return rank_in("connector", orig, sub); }
}  // namespace

// ABT #3342 / #3462 (R4): WAGO 2231-106/037-000 (6 positions, 5 mm) and Samtec TW-18-02-F-Q-140-090
// (72 positions, 2 mm) state no row count; their substitutes Amphenol 10158453-06LF (5.7 mm) and
// 67997-172HLF (2.54 mm) state 2 rows. The pitch FAILs on the neighbouring contact alone, but the
// note worked out an end-pin offset over the SUBSTITUTE's rows as if it were the original's.
TEST_CASE("ABT #3342 #3462: the pitch note does not lend the substitute's row count to the original",
          "[qarlos-3342][qarlos-3462][crossref][connector]") {
    const json rows = rows_by_mpn("qarlos_3342_connector_rows.ndjson");
    REQUIRE(rows.size() == 4);
    const struct { const char *orig, *sub, *neighbour; } pairs[] = {
        {"2231-106/037-000", "10158453-06LF", "0.7 mm"},
        {"TW-18-02-F-Q-140-090", "67997-172HLF", "0.54 mm"}};
    for (const auto& p : pairs) {
        const json orig = connector_spec(rows.at(p.orig)), sub = connector_spec(rows.at(p.sub));
        // Premise: only the substitute states its rows.
        REQUIRE(orig.at("rows").is_null());
        REQUIRE(sub.at("rows") == 2.0);
        const json c = rank_one(orig, sub);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "pitch_mm") == "fail");
        CHECK(verdict_of(c, "rows") == "unverified");
        CHECK(c.at("footprint") == "different_land_pattern");
        CHECK(c.at("grade") == "major_review");
        CHECK_FALSE(has_note(c, "positions per row"));
        CHECK(has_note(c, std::string("the neighbouring contact sits ") + p.neighbour));

        // With the row count on the original's own record the end-pin figure is supported.
        json o2 = orig;
        o2["rows"] = 2.0;
        CHECK(has_note(rank_one(o2, sub), "positions per row"));
    }

    // A difference within 0.1 mm per contact that only adds up along the row: still a FAIL
    // (the substitute's arrangement, or another one), and the figure is named as the
    // substitute's own row.
    const json orig = connector_spec(rows.at("TW-18-02-F-Q-140-090"));
    json near = connector_spec(rows.at("67997-172HLF"));
    near["pitch_mm"] = 2.05;
    const json c = rank_one(orig, near);
    INFO(c.dump(1));
    CHECK(verdict_of(c, "pitch_mm") == "fail");
    CHECK_FALSE(has_note(c, "positions per row"));
    CHECK(has_note(c, "the substitute's own rows of 36"));
}

namespace {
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
}  // namespace

// ABT #3426: Murata CSTNE11M0G520000R0 states a 30 ohm maximum resonant impedance, a ceramic
// resonator's ESR-equivalent, and nothing carried it. Rule R1: higher WARNs with a note, one side
// only is unverified with a note, lower or equal passes.
TEST_CASE("ABT #3426: a ceramic resonator's resonant impedance is carried and compared",
          "[qarlos-3426][crossref][timing]") {
    const json rows = timing_rows_by_mpn("qarlos_3426_resonator_impedance.ndjson");
    REQUIRE(rows.size() == 6);
    const auto spec = [&](const char* mpn) { return timing_spec(rows.at(mpn)); };
    const json orig = spec("CSTNE11M0G520000R0"), same = spec("AWSZT-11.00CV-T");
    const json low = spec("CSTNE12M0G520000R0"), high = spec("AWSCR-12.00CELA-C10-T3");
    const json stated = spec("AWSZT-16.00CV-T"), none = spec("C16M000000S004");
    CHECK(orig.at("resonant_impedance") == 30.0);
    CHECK(same.at("resonant_impedance") == 30.0);
    CHECK(low.at("resonant_impedance") == 30.0);
    CHECK(high.at("resonant_impedance") == 40.0);
    CHECK(stated.at("resonant_impedance") == 40.0);
    CHECK(none.at("resonant_impedance").is_null());

    CHECK(verdict_of(rank_in("timeBase", orig, same), "resonant_impedance") == "pass");

    const json h = rank_in("timeBase", low, high);
    INFO(h.dump(1));
    CHECK(verdict_of(h, "resonant_impedance") == "warn");
    CHECK(has_note(h, "resonant impedance"));
    CHECK(h.at("status") != "recommended");
    CHECK(h.at("grade") != "drop_in");
    CHECK(verdict_of(rank_in("timeBase", high, low), "resonant_impedance") == "pass");

    const json u = rank_in("timeBase", stated, none);
    INFO(u.dump(1));
    CHECK(verdict_of(u, "resonant_impedance") == "unverified");
    CHECK(has_note(u, "resonant impedance"));
    CHECK(u.at("direction") != "upgrade");
    CHECK(u.at("direction") != "equivalent");
    const json v = rank_in("timeBase", none, stated);
    CHECK(verdict_of(v, "resonant_impedance") == "unverified");
    CHECK(has_note(v, "resonant impedance"));
}

// ABT #3284: Molex 5024306012 states a 1.0 mm mated height with its counterpart
// (mating.matesWith[].matedHeight) and nothing carried it: 0.4-0.5 mm-pitch plugs came back
// 'recommended' with no word about the board spacing. Decision: both stated and different is a
// FAIL; one side only is unverified with a note (R1); within 0.5 % is the same height (R3).
TEST_CASE("ABT #3284: a board-to-board connector's mated height is carried and compared",
          "[qarlos-3284][crossref][connector]") {
    const json rows = rows_by_mpn("qarlos_3284_mated_height.ndjson");
    REQUIRE(rows.size() == 5);
    const auto spec = [&](const char* mpn) { return connector_spec(rows.at(mpn)); };
    const json orig = spec("5024306012"), same = spec("5024306030"), taller = spec("559090674");
    const json none = spec("DF40C-60DP-0.4V(51)"), two = spec("FLE-147-01-G-DV");
    CHECK(orig.at("mated_heights_m") == json::array({0.001}));
    CHECK(same.at("mated_heights_m") == json::array({0.001}));
    CHECK(taller.at("mated_heights_m") == json::array({0.0015}));
    CHECK(none.at("mated_heights_m").is_null());
    CHECK(two.at("mated_heights_m") == json::array({0.00582, 0.00747}));

    const json t = rank_one(orig, taller);
    INFO(t.dump(1));
    CHECK(verdict_of(t, "mated_height_m") == "fail");
    CHECK(has_note(t, "mated board-to-board height"));
    CHECK(t.at("status") == "partial");
    CHECK(t.at("grade") == "major_review");

    const json n = rank_one(orig, none);
    INFO(n.dump(1));
    CHECK(verdict_of(n, "mated_height_m") == "unverified");
    CHECK(has_note(n, "mated board-to-board height"));
    CHECK(verdict_of(rank_one(none, orig), "mated_height_m") == "unverified");

    CHECK(verdict_of(rank_one(orig, same), "mated_height_m") == "pass");
    json near = taller, past = taller;
    near["mated_heights_m"] = json::array({0.001 * 1.004});
    past["mated_heights_m"] = json::array({0.001 * 1.006});
    CHECK(verdict_of(rank_one(orig, near), "mated_height_m") == "pass");
    CHECK(verdict_of(rank_one(orig, past), "mated_height_m") == "fail");

    // Two counterparts, two heights: all shared passes, some shared is unverified.
    json one = two;
    one["mated_heights_m"] = json::array({0.00582});
    CHECK(verdict_of(rank_one(two, two), "mated_height_m") == "pass");
    CHECK(verdict_of(rank_one(one, two), "mated_height_m") == "pass");
    CHECK(verdict_of(rank_one(two, one), "mated_height_m") == "unverified");

    // familyDetails.stackHeight states the same quantity: compared here, with one row only.
    json stack = none;
    stack["stack_height_m"] = 0.004;
    const json c = rank_one(orig, stack);
    CHECK(verdict_of(c, "mated_height_m") == "fail");
    CHECK(verdict_of(c, "stack_height_m").empty());
}

namespace {
// web/src/crossref.js XREF magnetic spec(), without the measured curves (the fixtures state none).
json magnetic_spec(const json& r) {
    json s = base(r);
    s["value_si"] = num_at(r, "inductance");
    s["saturation_current"] = num_at(r, "saturation_current");
    s["device_type"] = r.value("device_type", "");
    s["saturation_points"] = r.contains("saturation_points") && r["saturation_points"].is_array() &&
                                     !r["saturation_points"].empty()
                                 ? r["saturation_points"]
                                 : json(nullptr);
    for (const char* k : {"rated_current", "dcr", "srf"}) s[k] = num_at(r, k);
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["tolerance_minus_pct"] = raw(r, "inductance_tol_minus_pct");
    s["tolerance_plus_pct"] = raw(r, "inductance_tol_plus_pct");
    s["shielded"] = str_or_null(r, "shielded");
    s["automotive"] = str_or_null(r, "automotive");
    return s;
}
json magnetic_rows_by_mpn(const char* f) {
    const auto built = kelvin::build_magnetic_shard(fixture(f));
    auto sh = kelvin::deserialize_magnetic_shard(kelvin::serialize_shard(built));
    json m = json::object();
    const json page = kelvin::browse::browse_rows(sh, json{{"limit", 100}});
    for (const auto& r : page.at("rows")) m[r.at("mpn").get<std::string>()] = r;
    return m;
}
}  // namespace

// ABT #3379: Murata LQP15MN1N5W02D states no saturation current and is rejected for it against
// Abracon AIMC-Q0603-1N5S-T (Isat 1 A). Its 0.28 A rated current against 1 A, and its narrower
// operating range, were known and shown nowhere. Disclosure only: the rejection is unchanged.
TEST_CASE("ABT #3379: a magnetic rejected on an unstated Isat still shows its known shortfalls",
          "[qarlos-3379][crossref][magnetic]") {
    const json rows = magnetic_rows_by_mpn("qarlos_3379_magnetic_isat_absent.ndjson");
    REQUIRE(rows.size() == 2);
    const json orig = magnetic_spec(rows.at("AIMC-Q0603-1N5S-T"));
    const json sub = magnetic_spec(rows.at("LQP15MN1N5W02D"));
    REQUIRE(orig.at("rated_current") == 1.0);
    REQUIRE(sub.at("rated_current") == 0.28);
    REQUIRE(sub.at("saturation_current").is_null());
    REQUIRE(sub.at("dcr").is_null());

    const json c = rank_in("magnetic", orig, sub);
    INFO(c.dump(1));
    CHECK(verdict_of(c, "saturation_current") == "unverified");
    CHECK(verdict_of(c, "rated_current") == "fail");
    CHECK(verdict_of(c, "dcr") == "unverified");
    CHECK(verdict_of(c, "temp_max_C") == "fail");
    CHECK(has_note(c, "rated current (0.28 A against 1 A)"));
    // The decision itself is the one taken before.
    CHECK(c.at("status") == "no_substitute");
    CHECK(c.at("grade") == "no_substitute");
    CHECK(c.at("direction") == "unknown");
}

// ABT #3452: Vanguard WW0805-15RJG records case 0805 and no dimensions; Murata LQW15AN15NG8ZB
// records "1005/0402". The slash pair was not read, so the footprint came back 'unknown' although
// no reading of 0805 is an 0402. The existing different-case rule for magnetic codes applies.
TEST_CASE("ABT #3452: a magnetic's slash-written metric / imperial case code is read",
          "[qarlos-3452][crossref][magnetic]") {
    using kelvin::crossref::magnetic_chip_case_readings;
    using Codes = std::set<std::string>;
    CHECK(magnetic_chip_case_readings("1005/0402") == Codes{"0402"});
    CHECK(magnetic_chip_case_readings("0402/1005") == Codes{"0402"});
    CHECK(magnetic_chip_case_readings("0402/01005") == Codes{"01005"});
    CHECK(magnetic_chip_case_readings("2015/0805").empty());  // not an IEC pair
    CHECK(magnetic_chip_case_readings("4040/1515").empty());

    const json rows = magnetic_rows_by_mpn("qarlos_3452_magnetic_slash_case.ndjson");
    REQUIRE(rows.size() == 2);
    const json orig = magnetic_spec(rows.at("WW0805-15RJG"));
    const json sub = magnetic_spec(rows.at("LQW15AN15NG8ZB"));
    REQUIRE(orig.at("case_code") == "0805");
    REQUIRE(orig.at("length_m").is_null());
    REQUIRE(sub.at("case_code") == "1005/0402");

    const json c = rank_in("magnetic", orig, sub);
    INFO(c.dump(1));
    CHECK(c.at("footprint") == "different_case");
    CHECK(verdict_of(c, "footprint") == "warn");
    CHECK(has_note(c, "0805"));
    CHECK(c.at("grade") == "minor_review");

    // A bare 0402 may be that same chip: nothing is established, so never a different case.
    json same = orig;
    same["case_code"] = "0402";
    CHECK(rank_in("magnetic", same, sub).at("footprint") != "different_case");
}
