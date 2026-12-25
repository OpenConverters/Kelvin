// Qarlos rounds 50-51, MOSFET / diode notes and TVS rounding (wave 7, group "fet"). Real records,
// copied verbatim from TAS 179d9a8 into tests/fixtures/qarlos_w7_fet_*.ndjson, extracted into a
// shard, browsed (the row the web receives), turned into the ranker spec the way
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

// web/src/crossref.js XREF mosfet spec(), the fields these cases read.
json mosfet_spec(const json& r) {
    json s = base(r);
    s["vds"] = num_at(r, "vds_rated");
    s["id"] = num_at(r, "id_continuous");
    s["rds_on"] = num_at(r, "rds_on");
    s["rds_on_vgs"] = num_at(r, "rds_on_vgs");
    s["vgs_max"] = num_at(r, "vgs_max");
    s["vgs_threshold_max"] = num_at(r, "vgs_threshold_max");
    s["vgs_threshold_typ"] = num_at(r, "vgs_threshold_typ");
    s["technology"] = r.value("technology", "");
    s["qualification"] = r.value("qualification", "");
    s["channel"] = str_or_null(r, "channel");
    s["die_configuration"] = str_or_null(r, "die_configuration");
    s["internal_connection"] = str_or_null(r, "internal_connection");
    return s;
}

// web/src/crossref.js XREF diode spec(), the fields these cases read.
json diode_spec(const json& r) {
    json s = base(r);
    s["vrrm"] = num_at(r, "vrrm_rated");
    s["if_avg"] = num_at(r, "if_avg_rated");
    s["vf"] = num_at(r, "vf_typ");
    s["vf_test_current"] = num_at(r, "vf_test_current");
    s["technology"] = r.value("technology", "");
    s["vz_min_V"] = num_at(r, "vz_min");
    s["vz_max_V"] = num_at(r, "vz_max");
    for (const char* k : {"clamping_voltage", "clamping_current", "peak_pulse_power",
                          "peak_pulse_current"})
        s[k] = num_at(r, k);
    for (const char* k : {"clamping_waveform", "peak_pulse_power_waveform",
                          "peak_pulse_current_waveform"})
        s[k] = r.value(k, "");
    s["tvs_polarity"] = str_or_null(r, "tvs_polarity");
    return s;
}

// web/src/crossref.js XREF varistor spec().
json varistor_spec(const json& r) {
    json s = base(r);
    s["value_si"] = num_at(r, "varistor_voltage");
    for (const char* k : {"clamping_voltage", "peak_surge_current", "max_continuous_dc_voltage",
                          "capacitance", "max_continuous_ac_voltage", "energy_absorption",
                          "energy_absorption_2ms", "clamping_current"})
        s[k] = num_at(r, k);
    s["surge_waveform"] = r.value("surge_waveform", "");
    s["temp_min_C"] = raw(r, "temp_min_c");
    s["temp_max_C"] = raw(r, "temp_max_c");
    s["technology"] = r.value("technology", "");
    s["diameter_kind"] = raw(r, "diameter_kind");
    s["diameter_min"] = num_at(r, "diameter_min");
    return s;
}

// Rows keyed "manufacturer|mpn": two makers print the same 5.0SMDJ numbers.
template <class Shard>
json rows_by_key(const Shard& sh) {
    json m = json::object();
    const json page = kelvin::browse::browse_rows(sh, json{{"limit", 100}});
    for (const auto& r : page.at("rows"))
        m[r.at("manufacturer").template get<std::string>() + "|" +
          r.at("mpn").template get<std::string>()] = r;
    return m;
}
[[maybe_unused]] json mosfets() {
    return rows_by_key(kelvin::build_mosfet_shard(fixture("qarlos_w7_fet_mosfets.ndjson")));
}
[[maybe_unused]] json diodes() {
    return rows_by_key(kelvin::build_diode_shard(fixture("qarlos_w7_fet_diodes.ndjson")));
}
[[maybe_unused]] json varistors() {
    return rows_by_key(kelvin::build_varistor_shard(fixture("qarlos_w7_fet_varistors.ndjson")));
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
json rank(const char* cat, const json& o, const json& s) {
    const json r = kelvin::crossref::cross_reference(cat, o, json::array({s}));
    REQUIRE(r.at("candidates").size() == 1);
    return r["candidates"][0];
}
}  // namespace

