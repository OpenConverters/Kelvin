// Qarlos round 38 analog batch (ABT #2931, #2932, #2933, #2934, #2935, #2949, #2963, #2977). Real
// catalogue records, copied verbatim from the live data
// (tools/qarlos/bench/refresh-1203/public-data) into tests/fixtures/qarlos_29*.ndjson. Each is
// extracted into a shard, browsed (the row the web receives), turned into the ranker spec the way
// web/src/crossref.js builds it, and ranked.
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

// web/src/crossref.js XREF analog spec().
json analog_spec(const json& r) {
    json s = base(r);
    s["subtype"] = str_or_null(r, "device_type");
    s["channels"] = num_at(r, "channels");
    s["supply_min_V"] = num_at(r, "vsupply_min");
    s["supply_max_V"] = num_at(r, "vsupply_max");
    s["gbw"] = num_at(r, "gain_bandwidth");
    s["slew_rate"] = num_at(r, "slew_rate");
    s["input_offset_voltage"] = raw(r, "input_offset_voltage");
    s["input_bias_current"] = raw(r, "input_bias_current");
    s["cmrr_db"] = num_at(r, "cmrr");
    s["resolution"] = num_at(r, "resolution");
    s["sample_rate"] = num_at(r, "sample_rate");
    s["offset_drift"] = num_at(r, "offset_drift");
    s["quiescent_current"] = num_at(r, "quiescent_current");
    s["propagation_delay"] = num_at(r, "propagation_delay");
    s["on_resistance"] = num_at(r, "on_resistance");
    for (const char* k : {"rail_to_rail_input", "rail_to_rail_output", "output_stage",
                          "architecture", "configuration"})
        s[k] = str_or_null(r, k);
    s["forward_channels"] = raw(r, "forward_channels");
    s["reverse_channels"] = raw(r, "reverse_channels");
    s["gain_min"] = num_at(r, "minimum_gain");
    s["gain_max"] = num_at(r, "maximum_gain");
    s["isolation_voltage_V"] = num_at(r, "isolation_voltage_rms");
    s["isolation_duration_s"] = num_at(r, "isolation_duration_s");
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["fixed_gain"] = num_at(r, "fixed_gain");
    s["snr_db"] = num_at(r, "snr");
    s["snr_frequency"] = raw(r, "snr_frequency");
    s["qualification"] = r.value("qualification", "");
    s["data_rate"] = num_at(r, "data_rate");  // v27 (ABT #2933)
    s["bandwidth"] = num_at(r, "bandwidth");  // v27 (ABT #2977)
    s["charge_injection"] = raw(r, "charge_injection");  // v27 (ABT #2931), signed
    s["default_output_state"] = str_or_null(r, "default_output_state");  // v27 (ABT #2932)
    s["shutdown_pins"] = raw(r, "shutdown_pins");  // v27 (ABT #2949), 0 is stated
    return s;
}

template <class Shard>
json rows_by_mpn(const Shard& sh) {
    json m = json::object();
    const json b = kelvin::browse::browse_rows(sh, json{{"limit", 100}});
    for (const auto& r : b.at("rows")) m[r.at("mpn").get<std::string>()] = r;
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

json isolators() {
    return rows_by_mpn(kelvin::build_analog_shard(fixture("qarlos_2932_isolators.ndjson")));
}
}  // namespace

// ABT #2934. Mornsun TD541S-41H5 states electrical.propagationDelay {nominal 8 ns, maximum 13 ns}
// (AAS digitalIsolator: a PEAS dimensionWithTolerance). The extractor read it with a scalar-only
// getter, so the row carried none and the delay was never compared against TI ISOW7841AQDWEQ1
// ({nominal 13 ns, maximum 17.6 ns}) or ISOW7741DFMR ({7.6, 10.7, 15.7 ns}). Resolved with the
// canonical resolver (nominal), the kAnalog propagation_delay row grades both (lower is better,
// up to 2x warns).
TEST_CASE("ABT #2934: an isolator's propagation delay stated as {nominal, maximum} is extracted "
          "and compared",
          "[qarlos-2934][crossref][analog]") {
    const json rows = isolators();
    REQUIRE(rows.size() == 4);
    REQUIRE(rows.at("TD541S-41H5").value("propagation_delay", 0.0) == 8e-9);
    REQUIRE(rows.at("ISOW7841AQDWEQ1").value("propagation_delay", 0.0) == 1.3e-8);
    REQUIRE(rows.at("ISOW7741DFMR").value("propagation_delay", 0.0) == 1.07e-8);

    const json r = kelvin::crossref::cross_reference(
        "analog", analog_spec(rows.at("TD541S-41H5")),
        json::array({analog_spec(rows.at("ISOW7841AQDWEQ1")),
                     analog_spec(rows.at("ISOW7741DFMR"))}));
    for (const char* mpn : {"ISOW7841AQDWEQ1", "ISOW7741DFMR"}) {
        const json* c = cand(r, mpn);
        REQUIRE(c != nullptr);
        INFO(c->dump(1));
        CHECK(verdict_of(*c, "propagation_delay") == "warn");
    }
}

