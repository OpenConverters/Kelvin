// Physical-fit + MPN-decode tests: the case-code resolver, the footprint
// penalty/tier, mount-type compatibility, AEC-Q and rated-voltage decoding, the
// MLCC DC-bias model, and their integration into the ranker.
//
// The values asserted here are the published table entries and Heaviside's
// formula outputs, not this implementation's own output — a characterisation
// test that only pins current behaviour would not catch a porting error.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "../src/CrossRef.hpp"
#include "../src/CrossRefDecode.hpp"
#include "../src/CrossRefDimensions.hpp"

using namespace kelvin::crossref;
using Catch::Matchers::WithinRel;

// ── case-code resolution ─────────────────────────────────────────────────────

TEST_CASE("chip EIA codes resolve to the published footprint", "[crossref][dims]") {
    auto d = resolve_dimensions("0603", "capacitor");
    REQUIRE(d.has_value());
    CHECK_THAT(*d->length, WithinRel(1.60e-3, 1e-9));
    CHECK_THAT(*d->width, WithinRel(0.80e-3, 1e-9));
    // MLCC height varies with value/dielectric and is NOT encoded in the code.
    CHECK_FALSE(d->height.has_value());
}

TEST_CASE("a chip resistor keeps its standardised height", "[crossref][dims]") {
    auto d = resolve_dimensions("0603", "resistor");
    REQUIRE(d.has_value());
    REQUIRE(d->height.has_value());
    CHECK_THAT(*d->height, WithinRel(0.45e-3, 1e-9));
}

// The central category-aware rule: the same 4-digit string means different
// things per family. This is the gotcha the whole resolver exists for.
TEST_CASE("4020 is a chip footprint on a capacitor but a cube on an inductor",
          "[crossref][dims]") {
    auto chip = resolve_dimensions("2010", "capacitor");  // imperial EIA chip
    REQUIRE(chip.has_value());
    CHECK_THAT(*chip->length, WithinRel(5.00e-3, 1e-9));
    CHECK_THAT(*chip->width, WithinRel(2.50e-3, 1e-9));

    // "4020" is not a standard chip code, so on a magnetic it reads as a molded
    // power inductor: 4.0 x 4.0 mm square footprint x 2.0 mm high.
    auto ind = resolve_dimensions("4020", "magnetic");
    REQUIRE(ind.has_value());
    CHECK_THAT(*ind->length, WithinRel(4.0e-3, 1e-9));
    CHECK_THAT(*ind->width, WithinRel(4.0e-3, 1e-9));
    REQUIRE(ind->height.has_value());
    CHECK_THAT(*ind->height, WithinRel(2.0e-3, 1e-9));
}

TEST_CASE("molded tantalum letters and can DxL codes resolve", "[crossref][dims]") {
    auto b = resolve_dimensions("B", "capacitor");  // 3528-21
    REQUIRE(b.has_value());
    CHECK_THAT(*b->length, WithinRel(3.50e-3, 1e-9));
    CHECK_THAT(*b->width, WithinRel(2.80e-3, 1e-9));

    auto can = resolve_dimensions("10x20", "capacitor");  // diameter x height
    REQUIRE(can.has_value());
    CHECK_THAT(*can->length, WithinRel(10e-3, 1e-9));
    REQUIRE(can->height.has_value());
    CHECK_THAT(*can->height, WithinRel(20e-3, 1e-9));
}

TEST_CASE("JEDEC packages and their aliases resolve", "[crossref][dims]") {
    auto sot = resolve_dimensions("SOT-23", "mosfet");
    REQUIRE(sot.has_value());
    CHECK_THAT(*sot->length, WithinRel(2.90e-3, 1e-9));
    // alias: SC-59 is the same outline
    auto alias = resolve_dimensions("SC-59", "mosfet");
    REQUIRE(alias.has_value());
    CHECK_THAT(*alias->length, WithinRel(*sot->length, 1e-9));
    // separator normalisation
    auto loose = resolve_dimensions("sc 70", "diode");
    REQUIRE(loose.has_value());
    CHECK_THAT(*loose->length, WithinRel(2.00e-3, 1e-9));
}

TEST_CASE("an unrecognised code resolves to nothing rather than a guess",
          "[crossref][dims]") {
    CHECK_FALSE(resolve_dimensions("WHO-KNOWS", "capacitor").has_value());
    CHECK_FALSE(resolve_dimensions("", "capacitor").has_value());
}

// ── footprint penalty / tier ─────────────────────────────────────────────────

TEST_CASE("footprint fit is orientation-agnostic", "[crossref][dims]") {
    Dims source{3.20e-3, 1.60e-3, std::nullopt};  // 1206
    Dims rotated{1.60e-3, 3.20e-3, std::nullopt};  // same part, rotated
    CHECK(footprint_tier(source, rotated) == FootprintTier::Fits);
}

TEST_CASE("a smaller part fits and scores below any oversize part", "[crossref][dims]") {
    Dims source{3.20e-3, 1.60e-3, std::nullopt};   // 1206
    Dims smaller{1.60e-3, 0.80e-3, std::nullopt};  // 0603
    Dims bigger{5.00e-3, 2.50e-3, std::nullopt};   // 2010
    double p_small = footprint_penalty(source, smaller);
    double p_big = footprint_penalty(source, bigger);
    CHECK(footprint_tier(source, smaller) == FootprintTier::Fits);
    CHECK(p_small < kFitAreaWeight);
    CHECK(p_big > p_small);
    // any part that fits outranks any part that does not
    CHECK(p_small < kSlightlyOversizeBase);
}

