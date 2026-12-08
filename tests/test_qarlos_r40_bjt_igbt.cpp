// Qarlos rounds 40-42 (Kelvin v27 49e5758, TAS 5bcf4c5 shards 2026-12-06), the BJT / IGBT batch.
// Real catalogue records, copied verbatim from the live data
// (tools/qarlos/bench/refresh-1203/public-data/bjts.ndjson) into tests/fixtures/qarlos_3*.ndjson.
// Each is extracted into a shard by the real shard builder, read back through browse_rows (the
// row the web receives), turned into the ranker spec the way web/src/crossref.js builds it, and
// ranked.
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

// web/src/crossref.js XREF bjt spec().
json bjt_spec(const json& r) {
    json s = base(r);
    s["vceo"] = num_at(r, "vceo_rated");
    s["ic"] = num_at(r, "ic_continuous");
    s["hfe_min"] = num_at(r, "hfe_min");
    s["hfe_ic"] = num_at(r, "hfe_ic");
    s["transition_frequency"] = num_at(r, "transition_frequency");
    s["power_dissipation"] = num_at(r, "power_dissipation");
    s["polarity"] = r.contains("polarity") && r["polarity"].is_string() &&
                            !r["polarity"].get<std::string>().empty()
                        ? r["polarity"]
                        : json(nullptr);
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
    s["vcbo"] = num_at(r, "vcbo_rated");
    s["hfe_max"] = num_at(r, "hfe_max");
    return s;
}

template <class Shard>
json rows_by_mpn(const Shard& sh) {
    json m = json::object();
    const json page = kelvin::browse::browse_rows(sh, json{{"limit", 100}});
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

json bjt_rows(const char* file, size_t n) {
    const json rows = rows_by_mpn(kelvin::build_bjt_shard(fixture(file)));
    REQUIRE(rows.size() == n);
    return rows;
}
json rank_bjt(const json& rows, const char* o, const char* s) {
    const json r = kelvin::crossref::cross_reference("bjt", bjt_spec(rows.at(o)),
                                                     json::array({bjt_spec(rows.at(s))}));
    REQUIRE(r.at("candidates").size() == 1);
    return r["candidates"][0];
}
}  // namespace

// ABT #3093 (Qarlos seed 39321787): Central 2N3020 (V_CBO 140 V) took onsemi BC63916-D27Z
// (V_CBO 100 V) with nothing said: the row carried no collector-base voltage. Rule R1
// (2026-12-08): a lower V_CBO WARNs with a note naming both ratings; one stated by one record only
// is UNVERIFIED with a note; neither stated, no row.
TEST_CASE("ABT #3093: a lower BJT V_CBO warns and the note names both ratings",
          "[abt-3093][crossref][bjt][vcbo]") {
    const json rows = bjt_rows("qarlos_3093_bjt_vcbo.ndjson", 4);
    // Premise: the extractor carries collectorBaseVoltage where the record states it.
    REQUIRE(rows.at("2N3020").at("vcbo_rated") == 140.0);
    REQUIRE(rows.at("BC63916-D27Z").at("vcbo_rated") == 100.0);
    REQUIRE(rows.at("MMBTH10Q").at("vcbo_rated").is_null());
    REQUIRE(rows.at("BD679AS").at("vcbo_rated").is_null());

    const json c = rank_bjt(rows, "2N3020", "BC63916-D27Z");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "vcbo") == "warn");
    CHECK(has_note(c, "lower collector-base voltage rating (Vcbo): 100 V against the original's "
                      "140 V"));

    // The reverse pair: a higher V_CBO passes, nothing said.
    const json r = rank_bjt(rows, "BC63916-D27Z", "2N3020");
    INFO(r.dump(1));
    CHECK(verdict_of(r, "vcbo") == "pass");
    CHECK_FALSE(has_note(r, "Vcbo"));
}

TEST_CASE("ABT #3093: a BJT V_CBO stated by one record only is unverified with a note",
          "[abt-3093][crossref][bjt][vcbo]") {
    const json rows = bjt_rows("qarlos_3093_bjt_vcbo.ndjson", 4);
    const json o = rank_bjt(rows, "2N3020", "BD679AS");
    INFO(o.dump(1));
    CHECK(verdict_of(o, "vcbo") == "unverified");
    CHECK(has_note(o, "the original's collector-base voltage rating (Vcbo) is 140 V; the "
                      "substitute's record states none"));

    const json s = rank_bjt(rows, "MMBTH10Q", "BC63916-D27Z");
    INFO(s.dump(1));
    CHECK(verdict_of(s, "vcbo") == "unverified");
    CHECK(has_note(s, "collector-base voltage rating (Vcbo) stated by the substitute only "
                      "(100 V)"));

    // Neither states one: no row and no note.
    const json n = rank_bjt(rows, "MMBTH10Q", "BD679AS");
    INFO(n.dump(1));
    CHECK(verdict_of(n, "vcbo").empty());
    CHECK_FALSE(has_note(n, "Vcbo"));
}

