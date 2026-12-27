// ABT #4196 (2026-12-27): SAS mosfet.json continuousDrainCurrent is a number (the Tc = 25 degC
// rating) or a list of {value, temperature} points, as the IGBT's continuousCollectorCurrent.
// Records copied verbatim from TAS dc57266 into tests/fixtures/w7_idlist_mosfets.ndjson. No record
// states the list yet, so the tests rewrite ONLY that field (and drop continuousDrainCurrentAt100C,
// which SAS leaves out of the list form) to what each maker's datasheet prints:
//   IPDQ60R065S7   Infineon Rev 2.0 2021-08-20, table 2:  9 A at TC = 140 degC, no other rating
//   IPDQ60R040S7   Infineon Rev 2.0 2021-08-20, table 2: 14 A at TC = 140 degC, no other rating
//   IPB80N06S4-05  Infineon Rev 1.0 2009-03-24, p. 1:    80 A at 25 degC, 75 A at 100 degC
//   IPB80N06S4-07  Infineon Rev 1.0 2009-03-24, p. 1:    80 A at 25 degC, 58 A at 100 degC
//   IPP65R045C7    Infineon Rev 2.1 2013-04-30, table 2: 46 A at 25 degC, 29 A at 100 degC
//   IRF9640        Vishay S21-0867 Rev D, p. 1:         -11 A at 25 degC, -6.8 A at 100 degC
// Any other figure is an in-test probe and is marked so.
#include <fstream>
#include <stdexcept>
#include <string>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRef.hpp"
#include "Views.hpp"
#include "Index.hpp"
#include "TempDir.hpp"

using nlohmann::json;

