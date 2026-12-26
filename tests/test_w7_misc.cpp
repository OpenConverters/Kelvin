// Fix wave of Qarlos rounds 52-53: spread-spectrum clocks, bipolar transistors, package names and two
// explanations. Real records, copied verbatim from TAS 179d9a8 into tests/fixtures/w7_misc_*.ndjson,
// extracted into a shard, serialised and read back, browsed (the row the web receives), turned into
// the ranker spec the way web/src/crossref.js builds it, and ranked.
#include <stdexcept>
#include <string>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "Index.hpp"
#include "Views.hpp"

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
    s["spread_bandwidth"] = num_at(r, "spread_bandwidth");  // v34 (ABT #4143)
    s["spread_mode"] = raw(r, "spread_mode");               // v34 (ABT #4143)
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
// The original ranked against one substitute on its own; a rejected one is returned as well.
json rank_in(const char* category, const json& orig, const json& sub) {
    kelvin::crossref::Options opt;
    opt.original_verified = true;
    opt.max_results = 12;
    const json r = kelvin::crossref::cross_reference(category, orig, json::array({sub}), opt);
    REQUIRE(r.at("candidates").size() == 1);
    return r.at("candidates").at(0);
}
}  // namespace

// ── ABT #4143: spread-spectrum clocks ────────────────────────────────────────────────────────
// EC2600ETTS-14.7456M TR (fixed frequency, +/-100 ppm) took ASSVP-14.7456MHZ-R-C16, modulated by
// +/-2 %, first and with no word. On the old code the row has no spread_bandwidth and the result has
// neither the parameter nor a note, so every case below fails there.
namespace {
json timing_rows() {
    const json rows = rows_by_mpn(kelvin::deserialize_timing_shard(kelvin::serialize_shard(
        kelvin::build_timing_shard(fixture("w7_misc_timing.ndjson")))));
    REQUIRE(rows.size() == 7);
    return rows;
}
json rank_timing(const json& rows, const char* o, const char* s) {
    return rank_in("timeBase", timing_spec(rows.at(o)), timing_spec(rows.at(s)));
}
}  // namespace

TEST_CASE("ABT #4143: the timing row carries the spread-spectrum bandwidth and mode",
          "[w7-misc][w7-4143][timing][index]") {
    const json r = timing_rows();
    CHECK(r.at("ASSVP-14.7456MHZ-R-C16").at("spread_bandwidth") == 0.02);
    CHECK(r.at("ASSVP-14.7456MHZ-R-C16").at("spread_mode") == "centerSpread");
    CHECK(r.at("ASSVP-25.000MHZ-D02-T").at("spread_bandwidth") == 0.005);
    CHECK(r.at("ASSVP-25.000MHZ-D02-T").at("spread_mode") == "downSpread");
    CHECK(r.at("EC2600ETTS-14.7456M TR").at("spread_bandwidth").is_null());
    CHECK(r.at("EC2600ETTS-14.7456M TR").at("spread_mode").is_null());
}

TEST_CASE("ABT #4143: a spread-spectrum part for a fixed-frequency original fails, major_review",
          "[w7-misc][w7-4143][crossref][timing]") {
    const json c = rank_timing(timing_rows(), "EC2600ETTS-14.7456M TR", "ASSVP-14.7456MHZ-R-C16");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "spread_bandwidth") == "fail");
    CHECK(c.at("grade") == "major_review");
    CHECK(has_note(c, "modulated +/-2 % around the nominal frequency (20000 ppm)"));
    CHECK(has_note(c, "the original's record states no spread spectrum"));
    CHECK(c.at("direction") != "upgrade");
    CHECK(c.at("direction") != "equivalent");
}