// ABT #2935. A digital isolator states no electrical.supply: AAS digitalIsolator gives each side
// of the barrier its own window (side1Supply / side2Supply). Mornsun TD541S-41H5 states side 1 as
// 4.75-5.25 V, TI ISOW7841AQDWEQ1 as 3.0-5.5 V; neither reached the row, so the supply range was
// null and never checked. Read, the supply rows grade the pair (3.0-5.5 V covers 4.75-5.25 V),
// and ISOW7741DFMR, stating no side supply, is the one-sided primary axis it is everywhere else.
TEST_CASE("ABT #2935: an isolator's side-1 supply window is the row's supply range and is checked",
          "[qarlos-2935][crossref][analog]") {
    const json rows = isolators();
    REQUIRE(rows.at("TD541S-41H5").value("vsupply_min", 0.0) == 4.75);
    REQUIRE(rows.at("TD541S-41H5").value("vsupply_max", 0.0) == 5.25);
    REQUIRE(rows.at("ISOW7841AQDWEQ1").value("vsupply_min", 0.0) == 3.0);
    REQUIRE(rows.at("ISOW7841AQDWEQ1").value("vsupply_max", 0.0) == 5.5);
    REQUIRE(rows.at("ISOW7741DFMR").at("vsupply_min").is_null());

    const json r = kelvin::crossref::cross_reference(
        "analog", analog_spec(rows.at("TD541S-41H5")),
        json::array({analog_spec(rows.at("ISOW7841AQDWEQ1")),
                     analog_spec(rows.at("ISOW7741DFMR"))}));
    const json* wide = cand(r, "ISOW7841AQDWEQ1");
    REQUIRE(wide != nullptr);
    {
        INFO(wide->dump(1));
        CHECK(verdict_of(*wide, "supply_min_V") == "pass");
        CHECK(verdict_of(*wide, "supply_max_V") == "pass");
    }
    const json* none = cand(r, "ISOW7741DFMR");
    REQUIRE(none != nullptr);
    {
        INFO(none->dump(1));
        CHECK(verdict_of(*none, "supply_min_V") == "unverified");
        CHECK(has_note(*none, "supply range stated by one record only: the original's record "
                              "states 4.75-5.25 V"));
        CHECK(none->value("grade", "") != "drop_in");
    }
}

// ABT #2933. Mornsun TD541S-41H5 states electrical.maximumDataRate 150 Mbit/s; TI ISOW7741DFMR
// states 100 Mbit/s and came back 'equivalent': the row carried no data rate. Carried, the
// kAnalog data_rate row (the sample rate's rule: down to 0.9x warns, below FAILs) fails it with
// a note naming both figures. The mirror (TD541S-41H5 for ISOW7741DFMR) passes.
TEST_CASE("ABT #2933: an isolator's maximum data rate is carried and graded, lower = regression",
          "[qarlos-2933][crossref][analog]") {
    const json rows = isolators();
    REQUIRE(rows.at("TD541S-41H5").value("data_rate", 0.0) == 150e6);
    REQUIRE(rows.at("ISOW7741DFMR").value("data_rate", 0.0) == 100e6);

    const json r = kelvin::crossref::cross_reference(
        "analog", analog_spec(rows.at("TD541S-41H5")),
        json::array({analog_spec(rows.at("ISOW7741DFMR"))}));
    const json* c = cand(r, "ISOW7741DFMR");
    REQUIRE(c != nullptr);
    {
        INFO(c->dump(1));
        CHECK(verdict_of(*c, "data_rate") == "fail");
        CHECK(has_note(*c, "lower maximum data rate: 100 Mbit/s against the original's "
                           "150 Mbit/s"));
        CHECK(c->value("direction", "") != "equivalent");
        CHECK(c->value("direction", "") != "upgrade");
        CHECK(c->value("grade", "") != "drop_in");
    }

    const json back = kelvin::crossref::cross_reference(
        "analog", analog_spec(rows.at("ISOW7741DFMR")),
        json::array({analog_spec(rows.at("TD541S-41H5"))}));
    const json* m = cand(back, "TD541S-41H5");
    REQUIRE(m != nullptr);
    INFO(m->dump(1));
    CHECK(verdict_of(*m, "data_rate") == "pass");
    CHECK_FALSE(has_note(*m, "maximum data rate"));
}

