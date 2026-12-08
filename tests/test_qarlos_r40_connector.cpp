// Qarlos rounds 40-42 (Kelvin v27 49e5758, TAS 5bcf4c5 shards 2026-12-06), the connector batch:
// ABT #3070 (solder-tail length), #3085 (dielectric withstanding voltage), #3101 (terminal-block levels), #3102 (board-to-board stack height), #3071 / #3165 (card-edge pitch), #3192 (positions-per-row note). Real catalogue records, copied verbatim from the live public
// data into tests/fixtures/qarlos_<ticket>_*.ndjson. Each is extracted into a shard, serialised
// and read back (the shard format), browsed (the row the web receives), turned into the ranker
// spec the way web/src/crossref.js builds it, and ranked with the options the web passes.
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
json rank_one(const json& orig, const json& sub) {
    kelvin::crossref::Options opt;
    opt.original_verified = true;
    opt.max_results = 12;
    const json r = kelvin::crossref::cross_reference("connector", orig, json::array({sub}), opt);
    REQUIRE(r.at("candidates").size() == 1);
    return r.at("candidates").at(0);
}
}  // namespace

// ABT #3070: Sullins NRBC040DFHN-RC states a 20.57 mm solder tail (familyDetails.tailLength).
// Molex 10897803 states 2.79 mm; Molex 10897800 states none. The tail length was dropped on the
// way into the shard, so neither came with a word about it. Rule R1: both stated and different
// is a WARN naming both figures; one side only is unverified with a note.
TEST_CASE("ABT #3070: a connector's solder-tail length is carried and compared",
          "[qarlos-3070][crossref][connector]") {
    const json rows = rows_by_mpn("qarlos_3070_connector_tail.ndjson");
    REQUIRE(rows.size() == 3);
    const json orig = connector_spec(rows.at("NRBC040DFHN-RC"));
    const json shorter = connector_spec(rows.at("10897803"));
    const json unstated = connector_spec(rows.at("10897800"));
    // The extractor and the shard carry the stated tails, and only those.
    CHECK(orig.at("tail_length_m") == 0.02057);
    CHECK(shorter.at("tail_length_m") == 0.00279);
    CHECK(unstated.at("tail_length_m").is_null());

    const json c = rank_one(orig, shorter);
    INFO(c.dump(1));
    CHECK(verdict_of(c, "tail_length_m") == "warn");
    CHECK(has_note(c, "solder-tail length differs: 20.57 mm -> 2.79 mm"));
    CHECK(c.at("grade") != "drop_in");

    const json u = rank_one(orig, unstated);
    INFO(u.dump(1));
    CHECK(verdict_of(u, "tail_length_m") == "unverified");
    CHECK(has_note(u, "solder-tail length not established (original: 20.57 mm, substitute: "
                      "not stated)"));

    // R3 (the #3023 rounding rule): a tail within 0.5 % of the original's is the same tail;
    // one just past it warns.
    json near = shorter, past = shorter;
    near["tail_length_m"] = 0.02057 * 1.004;
    past["tail_length_m"] = 0.02057 * 1.006;
    CHECK(verdict_of(rank_one(orig, near), "tail_length_m") == "pass");
    CHECK(verdict_of(rank_one(orig, past), "tail_length_m") == "warn");

}

// ABT #3085: TE 5-826632-0 states a 750 V dielectric withstanding (proof) voltage and no rated
// voltage; Molex WTB100PR7SY-16 states a 1000 V rated voltage and no proof voltage. The proof
// voltage was dropped on the way into the shard, so nothing named the 750 V. Rule R1: one side
// only is unverified with a note naming both sides; both stated and lower is a WARN (never a
// FAIL) naming both figures. Sullins NRBC040DFHN-RC (1000 V proof) against Sullins
// GRPB402VWVN-RC (500 V) and LRBC040DAAN-RC (1000 V) covers the two-sided cases.
TEST_CASE("ABT #3085: a connector's dielectric withstanding voltage is carried and compared",
          "[qarlos-3085][crossref][connector]") {
    const json rows = rows_by_mpn("qarlos_3085_connector_dwv.ndjson");
    REQUIRE(rows.size() == 5);
    const json wtb = connector_spec(rows.at("WTB100PR7SY-16"));
    const json te = connector_spec(rows.at("5-826632-0"));
    CHECK(wtb.at("dielectric_withstanding_V").is_null());
    CHECK(wtb.at("rated_voltage_V") == 1000.0);
    CHECK(te.at("dielectric_withstanding_V") == 750.0);
    CHECK(te.at("rated_voltage_V").is_null());

    const json c = rank_one(wtb, te);
    INFO(c.dump(1));
    CHECK(verdict_of(c, "dielectric_withstanding_V") == "unverified");
    CHECK(has_note(c, "dielectric withstanding voltage not established (original: not stated, "
                      "substitute: 750 V)"));
    CHECK(has_note(c, "the substitute's dielectric withstanding voltage, 750 V, is below the "
                      "original's rated working voltage, 1000 V"));

    const json nrbc = connector_spec(rows.at("NRBC040DFHN-RC"));
    const json lower = connector_spec(rows.at("GRPB402VWVN-RC"));
    const json same = connector_spec(rows.at("LRBC040DAAN-RC"));
    REQUIRE(nrbc.at("dielectric_withstanding_V") == 1000.0);
    REQUIRE(lower.at("dielectric_withstanding_V") == 500.0);
    REQUIRE(same.at("dielectric_withstanding_V") == 1000.0);
    const json l = rank_one(nrbc, lower);
    INFO(l.dump(1));
    CHECK(verdict_of(l, "dielectric_withstanding_V") == "warn");
    CHECK(has_note(l, "lower dielectric withstanding voltage: 500 V against the original's "
                      "1000 V"));
    CHECK(verdict_of(rank_one(nrbc, same), "dielectric_withstanding_V") == "pass");
}