namespace {
json raw(const json& r, const char* k) {
    return r.contains(k) && !r[k].is_null() ? r[k] : json(nullptr);
}
json num_at(const json& r, const char* k) {
    const json v = raw(r, k);
    return v.is_number() && v.get<double>() > 0 ? v : json(nullptr);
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

// web/src/crossref.js XREF mosfet spec(), the fields these cases read.
json mosfet_spec(const json& r) {
    json s = base(r);
    s["vds"] = num_at(r, "vds_rated");
    s["id"] = num_at(r, "id_continuous");
    s["qg"] = num_at(r, "qg_total");
    for (const char* k : {"rds_on", "rds_on_vgs", "qg_vgs", "coss", "coss_vds", "vgs_max",
                          "vgs_threshold_max", "vgs_threshold_typ", "power_dissipation", "rth_jc",
                          "id_pulsed", "vds_withdrawn", "id_100c"})
        s[k] = num_at(r, k);
    for (const char* k : {"tj_max", "qrr", "trr", "id_ambient_ta", "id_ambient_a",
                          "id_transient_ta", "id_transient_a", "id_transient_s", "pd_ambient_ta",
                          "pd_ambient_w", "pd_ambient_limit_s", "id_points_tc", "id_points_a"})
        s[k] = raw(r, k);
    s["technology"] = r.value("technology", "");
    s["qualification"] = r.value("qualification", "");
    for (const char* k : {"channel", "die_configuration", "internal_connection"})
        s[k] = str_or_null(r, k);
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
json pts(std::initializer_list<std::pair<double, double>> l) {  // {A, degC}
    json a = json::array();
    for (const auto& [v, t] : l) a.push_back({{"value", v}, {"temperature", t}});
    return a;
}
// The datasheet lists of the header.
const json k065S7 = pts({{9.0, 140.0}}), k040S7 = pts({{14.0, 140.0}}),
           k05 = pts({{75.0, 100.0}, {80.0, 25.0}}), k07 = pts({{58.0, 100.0}, {80.0, 25.0}}),
           kC7 = pts({{46.0, 25.0}, {29.0, 100.0}}), kIrf = pts({{-11.0, 25.0}, {-6.8, 100.0}});

// The fixture's records, each MPN in `lists` with its drain current rewritten to that list.
std::string patched(const kelvin_test::TempDir& dir, const json& lists, const json& extra) {
    std::ifstream in(std::string(KELVIN_TEST_DIR) + "/fixtures/w7_idlist_mosfets.ndjson");
    const std::string tmp = dir.file("mosfets.ndjson");
    std::ofstream out(tmp);
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        json rec = json::parse(line);
        json& mi = rec["semiconductor"]["mosfet"]["manufacturerInfo"];
        json& e = mi["datasheetInfo"]["electrical"];
        const std::string mpn = mi.at("reference");
        if (lists.contains(mpn)) {
            e["continuousDrainCurrent"] = lists[mpn];
            e.erase("continuousDrainCurrentAt100C");
        }
        if (extra.contains(mpn)) e.merge_patch(extra[mpn]);
        out << rec.dump() << "\n";
    }
    return tmp;
}
json rows(const json& lists, const json& extra = json::object()) {
    const kelvin_test::TempDir dir;
    json m = json::object();
    const json page = kelvin::browse::browse_rows(
        kelvin::build_mosfet_shard(patched(dir, lists, extra)), json{{"limit", 100}});
    for (const auto& r : page.at("rows")) m[r.at("mpn").get<std::string>()] = r;
    return m;
}
json rank(const json& rs, const char* o, const char* s) {
    const json r = kelvin::crossref::cross_reference("mosfet", mosfet_spec(rs.at(o)),
                                                     json::array({mosfet_spec(rs.at(s))}));
    REQUIRE(r.at("candidates").size() == 1);
    return r["candidates"][0];
}
json env(const json& id) {
    std::ifstream in(std::string(KELVIN_TEST_DIR) + "/fixtures/w7_idlist_mosfets.ndjson");
    std::string line;
    std::getline(in, line);  // IPDQ60R065S7
    json rec = json::parse(line);
    rec["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["electrical"]
       ["continuousDrainCurrent"] = id;
    return rec;
}
}  // namespace

// Old code: get_num gives nothing for a list, so every listed record left the catalogue.
TEST_CASE("ABT #4196: a MOSFET drain current list is read, never moved to 25 degC",
          "[w7-idlist][index][mosfet]") {
    const json rs = rows({{"IPDQ60R065S7", k065S7}, {"IPB80N06S4-05", k05}, {"IRF9640", kIrf}});
    REQUIRE(rs.size() == 6);
    // Rated only at 140 degC: kept, the 25 degC rating unstated.
    const json& s7 = rs.at("IPDQ60R065S7");
    CHECK(s7.at("id_continuous").is_null());
    CHECK(s7.at("id_points_tc") == json::array({140.0}));
    CHECK(s7.at("id_points_a") == json::array({9.0}));
    // A 25 degC point is the 25 degC rating, whatever the order in the list.
    const json& i05 = rs.at("IPB80N06S4-05");
    CHECK(i05.at("id_continuous") == 80.0);
    CHECK(i05.at("id_points_tc") == json::array({25.0, 100.0}));
    CHECK(i05.at("id_points_a") == json::array({80.0, 75.0}));
    CHECK(i05.at("id_100c").is_null());
    // A P-channel list, signed as printed: magnitudes, like the bare number.
    CHECK(rs.at("IRF9640").at("id_continuous") == 11.0);
    CHECK(rs.at("IRF9640").at("id_points_a") == json::array({11.0, 6.8}));
    // Bare numbers: no points, the 100 degC rating beside them.
    CHECK(rs.at("IPB80N06S4-07").at("id_continuous") == 80.0);
    CHECK(rs.at("IPB80N06S4-07").at("id_points_tc").is_null());
    CHECK(rs.at("IPB80N06S4-07").at("id_points_a").is_null());
    CHECK(rs.at("IPB80N06S4-07").at("id_100c") == 58.0);
    CHECK(rs.at("IPDQ60R040S7").at("id_100c").is_null());
    CHECK(rows(json::object()).at("IRF9640").at("id_100c") == 6.8);

    // continuousDrainCurrentAt100C beside a list is its 100 degC point; a contradiction throws.
    const json both = rows({{"IPB80N06S4-07", pts({{80.0, 25.0}})}},
                           {{"IPB80N06S4-07", {{"continuousDrainCurrentAt100C", 58.0}}}});
    CHECK(both.at("IPB80N06S4-07").at("id_points_a") == json::array({80.0, 58.0}));
    CHECK_THROWS(rows({{"IPB80N06S4-07", k07}},
                      {{"IPB80N06S4-07", {{"continuousDrainCurrentAt100C", 60.0}}}}));
}

TEST_CASE("ABT #4196: a malformed MOSFET drain current list throws", "[w7-idlist][views][mosfet]") {
    REQUIRE(kelvin::extract_mosfet(env(k065S7)).has_value());
    CHECK_THROWS(kelvin::extract_mosfet(env(json::array())));
    for (const char* bad : {R"([9])", R"([{"value":9}])", R"([{"temperature":140}])",
                            R"([{"value":"9","temperature":140}])",
                            R"([{"value":9,"temperature":null}])",
                            R"([{"value":9,"temperature":140},{"value":10,"temperature":140}])",
                            R"([{"value":20,"temperature":25},{"value":21,"temperature":25}])",
                            R"([{"value":0,"temperature":140}])",
                            R"([{"value":-9,"temperature":140}])"}) {  // N-channel, signed
        INFO(bad);
        CHECK_THROWS(kelvin::extract_mosfet(env(json::parse(bad))));
    }
    // A non-positive 25 degC point is unreadable, exactly like a non-positive bare number.
    CHECK_FALSE(kelvin::extract_mosfet(env(pts({{0.0, 25.0}}))).has_value());
    CHECK_FALSE(kelvin::extract_mosfet(env(json(0.0))).has_value());
}

// IPB80N06S4-05 -> IPB80N06S4-07: 80 A each at 25 degC, 75 A against 58 A at 100 degC.
TEST_CASE("ABT #4196: MOSFET drain currents are compared at the highest common case temperature",
          "[w7-idlist][crossref][mosfet]") {
    const char *o = "IPB80N06S4-05", *s = "IPB80N06S4-07";
    {  // Two bare numbers: at 25 degC, no word on case temperatures, as before.
        const json c = rank(rows(json::object()), o, s);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "id") == "pass");
        CHECK_FALSE(has_note(c, "case temperature"));
    }
    // Both lists; a list against a bare number whose 100 degC rating is stated beside it, both ways.
    for (const json& lists : {json{{o, k05}, {s, k07}}, json{{o, k05}}, json{{s, k07}}}) {
        const json rs = rows(lists);
        const json c = rank(rs, o, s);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "id") == "warn");
        CHECK(has_note(c, "continuous drain current (Id) compared at Tc = 100 degC, the highest "
                          "case temperature both records state: 58 A against the original's 75 A"));
        const json back = rank(rs, s, o);
        CHECK(verdict_of(back, "id") == "pass");
        CHECK(has_note(back, "75 A against the original's 58 A"));
    }
    {  // Only 25 degC is common (the substitute's hot point left out): compared there, with a note.
        const json c = rank(rows({{o, k05}, {s, pts({{80.0, 25.0}})}}), o, s);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "id") == "pass");
        CHECK(has_note(c, "the original states a continuous drain current (Id) of 75 A at Tc = 100 "
                          "degC; the substitute's record states no rating at that case "
                          "temperature, so Id is compared at 25 degC only"));
    }
    {  // Two parts rated only at 140 degC: 14 A -> 9 A fails there.
        const json rs = rows({{"IPDQ60R040S7", k040S7}, {"IPDQ60R065S7", k065S7}});
        const json c = rank(rs, "IPDQ60R040S7", "IPDQ60R065S7");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "id") == "fail");
        CHECK(has_note(c, "compared at Tc = 140 degC"));
        CHECK(verdict_of(rank(rs, "IPDQ60R065S7", "IPDQ60R040S7"), "id") == "pass");
    }
    // A retracted 100 degC figure is not a point (in-test: the row's retracted_fields).
    {
        const json rs = rows({{o, k05}});
        json sub = mosfet_spec(rs.at(s));
        sub["retracted_fields"] = json::array({"electrical.continuousDrainCurrentAt100C"});
        const json c = kelvin::crossref::cross_reference("mosfet", mosfet_spec(rs.at(o)),
                                                         json::array({sub}))["candidates"][0];
        INFO(c.dump(1));
        CHECK_FALSE(has_note(c, "compared at Tc = 100 degC"));
        CHECK(has_note(c, "so Id is compared at 25 degC only"));
    }
}