// ABT #2977. TI SN74CBT3257C (quad SPDT bus switch) states electrical.bandwidth 200 MHz; the row
// dropped it, so no switch's bandwidth was ever compared or mentioned. Carried, the kAnalog
// bandwidth row (the GBW's rule: down to 0.7x warns, below FAILs) passes TMUX1574 (2 GHz), fails
// SN74CB3T3257 (100 MHz) with a note naming both, and leaves Vishay DG333A (none stated)
// UNVERIFIED with a note.
TEST_CASE("ABT #2977: a switch's -3 dB bandwidth is carried, graded and disclosed",
          "[qarlos-2977][crossref][analog]") {
    const json rows = rows_by_mpn(
        kelvin::build_analog_shard(fixture("qarlos_2977_switch_bandwidth.ndjson")));
    REQUIRE(rows.size() == 4);
    REQUIRE(rows.at("SN74CBT3257C").value("bandwidth", 0.0) == 200e6);
    REQUIRE(rows.at("SN74CB3T3257").value("bandwidth", 0.0) == 100e6);
    REQUIRE(rows.at("DG333A").at("bandwidth").is_null());

    const json r = kelvin::crossref::cross_reference(
        "analog", analog_spec(rows.at("SN74CBT3257C")),
        json::array({analog_spec(rows.at("TMUX1574")), analog_spec(rows.at("SN74CB3T3257")),
                     analog_spec(rows.at("DG333A"))}));
    const json* wide = cand(r, "TMUX1574");
    REQUIRE(wide != nullptr);
    {
        INFO(wide->dump(1));
        CHECK(verdict_of(*wide, "bandwidth") == "pass");
        CHECK_FALSE(has_note(*wide, "bandwidth"));
    }
    const json* narrow = cand(r, "SN74CB3T3257");
    REQUIRE(narrow != nullptr);
    {
        INFO(narrow->dump(1));
        CHECK(verdict_of(*narrow, "bandwidth") == "fail");
        CHECK(has_note(*narrow, "lower -3 dB bandwidth: 100 MHz against the original's 200 MHz"));
        CHECK(narrow->value("grade", "") != "drop_in");
    }
    const json* none = cand(r, "DG333A");
    REQUIRE(none != nullptr);
    {
        INFO(none->dump(1));
        CHECK(verdict_of(*none, "bandwidth") == "unverified");
        CHECK(has_note(*none, "the original's -3 dB on-path bandwidth is 200 MHz; the "
                              "substitute's record states none"));
    }
}

