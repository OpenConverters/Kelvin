// Property / fuzz pass over REAL catalogue fixture rows, driven the same way the
// web UI drives the engine (browse row -> flat spec -> cross_reference).
//
// Every "are you happy?" probe this session found a defect the targeted unit
// tests passed straight through — the identity-key collision that disabled the
// MOSFET current check, a no-data bead ranking first, a connector rejected on a
// blank field. Those share a shape: they only surface on a real pool run end to
// end, not on a hand-built two-row case. This test asserts the invariants that
// must hold for ANY input, over hundreds of real rows per family, so that class
// of bug fails here instead of in production.
//
// Invariants (each is a real bug class):
//   * never throws on well-formed input (the identity guard is exercised
//     separately and deliberately)
//   * every penalty is finite and non-negative — no NaN leaking from a bad ratio
//   * an EXACT COPY of the original is always offered, is never rejected, reads
//     as "equivalent" (nothing is better or worse than itself), and never needs
//     a major review or redesign (one approved exception: surge_waveform_unstated). It may be OUTRANKED by a genuinely better part
//     (a smaller footprint frees board space — the intended right-sizing
//     tie-breaker), so "ranks first" is NOT asserted; "is a clean match" is.
//   * the ranking is deterministic — same question, same answer
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <string>
#include <utility>

#include <catch2/catch_test_macros.hpp>

#include "../src/Browse.hpp"
#include "../src/CrossRef.hpp"
#include "../src/Index.hpp"
#include "../src/Views.hpp"  // extract_bjt (ABT #2445 throw cases)

using namespace kelvin;
using namespace kelvin::crossref;
using nlohmann::json;

