// Qarlos rounds 42-44, the second fix wave, BJT / IGBT batch (2026-12-13). Real catalogue records,
// copied verbatim from tools/qarlos/bench/refresh-1203/public-data/{bjts,igbts}.ndjson into
// tests/fixtures/qarlos_<id>_*.ndjson. Each is extracted into a shard by the real shard builder,
// read back through browse_rows (the row the web receives), turned into the ranker spec the way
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
    s["darlington"] = r.value("darlington_stated", false) ? r.at("darlington") : json(nullptr);
    s["vcbo"] = num_at(r, "vcbo_rated");
    s["hfe_max"] = num_at(r, "hfe_max");
    return s;
}

// web/src/crossref.js XREF igbt spec().
json igbt_spec(const json& r) {
    json s = base(r);
    s["vces"] = num_at(r, "vces_rated");
    s["ic"] = num_at(r, "ic_continuous");
    s["vce_sat"] = num_at(r, "vce_sat");
    s["vce_sat_ic"] = num_at(r, "vce_sat_ic");
    s["technology"] = r.value("technology", "");
    s["rth_jc"] = num_at(r, "rth_jc");
    s["eoff"] = num_at(r, "eoff");
    s["short_circuit_time"] = num_at(r, "short_circuit_time");
    s["ic_points_tc"] = raw(r, "ic_points_tc");
    s["ic_points_a"] = raw(r, "ic_points_a");
    s["tj_max"] = raw(r, "tj_max");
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
json igbt_rows(const char* file, size_t n) {
    const json rows = rows_by_mpn(kelvin::build_igbt_shard(fixture(file)));
    REQUIRE(rows.size() == n);
    return rows;
}
json rank_igbt(const json& rows, const char* o, const char* s) {
    const json r = kelvin::crossref::cross_reference("igbt", igbt_spec(rows.at(o)),
                                                     json::array({igbt_spec(rows.at(s))}));
    REQUIRE(r.at("candidates").size() == 1);
    return r["candidates"][0];
}
}  // namespace

// ABT #3352, #3378: SC-73 is the JEITA name of the SOT223 outline; the two were "a different land
// pattern". Both pairs now keep the land.
TEST_CASE("ABT #3352: SC-73 and SOT223 are one BJT land pattern",
          "[qarlos-3352][qarlos-3378][crossref][bjt][footprint]") {
    const json rows = bjt_rows("qarlos_3352_bjt_sc73.ndjson", 4);
    REQUIRE(rows.at("PBSS302PZ").at("caseCode") == "SC-73");
    REQUIRE(rows.at("PBSS4021PZ").at("caseCode") == "SC-73");
    for (const auto& [o, s] : {std::pair{"FZT1147A", "PBSS302PZ"},
                               std::pair{"ZXTP19020DG", "PBSS4021PZ"}}) {
        const json c = rank_bjt(rows, o, s);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "footprint") == "pass");
        CHECK(c.value("footprint", "") == "fits");
    }
    using kelvin::crossref::canonical_transistor_case;
    CHECK(canonical_transistor_case("SC-73") == canonical_transistor_case("SOT-223-4 / TO-261-4"));
    CHECK(canonical_transistor_case("SC-73") != canonical_transistor_case("SC-74"));
}

// ABT #3365: onsemi's "TO-204-2" (CASE 1-07, TO-204AA) is the TO-3; its "TO-204-2 / TO-3-2"
// (CASE 197A-05) has 1.45-1.60 mm pins that do not enter the TO-3's holes and stays apart.
TEST_CASE("ABT #3365: TO-204-2 is the TO-3 land, the thick-pin TO-204-2 / TO-3-2 is not",
          "[qarlos-3365][crossref][bjt][footprint]") {
    const json rows = bjt_rows("qarlos_3365_bjt_to204.ndjson", 4);
    REQUIRE(rows.at("2N5886").at("caseCode") == "TO-3");
    REQUIRE(rows.at("MJ11016G").at("caseCode") == "TO-204-2");
    REQUIRE(rows.at("MJ11032G").at("caseCode") == "TO-204-2 / TO-3-2");

    const json same = rank_bjt(rows, "2N5886", "MJ11016G");
    INFO(same.dump(1));
    CHECK(verdict_of(same, "footprint") == "pass");
    CHECK(same.value("footprint", "") == "fits");
    for (const char* s : {"MJ11032G", "BUV22G"}) {
        const json c = rank_bjt(rows, "2N5886", s);
        INFO(c.dump(1));
        CHECK(c.value("footprint", "") == "different_case");
        CHECK(verdict_of(c, "footprint") == "warn");
    }
    using kelvin::crossref::canonical_transistor_case;
    CHECK(canonical_transistor_case("TO-204AA") == canonical_transistor_case("TO-3"));
    CHECK(canonical_transistor_case("TO-3P") != canonical_transistor_case("TO-3"));
    CHECK(canonical_transistor_case("TO-3P-3") != canonical_transistor_case("TO-3"));
}