// ABT #4047. Neither IRF730 nor IPP60R120C7 states the Vgs its Rds(on) is specified at; the pair
// passed Rds(on) with no word on it. Old code: no such note, so the has_note check fails.
TEST_CASE("ABT #4047: two on-resistances with no stated Vgs are compared as stated, and noted",
          "[qarlos-4047][crossref][mosfet]") {
    const json rows = mosfets();
    const json &o = rows.at("Vishay|IRF730"), &s = rows.at("Infineon|IPP60R120C7");
    REQUIRE(o.at("rds_on_vgs").is_null());
    REQUIRE(s.at("rds_on_vgs").is_null());
    const json c = rank("mosfet", mosfet_spec(o), mosfet_spec(s));
    INFO(c.dump(1));
    CHECK(verdict_of(c, "rds_on") == "pass");
    CHECK(verdict_of(c, "rds_on_basis") == "");
    CHECK(has_note(c, "on-resistance (original 1 ohm, substitute 0.12 ohm) is compared as stated: "
                      "neither record states the Vgs"));
    // Both stated (10 V): no such note.
    const json d = rank("mosfet", mosfet_spec(rows.at("Diodes Inc.|DMTH3002LPS")),
                        mosfet_spec(rows.at("Infineon|BSC010N04LS6")));
    CHECK_FALSE(has_note(d, "is compared as stated: neither record states the Vgs"));
}


// ABT #4048. 387.7 A and 387.6 A, both 5000 W and 12.9 V at 10/1000 us, are one rating printed
// twice. Old code: peak_pulse_current 'warn' with the "survives less surge current" note.
TEST_CASE("ABT #4048: a TVS pulse current within 0.5 % at the same power and clamp is the same",
          "[qarlos-4048][crossref][diode]") {
    const json rows = diodes();
    const json o = diode_spec(rows.at("Bourns|5.0SMDJ7.5A"));
    const json s = diode_spec(rows.at("Littelfuse|5.0SMDJ7.5AS"));
    REQUIRE(o.at("peak_pulse_current") == 387.7);
    REQUIRE(s.at("peak_pulse_current") == 387.6);
    {
        const json c = rank("diode", o, s);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "peak_pulse_current") == "pass");
        CHECK_FALSE(has_note(c, "survives less surge current"));
    }
    {  // A real shortfall: 367.6 A at 13.6 V.
        const json c = rank("diode", o, diode_spec(rows.at("Littelfuse|5.0SMDJ8.0AS")));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "peak_pulse_current") == "warn");
        CHECK(has_note(c, "survives less surge current"));
    }
    {  // In-test probe: a different clamping voltage is not the same rating, so it still warns.
        json p = s;
        p["clamping_voltage"] = 13.0;
        CHECK(verdict_of(rank("diode", o, p), "peak_pulse_current") == "warn");
    }
}


// ABT #4049. "states 0.95 V at no forward current" read as a voltage at zero current. Old code
// prints that text, so both note checks fail.
TEST_CASE("ABT #4049: a forward voltage with no test current is said to state none",
          "[qarlos-4049][crossref][diode]") {
    const json rows = diodes();
    const json &o = rows.at("Panjit|SC4200VPC"), &s = rows.at("Taiwan Semiconductor|SS520ALH");
    REQUIRE(o.at("vf_test_current").is_number());
    REQUIRE(s.at("vf_test_current").is_null());
    const json c = rank("diode", diode_spec(o), diode_spec(s));
    INFO(c.dump(1));
    CHECK(verdict_of(c, "vf_basis") == "unverified");
    CHECK(has_note(c, "record states 0.95 V with no test current stated"));
    CHECK_FALSE(has_note(c, "at no forward current"));
}