TEST_CASE("ABT #4143: two spread-spectrum parts are compared on the band they cover",
          "[w7-misc][w7-4143][crossref][timing]") {
    const json r = timing_rows();
    {  // +/-0.25 % -> +/-1 %: outside.
        const json c = rank_timing(r, "ASSVP-25.000MHZ-C02-T", "ASSVP-25.000MHZ-C08-T");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "spread_bandwidth") == "fail");
        CHECK(c.at("grade") == "major_review");
    }
    {  // 0.5 % down -> +/-0.25 %: a smaller figure, but it goes above the nominal frequency.
        const json c = rank_timing(r, "ASSVP-25.000MHZ-D02-T", "ASSVP-25.000MHZ-C02-T");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "spread_bandwidth") == "fail");
        CHECK(has_note(c, "0.5 % below the nominal frequency"));
    }
    {  // +/-1 % -> +/-0.25 %: inside, less EMI reduction.
        const json c = rank_timing(r, "ASSVP-25.000MHZ-C08-T", "ASSVP-25.000MHZ-C02-T");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "spread_bandwidth") == "warn");
        CHECK(has_note(c, "less spread-spectrum modulation"));
        CHECK(c.at("grade") == "minor_review");
    }
    {  // The same modulation.
        const json c = rank_timing(r, "ASSVP-25.000MHZ-C08-T", "ASSVP-25.000MHZ-C08");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "spread_bandwidth") == "pass");
        CHECK_FALSE(has_note(c, "spread"));
    }
}

TEST_CASE("ABT #4143: a spread-spectrum original against a record stating none is unverified",
          "[w7-misc][w7-4143][crossref][timing]") {
    const json c = rank_timing(timing_rows(), "ASSVP-25.000MHZ-C08", "ASVDVN-25.000MHz-LC-T");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "spread_bandwidth") == "unverified");
    CHECK(has_note(c, "the original is a spread-spectrum clock, modulated +/-1 % around"));
    CHECK(c.at("grade") != "drop_in");
    CHECK(c.at("direction") != "upgrade");
    CHECK(c.at("direction") != "equivalent");
}

TEST_CASE("ABT #4143: half of a spread-spectrum modulation, or an unknown mode, throws",
          "[w7-misc][w7-4143][crossref][timing]") {
    const json r = timing_rows();
    const json orig = timing_spec(r.at("EC2600ETTS-14.7456M TR"));
    json half = timing_spec(r.at("ASSVP-14.7456MHZ-R-C16"));
    half["spread_mode"] = nullptr;
    CHECK_THROWS_AS(rank_in("timeBase", orig, half), std::invalid_argument);
    half["spread_mode"] = "upSpread";
    CHECK_THROWS_AS(rank_in("timeBase", orig, half), std::invalid_argument);
}

// ── ABT #4145: a BJT gain or saturation voltage the substitute does not state ─────────────────
namespace {
// web/src/crossref.js XREF bjt spec().
json bjt_spec(const json& r) {
    json s = base(r);
    s["vceo"] = num_at(r, "vceo_rated");
    s["ic"] = num_at(r, "ic_continuous");
    s["hfe_min"] = num_at(r, "hfe_min");
    s["hfe_ic"] = num_at(r, "hfe_ic");
    s["transition_frequency"] = num_at(r, "transition_frequency");
    s["power_dissipation"] = num_at(r, "power_dissipation");
    s["polarity"] = str_or_null(r, "polarity");
    s["vce_sat"] = num_at(r, "vce_sat");
    s["vce_sat_ic"] = num_at(r, "vce_sat_ic");
    s["tj_max"] = raw(r, "tj_max");
    s["technology"] = r.value("technology", "");
    s["qualification"] = r.value("qualification", "");
    s["prebiased"] = r.contains("prebiased") && r["prebiased"].is_boolean() ? r["prebiased"]
                                                                            : json(nullptr);
    s["bias_r1"] = num_at(r, "bias_r1");
    s["bias_r2"] = num_at(r, "bias_r2");
    s["bias_r2_open"] = r.value("bias_r2_open", false);
    s["darlington"] = r.value("darlington_stated", false) ? r.at("darlington") : json(nullptr);
    s["vcbo"] = num_at(r, "vcbo_rated");
    s["hfe_max"] = num_at(r, "hfe_max");
    s["input_voltage_max"] = num_at(r, "input_voltage_max");                  // v34 (ABT #4026)
    s["input_reverse_voltage_max"] = num_at(r, "input_reverse_voltage_max");  // v34 (ABT #4026)
    s["package_power_dissipation"] = num_at(r, "package_power_dissipation");  // v34 (ABT #3652)
    s["power_dissipation_basis"] = raw(r, "power_dissipation_basis");         // v34 (ABT #3739)
    s["die_configuration"] = str_or_null(r, "die_configuration");
    s["internal_connection"] = str_or_null(r, "internal_connection");
    return s;
}
json bjt_rows() {
    return rows_by_mpn(kelvin::deserialize_bjt_shard(kelvin::serialize_shard(
        kelvin::build_bjt_shard(fixture("w7_misc_bjt.ndjson")))));
}
json rank_bjt(const json& rows, const char* o, const char* s) {
    return rank_in("bjt", bjt_spec(rows.at(o)), bjt_spec(rows.at(s)));
}
}  // namespace