// ABT #3433: a BJT / IGBT case written as a pair or with its pin count resolved no body, so the
// 2x footprint-area rule was skipped and packages 10x to 47x the SOT666's area only WARNed.
TEST_CASE("ABT #3433: a BJT package 2x the original's area or more fails the footprint",
          "[qarlos-3433][crossref][bjt][footprint]") {
    const json rows = bjt_rows("qarlos_3433_bjt_footprint.ndjson", 5);
    REQUIRE(rows.at("ZXTN26070CV").at("caseCode") == "SOT666");
    for (const char* s : {"FJB102TM", "BD681G", "NZT605"}) {
        const json c = rank_bjt(rows, "ZXTN26070CV", s);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "footprint") == "fail");
        CHECK(c.value("grade", "") != "drop_in");
        CHECK(c.value("grade", "") != "minor_review");
    }
    // A SOT-23 is 1.96x the SOT666: under the 2x line, so it stays a WARN.
    const json n = rank_bjt(rows, "ZXTN26070CV", "NSV1C201LT1G");
    INFO(n.dump(1));
    CHECK(verdict_of(n, "footprint") == "warn");
}

TEST_CASE("ABT #3433: BJT and IGBT case groups size every spelling of their outline",
          "[qarlos-3433][crossref][bjt][igbt][footprint]") {
    using kelvin::crossref::resolve_dimensions;
    for (const char* cat : {"bjt", "igbt"})
        for (const auto& [spelling, plain] :
             {std::pair{"D2PAK-3 / TO-263-2", "D2PAK"}, std::pair{"SOT-223-4 / TO-261-4", "SOT-223"},
              std::pair{"TO-225-3", "TO-126"}, std::pair{"SOT-32", "TO-126"},
              std::pair{"TO-247-3", "TO-247"}}) {
            INFO(cat << " " << spelling);
            const auto a = resolve_dimensions(spelling, cat), b = resolve_dimensions(plain, cat);
            REQUIRE(a.has_value());
            REQUIRE(b.has_value());
            CHECK(a->length == b->length);
            CHECK(a->width == b->width);
            CHECK(a->height == b->height);
        }
    // Other outlines still resolve nothing.
    CHECK_FALSE(resolve_dimensions("TO-247-4", "igbt").has_value());
    CHECK_FALSE(resolve_dimensions("TO-220F", "bjt").has_value());
}

// ABT #3405: a 50 A TO-3 Darlington was a 'minor_review' upgrade for a 50 mA TO-92 2N5961,
// because neither case string had an outline and the 2x footprint-area rule was skipped.
TEST_CASE("ABT #3405: a TO-3 fails the footprint of a TO-92",
          "[qarlos-3405][crossref][bjt][footprint]") {
    const json rows = bjt_rows("qarlos_3405_bjt_to3_to92.ndjson", 5);
    REQUIRE(rows.at("2N5961").at("caseCode") == "TO-92 (TO-92HS)");
    for (const char* s : {"MJ11028G", "2N5886", "MJ11016G"}) {
        const json c = rank_bjt(rows, "2N5961", s);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "footprint") == "fail");
        CHECK(c.value("grade", "") != "drop_in");
        CHECK(c.value("grade", "") != "minor_review");
    }
    // The thin- and thick-pin TO-3 bodies are one size and still two cases.
    const json t = rank_bjt(rows, "2N5886", "MJ11032G");
    INFO(t.dump(1));
    CHECK(verdict_of(t, "footprint") == "warn");
    CHECK(t.value("footprint", "") == "different_case");
}

// ABT #3323: two hFE minimums on different or unstated test currents were only ever UNVERIFIED, so
// a single transistor with 100x less gain was a drop_in 'upgrade' for a Darlington.
TEST_CASE("ABT #3323: a BJT hFE minimum below a tenth of the original's fails on any basis",
          "[qarlos-3323][crossref][bjt][hfe]") {
    const json rows = bjt_rows("qarlos_3323_bjt_hfe_gap.ndjson", 7);
    // Premise: 20000 at no stated current against 200 at 1 A.
    REQUIRE(rows.at("FZTA14").at("hfe_min") == 20000.0);
    REQUIRE(rows.at("FZTA14").at("hfe_ic").is_null());
    REQUIRE(rows.at("NJT4031NT1G").at("hfe_min") == 200.0);
    REQUIRE(rows.at("NJT4031NT1G").at("hfe_ic") == 1.0);
    const json c = rank_bjt(rows, "FZTA14", "NJT4031NT1G");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "hfe_min") == "fail");
    CHECK(verdict_of(c, "hfe_basis") == "unverified");
    CHECK(c.at("grade") == "major_review");
    CHECK(c.at("direction") != "upgrade");
    CHECK(c.at("direction") != "equivalent");
    CHECK(has_note(c, "minimum DC current gain 100x lower"));
}