TEST_CASE("strict_case: the same footprint is the true drop-in, a smaller body is a change",
          "[crossref][dims]") {
    // Magnetics / chip beads have custom land patterns: only a same-size part keeps
    // the pads. A materially smaller body must NOT rank as a free fit.
    Dims source{7.3e-3, 7.3e-3, 4.3e-3};
    Dims same{7.3e-3, 7.3e-3, 4.3e-3};   // case kept — the true drop-in
    Dims tiny{4.45e-3, 4.45e-3, 3.0e-3}; // ~40% smaller — pads won't match
    // same size scores 0 (best) and ranks first; the smaller body is penalised.
    CHECK(footprint_penalty(source, same, /*strict*/ true) == 0.0);
    CHECK(footprint_penalty(source, tiny, /*strict*/ true) > footprint_penalty(source, same, true));
    CHECK(footprint_tier(source, same, true) == FootprintTier::Fits);
    CHECK(footprint_tier(source, tiny, true) == FootprintTier::Smaller);
    // Non-strict (chip passives) keeps the historical right-sizing: smaller still fits.
    CHECK(footprint_tier(source, tiny) == FootprintTier::Fits);
}

TEST_CASE("one case size up is a partial, two sizes up is a respin", "[crossref][dims]") {
    Dims source{1.00e-3, 0.50e-3, std::nullopt};   // 0402
    Dims one_up{1.60e-3, 0.80e-3, std::nullopt};   // 0603: 0.6 linear overflow
    Dims way_up{3.20e-3, 1.60e-3, std::nullopt};   // 1206
    CHECK(footprint_tier(source, one_up) == FootprintTier::OneSizeLarger);
    CHECK(footprint_tier(source, way_up) == FootprintTier::Overflows);
    CHECK(footprint_penalty(source, way_up) >= kOversizeBase);
}

TEST_CASE("height is enforced when both sides know it — on its own axis", "[crossref][dims]") {
    Dims source{4.0e-3, 4.0e-3, 2.0e-3};
    Dims tall{4.0e-3, 4.0e-3, 6.0e-3};   // same footprint, three times the height
    Dims short_{4.0e-3, 4.0e-3, 1.0e-3};  // same footprint, half the height
    // The land pattern is unchanged, so the FOOTPRINT still fits — the height is a
    // clearance question and is answered by its own verdict, which is not "fits".
    CHECK(footprint_tier(source, tall, /*strict*/ true) == FootprintTier::Fits);
    CHECK(height_fit(source, tall) == HeightFit::MuchTaller);
    CHECK(height_penalty(source, tall) >= kOversizeBase);
    // A SHORTER part keeps the pads and asks less of the enclosure — not a defect.
    CHECK(height_fit(source, short_) == HeightFit::Fits);
    CHECK(height_penalty(source, short_) == 0.0);
    CHECK(footprint_tier(source, short_, /*strict*/ true) == FootprintTier::Fits);
    // Neither side stating a height is UNVERIFIED, never a silent pass.
    Dims no_h{4.0e-3, 4.0e-3, std::nullopt};
    CHECK(height_fit(source, no_h) == HeightFit::Unknown);
    CHECK(height_fit(no_h, tall) == HeightFit::Unknown);
}

TEST_CASE("a smaller-but-taller body is smaller, never 'one size larger'", "[crossref][dims]") {
    // ABT #513: Würth 74439346100 (6.36 x 6.56 x 6.0 mm) offered for Abracon
    // ASPI-104S-100N-T (10.3 x 10.4 x 4.0 mm) came out "one_size_larger". Height
    // rode in the same scalar as the two land axes, so its overshoot both cleared
    // the `fits` test — skipping the undersize check — and named the tier. The land
    // is 39% of the original's: it cannot be one case size larger.
    Dims source{10.3e-3, 10.4e-3, 4.0e-3};
    Dims smaller_taller{6.36e-3, 6.56e-3, 6.0e-3};
    CHECK(footprint_tier(source, smaller_taller, /*strict*/ true) == FootprintTier::Smaller);
    CHECK(height_fit(source, smaller_taller) == HeightFit::Taller);
    // Both risks are priced; neither is allowed to hide the other.
    CHECK(footprint_penalty(source, smaller_taller, /*strict*/ true) > 0.0);
    CHECK(height_penalty(source, smaller_taller) > 0.0);
}

TEST_CASE("unknown dimensions are penalised, not silently passed", "[crossref][dims]") {
    Dims source{3.20e-3, 1.60e-3, std::nullopt};
    CHECK(footprint_penalty(source, std::nullopt) == kUnknownDimPenalty);
    CHECK(footprint_tier(source, std::nullopt) == FootprintTier::Unknown);
    // An unknown SOURCE cannot be enforced at all — no penalty, surfaced elsewhere.
    CHECK(footprint_penalty(std::nullopt, source) == 0.0);
}