// The old code said nothing about the gain and graded the pair drop_in.
TEST_CASE("ABT #4145: a substitute stating no hFE minimum is noted and capped at minor_review",
          "[w7-misc][w7-4145][crossref][bjt][hfe]") {
    const json r = bjt_rows();
    REQUIRE(r.at("NSVMUN5131T1G").at("hfe_min") == 8.0);
    REQUIRE(r.at("PDTA123EU").at("hfe_min").is_null());
    const json c = rank_bjt(r, "NSVMUN5131T1G", "PDTA123EU");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "hfe_min") == "unverified");
    CHECK(has_note(c, "the original guarantees a DC current gain hFE >= 8 at 0.005 A; the "
                      "substitute's record states no minimum"));
    CHECK(c.at("grade") == "minor_review");

    // The other way round there is no figure to miss: no such note.
    const json u = rank_bjt(r, "PDTA123EU", "NSVMUN5131T1G");
    INFO(u.dump(1));
    CHECK_FALSE(has_note(u, "the substitute's record states no minimum"));
}

TEST_CASE("ABT #4145: a substitute stating no Vce(sat) is noted with the original's figure",
          "[w7-misc][w7-4145][crossref][bjt][vce_sat]") {
    const json r = bjt_rows();
    const json a = rank_bjt(r, "NSS12501UW3T2G", "PHPT60415NY-Q");
    INFO(a.dump(1));
    CHECK(verdict_of(a, "vce_sat") == "unverified");
    CHECK(has_note(a, "the original's collector-emitter saturation voltage is 0.035 V at 1 A; the "
                      "substitute's record states none"));
    const json b = rank_bjt(r, "TTA2097", "PBSS5560PA");
    INFO(b.dump(1));
    CHECK(verdict_of(b, "vce_sat") == "unverified");
    CHECK(has_note(b, "the original's collector-emitter saturation voltage is 0.27 V at 1.6 A; the "
                      "substitute's record states none"));
}

// ── ABT #4146: the direction when the Darlington state or the gain basis is unverified ────────
// NJVMJD112T4G (Darlington, hFE >= 1000 at 2 A) -> PHPT610030NK-Q (hFE >= 150 at 0.5 A, no
// Darlington statement) read 'upgrade' on the old code.
TEST_CASE("ABT #4146: a one-sided Darlington or an unverified gain basis is no 'upgrade'",
          "[w7-misc][w7-4146][crossref][bjt][direction]") {
    const json r = bjt_rows();
    const json c = rank_bjt(r, "NJVMJD112T4G", "PHPT610030NK-Q");
    INFO(c.dump(1));
    REQUIRE(verdict_of(c, "darlington") == "unverified");
    REQUIRE(verdict_of(c, "hfe_basis") == "unverified");
    CHECK(c.at("direction") == "unknown");
    CHECK(c.at("grade") != "drop_in");
}

// Each gap on its own, on the original's own copy with one field changed: 'equivalent' on the old
// code. The unchanged copy keeps 'equivalent' (the fuzz self-copy invariant).
TEST_CASE("ABT #4146: each gap alone makes the direction unknown, a part's own copy keeps it",
          "[w7-misc][w7-4146][crossref][bjt][direction]") {
    const json o = bjt_spec(bjt_rows().at("NJVMJD112T4G"));
    json copy = o;
    copy["mpn"] = "copy";
    const json same = rank_in("bjt", o, copy);
    INFO(same.dump(1));
    CHECK(same.at("direction") == "equivalent");

    json silent = copy;
    silent["darlington"] = nullptr;
    const json d = rank_in("bjt", o, silent);
    INFO(d.dump(1));
    CHECK(verdict_of(d, "darlington") == "unverified");
    CHECK(d.at("direction") == "unknown");

    json other_current = copy;
    other_current["hfe_ic"] = 0.5;
    const json h = rank_in("bjt", o, other_current);
    INFO(h.dump(1));
    CHECK(verdict_of(h, "hfe_basis") == "unverified");
    CHECK(h.at("direction") == "unknown");
}