namespace {
std::string fixtures() { return std::string(KELVIN_TEST_DIR) + "/fixtures"; }

// Browse row -> flat spec, exactly as the web app builds it: tests/fixtures/crossref_spec_table.json
// lists every field web/src/crossref.js sends, per model, with the row field it reads and the
// projection it applies. The table is generated from crossref.js (tests/crossref_spec_table.mjs)
// and the case "fuzz: the spec table is what crossref.js sends" fails when the two drift, so no
// field list is kept by hand here (it used to be, and lacked 30 of 44 MOSFET fields: ABT #3947).
const json& spec_table() {
    static const json t = [] {
        std::ifstream in(fixtures() + "/crossref_spec_table.json");
        if (!in) throw std::runtime_error("crossref_spec_table.json is missing");
        return json::parse(in);
    }();
    return t;
}

// One field, projected as crossref.js does (KINDS / GATED in crossref_spec_table.mjs). `v` is
// null for a field the row does not carry. A value of a type the projection was not made for
// throws: it would be a different number in JavaScript than here.
json project(const json& f, const json& v, bool gate) {
    const std::string kind = f.at("kind");
    auto number = [&] {
        if (!v.is_number())
            throw std::runtime_error("spec table: row field '" + f.at("row").get<std::string>() +
                                     "' is not a number: " + v.dump());
        return v.get<double>();
    };
    if (kind == "positive") return !v.is_null() && number() > 0 ? v : json(nullptr);
    if (kind == "orNull") return v;
    if (kind == "orEmpty") return v.is_null() ? json("") : v;
    if (kind == "truthyOrNull") {
        const bool falsy = v.is_null() || v == json("") || v == json(false) ||
                           (v.is_number() && v.get<double>() == 0);
        return falsy ? json(nullptr) : v;
    }
    if (kind == "isTrue") return v == json(true);
    if (kind == "booleanOrNull") return v.is_boolean() ? v : json(nullptr);
    if (kind == "boolString")
        return v == json("true") ? json(true) : v == json("false") ? json(false) : json(nullptr);
    if (kind == "arrayOrEmpty") return v.is_array() ? v : json::array();
    if (kind == "nonEmptyArrayOrNull") return v.is_array() && !v.empty() ? v : json(nullptr);
    if (kind == "curveWithCurrentOrNull")
        return v.is_object() && v.contains("current") && v.at("current").is_array() ? v
                                                                                   : json(nullptr);
    if (kind == "scaled")
        return v.is_null() ? json(nullptr) : json(number() * f.at("scale").get<double>());
    if (kind == "scaledPositive")
        return !v.is_null() && number() > 0 ? json(number() * f.at("scale").get<double>())
                                            : json(nullptr);
    if (kind == "gatedOrNull") return gate ? v : json(nullptr);
    if (kind == "gatedIsTrue") return gate ? json(v == json(true)) : json(nullptr);
    throw std::runtime_error("spec table: unknown projection '" + kind + "'");
}

// The model crossref.js (famFor) puts in force for this original: its family, except that a
// magnetic takes the impedance model of a bead / cable core by its device type and by which of
// the deciding quantities its record states.
std::string model_for(const std::string& family, const json& row) {
    if (family != "magnetic") return family;
    json stated = json::array();
    for (const auto& d : spec_table().at("magneticDeciders")) {
        const json v = row.value(d.get<std::string>(), json(nullptr));
        if (v.is_number() ? v.get<double>() > 0
                          : v.is_object() && v.contains("x") && v.at("x").is_array())
            stated.push_back(d);
    }
    bool named = false;
    for (const auto& m : spec_table().at("magneticModels")) {
        if (m.at("device_type") != row.at("device_type")) continue;
        named = true;
        if (m.at("stated") == stated) return m.at("model");
    }
    if (named) throw std::runtime_error("spec table: no magnetic model for " + stated.dump());
    return family;  // a device type famFor does not single out: the inductor model
}

const json& model_of(const std::string& name) { return spec_table().at("models").at(name); }

// `_key` carries the identity, so the MOSFET-id-collision class of bug is exercised.
json spec_for(const std::string& family, const json& row) {
    json o = json::object();
    const std::string model = model_for(family, row);
    const json& fields = model_of(model).at("fields");
    for (const auto& f : fields) {
        const std::string key = f.at("key"), field = f.at("row");
        const auto it = row.find(field);
        if (f.at("kind") == "verbatim") {
            if (it != row.end()) o[key] = *it;  // undefined in JavaScript: the key is not sent
            continue;
        }
        const bool gate = f.contains("gate") &&
                          row.value(f.at("gate").get<std::string>(), json(nullptr)) == json(true);
        o[key] = project(f, it != row.end() ? *it : json(nullptr), gate);
    }
    o["_key"] = row.at("manufacturer").get<std::string>() + "|" + row.at("mpn").get<std::string>();
    return o;
}

// THE one approved exception to "an exact copy never needs a major review" (Alf 2026-12-22, ABT
// #3947): a TVS or ESD diode whose record states a surge rating without its waveform. The rule of
// 2026-10-25 leaves such a rating unverified and caps the grade, against the same part too.
constexpr std::pair<const char*, const char*> kSurgeRatings[] = {
    {"peak_pulse_power", "peak_pulse_power_waveform"},
    {"peak_pulse_current", "peak_pulse_current_waveform"}};
bool surge_waveform_unstated(const std::string& category, const json& orig) {
    if (category != "diode") return false;
    const std::string tech = orig.at("technology");
    if (tech != "tvs" && tech != "esd") return false;
    for (const auto& [rating, waveform] : kSurgeRatings)
        if (!orig.at(rating).is_null() && orig.at(waveform) == "") return true;
    return false;
}

json self_copy_result(const std::string& category, const json& orig) {
    json copy = orig;
    copy["_key"] = "SELF_COPY";
    Options opt; opt.max_results = 2;
    return cross_reference(category, orig, json::array({copy}), opt).at("candidates").at(0);
}

struct FuzzCount { size_t sampled = 0, waveform_exempt = 0, mounting_form_exempt = 0; };

// Every original is compared within its own model, as the app's pool is: a bead with beads.
// `filters` narrows the rows (browse filters); `every` samples all of them instead of about 40.
template <class Row>
FuzzCount fuzz_family(const std::string& family, const Shard<Row>& shard,
                      const json& filters = json::object(), bool every = false) {
    json all = browse::browse_rows(shard,
                                   json{{"limit", 400}, {"curves", true}, {"filters", filters}});
    const json& rows = all.at("rows");
    REQUIRE(rows.size() > 2);
    FuzzCount count;

    // a fixed, spread-out sample of originals (deterministic — no RNG in tests)
    const size_t step = every ? 1 : std::max<size_t>(1, rows.size() / 40);
    for (size_t i = 0; i < rows.size(); i += step) {
        const std::string model = model_for(family, rows[i]);
        const std::string cat = model_of(model).at("category");
        json orig = spec_for(family, rows[i]);
        ++count.sampled;
        INFO(family << " original " << orig.at("mpn") << ", line "
                    << rows[i].at("lineno") << ", model " << model);

        // candidate pool: a slice of other rows, PLUS an exact copy of the original
        json pool = json::array();
        for (size_t j = 0; j < rows.size() && pool.size() < 30; ++j)
            if (j != i && model_for(family, rows[j]) == model)
                pool.push_back(spec_for(family, rows[j]));
        json self_copy = orig;
        self_copy["_key"] = "SELF_COPY";
        self_copy["mpn"] = orig.value("mpn", std::string());
        pool.push_back(self_copy);

        // max_results high enough that a perfect match is never truncated away.
        Options opt; opt.max_results = pool.size() + 1;
        json r1, r2;
        REQUIRE_NOTHROW(r1 = cross_reference(cat, orig, pool, opt));
        REQUIRE_NOTHROW(r2 = cross_reference(cat, orig, pool, opt));

        // determinism
        REQUIRE(r1.dump() == r2.dump());

        // every penalty finite and non-negative
        for (const auto& c : r1.at("candidates")) {
            double pen = c.value("penalty", -1.0);
            INFO(cat << " candidate " << c.value("mpn", std::string()) << " penalty " << pen);
            CHECK(std::isfinite(pen));
            CHECK(pen >= 0.0);
        }

        // an exact copy of the original is always a clean, equivalent match.
        const auto& cands = r1.at("candidates");
        auto self = std::find_if(cands.begin(), cands.end(), [](const json& c) {
            return c.value("_key", std::string()) == "SELF_COPY";
        });
        REQUIRE(self != cands.end());
        INFO(cat << " self-copy graded " << self->value("grade", std::string())
                 << " / " << self->value("direction", std::string()));
        CHECK(self->value("status", std::string()) != "no_substitute");
        if (surge_waveform_unstated(cat, orig)) {
            ++count.waveform_exempt;
            CHECK(self->value("direction", std::string()) == "unknown");
            CHECK(self->value("grade", std::string()) == "major_review");
            // The missing waveform must be the ONLY reason: with one stated, the same copy is
            // held to the invariant like every other part.
            json stated = orig;
            for (const char* w : {"peak_pulse_power_waveform", "peak_pulse_current_waveform",
                                  "clamping_waveform"})
                if (stated.at(w) == "") stated[w] = "10/1000";
            const json c = self_copy_result(cat, stated);
            INFO("with the waveform stated: " << c.dump());
            CHECK(c.value("status", std::string()) != "no_substitute");
            CHECK(c.value("direction", std::string()) == "equivalent");
            CHECK(c.value("grade", std::string()) != "major_review");
            CHECK(c.value("grade", std::string()) != "redesign");
            continue;
        }
        // A magnetic whose record states no saturation current reads 'unknown', not
        // 'equivalent': Isat stated by neither record (the copy is the original) leaves the axis
        // the match turns on uncompared (owner 2026-11-13, N1c, approved this exception).
        const bool isat_absent_both =
            cat == "magnetic" && !kelvin::crossref::detail::present(orig, "saturation_current") &&
            !kelvin::crossref::detail::present(orig, "saturation_points");
        // A cable core whose mounting form rests only on a withdrawn source is not verified on it,
        // not even against its own copy (ABT #4138; Alf approved this exception 2026-12-26).
        const bool form_withdrawn =
            orig.contains("mounting_form") && !orig.at("mounting_form").is_null() &&
            kelvin::crossref::rests_on_retracted(cat, "mounting_form", orig);
        if (form_withdrawn) ++count.mounting_form_exempt;
        if (isat_absent_both || form_withdrawn)
            CHECK(self->value("direction", std::string()) == "unknown");
        else
            CHECK(self->value("direction", std::string()) == "equivalent");
        CHECK(self->value("grade", std::string()) != "major_review");
        CHECK(self->value("grade", std::string()) != "redesign");
    }
    return count;
}
}  // namespace