// ABT #3101: CUI TB0014-508-12BE states one wiring level (familyDetails.levels); Molex 398800512
// (series "Eurostyle Multi-Level") states none, WAGO 738-303 states four and WAGO 741-242 one.
// The level count was dropped on the way into the shard, so the multi-level block came with no
// word about it. Rule R1: one side only is unverified with a note; both stated and different is
// a WARN naming both counts. The series name is not read.
TEST_CASE("ABT #3101: a terminal block's number of wiring levels is carried and compared",
          "[qarlos-3101][crossref][connector]") {
    const json rows = rows_by_mpn("qarlos_3101_terminal_levels.ndjson");
    REQUIRE(rows.size() == 4);
    const json orig = connector_spec(rows.at("TB0014-508-12BE"));
    const json multi = connector_spec(rows.at("398800512"));
    const json four = connector_spec(rows.at("738-303"));
    const json one = connector_spec(rows.at("741-242"));
    CHECK(orig.at("levels") == 1.0);
    CHECK(multi.at("levels").is_null());
    CHECK(four.at("levels") == 4.0);
    CHECK(one.at("levels") == 1.0);

    const json m = rank_one(orig, multi);
    INFO(m.dump(1));
    CHECK(verdict_of(m, "levels") == "unverified");
    CHECK(has_note(m, "number of wiring levels not established (original: 1, substitute: not "
                      "stated)"));

    const json f = rank_one(orig, four);
    INFO(f.dump(1));
    CHECK(verdict_of(f, "levels") == "warn");
    CHECK(has_note(f, "number of wiring levels differs: 1 -> 4"));
    CHECK(f.at("grade") != "drop_in");

    CHECK(verdict_of(rank_one(orig, one), "levels") == "pass");
}

// ABT #3102: Amphenol 10159559-A30221RLF states a 10 mm mated stack height
// (familyDetails.stackHeight). Molex PB20SD11JT states none, Amphenol 10159559-410221RLF 12 mm and
// Amphenol 10159561-A00221RLF 10 mm. The stack height was dropped on the way into the shard, so
// substitutes came with no word about the board spacing. Rule R1: one side only is unverified
// with a note; both stated and different is a WARN naming both figures.
TEST_CASE("ABT #3102: a board-to-board connector's stack height is carried and compared",
          "[qarlos-3102][crossref][connector]") {
    const json rows = rows_by_mpn("qarlos_3102_b2b_stack.ndjson");
    REQUIRE(rows.size() == 4);
    const json orig = connector_spec(rows.at("10159559-A30221RLF"));
    const json none = connector_spec(rows.at("PB20SD11JT"));
    const json taller = connector_spec(rows.at("10159559-410221RLF"));
    const json same = connector_spec(rows.at("10159561-A00221RLF"));
    CHECK(orig.at("stack_height_m") == 0.01);
    CHECK(none.at("stack_height_m").is_null());
    CHECK(taller.at("stack_height_m") == 0.012);
    CHECK(same.at("stack_height_m") == 0.01);

    const json n = rank_one(orig, none);
    INFO(n.dump(1));
    CHECK(verdict_of(n, "stack_height_m") == "unverified");
    CHECK(has_note(n, "board-to-board stack height not established (original: 10 mm, "
                      "substitute: not stated)"));

    const json t = rank_one(orig, taller);
    INFO(t.dump(1));
    CHECK(verdict_of(t, "stack_height_m") == "warn");
    CHECK(has_note(t, "board-to-board stack height differs: 10 mm -> 12 mm"));
    CHECK(t.at("grade") != "drop_in");

    CHECK(verdict_of(rank_one(orig, same), "stack_height_m") == "pass");
    // R3 (the #3023 rounding rule): within 0.5 % of the original's stack is the same stack.
    json near = taller, past = taller;
    near["stack_height_m"] = 0.01 * 0.996;
    past["stack_height_m"] = 0.01 * 0.994;
    CHECK(verdict_of(rank_one(orig, near), "stack_height_m") == "pass");
    CHECK(verdict_of(rank_one(orig, past), "stack_height_m") == "warn");
}