TEST_CASE("one stated land axis refutes a fit but never confirms one — ABT #516",
          "[crossref][dims]") {
    // KEMET C0805C103M5GECTU states length 2.0 mm and no width. A 3.2 mm 1206 body
    // does not sit on that land however the unstated axis went, so the missing width
    // must not blank the comparison the stated axis already settles.
    Dims orig_len_only{};
    orig_len_only.length = 2.00e-3;
    Dims c_1206{3.20e-3, 1.60e-3, std::nullopt};
    Dims c_0805{2.00e-3, 1.25e-3, std::nullopt};
    Dims c_0603{1.60e-3, 0.80e-3, std::nullopt};

    CHECK(footprint_tier(orig_len_only, c_1206, /*strict*/ true) == FootprintTier::OneSizeLarger);
    // The axes that match cannot vouch for the one nobody stated: an 0805 body is
    // UNVERIFIED, never a confirmed fit.
    CHECK(footprint_tier(orig_len_only, c_0805, /*strict*/ true) == FootprintTier::Unknown);
    // A materially shorter body cannot reach the same pads — refuted from below.
    CHECK(footprint_tier(orig_len_only, c_0603, /*strict*/ true) == FootprintTier::Smaller);
    // The raw land term: a 1206 on a 2 mm land is 1.0 + 2.5 x 0.6 = 2.5, the unverified rung.
    // The ranker floors an established mismatch onto kEstablishedFootprintMismatchPenalty
    // (3.0 since owner 2026-12-04, ABT #2824), above this unverified rung.
    CHECK_THAT(footprint_penalty(orig_len_only, c_1206, true),
               WithinRel(footprint_penalty(orig_len_only, c_0805, true), 1e-12));
    CHECK(footprint_penalty(orig_len_only, c_0805, true) == kUnknownDimPenalty);

    // The same rule the other way round (the SUBSTITUTE half-stated), and on the
    // width axis — 4001 connector rows state a width and no length.
    Dims sub_len_only{};
    sub_len_only.length = 3.20e-3;
    CHECK(footprint_tier(c_0805, sub_len_only, true) == FootprintTier::OneSizeLarger);
    Dims orig_wid_only{}, sub_wid_only{};
    orig_wid_only.width = 1.25e-3;
    sub_wid_only.width = 2.50e-3;
    CHECK(footprint_tier(orig_wid_only, sub_wid_only, true) == FootprintTier::Overflows);

    // Two records that share no land axis at all stay Unknown — nothing to compare.
    CHECK(footprint_tier(orig_len_only, sub_wid_only, true) == FootprintTier::Unknown);
    CHECK(footprint_penalty(orig_len_only, sub_wid_only, true) == kUnknownDimPenalty);

    // The height axis is judged on its own and is unaffected by a half-stated land.
    Dims orig_len_h{}, sub_len_h{};
    orig_len_h.length = 2.00e-3;
    orig_len_h.height = 0.90e-3;
    sub_len_h.length = 2.00e-3;
    sub_len_h.height = 1.60e-3;
    CHECK(height_fit(orig_len_h, sub_len_h) == HeightFit::MuchTaller);
}

// ── mount type ───────────────────────────────────────────────────────────────

TEST_CASE("SMD and leaded are mutually incompatible", "[crossref][dims]") {
    CHECK(mount_type_incompatible("0805", "TO-220"));
    CHECK(mount_type_incompatible("RADIAL", "SOIC-8"));
    CHECK_FALSE(mount_type_incompatible("0805", "0603"));
    CHECK_FALSE(mount_type_incompatible("TO-220", "TO-247"));
    // an unreadable package string never triggers a rejection
    CHECK_FALSE(mount_type_incompatible("", "TO-220"));
    CHECK_FALSE(mount_type_incompatible("MYSTERY", "TO-220"));
    // the gate is skipped for the categories whose packages vary too much
    CHECK_FALSE(mount_gate_applies("magnetic"));
    CHECK_FALSE(mount_gate_applies("mosfet"));
    CHECK(mount_gate_applies("capacitor"));
}

// ── MPN decoding ─────────────────────────────────────────────────────────────

// The maker is given since 2026-12-23 (owner): a series counts only under its own maker (ABT #3932,
// #3933), so every MPN below carries the one it belongs to.
TEST_CASE("automotive grade is read from vendor MPN conventions", "[crossref][decode]") {
    CHECK(is_automotive_grade("GCM188R71H104KA57D", "Murata", "capacitor"));   // Murata automotive
    CHECK(is_automotive_grade("CGA4J2X7R1H104K125AA", "TDK", "capacitor")); // TDK automotive
    CHECK(is_automotive_grade("C0805X7R1H104K-AUTO", "KEMET", "capacitor"));
    CHECK_FALSE(is_automotive_grade("GRM188R71H104KA93D", "Murata", "capacitor"));  // GRM = commercial
    CHECK_FALSE(is_automotive_grade(""));
}

TEST_CASE("capacitor rated voltage decodes from the MPN", "[crossref][decode]") {
    auto d = decode_cap_mpn("GRM188R71H104KA93D", "Murata");  // 1H = 50 V
    REQUIRE(d.voltage.has_value());
    CHECK_THAT(*d.voltage, WithinRel(50.0, 1e-9));

    auto lit = decode_cap_mpn("C0805X7R500104K");  // literal dielectric
    CHECK(lit.dielectric == "X7R");

    // Nothing decodable -> nothing claimed.
    auto none = decode_cap_mpn("SOME-PART-9000");
    CHECK_FALSE(none.voltage.has_value());
    CHECK(none.dielectric.empty());
}

// ── MLCC DC bias ─────────────────────────────────────────────────────────────

TEST_CASE("class-2 MLCC loses capacitance under DC bias", "[crossref][decode]") {
    // C_nom 10uF, 25V rated, 30% remaining at rated, 50% loss at 8V.
    auto c = effective_capacitance_at_bias(10e-6, 25.0, 0.30, 8.0, 8.0);
    REQUIRE(c.has_value());
    // at vth the model is exactly half the nameplate, by construction
    CHECK_THAT(*c, WithinRel(5e-6, 1e-9));
    // more bias -> less capacitance
    auto more = effective_capacitance_at_bias(10e-6, 25.0, 0.30, 8.0, 16.0);
    REQUIRE(more.has_value());
    CHECK(*more < *c);
}