TEST_CASE("fuzz: the spec table is what crossref.js sends", "[crossref][fuzz][spec_table]") {
    // Exit 0 = same, 1 = drift (it prints the fields); anything else = node could not run it.
    const std::string cmd =
        "node \"" + std::string(KELVIN_TEST_DIR) + "/crossref_spec_table.mjs\" --check";
    INFO(cmd << "\nregenerate with: node tests/crossref_spec_table.mjs");
    CHECK(std::system(cmd.c_str()) == 0);
}

TEST_CASE("fuzz: mosfet ranker holds its invariants over real rows", "[crossref][fuzz]") {
    fuzz_family("mosfet", build_mosfet_shard(fixtures() + "/mosfets.ndjson"));
}
TEST_CASE("fuzz: diode ranker holds its invariants over real rows", "[crossref][fuzz]") {
    const FuzzCount n = fuzz_family("diode", build_diode_shard(fixtures() + "/diodes.ndjson"));
    CHECK(n.waveform_exempt > 0);          // premise: the approved exception is exercised...
    CHECK(n.waveform_exempt < n.sampled);  // ...and is not the whole sample
}
TEST_CASE("fuzz: capacitor ranker holds its invariants over real rows", "[crossref][fuzz]") {
    fuzz_family("capacitor", build_capacitor_shard(fixtures() + "/capacitors.ndjson"));
}
TEST_CASE("fuzz: resistor ranker holds its invariants over real rows", "[crossref][fuzz]") {
    fuzz_family("resistor", build_resistor_shard(fixtures() + "/resistors.ndjson"));
}
TEST_CASE("fuzz: magnetic ranker holds its invariants over real rows", "[crossref][fuzz]") {
    fuzz_family("magnetic", build_magnetic_shard(fixtures() + "/magnetics.ndjson"));
}
TEST_CASE("fuzz: chip-bead ranker holds its invariants over real rows", "[crossref][fuzz]") {
    fuzz_family("magnetic", build_magnetic_shard(fixtures() + "/magnetics.ndjson"),
                json{{"device_type", json::array({"chipBead"})}}, true);
}
TEST_CASE("fuzz: cable-core ranker holds its invariants over real rows", "[crossref][fuzz]") {
    fuzz_family("magnetic", build_magnetic_shard(fixtures() + "/magnetic_curves.ndjson"),
                json{{"device_type", json::array({"cableCore"})}}, true);
}
TEST_CASE("fuzz: timing ranker holds its invariants over real rows", "[crossref][fuzz]") {
    fuzz_family("timing", build_timing_shard(fixtures() + "/timing_devices.ndjson"));
}
TEST_CASE("fuzz: connector ranker holds its invariants over real rows", "[crossref][fuzz]") {
    fuzz_family("connector", build_connector_shard(fixtures() + "/connectors.ndjson"));
}
TEST_CASE("fuzz: analog ranker holds its invariants over real rows", "[crossref][fuzz]") {
    fuzz_family("analog", build_analog_shard(fixtures() + "/analog_ics.ndjson"));
}
TEST_CASE("fuzz: igbt ranker holds its invariants over real rows", "[crossref][fuzz]") {
    fuzz_family("igbt", build_igbt_shard(fixtures() + "/igbts.ndjson"));
}
TEST_CASE("fuzz: bjt ranker holds its invariants over real rows", "[crossref][fuzz]") {
    fuzz_family("bjt", build_bjt_shard(fixtures() + "/bjts.ndjson"));
}
TEST_CASE("fuzz: varistor ranker holds its invariants over real rows", "[crossref][fuzz]") {
    fuzz_family("varistor", build_varistor_shard(fixtures() + "/varistors.ndjson"));
}

