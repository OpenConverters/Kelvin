// Fix wave 7, magnetics / connectors / timing: ABT #4022 (a higher supply current is not a supply
// range failure), #4025 (equal stated timing bodies), #4038 (an Isat equal to the rated current up
// to the last bit), #4039 (an FFC/FPC mated height is a height, not a board spacing), #530 (an
// unstated connector pitch costs an unverified land). Real records, copied verbatim from TAS
// 179d9a8 into tests/fixtures/, extracted into a shard, browsed (the row the web receives) and
// turned into the ranker spec the way web/src/crossref.js builds it.
#include <string>

#include <catch2/catch_approx.hpp>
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
json connector_rows_by_mpn(const char* f) {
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

double penalty_of(const json& c) { return c.at("penalty").get<double>(); }
}  // namespace

// ABT #4022: ASA2-26.000MHZ-L-T (1.8 V, 5 mA) -> 7XL-26.000MDD-T (1.8 V, 30 mA) was rejected with
// "supply range does not cover the original's" on two equal 1.8 V rails. Würth 831056297 runs from
// 3.3 V only (and draws 25 mA): a real range failure, still rejected. Old code: the first pair is
// no_substitute, with the range note and no row after the supply current.
TEST_CASE("ABT #4022: a higher supply current is a failed row, not a supply-range rejection",
          "[w7-mag][abt-4022][crossref][timing]") {
    const json rows = timing_rows_by_mpn("qarlos_4022_supply_current.ndjson");
    REQUIRE(rows.size() == 3);
    const json orig = timing_spec(rows.at("ASA2-26.000MHZ-L-T"));
    const json hungry = timing_spec(rows.at("7XL-26.000MDD-T"));
    const json other_rail = timing_spec(rows.at("831056297"));
    REQUIRE(orig.at("supply_max_V") == hungry.at("supply_max_V"));
    REQUIRE(hungry.at("current_consumption").get<double>() >
            3.0 * orig.at("current_consumption").get<double>());

    const json c = rank_in("timeBase", orig, hungry);
    INFO(c.dump(1));
    CHECK(verdict_of(c, "supply_min_V") == "pass");
    CHECK(verdict_of(c, "supply_max_V") == "pass");
    CHECK(verdict_of(c, "current_consumption") == "fail");
    CHECK(c.at("status") == "partial");
    CHECK(c.at("grade") == "major_review");
    CHECK(has_note(c, "higher supply current: the substitute draws 30 mA against the original's 5 mA"));
    CHECK_FALSE(has_note(c, "supply range does not cover"));
    // The rows after the supply current are judged again.
    CHECK(verdict_of(c, "temp_min_C") == "pass");
    CHECK(verdict_of(c, "temp_max_C") == "pass");
    CHECK_FALSE(verdict_of(c, "footprint").empty());

    const json r = rank_in("timeBase", orig, other_rail);
    INFO(r.dump(1));
    CHECK(verdict_of(r, "supply_min_V") == "fail");
    CHECK(r.at("status") == "no_substitute");
    CHECK(has_note(r, "supply range does not cover the original's"));
}

// ABT #4025: SXT11412ED27-25.000M ("1.6mm x 1.2mm") -> 416F250X2CLR ("1.6 x 1.2 x 0.45 mm") read
// "1.6 x 1.2 mm against 1.6 x 1.2 mm - different land pattern" (different_case, a WARN). Both
// records state the same length and width: one body, pads not on record. CTS 402F2501XILR
// (2.0 x 1.6 mm) stays a different case.
TEST_CASE("ABT #4025: two timing records stating the same body are not a different land pattern",
          "[w7-mag][abt-4025][crossref][timing]") {
    const json rows = timing_rows_by_mpn("qarlos_4025_timing_same_body.ndjson");
    REQUIRE(rows.size() == 3);
    const json orig = timing_spec(rows.at("SXT11412ED27-25.000M"));
    const json same = timing_spec(rows.at("416F250X2CLR"));
    const json bigger = timing_spec(rows.at("402F2501XILR"));
    REQUIRE(orig.at("case_code") != same.at("case_code"));

    const json c = rank_in("timeBase", orig, same);
    INFO(c.dump(1));
    CHECK(c.at("footprint") == "unknown");
    CHECK(verdict_of(c, "footprint") == "unverified");
    CHECK_FALSE(has_note(c, "different land pattern"));
    CHECK(has_note(c, "both records state the same body size"));
    CHECK(c.at("grade") == "minor_review");  // the pads are unverified: never a drop-in
    CHECK(c.at("status") != "recommended");

    const json b = rank_in("timeBase", orig, bigger);
    INFO(b.dump(1));
    CHECK(b.at("footprint") == "different_case");
    CHECK(has_note(b, "different land pattern"));
    CHECK(penalty_of(c) < penalty_of(b));

    // Turned by 90 degrees it is the same body; 0.1 mm wider it is not.
    json turned = same, wider = same;
    turned["length_m"] = same.at("width_m");
    turned["width_m"] = same.at("length_m");
    wider["width_m"] = same.at("width_m").get<double>() + 1e-4;
    CHECK(rank_in("timeBase", orig, turned).at("footprint") == "unknown");
    CHECK(rank_in("timeBase", orig, wider).at("footprint") == "different_case");
}