TEST_CASE("DC bias returns nothing when an anchor is missing", "[crossref][decode]") {
    CHECK_FALSE(effective_capacitance_at_bias(10e-6, 25.0, std::nullopt, 8.0, 8.0).has_value());
    CHECK_FALSE(effective_capacitance_at_bias(10e-6, 25.0, 0.30, std::nullopt, 8.0).has_value());
    // class-1 style (no derating anchors) -> unverified, never an estimate
    CHECK_FALSE(effective_capacitance_at_bias(10e-6, std::nullopt, 0.30, 8.0, 8.0).has_value());
}

// ── ranker integration ───────────────────────────────────────────────────────

TEST_CASE("a mount-type mismatch rejects the candidate", "[crossref][rank][dims]") {
    json original = {{"mpn", "O"}, {"value_si", 1e-7}, {"voltage", 50.0}, {"package", "0805"}};
    json cands = json::array({
        {{"mpn", "THT"}, {"value_si", 1e-7}, {"voltage", 50.0}, {"package", "RADIAL"}}});
    auto r = cross_reference("capacitor", original, cands, Options{});
    CHECK(r["candidates"][0]["status"] == "no_substitute");

    // Decided by the STATED assembly types -> the note must name those. A can that
    // states its mount often carries no package string, and quoting the packages
    // regardless printed a half-empty "mount type incompatible:  -> 8x8x10".
    json radial = {{"mpn", "O"}, {"value_si", 1e-7}, {"voltage", 50.0}, {"mount", "THT"}};
    json smd = json::array({{{"mpn", "S"},
                             {"value_si", 1e-7},
                             {"voltage", 50.0},
                             {"mount", "SMT"},
                             {"case_code", "8x8x10"}}});
    auto r2 = cross_reference("capacitor", radial, smd, Options{});
    CHECK(r2["candidates"][0]["status"] == "no_substitute");
    CHECK(r2["candidates"][0]["notes"][0] == "mount type incompatible: THT -> SMT");
}

TEST_CASE("an oversize part is demoted to partial, not dropped", "[crossref][rank][dims]") {
    json original = {{"mpn", "O"}, {"value_si", 1e-7}, {"voltage", 50.0}, {"package", "0402"}};
    json cands = json::array({
        {{"mpn", "BIG"}, {"lifecycle_status", "production"}, {"value_si", 1e-7}, {"voltage", 50.0}, {"package", "1206"}}});
    auto r = cross_reference("capacitor", original, cands, Options{});
    // still offered — it is a real part that works electrically
    CHECK(r["candidates"][0]["status"] == "partial");
    CHECK(r["candidates"][0]["footprint"] == "overflows");
}

TEST_CASE("a fitting part outranks an oversize one", "[crossref][rank][dims]") {
    json original = {{"mpn", "O"}, {"value_si", 1e-7}, {"voltage", 50.0}, {"package", "0805"}};
    json cands = json::array({
        {{"mpn", "BIG"}, {"lifecycle_status", "production"}, {"value_si", 1e-7}, {"voltage", 50.0}, {"package", "1210"}},
        {{"mpn", "FITS"}, {"lifecycle_status", "production"}, {"value_si", 1e-7}, {"voltage", 50.0}, {"package", "0603"}}});
    auto r = cross_reference("capacitor", original, cands, Options{});
    CHECK(r["candidates"][0]["mpn"] == "FITS");
}

TEST_CASE("an automotive original is not silently replaced by a commercial part",
          "[crossref][rank][decode]") {
    json original = {{"mpn", "GCM188R71H104KA57D"}, {"manufacturer", "Murata"}, {"value_si", 1e-7}, {"voltage", 50.0}};
    json cands = json::array({
        {{"mpn", "GRM188R71H104KA93D"}, {"manufacturer", "Murata"}, {"lifecycle_status", nullptr}, {"value_si", 1e-7}, {"voltage", 50.0}}});
    auto r = cross_reference("capacitor", original, cands, Options{});
    CHECK(r["candidates"][0]["status"] == "partial");
}

TEST_CASE("a non-production substitute is surfaced", "[crossref][rank]") {
    json original = {{"mpn", "O"}, {"value_si", 1e-7}, {"voltage", 50.0}};
    json cands = json::array({
        {{"mpn", "EOL"}, {"lifecycle_status", "obsolete"}, {"value_si", 1e-7}, {"voltage", 50.0}, {"is_production", false}}});
    auto r = cross_reference("capacitor", original, cands, Options{});
    CHECK(r["candidates"][0]["status"] == "partial");
}

TEST_CASE("a dielectric class regression is caught", "[crossref][rank]") {
    // C0G -> X5R is a real regression: far worse temperature and bias behaviour.
    json original = {{"mpn", "O"}, {"value_si", 1e-9}, {"voltage", 50.0}, {"technology", "C0G"}};
    json cands = json::array({
        {{"mpn", "X5R"}, {"lifecycle_status", "production"}, {"value_si", 1e-9}, {"voltage", 50.0}, {"technology", "X5R"}}});
    auto r = cross_reference("capacitor", original, cands, Options{});
    CHECK(r["candidates"][0]["status"] != "recommended");
}