// ── ABT #4147: two explanations that did not match the pair ──────────────────────────────────
namespace {
// web/src/crossref.js XREF varistor spec().
json varistor_spec(const json& r) {
    json s = base(r);
    s["value_si"] = num_at(r, "varistor_voltage");
    s["max_continuous_dc_voltage"] = num_at(r, "max_continuous_dc_voltage");
    s["max_continuous_ac_voltage"] = num_at(r, "max_continuous_ac_voltage");
    s["energy_absorption"] = num_at(r, "energy_absorption");
    s["energy_absorption_2ms"] = num_at(r, "energy_absorption_2ms");
    s["clamping_voltage"] = num_at(r, "clamping_voltage");
    s["peak_surge_current"] = num_at(r, "peak_surge_current");
    s["capacitance"] = num_at(r, "capacitance");
    s["diameter_kind"] = raw(r, "diameter_kind");
    s["diameter_min"] = num_at(r, "diameter_min");
    s["surge_waveform"] = r.value("surge_waveform", "");
    s["clamping_current"] = num_at(r, "clamping_current");
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["technology"] = r.value("technology", "");
    return s;
}
}  // namespace

// The old reason was "a critical rating falls far below the original", with no figure.
TEST_CASE("ABT #4147: a rejection on a critical rating names the rating and both values",
          "[w7-misc][w7-4147][crossref][varistor]") {
    const json rows = rows_by_mpn(kelvin::deserialize_varistor_shard(kelvin::serialize_shard(
        kelvin::build_varistor_shard(fixture("w7_misc_varistor.ndjson")))));
    const json o = varistor_spec(rows.at("V10P75P")), s = varistor_spec(rows.at("CV75K14BL1"));
    REQUIRE(o.at("max_continuous_dc_voltage") == 102.0);
    REQUIRE(s.at("max_continuous_dc_voltage") == 100.0);
    const json c = rank_in("varistor", o, s);
    INFO(c.dump(1));
    CHECK(c.at("status") == "no_substitute");
    CHECK(verdict_of(c, "max_continuous_dc_voltage") == "fail");
    const std::string reason = c.at("reason");
    CHECK(reason.find("maximum continuous DC voltage") != std::string::npos);
    CHECK(reason.find("100 V is below the original's 102 V") != std::string::npos);
    CHECK(reason.find("far below") == std::string::npos);
}

// "7050 4-SMD" against "4-SMD, No Lead": the old note said the ORIGINAL states no land dimensions.
TEST_CASE("ABT #4147: a substitute that states no land is named as the one that does not",
          "[w7-misc][w7-4147][crossref][timing][footprint]") {
    const json rows = rows_by_mpn(kelvin::deserialize_timing_shard(kelvin::serialize_shard(
        kelvin::build_timing_shard(fixture("w7_misc_timing_land.ndjson")))));
    const char *sized = "EC2600ETTS-14.7456M TR", *generic = "ASD-14.7456MHZ-LCS-T";
    REQUIRE(rows.at(sized).at("caseCode") == "7050 4-SMD");
    REQUIRE(rows.at(generic).at("caseCode") == "4-SMD, No Lead");
    const json c = rank_timing(rows, sized, generic);
    INFO(c.dump(1));
    CHECK(verdict_of(c, "footprint") == "unverified");
    CHECK(has_note(c, "the original is 7050 4-SMD; the substitute's record states no land "
                      "dimensions and no case size"));
    CHECK_FALSE(has_note(c, "the original's record states no land dimensions"));

    // The other way round it is the original that states none: that sentence stays.
    const json r = rank_timing(rows, generic, sized);
    INFO(r.dump(1));
    CHECK(has_note(r, "the original's record states no land dimensions"));
    CHECK_FALSE(has_note(r, "the substitute's record states no land"));
}

