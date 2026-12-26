// ABT #4012 and #3642: the status and the package a part's orderable codes state. Real records,
// copied verbatim from TAS 179d9a8 into tests/fixtures/w7_order_*.ndjson, extracted into a shard,
// browsed (the row the web receives), turned into the ranker spec the way web/src/crossref.js
// builds it, and ranked. The cases marked (rule) feed the decision function directly: no
// catalogue record has that combination.
#include <algorithm>
#include <fstream>
#include <initializer_list>
#include <optional>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "Index.hpp"
#include "OrderCodeFacts.hpp"
#include "Views.hpp"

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
    s["order_code_statuses"] =
        r.contains("orderCodeStatuses") ? r["orderCodeStatuses"] : json::array();
    s["order_code_packages"] =
        r.contains("orderCodePackages") ? r["orderCodePackages"] : json::array();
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
    s["data_rate"] = num_at(r, "data_rate");
    s["bandwidth"] = num_at(r, "bandwidth");
    s["charge_injection"] = raw(r, "charge_injection");
    s["default_output_state"] = str_or_null(r, "default_output_state");
    s["shutdown_pins"] = raw(r, "shutdown_pins");
    s["sfdr_db"] = num_at(r, "sfdr");                                  // v27 (ABT #3146)
    s["pinout_pins"] = raw(r, "pinout_pins");                          // v27 (ABT #3125)
    s["output_enable"] = str_or_null(r, "output_enable");              // v27 (ABT #3170)
    s["isolated_power_current"] = num_at(r, "isolated_power_current");    // v27 (ABT #3169)
    s["isolated_power_vout_min"] = num_at(r, "isolated_power_vout_min");  // v27 (ABT #3169)
    s["isolated_power_vout_max"] = num_at(r, "isolated_power_vout_max");  // v27 (ABT #3169)
    s["cmti"] = num_at(r, "cmti");                                     // v27 (ABT #3171)
    s["output_current"] = num_at(r, "output_current");                 // v33 (ABT #3731)
    s["isolation_class"] = raw(r, "isolation_class");                  // v33 (ABT #4064)
    return s;
}

template <class Shard>
json rows_by_mpn(const Shard& sh) {
    json m = json::object();
    const json b = kelvin::browse::browse_rows(sh, json{{"limit", 100}});
    for (const auto& r : b.at("rows")) m[r.at("mpn").get<std::string>()] = r;
    return m;
}

// web/src/crossref.js XREF igbt spec(), the fields these pairs use.
json igbt_spec(const json& r) {
    json s = base(r);
    s["vces"] = num_at(r, "vces_rated");
    s["ic"] = num_at(r, "ic_continuous");
    s["vce_sat"] = num_at(r, "vce_sat");
    s["vce_sat_ic"] = num_at(r, "vce_sat_ic");
    s["technology"] = r.value("technology", "");
    s["rth_jc"] = num_at(r, "rth_jc");
    s["tj_max"] = raw(r, "tj_max");
    return s;
}
// web/src/crossref.js XREF mosfet spec(), the scalar fields.
json mosfet_spec(const json& r) {
    json s = base(r);
    s["vds"] = num_at(r, "vds_rated");
    s["id"] = num_at(r, "id_continuous");
    s["rds_on"] = num_at(r, "rds_on");
    s["qg"] = num_at(r, "qg_total");
    s["coss"] = num_at(r, "coss");
    s["coss_vds"] = num_at(r, "coss_vds");
    s["vgs_threshold_max"] = num_at(r, "vgs_threshold_max");
    s["vgs_threshold_typ"] = num_at(r, "vgs_threshold_typ");
    s["rds_on_vgs"] = num_at(r, "rds_on_vgs");
    s["vgs_max"] = num_at(r, "vgs_max");
    s["technology"] = r.value("technology", "");
    s["qualification"] = r.value("qualification", "");
    s["channel"] = str_or_null(r, "channel");
    s["die_configuration"] = str_or_null(r, "die_configuration");
    s["internal_connection"] = str_or_null(r, "internal_connection");
    s["tj_max"] = raw(r, "tj_max");
    s["power_dissipation"] = num_at(r, "power_dissipation");
    return s;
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
// One candidate, scored. The caller keeps the result.
json scored(const std::string& cat, const json& original, const json& substitute) {
    const json x = kelvin::crossref::cross_reference(cat, original, json::array({substitute}));
    REQUIRE(x.at("candidates").size() == 1);
    return x.at("candidates")[0];
}
json analog_rows() {
    return rows_by_mpn(kelvin::build_analog_shard(fixture("w7_order_analog_ics.ndjson")));
}
json analog_pair(const json& r, const char* o, const char* s) {
    INFO(o << " -> " << s);
    return scored("analog", analog_spec(r.at(o)), analog_spec(r.at(s)));
}
json igbt_rows() {
    return rows_by_mpn(kelvin::build_igbt_shard(fixture("w7_order_igbts.ndjson")));
}
json mosfet_rows() {
    return rows_by_mpn(kelvin::build_mosfet_shard(fixture("w7_order_mosfets.ndjson")));
}
using Strings = std::vector<std::string>;
}  // namespace