TEST_CASE("connectors and analog parts now rank (previously uncovered)", "[crossref][rank]") {
    json original = {{"mpn", "O"}, {"family", "terminalBlock"}, {"positions", 6},
                     {"rated_current_A", 10.0}};
    json cands = json::array({
        {{"mpn", "SAME"}, {"lifecycle_status", "production"}, {"family", "terminalBlock"}, {"positions", 6}, {"rated_current_A", 12.0}},
        {{"mpn", "WRONGPOS"}, {"family", "terminalBlock"}, {"positions", 4},
         {"rated_current_A", 12.0}}});
    auto r = cross_reference("connector", original, cands, Options{});
    CHECK(r["candidates"][0]["mpn"] == "SAME");
    // a different position count is a different part, not a partial substitute
    auto wrong = std::find_if(r["candidates"].begin(), r["candidates"].end(),
                              [](const json& c) { return c["mpn"] == "WRONGPOS"; });
    REQUIRE(wrong != r["candidates"].end());
    CHECK((*wrong)["status"] == "no_substitute");
}

// ── shard round-trip ─────────────────────────────────────────────────────────
// Dimensions are only useful if they survive indexing. This guards the v2 shard
// format: a field-order slip would silently mis-parse every row.
#include "../src/Browse.hpp"
#include "../src/Index.hpp"

TEST_CASE("dimensions survive the shard round-trip and reach browse rows",
          "[crossref][dims][browse]") {
    auto shard = kelvin::build_mosfet_shard(std::string(KELVIN_TEST_DIR) + "/fixtures/mosfets.ndjson");
    json r = kelvin::browse::browse_rows(shard, json{{"limit", 200}, {"curves", true}});
    REQUIRE(r.at("rows").size() > 0);

    size_t with_dims = 0;
    for (const auto& row : r.at("rows")) {
        REQUIRE(row.contains("lengthM"));  // key always present, null when unknown
        REQUIRE(row.contains("widthM"));
        if (!row.at("lengthM").is_null() && !row.at("widthM").is_null()) {
            ++with_dims;
            // a real body size, in metres — not zero, not millimetres
            double l = row.at("lengthM").get<double>();
            CHECK(l > 0.0);
            CHECK(l < 0.5);  // half a metre would mean the units are wrong
        }
    }
    // The fixture carries mechanical drawings; if none survived, indexing dropped them.
    CHECK(with_dims > 0);
}

// A cylindrical can states a DIAMETER, never a length/width, and CAS states its
// mount as mechanical.shape.assembly rather than the flat mechanical.assemblyType
// the extractor used to read. Dropping both left every electrolytic in the
// catalogue with no seat and no mount, so a Ø8.2 mm can and an SMD square-seat case
// went out as unremarked substitutes for a Ø6.3 mm THT radial (ABT #440).
TEST_CASE("a can's diameter and stated assembly reach the browse row",
          "[crossref][dims][browse]") {
    auto shard =
        kelvin::build_capacitor_shard(std::string(KELVIN_TEST_DIR) + "/fixtures/capacitors.ndjson");
    // 850617021001: Ø10 x 20 mm THT can. The seat is diameter x diameter and the
    // axial height is the third axis — the same box the case code "10x20" resolves
    // to, so a drawing and a code stay comparable.
    json r = kelvin::browse::browse_rows(
        shard, json{{"filters", {{"mpn", "850617021001"}}}, {"limit", 1}});
    REQUIRE(r.at("rows").size() == 1);
    const json& can = r.at("rows")[0];
    CHECK_THAT(can.at("lengthM").get<double>(), WithinRel(0.010, 1e-9));
    CHECK_THAT(can.at("widthM").get<double>(), WithinRel(0.010, 1e-9));
    CHECK_THAT(can.at("heightM").get<double>(), WithinRel(0.020, 1e-9));
    CHECK(can.at("mount") == "THT");
    auto code = resolve_dimensions("10x20", "capacitor");
    REQUIRE(code.has_value());
    CHECK_THAT(*code->length, WithinRel(can.at("lengthM").get<double>(), 1e-9));

    // Every CAS capacitor states shape.assembly, so no row may come back without a
    // mount — reading only the flat spelling silently emptied the whole catalogue.
    json all = kelvin::browse::browse_rows(shard, json{{"limit", 1000}, {"curves", true}});
    REQUIRE(all.at("rows").size() > 0);
    size_t with_mount = 0;
    for (const auto& row : all.at("rows"))
        if (row.contains("mount")) ++with_mount;
    CHECK(with_mount == all.at("rows").size());
}