// ── ABT #4146: a gain minimum only the original states (decided 2026-12-26) ──────────────────
// NSVMUN5131T1G's own copy with the minimum removed: nothing else differs, so the old code read
// 'equivalent'. PDTA123EU, whose record states no minimum, keeps its direction against its copy.
TEST_CASE("ABT #4146: a substitute stating no hFE minimum makes the direction unknown",
          "[w7-misc][w7-4146][crossref][bjt][direction]") {
    const json r = bjt_rows();
    const json o = bjt_spec(r.at("NSVMUN5131T1G"));
    json copy = o;
    copy["mpn"] = "copy";
    const json same = rank_in("bjt", o, copy);
    INFO(same.dump(1));
    CHECK(same.at("direction") == "equivalent");

    json silent = copy;
    silent["hfe_min"] = nullptr;
    silent["hfe_ic"] = nullptr;
    const json c = rank_in("bjt", o, silent);
    INFO(c.dump(1));
    CHECK(c.at("direction") == "unknown");
    CHECK(c.at("grade") == "minor_review");

    const json real = rank_bjt(r, "NSVMUN5131T1G", "PDTA123EU");
    INFO(real.dump(1));
    CHECK(real.at("direction") != "upgrade");
    CHECK(real.at("direction") != "equivalent");

    const json none = bjt_spec(r.at("PDTA123EU"));
    json none_copy = none;
    none_copy["mpn"] = "copy";
    const json n = rank_in("bjt", none, none_copy);
    INFO(n.dump(1));
    CHECK(n.at("direction") == "equivalent");
}

// ── ABT #4144: SOJ, TO-264 and "SOT-89 / PCP-1" ──────────────────────────────────────────────
TEST_CASE("ABT #4144: SOJ is surface mount, TO-264 is through hole", "[w7-misc][w7-4144][mount]") {
    using namespace kelvin::crossref;
    CHECK(mount_class("", "4-SOJ, 9.40mm pitch") == "smd");
    CHECK(mount_class("", "4-SOJ, 5.50mm pitch") == "smd");
    // Every spelling the catalogue uses (MOSFET, IGBT and BJT case strings).
    for (const char* p : {"TO-264", "TO-264-3", "TO-264-5", "TO-264AA", "TO-264 PLUS", "TO-264I",
                          "TO-264JD", "TO-264K", "TO-264U", "TO-264 (IXYK)"}) {
        INFO(p);
        CHECK(mount_class("", p) == "leaded");
        CHECK(through_hole_by_outline(p));
    }
    // Unchanged neighbours.
    CHECK(mount_class("", "TO-263") == "");
    CHECK(mount_class("", "TO-268") == "");
}

// On the old code each pair was minor_review with "mount type not established".
TEST_CASE("ABT #4144: a through-hole part for an SOJ or SOT323 one is rejected",
          "[w7-misc][w7-4144][crossref][mount]") {
    const json t = rows_by_mpn(kelvin::deserialize_timing_shard(kelvin::serialize_shard(
        kelvin::build_timing_shard(fixture("w7_misc_package_timing.ndjson")))));
    const json x = rank_timing(t, "ECS-60-32-7SX-TR", "ATS060A");
    INFO(x.dump(1));
    CHECK(x.at("status") == "no_substitute");
    CHECK_FALSE(has_note(x, "mount type not established"));

    const json b = rows_by_mpn(kelvin::deserialize_bjt_shard(kelvin::serialize_shard(
        kelvin::build_bjt_shard(fixture("w7_misc_package_bjt.ndjson")))));
    for (const char* to264 : {"MJL4281AG", "NJL0281DG"}) {
        const json q = rank_bjt(b, "MMSTA42", to264);
        INFO(q.dump(1));
        CHECK(q.at("status") == "no_substitute");
        CHECK_FALSE(has_note(q, "mount type not established"));
    }
}

TEST_CASE("ABT #4144: 'SOT-89 / PCP-1' is the SOT-89, a bare PCP-1 is not",
          "[w7-misc][w7-4144][crossref][bjt][footprint]") {
    using kelvin::crossref::canonical_transistor_case;
    CHECK(canonical_transistor_case("SOT-89 / PCP-1") == canonical_transistor_case("SOT89"));
    CHECK(canonical_transistor_case("PCP-1") != canonical_transistor_case("SOT89"));
    CHECK(canonical_transistor_case("SOT-89-5") != canonical_transistor_case("SOT89"));

    const json b = rows_by_mpn(kelvin::deserialize_bjt_shard(kelvin::serialize_shard(
        kelvin::build_bjt_shard(fixture("w7_misc_package_bjt.ndjson")))));
    const json c = rank_bjt(b, "2DD1664R", "2SD1624S-TD-E");
    INFO(c.dump(1));
    CHECK(c.at("footprint") != "different_case");
    CHECK_FALSE(has_note(c, "different land pattern"));
}