// ── IGBT / BJT / varistor guards on real records (owner 2026-11-15) ──────────────────────
// Each case takes real TAS rows through the same browse row -> spec path as the fuzz pass
// and asserts the one rule it guards, so reverting that rule fails here.
namespace {
template <class Row>
json spec_by_mpn(const std::string& cat, const Shard<Row>& shard, const std::string& mpn) {
    json all = browse::browse_rows(shard, json{{"limit", 1000}, {"curves", true}});
    for (const auto& r : all.at("rows"))
        if (r.value("mpn", std::string()) == mpn) return spec_for(cat, r);
    FAIL("fixture row " << mpn << " not found");
    return json();
}
const json& cand_by_mpn(const json& result, const std::string& mpn) {
    for (const auto& c : result.at("candidates"))
        if (c.value("mpn", std::string()) == mpn) return c;
    FAIL("candidate " << mpn << " missing from the result");
    static json none;
    return none;
}
std::string param_verdict(const json& c, const std::string& name) {
    for (const auto& p : c.at("params"))
        if (p.value("name", std::string()) == name) return p.value("verdict", std::string());
    return "";
}
}  // namespace

TEST_CASE("varistor: a substitute rated below the original's Vdc max is refused",
          "[crossref][5fam][varistor]") {
    // TDK B72500E0140S260 (Vdc max 18 V) and B72500E1140S260 (16 V): same 24.5 V varistor
    // voltage, clamping voltage, surge current, Vac max and 0603 case. 16 V < 18 V: the hard
    // working-voltage gate (factor 1.0) rejects it; the original's own copy passes.
    auto shard = build_varistor_shard(fixtures() + "/varistors.ndjson");
    json orig = spec_by_mpn("varistor", shard, "B72500E0140S260");
    json lower = spec_by_mpn("varistor", shard, "B72500E1140S260");
    REQUIRE(orig.at("max_continuous_dc_voltage") == 18.0);
    REQUIRE(lower.at("max_continuous_dc_voltage") == 16.0);
    json self = orig;
    self["_key"] = "SELF_COPY";
    Options opt; opt.max_results = 5;
    json r = cross_reference("varistor", orig, json::array({lower, self}), opt);
    const json& c = cand_by_mpn(r, "B72500E1140S260");
    INFO(c.dump());
    CHECK(c.value("status", std::string()) == "no_substitute");
    CHECK(param_verdict(c, "max_continuous_dc_voltage") == "fail");
}

TEST_CASE("igbt: Vce(sat) is compared only on a common collector current",
          "[crossref][5fam][igbt]") {
    // Real TAS 06fed09 rows, all 650 V / 100 A TO247. Original AOK50B65M2: 1.72 V at 50 A.
    //   AOK50B65H1       1.90 V at 50 A  -> same basis, compared (1.10x: within the 1.2x band)
    //   FGH4L50T65MQDC50 1.45 V at 50 A  -> same basis, compared (lower: pass)
    //   STGW100H65FB2-4  1.55 V at 100 A -> different current: UNVERIFIED + vce_sat_basis
    //   IKZA100N65EH7    1.40 V, no Ic   -> only one side states it: UNVERIFIED + vce_sat_basis
    auto shard = build_igbt_shard(fixtures() + "/igbts_vce_sat_basis.ndjson");
    json orig = spec_by_mpn("igbt", shard, "AOK50B65M2");
    REQUIRE(orig.at("vce_sat_ic") == 50.0);
    json pool = json::array();
    for (const char* m : {"AOK50B65H1", "FGH4L50T65MQDC50", "STGW100H65FB2-4", "IKZA100N65EH7XKSA1"})
        pool.push_back(spec_by_mpn("igbt", shard, m));
    Options opt; opt.max_results = 10;
    json r = cross_reference("igbt", orig, pool, opt);
    {
        const json& c = cand_by_mpn(r, "AOK50B65H1");
        INFO(c.dump());
        CHECK(param_verdict(c, "vce_sat") == "warn");
        CHECK(param_verdict(c, "vce_sat_basis") == "");
    }
    {
        const json& c = cand_by_mpn(r, "FGH4L50T65MQDC50");
        INFO(c.dump());
        CHECK(param_verdict(c, "vce_sat") == "pass");
        CHECK(param_verdict(c, "vce_sat_basis") == "");
    }
    for (const char* m : {"STGW100H65FB2-4", "IKZA100N65EH7XKSA1"}) {
        const json& c = cand_by_mpn(r, m);
        INFO(c.dump());
        CHECK(param_verdict(c, "vce_sat") == "unverified");
        CHECK(param_verdict(c, "vce_sat_basis") == "unverified");
    }
}

TEST_CASE("bjt: hFE is compared only on a common collector current (ABT #2615)",
          "[crossref][5fam][bjt][hfe_basis]") {
    // Verbatim prod records (2026-11-29). Original NSVPZTA92T1G: hFE >= 40, no stated current.
    //   CZTA92     hFE >= 25 at 1 mA   -> only one side states a current: UNVERIFIED + hfe_basis
    //              (it was a FAIL, 25 < 0.7 x 40: Qarlos seed 95939696)
    //   MJE15035G  hFE >= 100, no Ic   -> neither states one: compared (higher: pass)
    auto shard = build_bjt_shard(fixtures() + "/bjts_hfe_basis.ndjson");
    json orig = spec_by_mpn("bjt", shard, "NSVPZTA92T1G");
    REQUIRE(orig.at("hfe_min") == 40.0);
    REQUIRE(orig.at("hfe_ic").is_null());
    json pool = json::array({spec_by_mpn("bjt", shard, "CZTA92"), spec_by_mpn("bjt", shard, "MJE15035G")});
    REQUIRE(pool[0].at("hfe_ic") == 0.001);
    Options opt; opt.max_results = 10;
    json r = cross_reference("bjt", orig, pool, opt);
    {
        const json& c = cand_by_mpn(r, "CZTA92");
        INFO(c.dump());
        CHECK(param_verdict(c, "hfe_min") == "unverified");
        CHECK(param_verdict(c, "hfe_basis") == "unverified");
    }
    {
        const json& c = cand_by_mpn(r, "MJE15035G");
        INFO(c.dump());
        CHECK(param_verdict(c, "hfe_min") == "pass");
        CHECK(param_verdict(c, "hfe_basis") == "");
    }
}