TEST_CASE("order codes: the row carries the distinct statuses and packages the codes state",
          "[w7-order]") {
    const json r = analog_rows();
    CHECK(r.at("TLV2432").at("orderCodeStatuses") == json::array({"production", "obsolete"}));
    CHECK(r.at("TLV2432").at("orderCodePackages") == json::array({"SOIC (D)"}));
    CHECK(r.at("MCP6472").at("orderCodePackages") == json::array({"MSOP", "SOIC", "TDFN"}));
    CHECK_FALSE(r.at("MCP6472").contains("orderCodeStatuses"));  // no code states one
    // One code states none: "" is among them.
    CHECK(r.at("OPA4244").at("orderCodeStatuses") == json::array({"", "obsolete"}));
    CHECK_FALSE(r.at("SI86S640FC-AS1").contains("orderCodePackages"));  // no codes at all
}

TEST_CASE("order codes: both lists survive writing and reading the shard", "[w7-order]") {
    const auto built = kelvin::build_analog_shard(fixture("w7_order_analog_ics.ndjson"));
    const auto back = kelvin::deserialize_analog_shard(kelvin::serialize_shard(built));
    REQUIRE(back.rows.size() == built.rows.size());
    size_t statuses = 0, packages = 0;
    for (size_t i = 0; i < back.rows.size(); ++i) {
        CHECK(back.rows[i].mpn == built.rows[i].mpn);
        CHECK(back.rows[i].order_code_statuses == built.rows[i].order_code_statuses);
        CHECK(back.rows[i].order_code_packages == built.rows[i].order_code_packages);
        statuses += !back.rows[i].order_code_statuses.empty();
        packages += !back.rows[i].order_code_packages.empty();
    }
    CHECK(statuses > 0);
    CHECK(packages > 0);
}

TEST_CASE("order codes: a status or package that is not a string, or blank, is a typed error",
          "[w7-order]") {
    using R = kelvin::MalformedOrderableCodes::Reason;
    std::ifstream in(fixture("w7_order_igbts.ndjson"));
    std::string line;
    REQUIRE(std::getline(in, line));
    const json env = json::parse(line);
    auto reason = [&](const char* key, const json& v) -> std::optional<R> {
        json e = env;
        json entry = {{"code", "X1"}};
        entry[key] = v;
        e.at("semiconductor").at("igbt").at("manufacturerInfo")["orderableCodes"] =
            json::array({entry});
        try {
            kelvin::extract_igbt(e);
        } catch (const kelvin::MalformedOrderableCodes& x) {
            return x.reason;
        }
        return std::nullopt;
    };
    CHECK_FALSE(reason("status", "nrnd").has_value());
    CHECK(reason("status", 1) == R::StatusNotAString);
    CHECK(reason("status", nullptr) == R::StatusNotAString);
    CHECK(reason("status", " ") == R::StatusBlank);
    CHECK(reason("package", json::array()) == R::PackageNotAString);
    CHECK(reason("package", "") == R::PackageBlank);
}

// ── #4012 ────────────────────────────────────────────────────────────────────
TEST_CASE("ABT #4012: a part with no status takes the one status its codes share", "[w7-order]") {
    const json r = igbt_rows();
    REQUIRE(r.at("IKD15N60RF").at("lifecycleStatus").is_null());
    // nrnd: the ordinary NRND row (before: 'unverified', "status not stated", drop_in).
    const json nrnd = scored("igbt", igbt_spec(r.at("STGD10HF60KD")), igbt_spec(r.at("IKD15N60RF")));
    CHECK(verdict_of(nrnd, "lifecycle") == "warn");
    CHECK(nrnd.at("grade") != "drop_in");
    CHECK(has_note(nrnd, "NRND"));
    CHECK(has_note(nrnd, "'nrnd' is what its orderable codes state"));
    CHECK_FALSE(has_note(nrnd, "status not stated"));
    // obsolete: the ordinary obsolete FAIL.
    const json self = igbt_spec(r.at("IHW20N65R5"));
    const json dead = scored("igbt", self, self);
    CHECK(verdict_of(dead, "lifecycle") == "fail");
    CHECK(dead.at("grade") != "drop_in");
    CHECK(dead.at("grade") != "minor_review");
    // production on every code: in production, no lifecycle row.
    const json live = igbt_spec(r.at("IGB15N65S5"));
    const json ok = scored("igbt", live, live);
    CHECK(verdict_of(ok, "lifecycle").empty());
    CHECK_FALSE(has_note(ok, "status not stated"));
}