// ABT #2931. Vishay DG604E (4:1 multiplexer) states electrical.chargeInjection -0.3 pC; Analog
// Devices ADG5404F states 680 pC, about 2000x more, and nothing compared or mentioned it: the
// row dropped the field. No rule grades charge injection (no band is set), so it is carried and
// DISCLOSED: an UNVERIFIED charge_injection row and a note naming both figures; TI TMUX1204
// (none stated) gets the row and a note that it states none. The disclosure changes no grade.
TEST_CASE("ABT #2931: a multiplexer's charge injection is carried and disclosed, not graded",
          "[qarlos-2931][crossref][analog]") {
    const json rows = rows_by_mpn(
        kelvin::build_analog_shard(fixture("qarlos_2931_mux_charge_injection.ndjson")));
    REQUIRE(rows.size() == 3);
    REQUIRE(rows.at("DG604E").value("charge_injection", 0.0) == -3e-13);
    REQUIRE(rows.at("ADG5404F").value("charge_injection", 0.0) == 6.8e-10);
    REQUIRE(rows.at("TMUX1204").at("charge_injection").is_null());

    const json r = kelvin::crossref::cross_reference(
        "analog", analog_spec(rows.at("DG604E")),
        json::array({analog_spec(rows.at("ADG5404F")), analog_spec(rows.at("TMUX1204"))}));
    const json* big = cand(r, "ADG5404F");
    REQUIRE(big != nullptr);
    {
        INFO(big->dump(1));
        CHECK(verdict_of(*big, "charge_injection") == "unverified");
        CHECK(has_note(*big, "charge injection not graded (no rule is set for it): the original "
                             "states -0.3 pC, the substitute 680 pC, 2267x the original's "
                             "magnitude"));
    }
    const json* none = cand(r, "TMUX1204");
    REQUIRE(none != nullptr);
    {
        INFO(none->dump(1));
        CHECK(verdict_of(*none, "charge_injection") == "unverified");
        CHECK(has_note(*none, "the original states a charge injection of -0.3 pC; the "
                              "substitute's record states none"));
    }
    // Disclosure only: the same pair ranked without the field reaches the same grade.
    json o = analog_spec(rows.at("DG604E")), s = analog_spec(rows.at("ADG5404F"));
    o["charge_injection"] = nullptr;
    s["charge_injection"] = nullptr;
    const json bare = kelvin::crossref::cross_reference("analog", o, json::array({s}));
    REQUIRE(bare.at("candidates").size() == 1);
    CHECK(bare["candidates"][0].value("grade", "") == big->value("grade", ""));
    CHECK(bare["candidates"][0].value("direction", "") == big->value("direction", ""));
}

// ABT #2932. Mornsun TD541S-41H5 states electrical.defaultOutputState "high"; TI ISOW7741FDFMR
// (the F suffix) states "low" and was offered with no word: the row dropped the field. Owner
// 2026-12-05: two different stated levels are a WARN with a note naming both, so the pair is no
// drop-in. ISOW7741DFMR (also "high") adds neither; ISOW7841AQDWEQ1 (none stated) is UNVERIFIED
// with a note.
TEST_CASE("ABT #2932: an isolator's default output state is carried and a different one warns",
          "[qarlos-2932][crossref][analog]") {
    const json rows = isolators();
    REQUIRE(rows.at("TD541S-41H5").value("default_output_state", "") == "high");
    REQUIRE(rows.at("ISOW7741FDFMR").value("default_output_state", "") == "low");
    REQUIRE(rows.at("ISOW7741DFMR").value("default_output_state", "") == "high");

    const json r = kelvin::crossref::cross_reference(
        "analog", analog_spec(rows.at("TD541S-41H5")),
        json::array({analog_spec(rows.at("ISOW7741FDFMR")),
                     analog_spec(rows.at("ISOW7741DFMR"))}));
    const json* low = cand(r, "ISOW7741FDFMR");
    REQUIRE(low != nullptr);
    {
        INFO(low->dump(1));
        CHECK(verdict_of(*low, "default_output_state") == "warn");
        CHECK(has_note(*low, "default output state differs: with its input side unpowered or "
                             "open the original's outputs go high, the substitute's low"));
        CHECK(low->value("grade", "") != "drop_in");
        CHECK(low->value("status", "") != "recommended");
    }
    const json* high = cand(r, "ISOW7741DFMR");
    REQUIRE(high != nullptr);
    {
        INFO(high->dump(1));
        CHECK(verdict_of(*high, "default_output_state") == "");
        CHECK_FALSE(has_note(*high, "default output state"));
    }
}