// ABT #3268. BSC010N04LS6 stores the sheet's MAXIMUM 2.3 V as its nominal (a TAS defect), and the
// note then said "its maximum is higher still", which is false. All the record proves is that the
// maximum is at least the stated figure, so above the original's 2 V. Old code fails both notes.
TEST_CASE("ABT #3268: a nominal gate threshold above the original's maximum claims no higher one",
          "[qarlos-3268][crossref][mosfet]") {
    const json rows = mosfets();
    const json c = rank("mosfet", mosfet_spec(rows.at("Diodes Inc.|DMTH3002LPS")),
                        mosfet_spec(rows.at("Infineon|BSC010N04LS6")));
    INFO(c.dump(1));
    CHECK(verdict_of(c, "vgs_threshold_max") == "warn");
    CHECK(has_note(c, "so its maximum is above it too"));
    CHECK_FALSE(has_note(c, "higher still"));
}


// ABT #4024. RAS states a varistor's single-pulse energy at 10/1000 us or at 2 ms; the 2 ms one was
// dropped, so two records that state it had "no energy rating". Old code: the row has no
// energy_absorption_2ms, so every section fails.
TEST_CASE("ABT #4024: a varistor's 2 ms energy is read, and compared only with a 2 ms energy",
          "[qarlos-4024][crossref][varistor]") {
    const json rows = varistors();
    const json o = varistor_spec(rows.at("Littelfuse|V130LA20CP"));
    REQUIRE(o.at("energy_absorption").is_null());
    REQUIRE(o.at("energy_absorption_2ms") == 200.0);
    {  // 200 J against 200 J, both at 2 ms.
        const json c = rank("varistor", o, varistor_spec(rows.at("Littelfuse|V130LC20CP")));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "energy_absorption_2ms") == "pass");
        CHECK(verdict_of(c, "energy_absorption") == "");
        CHECK_FALSE(has_note(c, "energy rating"));
    }
    {  // 80 J against 200 J, both at 2 ms: the hard rule rejects it.
        const json c = rank("varistor", o, varistor_spec(rows.at("Littelfuse|V130LA10CP")));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "energy_absorption_2ms") == "fail");
        CHECK(c.at("grade") == "no_substitute");
    }
    {  // 70 J at 10/1000 us: another pulse, so not compared, either way round.
        const json ap = varistor_spec(rows.at("Littelfuse|V130LA20AP"));
        REQUIRE(ap.at("energy_absorption") == 70.0);
        const json c = rank("varistor", o, ap);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "energy_absorption_2ms") == "unverified");
        CHECK(verdict_of(c, "energy_absorption") == "");
        CHECK(has_note(c, "the original states 200 J for a 2 ms pulse, the substitute 70 J for a "
                          "10/1000 us pulse"));
        CHECK_FALSE(has_note(c, "states none"));
        CHECK(c.at("grade") != "drop_in");
        const json d = rank("varistor", ap, o);
        INFO(d.dump(1));
        CHECK(verdict_of(d, "energy_absorption") == "unverified");
        CHECK(verdict_of(d, "energy_absorption_2ms") == "");
        CHECK(has_note(d, "the original states 70 J for a 10/1000 us pulse, the substitute 200 J "
                          "for a 2 ms pulse"));
    }
    {  // V130SM10 states both (48 J, 34 J at 2 ms): compared on the pulse the original states.
        const json c = rank("varistor", o, varistor_spec(rows.at("Littelfuse|V130SM10")));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "energy_absorption_2ms") == "fail");
        CHECK(verdict_of(c, "energy_absorption") == "");
    }
    {  // A substitute that states no energy at all: the one-sided rule, naming the pulse.
        const json none = varistor_spec(rows.at("Bourns|CV130K20BL1"));
        REQUIRE(none.at("energy_absorption").is_null());
        REQUIRE(none.at("energy_absorption_2ms").is_null());
        const json c = rank("varistor", o, none);
        INFO(c.dump(1));
        CHECK(verdict_of(c, "energy_absorption_2ms") == "unverified");
        CHECK(has_note(c, "the original states a single-pulse energy rating (2 ms); the substitute's record "
                          "states none"));
    }
}