TEST_CASE("ABT #3323: a BJT hFE minimum more than 10x the original's warns, never a drop_in",
          "[qarlos-3323][crossref][bjt][hfe]") {
    const json rows = bjt_rows("qarlos_3323_bjt_hfe_gap.ndjson", 7);
    // 20 at 10 A against 1000 at 20 A.
    const json c = rank_bjt(rows, "2N5886", "MJ11016G");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "hfe_min") == "warn");
    CHECK(has_note(c, "minimum DC current gain 50x higher"));
    CHECK(c.at("grade") != "drop_in");
    CHECK(c.at("direction") != "upgrade");

    // 190 against 2000, neither stating a current: the same WARN on a common basis.
    REQUIRE(rows.at("ZXTN26070CV").at("hfe_ic").is_null());
    REQUIRE(rows.at("NZT605").at("hfe_ic").is_null());
    const json n = rank_bjt(rows, "ZXTN26070CV", "NZT605");
    INFO(n.dump(1));
    CHECK(verdict_of(n, "hfe_min") == "warn");
    CHECK(verdict_of(n, "hfe_basis").empty());
}

TEST_CASE("ABT #3323: hFE minimums within 10x on different currents stay unverified",
          "[qarlos-3323][crossref][bjt][hfe]") {
    const json rows = bjt_rows("qarlos_3323_bjt_hfe_gap.ndjson", 7);
    // 1000 at 25 A against 1000 at 20 A.
    const json a = rank_bjt(rows, "MJ11028G", "MJ11016G");
    INFO(a.dump(1));
    CHECK(verdict_of(a, "hfe_min") == "unverified");
    CHECK_FALSE(has_note(a, "minimum DC current gain"));
}

// ABT #3294: the 36 W BD437G took 2SC5703, whose record states no power dissipation, as an
// 'upgrade' with nothing said about it.
TEST_CASE("ABT #3294: a BJT power dissipation stated by one record only is noted, no 'upgrade'",
          "[qarlos-3294][crossref][bjt][power]") {
    const json rows = bjt_rows("qarlos_3294_bjt_power.ndjson", 5);
    REQUIRE(rows.at("BD437G").at("power_dissipation") == 36.0);
    REQUIRE(rows.at("2SC5703").at("power_dissipation").is_null());
    const json c = rank_bjt(rows, "BD437G", "2SC5703");
    INFO(c.dump(1));
    CHECK(verdict_of(c, "power_dissipation") == "unverified");
    CHECK(has_note(c, "the original's power dissipation rating is 36 W"));
    CHECK(c.at("direction") != "upgrade");
    CHECK(c.at("direction") != "equivalent");

    // Stated by the substitute only: noted too.
    REQUIRE(rows.at("MJ11028G").at("power_dissipation").is_null());
    const json s = rank_bjt(rows, "MJ11028G", "BUV21G");
    INFO(s.dump(1));
    CHECK(verdict_of(s, "power_dissipation") == "unverified");
    CHECK(has_note(s, "power dissipation rating stated by the substitute only (250 W)"));

    // Both stated, neither record with its basis: unverified, the note names both (ABT #3739).
    const json w = rank_bjt(rows, "BD437G", "ZXTN26070CV");
    INFO(w.dump(1));
    CHECK(verdict_of(w, "power_dissipation") == "unverified");
    CHECK(has_note(w, "the substitute's 0.6 W (basis not stated) against the original's 36 W "
                      "(basis not stated)"));
}