TEST_CASE("bjt: an NPN is never a PNP's substitute", "[crossref][5fam][bjt]") {
    // onsemi MJ15003G (NPN) and its complement MJ15004G (PNP): identical 140 V / 20 A / 250 W
    // ratings, gain and fT in the same TO-204 case. Only the polarity differs, and it rejects.
    auto shard = build_bjt_shard(fixtures() + "/bjts.ndjson");
    json npn = spec_by_mpn("bjt", shard, "MJ15003G");
    json pnp = spec_by_mpn("bjt", shard, "MJ15004G");
    REQUIRE(npn.at("polarity") == "npn");
    REQUIRE(pnp.at("polarity") == "pnp");
    json self = npn;
    self["_key"] = "SELF_COPY";
    Options opt; opt.max_results = 5;
    json r = cross_reference("bjt", npn, json::array({pnp, self}), opt);
    const json& c = cand_by_mpn(r, "MJ15004G");
    INFO(c.dump());
    CHECK(c.value("status", std::string()) == "no_substitute");
    CHECK(param_verdict(c, "polarity") == "fail");
}

TEST_CASE("bjt: package aliases with identical pads are one land pattern (Qarlos 2026-11-15)",
          "[crossref][5fam][bjt][case-alias]") {
    // Real TAS rows (tests/fixtures/qarlos_1115_bjt_case_aliases.ndjson, verbatim):
    //   TIP42C-S (Bourns, 'TO-220')  -> TIP42CG (onsemi, 'TO-220-3'): the 3-lead TO-220 under
    //     its pin-count suffix, one land pattern;
    //   BC817-Q (Nexperia, 'SOT23')  -> MMBT100 (onsemi, 'SOT-23 (TO-236) 2.90x1.30x1.00,
    //     1.90P'): SOT-23 is JEDEC TO-236AB, the same pads;
    //   negative: TIP42CG ('TO-220-3') -> MJF127G ('TO-220-3 FullPak'): the fully isolated
    //     TO-220 is a different outline and must stay a different case.
    auto shard = build_bjt_shard(fixtures() + "/qarlos_1115_bjt_case_aliases.ndjson");
    auto footprint = [&](const char* o, const char* s) {
        json orig = spec_by_mpn("bjt", shard, o);
        json sub = spec_by_mpn("bjt", shard, s);
        Options opt; opt.max_results = 5;
        json r = cross_reference("bjt", orig, json::array({sub}), opt);
        const json& c = cand_by_mpn(r, s);
        INFO(o << " -> " << s << ": " << c.dump());
        return c.value("footprint", std::string());
    };
    CHECK(footprint("TIP42C-S", "TIP42CG") != "different_case");
    CHECK(footprint("BC817-Q", "MMBT100") != "different_case");
    CHECK(footprint("TIP42CG", "MJF127G") == "different_case");
}

TEST_CASE("a hard rating the substitute does not state caps the grade below drop_in",
          "[crossref][5fam][varistor][hard-unverified]") {
    // Qarlos 2026-11-15: YAGEO 471KD20-P7.5 (Vdc max 385 V, 350 J) -> Littelfuse V300LA20CP,
    // whose record states no Vdc max and no energy rating, came back drop_in with no note.
    // Real TAS rows, verbatim (tests/fixtures/qarlos_1115_varistor_unverified_hard.ndjson).
    auto shard = build_varistor_shard(fixtures() + "/qarlos_1115_varistor_unverified_hard.ndjson");
    json orig = spec_by_mpn("varistor", shard, "471KD20-P7.5");
    json sub = spec_by_mpn("varistor", shard, "V300LA20CP");
    REQUIRE(orig.at("max_continuous_dc_voltage") == 385.0);
    REQUIRE(sub.at("max_continuous_dc_voltage").is_null());
    Options opt; opt.max_results = 5;
    json r = cross_reference("varistor", orig, json::array({sub}), opt);
    const json& c = cand_by_mpn(r, "V300LA20CP");
    INFO(c.dump());
    CHECK(param_verdict(c, "max_continuous_dc_voltage") == "unverified");
    CHECK(c.value("grade", std::string()) == "minor_review");
    bool named = false;
    for (const auto& n : c.value("notes", json::array()))
        if (n.get<std::string>().find("maximum continuous DC voltage") != std::string::npos)
            named = true;
    CHECK(named);
}