// ABT #2949. TI TLV2373 (dual op amp) has two shutdown pins in its pinout (1SHDN, 2SHDN); TI
// TLV2372, the same amplifier without them, states a pinout with none. Owner 2026-12-05: a lost
// shutdown pin is a FEATURE row — FAIL, demoted, and the direction never 'upgrade' or
// 'equivalent' (ABT #2803). Maxim MAX44242 (the candidate Qarlos saw) states no pinout, so
// whether it has the function is unknown: UNVERIFIED with a note. The mirror (TLV2373 for
// TLV2372) passes the row.
TEST_CASE("ABT #2949: a substitute with fewer shutdown pins fails a feature row",
          "[qarlos-2949][crossref][analog]") {
    const json rows = rows_by_mpn(
        kelvin::build_analog_shard(fixture("qarlos_2949_shutdown_pins.ndjson")));
    REQUIRE(rows.size() == 3);
    REQUIRE(rows.at("TLV2373").value("shutdown_pins", -1.0) == 2.0);
    REQUIRE(rows.at("TLV2372").value("shutdown_pins", -1.0) == 0.0);
    REQUIRE(rows.at("MAX44242").at("shutdown_pins").is_null());

    const json r = kelvin::crossref::cross_reference(
        "analog", analog_spec(rows.at("TLV2373")),
        json::array({analog_spec(rows.at("TLV2372")), analog_spec(rows.at("MAX44242"))}));
    const json* lost = cand(r, "TLV2372");
    REQUIRE(lost != nullptr);
    {
        INFO(lost->dump(1));
        CHECK(verdict_of(*lost, "shutdown_pins") == "fail");
        CHECK(has_note(*lost, "the original's pinout has 2 shutdown pins; the substitute's has 0 "
                              "— the shutdown function is lost"));
        CHECK(lost->value("direction", "") != "upgrade");
        CHECK(lost->value("direction", "") != "equivalent");
        CHECK(lost->value("grade", "") != "drop_in");
    }
    const json* unknown = cand(r, "MAX44242");
    REQUIRE(unknown != nullptr);
    {
        INFO(unknown->dump(1));
        CHECK(verdict_of(*unknown, "shutdown_pins") == "unverified");
        CHECK(has_note(*unknown, "the original's pinout has 2 shutdown pins; the substitute's "
                                 "record states no pinout"));
    }

    const json back = kelvin::crossref::cross_reference(
        "analog", analog_spec(rows.at("TLV2372")),
        json::array({analog_spec(rows.at("TLV2373"))}));
    const json* m = cand(back, "TLV2373");
    REQUIRE(m != nullptr);
    INFO(m->dump(1));
    CHECK(verdict_of(*m, "shutdown_pins") == "");
    CHECK_FALSE(has_note(*m, "shutdown"));
}

// ABT #2963. Analog Devices LT1125 runs from 8-44 V; TI OPA4397, OPA4392 and OPA4328 run from
// 1.7-5.5 V at most and came back major_review: the supply rows band each end only. Owner
// 2026-12-05: a window that does not overlap the original's at all is REJECTED, with a note naming
// both ranges; partial overlap (TI TLV9144, 2.7-18 V) keeps the table's bands and gets the note.
TEST_CASE("ABT #2963: a supply window that does not overlap the original's rejects",
          "[qarlos-2963][crossref][analog]") {
    const json rows = rows_by_mpn(
        kelvin::build_analog_shard(fixture("qarlos_2963_supply_window.ndjson")));
    REQUIRE(rows.size() == 5);
    REQUIRE(rows.at("LT1125").value("vsupply_min", 0.0) == 8.0);
    REQUIRE(rows.at("LT1125").value("vsupply_max", 0.0) == 44.0);

    json pool = json::array();
    for (const char* m : {"OPA4397", "OPA4392", "OPA4328", "TLV9144"})
        pool.push_back(analog_spec(rows.at(m)));
    const json r = kelvin::crossref::cross_reference("analog", analog_spec(rows.at("LT1125")),
                                                     pool);
    for (const char* mpn : {"OPA4397", "OPA4392", "OPA4328"}) {
        const json* c = cand(r, mpn);
        REQUIRE(c != nullptr);
        INFO(c->dump(1));
        CHECK(c->value("status", "") == "no_substitute");
        CHECK(c->value("reason", "") == "supply window does not overlap the original's");
        CHECK(has_note(*c, "supply window does not overlap the original's: the original runs "
                           "from 8-44 V, the substitute from "));
    }
    const json* part = cand(r, "TLV9144");
    REQUIRE(part != nullptr);
    INFO(part->dump(1));
    CHECK(part->value("status", "") != "no_substitute");
    CHECK(verdict_of(*part, "supply_max_V") == "fail");
    CHECK(has_note(*part, "supply window does not cover the original's: the original runs from "
                          "8-44 V, the substitute from 2.7-18 V"));
}