// The third dimension of a box film capacitor is stated as `thickness`, and reading it
// into no slot at all dropped it: R73TN2150SE00K states 26.5 x 17 x 8.5 mm and reached the
// ranker as a 26.5 mm box of unknown width, so no footprint or body-width gate could fire
// on it (ABT #480). Which slot T fills depends on the mount, and where the record does not
// say which axis T is, nothing is filled — see the tantalum and screw-terminal rows below.
TEST_CASE("a stated body thickness reaches the browse row as the axis it names",
          "[crossref][dims][browse]") {
    auto shard = kelvin::build_capacitor_shard(std::string(KELVIN_TEST_DIR) +
                                               "/fixtures/capacitors_thickness.ndjson");
    json all = kelvin::browse::browse_rows(shard, json{{"limit", 100}, {"curves", true}});
    std::map<std::string, json> by_mpn;
    for (const auto& row : all.at("rows")) by_mpn[row.at("mpn").get<std::string>()] = row;
    REQUIRE(by_mpn.size() == 5);

    // Leaded box (KEMET R73, 22.5 mm pitch): the drawing's H is the height above the board,
    // so T is the body DEPTH — the second footprint axis. 8.5 mm at 15 nF, 10 mm at 22 nF on
    // an unchanged 26.5 mm length: the wound-film stack thickening, not a lead or film.
    const json& r73 = by_mpn.at("R73TN2150SE00K");
    CHECK_THAT(r73.at("lengthM").get<double>(), WithinRel(0.0265, 1e-9));
    CHECK_THAT(r73.at("widthM").get<double>(), WithinRel(0.0085, 1e-9));
    CHECK_THAT(r73.at("heightM").get<double>(), WithinRel(0.017, 1e-9));
    CHECK_THAT(by_mpn.at("R73TN2220SE00K").at("widthM").get<double>(), WithinRel(0.010, 1e-9));

    // Chip-style SMT: CAS defines T as "the dimension perpendicular to the mounting plane",
    // which is the height. F161ZS105K250V states only L and T, so the width stays unknown —
    // one honest axis gained, none invented.
    const json& chip = by_mpn.at("F161ZS105K250V");
    CHECK_THAT(chip.at("heightM").get<double>(), WithinRel(0.007, 1e-9));
    CHECK(chip.at("widthM").is_null());

    // An SMT chip that already states its height: T is then not an axis of the box (0.13 mm
    // on a 7.3 mm tantalum is a termination, not a body dimension), so it fills nothing.
    // Guessing it into the free width slot would put a 0.13 mm-wide body in front of the
    // footprint check.
    const json& tant = by_mpn.at("T495X475K050AH4095");
    CHECK_THAT(tant.at("heightM").get<double>(), WithinRel(0.004, 1e-9));
    CHECK(tant.at("widthM").is_null());

    // A cylindrical body: the diameter fold already defines the box (Ø36 x 82 mm), and a
    // stated T is not one of its axes.
    const json& can = by_mpn.at("ALS30A472DE100");
    CHECK_THAT(can.at("lengthM").get<double>(), WithinRel(0.036, 1e-9));
    CHECK_THAT(can.at("widthM").get<double>(), WithinRel(0.036, 1e-9));
    CHECK_THAT(can.at("heightM").get<double>(), WithinRel(0.082, 1e-9));
}

TEST_CASE("an explicit assembly type beats package-string inference", "[crossref][dims]") {
    // Both records state their mount type -> use it, ignore the package strings.
    CHECK(mount_incompatible("smt", "tht", "", ""));
    CHECK_FALSE(mount_incompatible("smt", "smt", "", ""));
    // Owner decision A1 (2026-11-21): "chassis" is a mount class of its own, so chassis
    // against smt is an established mismatch whatever the package strings say.
    CHECK(mount_incompatible("chassis", "smt", "0805", "0603"));
    CHECK(mount_incompatible("chassis", "smt", "0805", "TO-220"));
    // No explicit types at all -> package inference, as before.
    CHECK(mount_incompatible("", "", "0805", "TO-220"));
    CHECK(normalize_mount("SMT") == "smd");
    CHECK(normalize_mount("tht") == "leaded");
    // Owner decision A1 (2026-11-21): "chassis" normalises to its own class.
    CHECK(normalize_mount("chassis") == "chassis");
}

TEST_CASE("caller identity travels in `_key`, leaving `mpn` decodable", "[crossref][rank]") {
    // Two vendors can ship the same MPN string, so callers pass their own `id`.
    // It must be echoed back UNCHANGED, and must not displace `mpn` — the AEC-Q
    // and rated-voltage gates decode `mpn`, and a composite key decodes to
    // nothing, silently disabling both gates.
    json original = {{"mpn", "GCM188R71H104KA57D"}, {"manufacturer", "Murata"}, {"_key", "Murata|GCM188R71H104KA57D"},
                     {"value_si", 1e-7}, {"voltage", 50.0}};
    json cands = json::array({
        {{"mpn", "GRM188R71H104KA93D"}, {"manufacturer", "Murata"}, {"lifecycle_status", nullptr}, {"_key", "Murata|GRM188R71H104KA93D"},
         {"value_si", 1e-7}, {"voltage", 50.0}}});
    auto r = cross_reference("capacitor", original, cands, Options{});
    const json& c = r["candidates"][0];
    CHECK(c["_key"] == "Murata|GRM188R71H104KA93D");
    CHECK(c["mpn"] == "GRM188R71H104KA93D");
    // the automotive gate still fires, which it cannot do on a composite key
    CHECK(c["status"] == "partial");
}

TEST_CASE("a caller identity key never masks a physical parameter", "[crossref][rank]") {
    // The identity field used to be `id`, which is ALSO the MOSFET drain-current
    // parameter. The key overwrote the current, num() read the string as absent,
    // and the drain-current comparison silently disabled itself in production:
    // a 31 A part ranked top against a 200 A original. This asserts the current
    // is still compared while an identity key is present.
    json original = {{"mpn", "ORIG"}, {"_key", "TI|ORIG"}, {"vds", 60.0}, {"id", 200.0},
                     {"rds_on", 0.00065}};
    json cands = json::array({
        {{"mpn", "WEAK"}, {"lifecycle_status", "production"}, {"_key", "Infineon|WEAK"}, {"vds", 650.0}, {"id", 31.0},
         {"rds_on", 0.099}},
        {{"mpn", "STRONG"}, {"lifecycle_status", "production"}, {"_key", "TI|STRONG"}, {"vds", 100.0}, {"id", 200.0},
         {"rds_on", 0.0009}}});
    auto r = cross_reference("mosfet", original, cands, Options{});
    CHECK(r["candidates"][0]["mpn"] == "STRONG");
    auto weak = std::find_if(r["candidates"].begin(), r["candidates"].end(),
                             [](const json& c) { return c["mpn"] == "WEAK"; });
    REQUIRE(weak != r["candidates"].end());
    // the drain-current shortfall must actually register
    bool id_failed = false;
    for (const auto& p : (*weak)["params"])
        if (p["name"] == "id" && p["verdict"] == FAIL) id_failed = true;
    CHECK(id_failed);
    CHECK((*weak)["penalty"].get<double>() > 100.0);
}