// ABT #3071: EDAC 357-086-422-202 is an 86-position card-edge connector at 3.96 mm; TE
// 1-5530843-0 is an 86-position card-edge connector at 2.54 mm. It came back 'partial' with only
// a land-pattern note, but a card-edge connector's pitch is the pitch of the fingers on the card
// it takes: the original's card does not fit at all. Lead decision 2026-12-08: a different
// card-edge pitch is a FAIL that rejects.
TEST_CASE("ABT #3071: a card-edge connector at another contact pitch is not a substitute",
          "[qarlos-3071][crossref][connector]") {
    const json rows = rows_by_mpn("qarlos_3071_card_edge_pitch.ndjson");
    REQUIRE(rows.size() == 3);
    const json orig = connector_spec(rows.at("357-086-422-202"));
    const json sub = connector_spec(rows.at("1-5530843-0"));
    // Premise: both card-edge, the same position count, the two stated pitches.
    REQUIRE(orig.at("family") == "cardEdge");
    REQUIRE(sub.at("family") == "cardEdge");
    REQUIRE(orig.at("positions") == sub.at("positions"));
    REQUIRE(orig.at("pitch_mm") == 3.96);
    REQUIRE(sub.at("pitch_mm") == 2.54);

    const json c = rank_one(orig, sub);
    INFO(c.dump(1));
    CHECK(verdict_of(c, "pitch_mm") == "fail");
    CHECK(c.at("status") == "no_substitute");
    CHECK(c.at("grade") == "no_substitute");
    CHECK(has_note(c, "card-edge contact pitch differs: 3.96 -> 2.54 mm"));
}

// ABT #3165: the same defect from a second original, EDAC 337-086-559-201 (86 positions,
// 3.96 mm, card-edge), against the same TE 1-5530843-0 (2.54 mm), graded 'partial'. Covered by
// the #3071 rule; this case holds it for the 337 series too.
TEST_CASE("ABT #3165: a 2.54 mm card-edge connector is not a substitute for a 3.96 mm one",
          "[qarlos-3165][crossref][connector]") {
    const json rows = rows_by_mpn("qarlos_3071_card_edge_pitch.ndjson");
    const json orig = connector_spec(rows.at("337-086-559-201"));
    const json sub = connector_spec(rows.at("1-5530843-0"));
    REQUIRE(orig.at("family") == "cardEdge");
    REQUIRE(orig.at("pitch_mm") == 3.96);
    REQUIRE(sub.at("pitch_mm") == 2.54);

    const json c = rank_one(orig, sub);
    INFO(c.dump(1));
    CHECK(c.at("status") == "no_substitute");
    CHECK(has_note(c, "card-edge contact pitch differs: 3.96 -> 2.54 mm"));
}

// ABT #3192 (R4): Amphenol 10131318-021210RLF states 2 positions in 2 rows (one contact per row)
// at 4.2 mm; TE 2178649-2 states 2 positions at 6.35 mm and no row count. The pitch FAILs (the
// neighbouring contact is 2.15 mm off), but the note claimed "over 2 positions per row", a row
// length neither record states. The note must name only what the records support.
TEST_CASE("ABT #3192: the pitch note does not claim a per-row count the records do not state",
          "[qarlos-3192][crossref][connector]") {
    const json rows = rows_by_mpn("qarlos_3192_connector_rows.ndjson");
    REQUIRE(rows.size() == 2);
    const json orig = connector_spec(rows.at("10131318-021210RLF"));
    const json sub = connector_spec(rows.at("2178649-2"));
    // Premise: one contact per row on the original, no row count on the substitute.
    REQUIRE(orig.at("positions") == 2.0);
    REQUIRE(orig.at("rows") == 2.0);
    REQUIRE(sub.at("rows").is_null());
    REQUIRE(sub.at("pitch_mm") == 6.35);

    const json c = rank_one(orig, sub);
    INFO(c.dump(1));
    CHECK(verdict_of(c, "pitch_mm") == "fail");
    CHECK(has_note(c, "pitch differs: 4.2 -> 6.35 mm"));
    CHECK(has_note(c, "the neighbouring contact sits 2.15 mm off its pad"));
    CHECK_FALSE(has_note(c, "positions per row"));
}