TEST_CASE("ABT #4196: MOSFET drain currents with no common case temperature: floors, else unverified",
          "[w7-idlist][crossref][mosfet]") {
    const auto unverified = [](const json& c) {
        INFO(c.dump(1));
        CHECK(verdict_of(c, "id") == "unverified");
        CHECK(has_note(c, "no common case temperature"));
        CHECK(c.at("grade") != "drop_in");
        CHECK(c.at("status") != "recommended");
    };
    // 9 A at 140 degC against 46 A at 25 / 29 A at 100 degC, as a list and as a bare number.
    for (const json& lists :
         {json{{"IPDQ60R065S7", k065S7}, {"IPP65R045C7", kC7}}, json{{"IPDQ60R065S7", k065S7}}}) {
        const json rs = rows(lists);
        // The hot rating is a floor on the 25 degC one, as the IGBT's (ABT #3648): 9 A at least
        // settles nothing against 46 A, either way.
        const json c = rank(rs, "IPDQ60R065S7", "IPP65R045C7");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "id") == "unverified");
        CHECK(c.at("status") != "recommended");
        CHECK(has_note(c, "the substitute states a continuous drain current (Id) of 46 A at 25 degC; "
                          "the original states one only at a hotter case, 9 A at Tc = 140 degC"));
        const json back = rank(rs, "IPP65R045C7", "IPDQ60R065S7");
        INFO(back.dump(1));
        CHECK(verdict_of(back, "id") == "unverified");
        CHECK(has_note(back, "whether it reaches the original's is unknown"));
    }
    {  // In-test probes: the floor settles it. 14 A at 140 degC against 8 A at 25 degC.
        const json rs = rows({{"IPDQ60R040S7", k040S7}, {"IPP65R045C7", pts({{8.0, 25.0}})}});
        const json c = rank(rs, "IPDQ60R040S7", "IPP65R045C7");
        INFO(c.dump(1));
        CHECK(verdict_of(c, "id") == "fail");
        CHECK(has_note(c, "the original states its continuous drain current (Id) only at a hotter "
                          "case: 14 A at Tc = 140 degC"));
        const json back = rank(rs, "IPP65R045C7", "IPDQ60R040S7");
        INFO(back.dump(1));
        CHECK(verdict_of(back, "id") == "pass");
        CHECK(has_note(back, "the substitute states its continuous drain current (Id) only at a "
                             "hotter case: 14 A at Tc = 140 degC"));
    }
    {  // In-test probe: the C7 at 10 A at 100 degC is below 14 A at 140 degC. The note says so.
        const json c = rank(rows({{"IPDQ60R040S7", k040S7}, {"IPP65R045C7", pts({{10.0, 100.0}})}}),
                            "IPDQ60R040S7", "IPP65R045C7");
        unverified(c);
        CHECK(has_note(c, "at 140 degC the substitute carries less than the original's 14 A"));
    }
    {  // One record states nothing (in-test: the C7's current removed from its spec).
        const json rs = rows({{"IPDQ60R065S7", k065S7}});
        json none = mosfet_spec(rs.at("IPP65R045C7"));
        none["id"] = nullptr;
        none["id_100c"] = nullptr;
        const json s7 = mosfet_spec(rs.at("IPDQ60R065S7"));
        const json a = kelvin::crossref::cross_reference("mosfet", s7, json::array({none})),
                   b = kelvin::crossref::cross_reference("mosfet", none, json::array({s7}));
        unverified(a["candidates"][0]);
        unverified(b["candidates"][0]);
        CHECK(has_note(a["candidates"][0], "the substitute states no drain current rating"));
        CHECK(b["candidates"][0].at("direction") == "downgrade");  // 650 V -> 600 V
    }
    // A points pair the caller built wrongly is an error, never "none".
    json bad = mosfet_spec(rows({{"IPDQ60R065S7", k065S7}}).at("IPDQ60R065S7"));
    bad["id_points_a"] = json::array({9.0, 8.0});
    CHECK_THROWS_AS(kelvin::crossref::cross_reference("mosfet", bad, json::array({bad})),
                    std::invalid_argument);
}

// The shard file round trip carries the new fields in front of the orderable-code facts.
TEST_CASE("ABT #4196: the drain current points survive the shard file", "[w7-idlist][index]") {
    const kelvin_test::TempDir dir;
    const auto sh = kelvin::build_mosfet_shard(
        patched(dir, {{"IPDQ60R065S7", k065S7}, {"IPB80N06S4-05", k05}}, json::object()));
    const std::string path = dir.file("mosfet.kidx");
    kelvin::write_shard(path, sh);
    const auto back = kelvin::read_mosfet_shard(path);
    CHECK(kelvin::browse::browse_rows(back, json{{"limit", 100}}).at("rows") ==
          kelvin::browse::browse_rows(sh, json{{"limit", 100}}).at("rows"));
}