// ABT #3187 (Qarlos seed 39950161): Infineon BC847BL3 (hFE 200-450, a B gain group) took onsemi
// BC550CTA (hFE 420-800, a C group) as an 'upgrade' with no note: the row carried only the
// minimum gain. Rule R1 (2026-12-08): the stated maximum gain is compared in its natural
// direction, a higher maximum WARNs with a note naming both ranges; one stated by one record only
// is UNVERIFIED with a note; neither stated, no row.
TEST_CASE("ABT #3187: a higher stated maximum hFE warns and names both gain ranges",
          "[abt-3187][crossref][bjt][hfe]") {
    const json rows = bjt_rows("qarlos_3187_bjt_hfe_max.ndjson", 4);
    // Premise: the extractor carries dcCurrentGain.maximum, and only a stated one.
    REQUIRE(rows.at("BC847BL3").at("hfe_max") == 450.0);
    REQUIRE(rows.at("BC550CTA").at("hfe_max") == 800.0);
    REQUIRE(rows.at("2N3020").at("hfe_max") == 200.0);
    REQUIRE(rows.at("BD679AS").at("hfe_max").is_null());
    REQUIRE(rows.at("BD679AS").at("hfe_min") == 750.0);

    const json c = rank_bjt(rows, "BC847BL3", "BC550CTA");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "hfe_max") == "warn");
    CHECK(has_note(c, "higher maximum DC current gain: hFE 420-800 against the original's "
                      "200-450 (a different gain group)"));
    CHECK(c.at("direction") != "upgrade");

    // The reverse pair: a lower maximum stays inside the original's bound, nothing said.
    const json r = rank_bjt(rows, "BC550CTA", "BC847BL3");
    INFO(r.dump(1));
    CHECK(verdict_of(r, "hfe_max") == "pass");
    CHECK_FALSE(has_note(r, "maximum DC current gain"));
}

TEST_CASE("ABT #3187: a maximum hFE stated by one record only is unverified with a note",
          "[abt-3187][crossref][bjt][hfe]") {
    const json rows = bjt_rows("qarlos_3187_bjt_hfe_max.ndjson", 4);
    const json o = rank_bjt(rows, "2N3020", "BD679AS");
    INFO(o.dump(1));
    CHECK(verdict_of(o, "hfe_max") == "unverified");
    CHECK(has_note(o, "the original's maximum DC current gain is hFE 200; the substitute's "
                      "record states no maximum"));

    const json s = rank_bjt(rows, "BD679AS", "2N3020");
    INFO(s.dump(1));
    CHECK(verdict_of(s, "hfe_max") == "unverified");
    CHECK(has_note(s, "maximum DC current gain stated by the substitute only (hFE 200)"));
}

// ABT #3188 (Qarlos seed 39950161): Nexperia PBSS4032NT (a 2.6 A switching transistor, no fT on
// record) came back 'recommended / drop_in' for Diodes MMBTH10Q (fT 650 MHz, an RF transistor):
// the fT row was UNVERIFIED with no word. Rule R1 (2026-12-08): one side unstated = UNVERIFIED
// with a note naming the side that states it.
TEST_CASE("ABT #3188: an fT stated by one record only is unverified with a note",
          "[abt-3188][crossref][bjt][ft]") {
    const json rows = bjt_rows("qarlos_3188_bjt_ft.ndjson", 4);
    // Premise: the original states fT, the substitute does not.
    REQUIRE(rows.at("MMBTH10Q").at("transition_frequency") == 650e6);
    REQUIRE(rows.at("PBSS4032NT").at("transition_frequency").is_null());

    const json c = rank_bjt(rows, "MMBTH10Q", "PBSS4032NT");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "transition_frequency") == "unverified");
    CHECK(has_note(c, "the original's transition frequency (fT) is 650 MHz; the substitute's "
                      "record states none"));

    // The other side: BD679AS states no fT, 2N3020 states 100 MHz.
    REQUIRE(rows.at("BD679AS").at("transition_frequency").is_null());
    const json s = rank_bjt(rows, "BD679AS", "2N3020");
    INFO(s.dump(1));
    CHECK(verdict_of(s, "transition_frequency") == "unverified");
    CHECK(has_note(s, "transition frequency (fT) stated by the substitute only (100 MHz)"));

    // Neither states fT: no row and no note.
    const json b = rank_bjt(rows, "PBSS4032NT", "BD679AS");
    INFO(b.dump(1));
    CHECK(verdict_of(b, "transition_frequency").empty());
    CHECK_FALSE(has_note(b, "transition frequency (fT)"));
}