TEST_CASE("a string where a numeric parameter belongs is rejected loudly",
          "[crossref][rank]") {
    // The silent-masking failure mode: `id` is the MOSFET drain current, so a
    // caller reusing it as a row key removed the check without any signal.
    json original = {{"mpn", "O"}, {"vds", 60.0}, {"id", 200.0}};
    json bad = json::array({{{"mpn", "C"}, {"vds", 60.0}, {"id", "Vendor|C"}}});
    CHECK_THROWS_AS(cross_reference("mosfet", original, bad, Options{}), std::invalid_argument);
}

// ── standard diode / power outlines and stated leadless bodies (owner 2026-11-14) ──
// Real records from the frozen catalogue (data-524a699), verbatim in
// tests/fixtures/case_std_outlines.ndjson, none of which draws a body: the land comes from the
// case string alone, exactly as the selectors' board area reads it (Select.cpp board_area_json
// builds the same fields and calls dims_of). Under the operating-point rankings a land that
// does not resolve is one more UNVERIFIED item, so these strings sank: "SMC" (STPS3L60),
// "SMB (DO-214AA)" (S2T-CT), "DO-201AD" (UF5402), "SON (3x3)" (CSD19537Q3).
#include <filesystem>
#include <fstream>
#include "../src/Views.hpp"

namespace {
std::map<std::string, json> case_std_rows() {
    std::map<std::string, json> out;
    std::ifstream in(std::string(KELVIN_TEST_DIR) + "/fixtures/case_std_outlines.ndjson");
    std::string line;
    while (std::getline(in, line)) {
        const json env = json::parse(line);
        json p = json::object();
        std::string mpn;
        auto fill = [&](const auto& r, const char* cat) {
            if (kelvin::present(r.length_m)) p["length_m"] = r.length_m;
            if (kelvin::present(r.width_m)) p["width_m"] = r.width_m;
            if (!r.case_code.empty()) p["case_code"] = r.case_code;
            if (!r.mount.empty()) p["mount"] = r.mount;
            p["_cat"] = cat;
            mpn = r.mpn;
        };
        if (env.at("semiconductor").contains("diode")) {
            const auto r = kelvin::extract_diode(env);
            if (!r) throw std::runtime_error("fixture diode record did not extract: " + line.substr(0, 200));
            fill(*r, "diode");
        } else {
            const auto r = kelvin::extract_mosfet(env);
            if (!r) throw std::runtime_error("fixture mosfet record did not extract: " + line.substr(0, 200));
            fill(*r, "mosfet");
        }
        out[mpn] = p;
    }
    return out;
}
}  // namespace

TEST_CASE("standard outlines: JEDEC diode and power packages and stated leadless bodies resolve",
          "[crossref][dims][case-std]") {
    const auto rows = case_std_rows();
    REQUIRE(rows.size() == 31);
    auto land = [&](const std::string& mpn) {
        const json& p = rows.at(mpn);
        return dims_of(p, p.at("_cat").get<std::string>());
    };
    auto check = [&](const std::string& mpn, double l_mm, double w_mm) {
        INFO(mpn << " case '" << rows.at(mpn).value("case_code", "") << "'");
        const auto d = land(mpn);
        REQUIRE(d.has_value());
        REQUIRE(has_land(*d));
        CHECK(d->land_from_table);
        CHECK_THAT(*d->length, WithinRel(l_mm / 1000.0, 1e-9));
        CHECK_THAT(*d->width, WithinRel(w_mm / 1000.0, 1e-9));
    };
    // JEDEC registrations (body outline: CrossRefDimensions.hpp package_mm cites each).
    check("STPS3L60", 6.88, 5.90);      // "SMC"             -> DO-214AB
    check("S2T-CT", 4.40, 3.63);        // "SMB (DO-214AA)"  -> DO-214AA
    check("SS34-HF", 4.25, 2.67);       // "DO-214AC (SMA)"  -> DO-214AC
    check("UF5402", 8.35, 5.05);        // "DO-201AD"
    check("1N4933", 4.65, 2.35);        // "DO-41 (DO-204AL)"
    check("SB260", 6.70, 3.10);         // "DO-15"           -> DO-204AC
    check("AU1PD", 3.40, 2.03);         // "SMP (DO-220AA)"
    check("IRF740PBF", 10.16, 4.57);    // "TO-220AB"        -> the TO-220 row
    check("DMG4468LK3", 6.10, 6.60);    // "TO252 (DPAK)"    -> DPAK, through its identity group
    check("IPB024N08N5", 10.00, 9.00);  // "D2PAK (TO-263)"
    check("FDT4N50NZU", 6.50, 3.50);    // "SOT-223-4 / TO-261-4"
    check("PH2520U", 3.95, 4.90);       // "LFPAK56; Power-SO8" -> SOT669 / MO-235
    // A leadless name that writes its body out.
    check("CSD19537Q3", 3.0, 3.0);      // "SON (3x3)"
    check("ISZ072N06NM6", 3.3, 3.3);    // "PQFN 3.3 x 3.3"
    check("AONS30300", 5.0, 6.0);       // "DFN5x6-8L"
    check("NTMFWS1D5N08XT1G", 4.90, 5.90);  // "DFNW5 4.90x5.90x1.00, 1.27P" (onsemi L x W x H)
    REQUIRE(land("NTMFWS1D5N08XT1G")->height.has_value());
    CHECK_THAT(*land("NTMFWS1D5N08XT1G")->height, WithinRel(1.00e-3, 1e-9));
    // TO-247: JEDEC TO-247 variation AC, Vishay 91360 nominal (owner 2026-11-14; was 15.90 x 5.30).
    check("IPW60R040C7", 15.70, 5.02);  // "TO-247"
    CHECK(land("CSD19537Q3")->land_source.find("'SON (3x3)'") != std::string::npos);
    CHECK(land("STPS3L60")->land_source.find("'SMC'") != std::string::npos);
    // Unchanged rows still resolve as before.
    check("SBAT54T1G", 2.70, 1.60);     // "SOD-123"
    check("2N7002NXAK", 2.90, 1.30);    // "SOT23"
    check("IRF7341", 4.90, 3.90);       // "SO-8"
    check("Si7461DP", 6.15, 5.15);      // "PowerPAK SO-8"
    // Vendor names and outlines no standard registers stay unresolved — never a guess.
    for (const char* mpn : {"NTMFD016N06CT1G",  // "SO-8FL Dual / DFN-8"
                            "MBR2045MFST1G",    // "SO-8FL / DFN-5"
                            "BSC007N04LS6",     // "SuperSO8 5x6"
                            "BSC010N08NS",      // "TDSON-8" (no JEDEC registration sourced)
                            "SQJ110EP",         // "PowerPAK SO-8L"
                            "AON3419",          // "DFN3x3A-8L": a variant letter after the size
                            "FDMC007N08LC",     // "PQFN-8": no size written
                            "BAS70H",           // "SOD123F": no registration sourced
                            "DFLZ10",           // "PowerDI123": Diodes Inc's own outline
                            "SS34AF"}) {        // "SMAF": no registration
        INFO(mpn << " case '" << rows.at(mpn).value("case_code", "") << "'");
        const auto d = land(mpn);
        CHECK_FALSE((d && has_land(*d)));
    }
}