// ABT #4046. electrical.ambientRatings holds two things the notes got wrong: a time-limited drain
// current was quoted with no time limit, and a power dissipation stated only there was "none".
// Old code: the row has none of the id_transient_* / pd_ambient_* fields, so .at() throws; its
// notes said "3.6 W; the substitute's record states none".
TEST_CASE("ABT #4046: a MOSFET's time-limited Id and ambient-only Pd are named with their conditions",
          "[qarlos-4046][crossref][mosfet]") {
    const json rows = mosfets();
    const json &bsl802 = rows.at("Infineon|BSL802SN"), &bsl214 = rows.at("Infineon|BSL214N"),
               &si3464 = rows.at("Vishay|Si3464DV");
    // BSL802SN: 7.5 A at 25 degC and 6 A at 70 degC, 2 W at 25 degC, all for t < 5 s.
    CHECK(bsl802.at("id_continuous").is_null());
    CHECK(bsl802.at("id_ambient_ta").is_null());
    CHECK(bsl802.at("id_transient_a") == 7.5);
    CHECK(bsl802.at("id_transient_ta") == 25.0);
    CHECK(bsl802.at("id_transient_s") == 5.0);
    CHECK(bsl802.at("pd_ambient_w") == 2.0);
    CHECK(bsl802.at("pd_ambient_limit_s") == 5.0);
    // BSL214N: 1.5 A and 0.5 W at 25 degC ambient, no time limit.
    CHECK(bsl214.at("id_transient_a").is_null());
    CHECK(bsl214.at("id_ambient_a") == json::array({1.5, 1.2}));
    CHECK(bsl214.at("pd_ambient_w") == 0.5);
    CHECK(bsl214.at("pd_ambient_ta") == 25.0);
    CHECK(bsl214.at("pd_ambient_limit_s").is_null());
    // Si3464DV: case-referred ratings, so neither is read.
    CHECK(si3464.at("power_dissipation") == 3.6);
    CHECK(si3464.at("pd_ambient_w").is_null());
    CHECK(si3464.at("id_transient_a").is_null());

    auto spec = [](const json& r) {
        json s = mosfet_spec(r);
        s["power_dissipation"] = num_at(r, "power_dissipation");
        for (const char* k : {"id_ambient_ta", "id_ambient_a", "id_transient_ta", "id_transient_a",
                              "id_transient_s", "pd_ambient_ta", "pd_ambient_w",
                              "pd_ambient_limit_s"})
            s[k] = raw(r, k);
        return s;
    };
    {
        const json c = rank("mosfet", spec(si3464), spec(bsl802));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "id") == "unverified");
        CHECK(has_note(c, "it states only a time-limited ambient rating, 7.5 A at 25 degC ambient "
                          "for at most 5 s"));
        CHECK(verdict_of(c, "power_dissipation") == "unverified");
        CHECK(has_note(c, "the original states a case-referred 3.6 W, the substitute only an "
                          "ambient-referred rating, 2 W at 25 degC ambient for at most 5 s"));
        CHECK_FALSE(has_note(c, "power dissipation rating is 3.6 W; the substitute's record "
                                "states none"));
    }
    {
        const json c = rank("mosfet", spec(si3464), spec(bsl214));
        INFO(c.dump(1));
        CHECK(has_note(c, "the substitute only an ambient-referred rating, 0.5 W at 25 degC "
                          "ambient —"));
    }
    {  // Neither states a case-referred Id; one states an ambient one, one a time-limited one.
        const json c = rank("mosfet", spec(bsl802), spec(bsl214));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "id") == "unverified");
        CHECK(has_note(c, "the original states only a time-limited rating, 7.5 A at 25 degC "
                          "ambient for at most 5 s; the substitute states only ambient-referred "
                          "ratings, 1.5 A at 25 degC"));
    }
    {  // In-test probe: a curve that states a duration is not quoted as an ambient rating.
        json s = mosfet_spec(bsl802);
        s["id_ambient_curves"] =
            json::array({{{"x", {25.0, 70.0}}, {"y", {7.5, 6.0}}, {"conditions", {{"duration", 5.0}}}}});
        const json c = rank("mosfet", mosfet_spec(si3464), s);
        INFO(c.dump(1));
        CHECK_FALSE(has_note(c, "7.5 A at 25 degC ambient"));
    }
}