// ── ABT #2445: a pre-biased ("digital") BJT carries an identity, its bias resistors ─────────
// Real TAS rows, verbatim (tests/fixtures/qarlos_1120_bjt_bias_resistors.ndjson, TAS bf7fd94):
//   PDTC114ET  (Nexperia, SOT23)   R1 10k, R2 10k
//   PDTC124ET  (Nexperia, SOT23)   R1 22k, R2 22k
//   PDTC114TT  (Nexperia, SOT23)   R1 10k, R2 omitted = open (R1-only type)
//   BC847BLT1G (onsemi, SOT-23)    plain BJT, no biasResistors block
//   DDTC114GCA (Diodes, SOT23)     R2 10k only; the record states no R1
TEST_CASE("bjt: the extractor reads the bias-resistor block (ABT #2445)",
          "[crossref][5fam][bjt][bias-resistors]") {
    auto shard = build_bjt_shard(fixtures() + "/qarlos_1120_bjt_bias_resistors.ndjson");
    REQUIRE(shard.rows.size() == 5);
    auto row = [&](const char* mpn) -> const BjtRow& {
        for (const auto& r : shard.rows)
            if (r.mpn == mpn) return r;
        FAIL("row " << mpn << " missing");
        return shard.rows.front();
    };
    const BjtRow& e = row("PDTC114ET");
    CHECK(e.prebiased);
    CHECK(e.bias_r1 == 10000.0);
    CHECK(e.bias_r2 == 10000.0);
    CHECK_FALSE(e.bias_r2_open);
    const BjtRow& t = row("PDTC114TT");
    CHECK(t.prebiased);
    CHECK(t.bias_r1 == 10000.0);
    CHECK(std::isnan(t.bias_r2));
    CHECK(t.bias_r2_open);
    const BjtRow& g = row("DDTC114GCA");
    CHECK(g.prebiased);
    CHECK(std::isnan(g.bias_r1));
    CHECK(g.bias_r2 == 10000.0);
    const BjtRow& plain = row("BC847BLT1G");
    CHECK_FALSE(plain.prebiased);
    CHECK(std::isnan(plain.bias_r1));
    CHECK(std::isnan(plain.bias_r2));
    CHECK_FALSE(plain.bias_r2_open);
}

TEST_CASE("bjt: a malformed bias-resistor block throws, it is never read as a plain part",
          "[crossref][5fam][bjt][bias-resistors]") {
    auto rec = [](const json& br) {
        json el = {{"collectorEmitterVoltage", 50.0}, {"collectorCurrent", 0.1}};
        if (!br.is_null()) el["biasResistors"] = br;
        json di = {{"part", {{"subType", "npn"}}}, {"electrical", el}};
        json mi = {{"name", "X"}, {"reference", "X1"}, {"datasheetInfo", di}};
        return json{{"semiconductor", {{"bjt", {{"manufacturerInfo", mi}}}}}};
    };
    CHECK_THROWS(extract_bjt(rec(json::object())));  // neither R1 nor R2
    CHECK_THROWS(extract_bjt(rec(json{{"baseResistance", json::object()}})));  // unresolvable
    CHECK_THROWS(extract_bjt(rec(json{{"baseResistance", {{"nominal", 0.0}}}})));
    CHECK_THROWS(extract_bjt(rec(json::array())));
    CHECK_NOTHROW(extract_bjt(rec(json(nullptr))));
}

TEST_CASE("bjt: a plain BJT is not a drop-in for a pre-biased one, nor the reverse",
          "[crossref][5fam][bjt][bias-resistors]") {
    auto shard = build_bjt_shard(fixtures() + "/qarlos_1120_bjt_bias_resistors.ndjson");
    const json dtc = spec_by_mpn("bjt", shard, "PDTC114ET");
    const json plain = spec_by_mpn("bjt", shard, "BC847BLT1G");
    REQUIRE(dtc.at("prebiased") == true);
    REQUIRE(plain.at("prebiased") == false);
    Options opt;
    opt.max_results = 5;
    {
        const json c =
            cand_by_mpn(cross_reference("bjt", dtc, json::array({plain}), opt), "BC847BLT1G");
        INFO(c.dump());
        CHECK(param_verdict(c, "configuration") == "fail");
        CHECK(c.value("grade", std::string()) == "major_review");
        CHECK(c.dump().find("the substitute is a plain BJT") != std::string::npos);
    }
    {
        const json c =
            cand_by_mpn(cross_reference("bjt", plain, json::array({dtc}), opt), "PDTC114ET");
        INFO(c.dump());
        CHECK(param_verdict(c, "configuration") == "fail");
        CHECK(c.value("grade", std::string()) == "major_review");
        CHECK(c.dump().find("the substitute is a pre-biased") != std::string::npos);
    }
}

TEST_CASE("bjt: two pre-biased BJTs must carry the same R1 and R2",
          "[crossref][5fam][bjt][bias-resistors]") {
    auto shard = build_bjt_shard(fixtures() + "/qarlos_1120_bjt_bias_resistors.ndjson");
    const json orig = spec_by_mpn("bjt", shard, "PDTC114ET");
    Options opt;
    opt.max_results = 5;
    auto against = [&](const char* mpn) {
        return cand_by_mpn(
            cross_reference("bjt", orig, json::array({spec_by_mpn("bjt", shard, mpn)}), opt), mpn);
    };
    // 10k / 10k -> 22k / 22k: both resistors differ.
    const json r124 = against("PDTC124ET");
    INFO(r124.dump());
    CHECK(param_verdict(r124, "bias_r1") == "fail");
    CHECK(param_verdict(r124, "bias_r2") == "fail");
    CHECK(r124.value("grade", std::string()) == "major_review");
    CHECK(r124.dump().find("R1 differs: the original's is 10 kOhm, the substitute's 22 kOhm") !=
          std::string::npos);
    // 10k / 10k -> 10k / open: R1 the same, R2 open is a different network.
    const json rT = against("PDTC114TT");
    INFO(rT.dump());
    CHECK(param_verdict(rT, "bias_r1") == "pass");
    CHECK(param_verdict(rT, "bias_r2") == "fail");
    CHECK(rT.value("grade", std::string()) == "major_review");
    CHECK(rT.dump().find("the substitute's open") != std::string::npos);
    // 10k / 10k -> R1 unstated / 10k: R1 UNVERIFIED with a note, capped below drop_in.
    const json rG = against("DDTC114GCA");
    INFO(rG.dump());
    CHECK(param_verdict(rG, "bias_r1") == "unverified");
    CHECK(param_verdict(rG, "bias_r2") == "pass");
    CHECK(rG.value("grade", std::string()) != "drop_in");
    CHECK(rG.dump().find("the substitute's record states no R1") != std::string::npos);
    // Its own copy: both resistors pass, nothing about the network is flagged.
    json self = orig;
    self["_key"] = "SELF_COPY";
    const json s = cross_reference("bjt", orig, json::array({self}), opt).at("candidates").at(0);
    INFO(s.dump());
    CHECK(param_verdict(s, "bias_r1") == "pass");
    CHECK(param_verdict(s, "bias_r2") == "pass");
    CHECK(param_verdict(s, "configuration") == "");
    CHECK(s.value("grade", std::string()) == "drop_in");
}