// ABT #3285: electrical.shortCircuitTime was read by nothing, so a substitute was never checked for
// the original's short-circuit withstand time. Rule R1 (2026-12-08).
TEST_CASE("ABT #3285: the IGBT short-circuit withstand time is compared",
          "[qarlos-3285][crossref][igbt][short_circuit]") {
    const json rows = igbt_rows("qarlos_3285_igbt_short_circuit.ndjson", 4);
    // Premise: the extractor carries it where stated, null where not.
    REQUIRE(rows.at("AFGY120T65SPD-B4").at("short_circuit_time") == 6e-6);
    REQUIRE(rows.at("AFGHL40T120RLD").at("short_circuit_time") == 9e-6);
    REQUIRE(rows.at("AFGHL25T120RHD").at("short_circuit_time") == 8e-6);
    REQUIRE(rows.at("STGP30H65DFB2").at("short_circuit_time").is_null());

    // Shorter: WARN, both times in the note. Longer: pass, nothing said.
    const json w = rank_igbt(rows, "AFGHL40T120RLD", "AFGHL25T120RHD");
    INFO(w.dump(1));
    CHECK(verdict_of(w, "short_circuit_time") == "warn");
    CHECK(has_note(w, "shorter short-circuit withstand time: 8 us against the original's 9 us"));
    const json p = rank_igbt(rows, "AFGHL25T120RHD", "AFGHL40T120RLD");
    INFO(p.dump(1));
    CHECK(verdict_of(p, "short_circuit_time") == "pass");
    CHECK_FALSE(has_note(p, "short-circuit withstand time"));

    // One side only: UNVERIFIED, noted.
    const json o = rank_igbt(rows, "AFGY120T65SPD-B4", "STGP30H65DFB2");
    INFO(o.dump(1));
    CHECK(verdict_of(o, "short_circuit_time") == "unverified");
    CHECK(has_note(o, "the original's short-circuit withstand time is 6 us"));
    const json s = rank_igbt(rows, "STGP30H65DFB2", "AFGY120T65SPD-B4");
    INFO(s.dump(1));
    CHECK(verdict_of(s, "short_circuit_time") == "unverified");
    CHECK(has_note(s, "short-circuit withstand time stated by the substitute only (6 us)"));
}

// ABT #3032 (#2630, #3293): SAS bjt.json part.darlington. Records verbatim from TAS data/bjts.ndjson
// (2026-12-13, the commit after e124f33).
TEST_CASE("ABT #3032: a Darlington against a single transistor fails, an unstated one is unverified",
          "[qarlos-3032][crossref][bjt][darlington]") {
    const json rows = bjt_rows("qarlos_3032_bjt_darlington.ndjson", 8);
    // Premise: true, false and not stated are three different things in the row.
    REQUIRE(rows.at("D40C1").at("darlington") == true);
    REQUIRE(rows.at("2N3020").at("darlington_stated") == true);
    REQUIRE(rows.at("2N3020").at("darlington") == false);
    REQUIRE(rows.at("BD681G").at("darlington_stated") == false);

    // The reported pair, and the other way round.
    for (const auto& [o, s] : {std::pair{"D40C1", "BD135G"}, std::pair{"2N3020", "BSP52"}}) {
        const json c = rank_bjt(rows, o, s);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "darlington") == "fail");
        CHECK(has_note(c, "a Darlington transistor"));
        CHECK(has_note(c, "not a Darlington"));
        CHECK(c.at("grade") != "drop_in");
        CHECK(c.at("grade") != "minor_review");
        CHECK(c.at("direction") != "upgrade");
        CHECK(c.at("direction") != "equivalent");
    }
    // Both state the same: no note, no effect.
    for (const auto& [o, s] : {std::pair{"2N3020", "2N3019"}, std::pair{"BDX53CG", "BSP52"}}) {
        const json c = rank_bjt(rows, o, s);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "darlington") == "pass");
        CHECK_FALSE(has_note(c, "Darlington"));
    }
    // One side unstated: unverified with a note, never read as a single transistor.
    const json u = rank_bjt(rows, "BDX53CG", "BD681G");
    INFO(u.dump(1));
    CHECK(verdict_of(u, "darlington") == "unverified");
    CHECK(has_note(u, "the substitute's record does not say whether it is a Darlington"));
    CHECK(u.at("grade") != "drop_in");
}

// ABT #3616: PEAS-RFC 0009 status 'lastTimeBuy'. No record states it yet, so 2N3019's record is
// given the value in the test.
TEST_CASE("ABT #3616: a last-time-buy substitute is a lifecycle warn that says it is being discontinued",
          "[qarlos-3616][crossref][lifecycle]") {
    const json rows = bjt_rows("qarlos_3032_bjt_darlington.ndjson", 8);
    json s = bjt_spec(rows.at("2N3019"));
    s["lifecycle_status"] = "lastTimeBuy";
    const json r = kelvin::crossref::cross_reference("bjt", bjt_spec(rows.at("2N3020")),
                                                     json::array({s}));
    REQUIRE(r.at("candidates").size() == 1);
    const json& c = r["candidates"][0];
    INFO(c.dump(1));
    CHECK(verdict_of(c, "lifecycle") == "warn");
    CHECK(has_note(c, "has announced its discontinuation"));
    CHECK(c.at("grade") != "drop_in");
}