// ABT #4023. A disc varistor states a diameter only. Old code folded it like an upright can (D x D,
// no height) at the midpoint of the tolerance: 511KH20J 21.25 x 21.25 mm, so every CHECK on the
// rows fails, and 511KK20J (at most 23 mm) read "one case size larger" than it.
TEST_CASE("ABT #4023: a disc varistor's diameter is one land axis, read at its maximum",
          "[qarlos-4023][crossref][varistor]") {
    const json rows = varistors();
    // Neither YAGEO record states a mount: one axis, nothing claimed for the other two.
    const json &kh = rows.at("YAGEO|511KH20J"), &kk = rows.at("YAGEO|511KK20J");
    CHECK(kh.at("lengthM") == 0.0235);
    CHECK(kh.at("widthM").is_null());
    CHECK(kh.at("heightM").is_null());
    CHECK(kk.at("lengthM") == 0.023);
    CHECK(kk.at("widthM").is_null());
    // MOV-20D201K states tht: an upright disc, D along the board and D tall, no thickness.
    const json& mov = rows.at("Bourns|MOV-20D201K");
    CHECK(mov.at("lengthM") == 0.02);
    CHECK(mov.at("widthM").is_null());
    CHECK(mov.at("heightM") == 0.02);

    const json c = rank("varistor", varistor_spec(kh), varistor_spec(kk));
    INFO(c.dump(1));
    CHECK(verdict_of(c, "footprint") == "unverified");
    CHECK(has_note(c, "width not stated"));
    CHECK_FALSE(has_note(c, "one case size larger"));
}