// ABT #4038: LQW18AS22NG00 stores its 0.7 A rated current as 0.7000000000000001 and
// CW161009A-22NJ its Isat as 0.7: the last bit read as "saturates below the original's rated
// current" (a WARN). AIMC-0603-22NJ-T (Isat 0.3 A) is a real shortfall and stays rejected.
TEST_CASE("ABT #4038: an Isat equal to the original's rated current is not a shortfall",
          "[w7-mag][abt-4038][crossref][magnetic]") {
    const json rows = magnetic_rows_by_mpn("qarlos_4038_isat_equal_rating.ndjson");
    REQUIRE(rows.size() == 3);
    const json orig = magnetic_spec(rows.at("LQW18AS22NG00"));
    const json equal = magnetic_spec(rows.at("CW161009A-22NJ"));
    const json lower = magnetic_spec(rows.at("AIMC-0603-22NJ-T"));
    // Premise: no Isat on the original, and the substitute's is lower by the last bit only.
    REQUIRE(orig.at("saturation_current").is_null());
    REQUIRE(equal.at("saturation_current").get<double>() < orig.at("rated_current").get<double>());
    REQUIRE(equal.at("saturation_current").get<double>() ==
            Catch::Approx(orig.at("rated_current").get<double>()).epsilon(1e-12));

    const json c = rank_in("magnetic", orig, equal);
    INFO(c.dump(1));
    CHECK(verdict_of(c, "saturation_current") == "unverified");
    CHECK_FALSE(has_note(c, "saturates below the original's rated current"));

    const json l = rank_in("magnetic", orig, lower);
    INFO(l.dump(1));
    CHECK(verdict_of(l, "saturation_current") == "fail");
    CHECK(l.at("status") == "no_substitute");
    CHECK(has_note(l, "saturates below the original's rated current"));
}