TEST_CASE("bjt: a spec that does not say whether it is pre-biased is unverified, never plain",
          "[crossref][5fam][bjt][bias-resistors]") {
    auto shard = build_bjt_shard(fixtures() + "/qarlos_1120_bjt_bias_resistors.ndjson");
    const json orig = spec_by_mpn("bjt", shard, "PDTC114ET");
    json sub = orig;
    sub["_key"] = "NO_V25_FIELDS";
    sub["mpn"] = "NO_V25_FIELDS";
    for (const char* k : {"prebiased", "bias_r1", "bias_r2", "bias_r2_open"}) sub.erase(k);
    Options opt;
    opt.max_results = 5;
    const json c =
        cand_by_mpn(cross_reference("bjt", orig, json::array({sub}), opt), "NO_V25_FIELDS");
    INFO(c.dump());
    CHECK(param_verdict(c, "configuration") == "unverified");
    CHECK(c.value("grade", std::string()) != "drop_in");
}

// ── ABT #2616: an obsolete substitute FAILS lifecycle; NRND warns and says so ───────────────
// Real TAS rows, verbatim from the live catalogue (tests/fixtures/qarlos_2616_bjt_lifecycle_smd.ndjson):
//   MMBTA06LT1G        (onsemi, production, SOT-23)          the original
//   SMBTA06 / MMBTA06  (Infineon, obsolete, SOT-23)          an obsolete part must FAIL lifecycle
//   BDP953             (Infineon, obsolete, P-SOT223-4-10)   same
//   SSTA06HZGT116      (ROHM, nrnd, SOT-23)                  NRND warns and says NRND
//   PMBTA06            (Nexperia, production, SOT23)         no lifecycle row
// The parts Qarlos probed (PBHV8540X against BU426A / BUV47 / TTC014 / MJB5742T4G) were
// replaced by these with the owner's approval (2026-12-05, logged on ABT #2936): reading
// SOT-93 / SOT-32 as through-hole (ABT #2936) took away that test's premise. Only the parts
// changed; the assertions are the original ones.
// Owner 2026-11-29: a stated 'obsolete' is a FAIL (never minor_review / drop_in) and its note
// names the status; NRND keeps the WARN, its note names NRND.
TEST_CASE("bjt: an obsolete substitute fails lifecycle and is never minor_review (ABT #2616)",
          "[crossref][5fam][bjt][lifecycle][abt2616]") {
    auto shard = build_bjt_shard(fixtures() + "/qarlos_2616_bjt_lifecycle_smd.ndjson");
    REQUIRE(shard.rows.size() == 5);
    const json orig = spec_by_mpn("bjt", shard, "MMBTA06LT1G");
    // Premise: the statuses reach the spec as the records state them.
    REQUIRE(orig.at("lifecycle_status") == "production");
    json pool = json::array();
    for (const char* m : {"SMBTA06 / MMBTA06", "BDP953", "SSTA06HZGT116", "PMBTA06"})
        pool.push_back(spec_by_mpn("bjt", shard, m));
    REQUIRE(pool[0].at("lifecycle_status") == "obsolete");
    REQUIRE(pool[1].at("lifecycle_status") == "obsolete");
    REQUIRE(pool[2].at("lifecycle_status") == "nrnd");
    REQUIRE(pool[3].at("lifecycle_status") == "production");
    Options opt;
    opt.max_results = 10;
    const json r = cross_reference("bjt", orig, pool, opt);
    auto note_names = [](const json& c, const char* word) {
        for (const auto& n : c.value("notes", json::array()))
            if (n.get<std::string>().find(word) != std::string::npos) return true;
        return false;
    };
    for (const char* m : {"SMBTA06 / MMBTA06", "BDP953"}) {
        const json& c = cand_by_mpn(r, m);
        INFO(c.dump());
        CHECK(param_verdict(c, "lifecycle") == "fail");
        const std::string g = c.value("grade", std::string());
        CHECK(g != "drop_in");
        CHECK(g != "minor_review");
        CHECK(note_names(c, "obsolete"));
    }
    {
        const json& c = cand_by_mpn(r, "SSTA06HZGT116");
        INFO(c.dump());
        CHECK(param_verdict(c, "lifecycle") == "warn");
        CHECK(note_names(c, "NRND"));
        CHECK_FALSE(note_names(c, "obsolete"));
    }
    {
        const json& c = cand_by_mpn(r, "PMBTA06");
        INFO(c.dump());
        CHECK(param_verdict(c, "lifecycle") == "");
    }
}