TEST_CASE("standard outlines: a stated leadless body is read only from an unambiguous name",
          "[crossref][dims][case-std]") {
    for (const char* s : {"SON (3x3)", "DFN 2x2", "QFN 5x6", "WSON 3x3mm", "PQFN 3.3 x 3.3",
                          "DFN5x6-8L", "VSON (3.3x3.3)", "DFN8 4.9x5.8"}) {
        INFO(s);
        CHECK(resolve_dimensions(s, "mosfet").has_value());
    }
    for (const char* s : {"DFN3x3A-8L", "PowerFLAT 5x6", "SuperSO8 5x6", "DFN-8 5x6 (SO-8FL)",
                          "DFN2020MD-6", "QFN 5x6x7", "SON 20x3",
                          "WDFNW8 3.30x3.30, 0.65P (Full-Cut 8FL WF)", "DFN5x6x1.0",
                          "DFNA5 4.90x5.90x1.00, 1.27P"}) {
        INFO(s);
        CHECK_FALSE(resolve_dimensions(s, "mosfet").has_value());
    }
    // Nexperia's DFN1006-2 (SOD882), 1.0 x 0.6 mm: Alf 2026-12-27, ABT #4211.
    const auto dfn = resolve_dimensions("DFN1006-2", "mosfet");
    REQUIRE(dfn.has_value());
    CHECK_THAT(*dfn->length, WithinRel(1.0e-3, 1e-9));
    CHECK_THAT(*dfn->width, WithinRel(0.6e-3, 1e-9));
    const auto d = resolve_dimensions("QFN (6x5)", "mosfet");
    REQUIRE(d.has_value());
    CHECK_THAT(*d->length, WithinRel(6.0e-3, 1e-9));  // in the order written
    CHECK_THAT(*d->width, WithinRel(5.0e-3, 1e-9));
    CHECK_FALSE(d->height.has_value());
}

// Owner 2026-11-14: onsemi's "<family> L x W x H[, pitch P]" form is read as the body it states,
// height included (the string's own height, not a table value). Real data-524a699 strings:
// "DFNW5 4.90x5.90x1.00, 1.27P" (126 MOSFET records), "TDFN4 8.00x8.00x1.00, 2.00P",
// "XDFNW-2 1.00x0.60x0.50, 0.65P", "DFN8 4.9x5.8x0.80", "XDFNW3 1.00x1.00x0.38 0.65P".
TEST_CASE("standard outlines: onsemi's leadless name with L x W x H and pitch",
          "[crossref][dims][case-std]") {
    struct Case { const char* s; double l, w, h; };
    for (const Case& c : {Case{"DFNW5 4.90x5.90x1.00, 1.27P", 4.90, 5.90, 1.00},
                          Case{"TDFN4 8.00x8.00x1.00, 2.00P", 8.00, 8.00, 1.00},
                          Case{"XDFNW-2 1.00x0.60x0.50, 0.65P", 1.00, 0.60, 0.50},
                          Case{"DFN8 4.9x5.8x0.80", 4.9, 5.8, 0.80},
                          Case{"XDFNW3 1.00x1.00x0.38 0.65P", 1.00, 1.00, 0.38}}) {
        INFO(c.s);
        const auto d = resolve_dimensions(c.s, "mosfet");
        REQUIRE(d.has_value());
        CHECK(d->land_from_table);
        CHECK_FALSE(d->height_from_table);
        CHECK_THAT(*d->length, WithinRel(c.l / 1000.0, 1e-9));
        CHECK_THAT(*d->width, WithinRel(c.w / 1000.0, 1e-9));
        REQUIRE(d->height.has_value());
        CHECK_THAT(*d->height, WithinRel(c.h / 1000.0, 1e-9));
    }
}