// ABT #4039: an FFC/FPC connector joins a cable to one board. Its matedHeight is its height above
// the board (Molex prints the same figure as "Height"), so it takes the height rule, not the
// board-to-board one. Old code: a mated_height_m row and a "board-to-board" note on every pair
// below, a FAIL for the shorter part too, and no height row.
TEST_CASE("ABT #4039: an FFC/FPC mated height is compared as a height above the board",
          "[w7-mag][abt-4039][crossref][connector]") {
    const json rows = connector_rows_by_mpn("qarlos_4039_ffc_height.ndjson");
    REQUIRE(rows.size() == 7);
    const auto spec = [&](const char* mpn) { return connector_spec(rows.at(mpn)); };

    // The ticket's pairs: the original states no height at all, so there is nothing to compare.
    const json te = spec("3-215911-0");
    for (const char* m : {"2005280300", "522073060", "39532305"}) {
        const json c = rank_in("connector", te, spec(m));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "mated_height_m").empty());
        CHECK_FALSE(has_note(c, "board-to-board"));
    }

    const json h27 = spec("522073060"), h19 = spec("2005280300");
    REQUIRE(h27.at("mated_heights_m") == json::array({0.0027}));
    REQUIRE(h19.at("mated_heights_m") == json::array({0.0019}));

    // 2.7 -> 1.9 mm: shorter fits.
    const json shorter = rank_in("connector", h27, h19);
    INFO(shorter.dump(1));
    CHECK(verdict_of(shorter, "mated_height_m").empty());
    CHECK_FALSE(has_note(shorter, "board-to-board"));
    CHECK(verdict_of(shorter, "height") == "pass");
    CHECK(shorter.at("height_fit") == "fits");
    CHECK(shorter.at("grade") == "minor_review");  // fewer mating cycles, nothing else

    // 1.9 -> 2.7 mm (+42 %): taller, a warning.
    const json taller = rank_in("connector", h19, h27);
    INFO(taller.dump(1));
    CHECK(verdict_of(taller, "height") == "warn");
    CHECK(taller.at("height_fit") == "taller");
    CHECK(has_note(taller, "taller than the original: 1.9 -> 2.7 mm"));

    // 1.0 -> 2.0 mm (both print it as "Height"): twice the height does not fit the envelope.
    const json low = spec("5034803000");
    const json much = rank_in("connector", low, spec("524353072"));
    INFO(much.dump(1));
    CHECK(verdict_of(much, "height") == "fail");
    CHECK(much.at("height_fit") == "much_taller");
    CHECK(much.at("grade") == "redesign");

    // Against a record that states its own mechanical.height (Hirose, 2.5 mm).
    const json hirose = spec("FH41-30S-0.5SH(05)");
    REQUIRE(hirose.at("height_m").get<double>() == Catch::Approx(0.0025));
    REQUIRE(hirose.at("mated_heights_m").is_null());
    CHECK(rank_in("connector", low, hirose).at("height_fit") == "much_taller");
    CHECK(rank_in("connector", hirose, low).at("height_fit") == "fits");

    // The figure comes from mating.matesWith: when that field rests on a retracted source only,
    // the height cannot read 'fits' (either side).
    json o_retracted = h27, s_retracted = h19;
    o_retracted["retracted_fields"] = json::array({"mating.matesWith"});
    s_retracted["retracted_fields"] = json::array({"mating.matesWith"});
    for (const json& c :
         {rank_in("connector", o_retracted, h19), rank_in("connector", h27, s_retracted)}) {
        INFO(c.dump(1));
        CHECK(verdict_of(c, "height") == "unverified");
        CHECK(c.at("height_fit") == "unknown");
    }
}

// ABT #530: EDAC 392-020-541-108 (card edge, 2.54 mm) ranked Molex 1718523520, no pitch on record,
// with penalty 0; TE 2232521-1 (4.2 mm) did the same with Molex 2068321203. An unstated pitch now
// costs what any unverified land costs, less than a pitch known to differ (10844122, 6.35 mm).
TEST_CASE("ABT #530: a connector with no pitch on record pays for an unverified land",
          "[w7-mag][abt-530][crossref][connector]") {
    const json rows = connector_rows_by_mpn("qarlos_530_connector_pitch.ndjson");
    REQUIRE(rows.size() == 7);
    const auto spec = [&](const char* mpn) { return connector_spec(rows.at(mpn)); };
    const double land = kelvin::crossref::kUnknownDimPenalty;

    const auto check = [&](const char* o, const char* s) {
        const json orig = spec(o), none = spec(s);
        REQUIRE(orig.at("pitch_mm").is_number());
        REQUIRE(none.at("pitch_mm").is_null());
        const json c = rank_in("connector", orig, none);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "pitch_mm") == "unverified");
        CHECK(has_note(c, "contact pitch not established"));
        CHECK(c.at("grade") == "minor_review");
        // The same record stating the original's pitch costs exactly the land rung less.
        json stated = none;
        stated["pitch_mm"] = orig.at("pitch_mm");
        CHECK(penalty_of(c) - penalty_of(rank_in("connector", orig, stated)) ==
              Catch::Approx(land));
        // An original that states no pitch charges nobody for it.
        json blind = orig;
        blind["pitch_mm"] = nullptr;
        CHECK(penalty_of(rank_in("connector", blind, none)) < land);
        return penalty_of(c);
    };
    const double edge = check("392-020-541-108", "1718523520");
    const json edge_orig = spec("392-020-541-108");
    CHECK(penalty_of(rank_in("connector", edge_orig, spec("392-020-520-101"))) < edge);

    const double header = check("2232521-1", "2068321203");
    const json header_orig = spec("2232521-1");
    CHECK(penalty_of(rank_in("connector", header_orig, spec("1-1586041-2"))) < header);
    const json differs = rank_in("connector", header_orig, spec("10844122"));
    CHECK(verdict_of(differs, "pitch_mm") == "fail");
    CHECK(header < penalty_of(differs));
}