// ── ABT #2608: a substitute whose every provenance entry is 'inferredNotVerified' ────────────
// Real TAS rows, verbatim from the live catalogue (tests/fixtures/qarlos_2608_mosfet_inferred_only.ndjson):
//   SQJ114ELP    (Vishay)   the original Qarlos probed; partNamed / valuesReadFromSource entries
//   BSC025N10NS6 (Infineon) one entry, manufacturerParametric, verification inferredNotVerified
//   BSC060N10NS6 (Infineon) the same
//   BSC070N10NS5 (Infineon) partNamed / valuesReadFromSource / digitizedFromGraph entries
// Owner 2026-11-29: such a candidate gets a caveat note and no clean drop_in; every entry counts,
// retracted or not.
TEST_CASE("provenance: every entry 'inferredNotVerified' is stamped on the row, retracted or not",
          "[crossref][provenance][abt2608]") {
    auto shard = build_mosfet_shard(fixtures() + "/qarlos_2608_mosfet_inferred_only.ndjson");
    REQUIRE(shard.rows.size() == 4);
    auto row = [&](const char* mpn) -> const MosfetRow& {
        for (const auto& r : shard.rows)
            if (r.mpn == mpn) return r;
        FAIL("row " << mpn << " missing");
        return shard.rows.front();
    };
    CHECK(row("BSC025N10NS6").provenance_inferred_only);
    CHECK(row("BSC060N10NS6").provenance_inferred_only);
    CHECK_FALSE(row("BSC070N10NS5").provenance_inferred_only);
    CHECK_FALSE(row("SQJ114ELP").provenance_inferred_only);
    // The flag survives the v26 shard round trip.
    const auto back = deserialize_mosfet_shard(serialize_shard(shard));
    for (size_t i = 0; i < shard.rows.size(); ++i)
        CHECK(back.rows[i].provenance_inferred_only == shard.rows[i].provenance_inferred_only);
    // Every entry counts, retracted or not (owner 2026-11-29); no provenance is not this gap.
    auto env = [](const json& pv) {
        json di = {{"part", {{"partNumber", "X1"}}}};
        if (!pv.is_null()) di["provenance"] = pv;
        return json{{"semiconductor", {{"mosfet", {{"manufacturerInfo",
                    {{"name", "X"}, {"reference", "X1"}, {"datasheetInfo", di}}}}}}}};
    };
    const json inf = {{"source", "manufacturerParametric"}, {"verification", "inferredNotVerified"}};
    json inf_retracted = inf;
    inf_retracted["retracted"] = true;
    const json read = {{"source", "manufacturerDatasheet"}, {"verification", "valuesReadFromSource"}};
    const json none = {{"source", "manufacturerParametric"}};
    CHECK(all_provenance_inferred_not_verified(env(json::array({inf, inf_retracted}))));
    CHECK_FALSE(all_provenance_inferred_not_verified(env(json::array({inf, read}))));
    CHECK_FALSE(all_provenance_inferred_not_verified(env(json::array({inf, none}))));
    CHECK_FALSE(all_provenance_inferred_not_verified(env(json::array())));
    CHECK_FALSE(all_provenance_inferred_not_verified(env(json(nullptr))));
}

TEST_CASE("crossref: an inferred-only substitute gets a caveat and no clean drop_in (ABT #2608)",
          "[crossref][provenance][abt2608]") {
    auto shard = build_mosfet_shard(fixtures() + "/qarlos_2608_mosfet_inferred_only.ndjson");
    const json orig = spec_by_mpn("mosfet", shard, "SQJ114ELP");
    const json inferred25 = spec_by_mpn("mosfet", shard, "BSC025N10NS6");
    const json inferred60 = spec_by_mpn("mosfet", shard, "BSC060N10NS6");
    const json verified = spec_by_mpn("mosfet", shard, "BSC070N10NS5");
    // Premise: the flag reaches the spec as crossref.js projects the browse row.
    REQUIRE(inferred25.at("provenance_inferred_only") == true);
    REQUIRE(inferred60.at("provenance_inferred_only") == true);
    REQUIRE(verified.at("provenance_inferred_only") == false);
    Options opt;
    opt.max_results = 10;
    const json r = cross_reference("mosfet", orig, json::array({inferred25, inferred60, verified}), opt);
    auto has_caveat = [](const json& c) {
        for (const auto& n : c.value("notes", json::array()))
            if (n.get<std::string>().find("inferred, not verified") != std::string::npos)
                return true;
        return false;
    };
    for (const char* m : {"BSC025N10NS6", "BSC060N10NS6"}) {
        const json& c = cand_by_mpn(r, m);
        INFO(c.dump());
        CHECK(param_verdict(c, "provenance") == "unverified");
        CHECK(c.value("grade", std::string()) != "drop_in");
        CHECK(c.value("status", std::string()) != "recommended");
        CHECK(has_caveat(c));
    }
    {
        const json& c = cand_by_mpn(r, "BSC070N10NS5");
        INFO(c.dump());
        CHECK(param_verdict(c, "provenance") == "");
        CHECK_FALSE(has_caveat(c));
    }
    // The cap itself: the inferred-only record as a candidate for an exact copy of itself. The
    // copy with the flag cleared is a clean drop_in (premise); with the flag it is not.
    json same = inferred25;
    same["_key"] = "COPY";
    same["mpn"] = "COPY";
    same["provenance_inferred_only"] = false;
    const json clean = cand_by_mpn(cross_reference("mosfet", inferred25, json::array({same}), opt), "COPY");
    INFO(clean.dump());
    REQUIRE(clean.value("grade", std::string()) == "drop_in");
    same["provenance_inferred_only"] = true;
    const json capped = cand_by_mpn(cross_reference("mosfet", inferred25, json::array({same}), opt), "COPY");
    INFO(capped.dump());
    CHECK(capped.value("grade", std::string()) == "minor_review");
    CHECK(param_verdict(capped, "provenance") == "unverified");
    CHECK(has_caveat(capped));
}