TEST_CASE("ABT #4012: production against codes that all say otherwise is unverified and capped",
          "[w7-order]") {
    const json r = mosfet_rows();
    REQUIRE(r.at("IPF013N04NF2S").at("lifecycleStatus") == "production");
    REQUIRE(r.at("IPF013N04NF2S").at("orderCodeStatuses") == json::array({"nrnd"}));
    // Against itself every other row passes, so the grade is the lifecycle's alone (before: no
    // lifecycle row, no note).
    const json self = mosfet_spec(r.at("IPF013N04NF2S"));
    const json c = scored("mosfet", self, self);
    CHECK(verdict_of(c, "lifecycle") == "unverified");
    CHECK(c.at("grade") == "minor_review");
    CHECK(c.at("status") != "recommended");
    CHECK(has_note(c, "contradicts itself"));
    CHECK(has_note(c, "(nrnd)"));
}

TEST_CASE("ABT #4012: how the part's and the codes' statuses are read together (rule)",
          "[w7-order]") {
    using kelvin::crossref::OrderCodeLifecycle;
    using kelvin::crossref::read_order_code_lifecycle;
    auto kind = [](const char* part, const Strings& codes) {
        return read_order_code_lifecycle(part, codes).kind;
    };
    CHECK(kind("", {}) == OrderCodeLifecycle::NotUsed);
    CHECK(kind("", {"production"}) == OrderCodeLifecycle::FromCodes);
    CHECK(kind("", {"", "obsolete"}) == OrderCodeLifecycle::FromCodes);  // OPA4244
    CHECK(read_order_code_lifecycle("", {"", "obsolete"}).status == "obsolete");
    CHECK(kind("", {"", "production"}) == OrderCodeLifecycle::PartlyProduction);
    CHECK(kind("", {"production", "obsolete"}) == OrderCodeLifecycle::CodesDiffer);
    CHECK(kind("", {"nrnd", "obsolete"}) == OrderCodeLifecycle::CodesDiffer);
    CHECK(kind("production", {"nrnd", "obsolete"}) == OrderCodeLifecycle::Contradiction);
    // A code that states none may be the one in production; one that states it is.
    CHECK(kind("production", {"nrnd", ""}) == OrderCodeLifecycle::NotUsed);
    CHECK(kind("production", {"production", "obsolete"}) == OrderCodeLifecycle::NotUsed);
    // A stated non-production part status always stands.
    CHECK(kind("preview", {"production"}) == OrderCodeLifecycle::NotUsed);
}

TEST_CASE("ABT #4012: codes with different statuses are noted and never production (rule)",
          "[w7-order]") {
    const json r = igbt_rows();
    const json original = igbt_spec(r.at("IGB15N65S5"));
    json mixed = original;
    mixed["order_code_statuses"] = {"production", "obsolete"};
    const json c = scored("igbt", original, mixed);
    CHECK(verdict_of(c, "lifecycle") == "warn");
    CHECK(c.at("grade") != "drop_in");
    CHECK(has_note(c, "different statuses (production, obsolete)"));
    json partly = original;
    partly["order_code_statuses"] = {"production", ""};
    CHECK(verdict_of(scored("igbt", original, partly), "lifecycle") == "unverified");
    json wrong = original;
    wrong["order_code_statuses"] = "nrnd";
    CHECK_THROWS_AS(scored("igbt", original, wrong), std::invalid_argument);
}

// ── #3642 ────────────────────────────────────────────────────────────────────
TEST_CASE("ABT #3642: one package on every code is the part's package", "[w7-order]") {
    const json r = analog_rows();
    REQUIRE_FALSE(r.at("ISO7641FM").contains("caseCode"));
    // The same drawing on both (before: footprint 'unknown').
    const json same = analog_pair(r, "ISO7641FC", "ISO7641FM");
    CHECK(same.at("footprint") == "fits");
    CHECK(verdict_of(same, "footprint") == "pass");
    const json adc = analog_pair(r, "ADC3549", "ADC3569");
    CHECK(adc.at("footprint") == "fits");
    // SSOP (DBQ) against SOIC (DW): another package.
    const json other = analog_pair(r, "ISO6540", "ISO6740-Q1");
    CHECK(other.at("footprint") == "different_case");
    CHECK(other.at("grade") != "drop_in");
    CHECK(has_note(other, "SSOP (DBQ)"));
    CHECK(has_note(other, "SOIC (DW)"));
}

TEST_CASE("ABT #3642: a package on the codes is physical data", "[w7-order]") {
    const json r = analog_rows();
    REQUIRE(r.at("SI86S640FC-AS1").at("caseCode") == "NB SOIC-16");
    // Before: "the substitute's record states no physical data at all".
    const json c = analog_pair(r, "SI86S640FC-AS1", "ISO6540");
    CHECK_FALSE(has_note(c, "no physical data"));
    CHECK(c.at("footprint") == "different_case");
}