// ABT #4023, second part. Bourns states a nominal disc size, Ruilongyuan and YAGEO a maximum. Old
// code compared the two figures as one: 20 mm nominal against 23 mm maximum read "about one case
// size larger" on the board and "taller" above it.
TEST_CASE("ABT #4023: a nominal disc diameter is not ranked against a maximum one",
          "[w7-fet][qarlos-4023][crossref][varistor]") {
    const json rows = varistors();
    const json &mov20 = rows.at("Bourns|MOV-20D201K"),
               &mov7 = rows.at("Bourns|MOV-07D201K"),
               &lry20 = rows.at("Shenzhen Ruilongyuan Electronics Co.Ltd|20D201K"),
               &kk20 = rows.at("YAGEO|201KK20J"), &kk14 = rows.at("YAGEO|201KK14"),
               &kd10 = rows.at("YAGEO|201KD10");
    CHECK(mov20.at("diameter_kind") == "nominal");
    CHECK(mov20.at("diameter_min").is_null());
    CHECK(lry20.at("diameter_kind") == "maximum");
    CHECK(kd10.at("diameter_kind") == "maximum");
    CHECK(kd10.at("diameter_min") == 0.01);
    CHECK(rows.at("Littelfuse|V130SM10").at("diameter_kind").is_null());  // states no diameter

    {  // Nominal 20 -> maximum 23, both standing (tht): neither land nor height is ordered.
        const json c = rank("varistor", varistor_spec(mov20), varistor_spec(lry20));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "footprint") == "unverified");
        CHECK(verdict_of(c, "height") == "unverified");
        CHECK(has_note(c, "the original's disc diameter is stated as a nominal of 20 mm and the "
                          "substitute's as a maximum of 23 mm"));
        CHECK_FALSE(has_note(c, "one case size larger"));
        CHECK_FALSE(has_note(c, "taller than the original"));
    }
    {  // The same pair the other way round.
        const json c = rank("varistor", varistor_spec(lry20), varistor_spec(mov20));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "footprint") == "unverified");
        CHECK(verdict_of(c, "height") == "unverified");
        CHECK(has_note(c, "a maximum of 23 mm and the substitute's as a nominal of 20 mm"));
    }
    {  // No mount stated by YAGEO: one land axis, no height to compare.
        const json c = rank("varistor", varistor_spec(mov20), varistor_spec(kk20));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "footprint") == "unverified");
        CHECK(has_note(c, "different kinds of figure"));
        CHECK_FALSE(has_note(c, "one case size larger"));
    }
    {  // Nominal 20 is above the original's maximum 16.5: certainly larger, the verdict stays.
        const json c = rank("varistor", varistor_spec(kk14), varistor_spec(mov20));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "footprint") == "warn");
        CHECK(has_note(c, "one case size larger"));
        CHECK_FALSE(has_note(c, "different kinds of figure"));
    }
    {  // 10 to 12.5 mm against nominal 7: larger even at 10 mm (+43 %), so one size larger. The
       // old code graded the maximum (+79 %), a FAIL the records do not prove.
        const json c = rank("varistor", varistor_spec(mov7), varistor_spec(kd10));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "footprint") == "warn");
        CHECK(has_note(c, "a maximum of 12.5 mm (minimum 10 mm)"));
        CHECK(has_note(c, "one case size larger"));
    }
    {  // The reverse: nominal 7 against 10 to 12.5 mm is smaller even at 10 mm (-30 %).
        const json c = rank("varistor", varistor_spec(kd10), varistor_spec(mov7));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "footprint") == "warn");
        CHECK(has_note(c, "smaller body than the original (7 mm long, width not stated vs 10 mm"));
    }
    {  // Maximum 16.5 is below nominal 20: certainly smaller, the verdict stays.
        const json c = rank("varistor", varistor_spec(mov20), varistor_spec(kk14));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "footprint") == "warn");
        CHECK(has_note(c, "smaller body than the original"));
        CHECK_FALSE(has_note(c, "different kinds of figure"));
    }
    {  // Maximum against maximum compares as before: 16.5 -> 23 mm.
        const json c = rank("varistor", varistor_spec(kk14), varistor_spec(kk20));
        INFO(c.dump(1));
        CHECK(verdict_of(c, "footprint") == "warn");
        CHECK(has_note(c, "one case size larger"));
        CHECK_FALSE(has_note(c, "different kinds of figure"));
    }
}


// ABT #4050. BZX84C3V6S is a dual zener in a six-lead SOT363 whose record does not say so; the
// two-lead SOD-323 BZX384C3V6 replaced it with no word on the leads. Old code: no such note.
TEST_CASE("ABT #4050: diode cases with different lead counts are noted when a diode count is unstated",
          "[qarlos-4050][crossref][diode]") {
    CHECK(kelvin::crossref::diode_case_leads("SOT363") == 6);
    CHECK(kelvin::crossref::diode_case_leads("SOD-323") == 2);
    CHECK(kelvin::crossref::diode_case_leads("SOT-23 (TO-236AB)") == 3);
    CHECK(kelvin::crossref::diode_case_leads("SOT-323") == 3);
    CHECK_FALSE(kelvin::crossref::diode_case_leads("SOT-23-6").has_value());
    CHECK_FALSE(kelvin::crossref::diode_case_leads("").has_value());

    const json rows = diodes();
    const json o = diode_spec(rows.at("Diodes Inc.|BZX84C3V6S"));
    const json s = diode_spec(rows.at("Vishay|BZX384C3V6"));
    const std::string note = "the original's SOT363 has 6, the substitute's SOD-323 has 2, and "
                             "neither record states how many diodes the package holds";
    const json c = rank("diode", o, s);
    INFO(c.dump(1));
    CHECK(has_note(c, note));
    CHECK(verdict_of(c, "number_of_elements") == "");  // a note only, no row
    // The same case on both sides: nothing to say.
    CHECK_FALSE(has_note(rank("diode", o, o), "different lead counts"));
}