TEST_CASE("ABT #3642: several packages leave the footprint unverified and are listed",
          "[w7-order]") {
    const json r = analog_rows();
    // Against itself: no other row rejects it first.
    const json c = analog_pair(r, "MCP6472", "MCP6472");
    CHECK(c.at("footprint") == "unknown");
    CHECK(verdict_of(c, "footprint") == "unverified");
    CHECK(c.at("grade") != "drop_in");
    CHECK(has_note(c, "MSOP, SOIC, TDFN"));
    CHECK(has_note(c, "do not settle on one package"));
    // Every one of them is surface-mount, so the mount is established.
    CHECK(verdict_of(c, "mounting").empty());
    CHECK_FALSE(has_note(c, "mount type not established"));
}

TEST_CASE("ABT #3642: \"SOIC (D)\" is not a different case from \"SOIC\"", "[w7-order]") {
    const json r = analog_rows();
    REQUIRE(r.at("TLV2170").at("caseCode") == "SOIC");
    // TLV2422 states its package on its order codes only.
    REQUIRE_FALSE(r.at("TLV2422").contains("caseCode"));
    REQUIRE(r.at("TLV2422").at("orderCodePackages") == json::array({"SOIC (D)"}));
    const json c = analog_pair(r, "TLV2422", "TLV2170");
    CHECK(c.at("footprint") == "unknown");
    CHECK_FALSE(has_note(c, "different package/case"));
    CHECK(has_note(c, "do not establish the same outline"));
}

TEST_CASE("ABT #3642: how two package names compare (rule)", "[w7-order]") {
    using namespace kelvin::crossref;
    auto match = [](const char* a, const char* b, std::optional<double> la = std::nullopt,
                    std::optional<double> lb = std::nullopt) {
        return package_outline_match("analog", a, b, la, lb);
    };
    CHECK(match("SOIC (D)", "SOIC (D)") == OutlineMatch::Same);
    CHECK(match("SOIC (D)", "SOIC") == OutlineMatch::NotEstablished);
    CHECK(match("8-Lead SOIC", "SOIC (D)") == OutlineMatch::NotEstablished);
    CHECK(match("SOIC (Narrow)", "SOIC (D)") == OutlineMatch::NotEstablished);
    CHECK(match("SOIC (D)", "SOIC (DW)") == OutlineMatch::Different);
    CHECK(match("SOIC (D)", "TSSOP") == OutlineMatch::Different);
    CHECK(match("MSOP", "VSSOP (DGK)") == OutlineMatch::NotEstablished);
    CHECK(match("SOP (NS)", "SOIC") == OutlineMatch::NotEstablished);
    CHECK(match("SOIC (D)", "SOIC (D)", 8, 14) == OutlineMatch::Different);
    CHECK(match("VQFN (RGC)", "VQFN (RGC)", 64, 65) == OutlineMatch::Same);  // exposed pad
    CHECK(package_designator("VQFN (RGZ)") == "RGZ");
    CHECK(package_designator("SOIC (Narrow)").empty());
    CHECK(package_designator("TO252 (DPAK)").empty());
    CHECK(package_designator("QFN (3x3)").empty());
    CHECK(package_family("16-Lead LFCSP (3mm x 3mm w/ EP)") == PackageFamily::Leadless);
    CHECK(package_family("HTSSOP (PWP)") == PackageFamily::Tssop);
    CHECK(package_family("HVSSOP (DGN)") == PackageFamily::Msop);
    CHECK(package_family("SOP (NS)") == PackageFamily::Unknown);
}

TEST_CASE("ABT #3642: what a list of code packages establishes (rule)", "[w7-order]") {
    using kelvin::crossref::order_code_outline;
    using Kind = kelvin::crossref::OrderCodeOutline::Kind;
    CHECK(order_code_outline("analog", {}).kind == Kind::None);
    const auto one = order_code_outline("analog", {"LQFP (NEY)"});  // ADC12040
    CHECK(one.kind == Kind::One);
    CHECK(one.package == "LQFP (NEY)");
    CHECK(one.mount == "smd");
    const auto mixed = order_code_outline("analog", {"SOIC (D)", "PDIP (P)"});  // INA106
    CHECK(mixed.kind == Kind::Several);
    CHECK(mixed.mount.empty());
    // A code that states no package has not agreed (TLV2252AM).
    const auto partly = order_code_outline("analog", {"CDIP (JG)", ""});
    CHECK(partly.kind == Kind::Several);
    CHECK(partly.mount.empty());
    CHECK(partly.listed == "CDIP (JG); no package on some codes");
}
