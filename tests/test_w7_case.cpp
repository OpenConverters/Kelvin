// Wave 7, group "case" (ABT #3645 package aliases, #3650 package sizes). The case strings are read
// from records copied verbatim from TAS 179d9a8 into tests/fixtures/w7_case_*.ndjson.
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <fstream>
#include <functional>
#include <map>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>

#include "CrossRefDimensions.hpp"

using namespace kelvin::crossref;
using nlohmann::json;

namespace {
// Part number -> the case string its record states (part.case, else mechanical.case).
std::map<std::string, std::string> cases(const std::string& family) {
    std::ifstream in(std::string(KELVIN_TEST_DIR) + "/fixtures/w7_case_" + family + ".ndjson");
    if (!in) throw std::runtime_error("missing fixture w7_case_" + family);
    std::map<std::string, std::string> out;
    std::function<void(const json&)> walk = [&](const json& j) {
        if (!j.is_object()) return;
        if (j.contains("manufacturerInfo")) {
            const json& m = j.at("manufacturerInfo");
            const json& d = m.at("datasheetInfo");
            const json& p = d.at("part");
            out[m.at("reference").get<std::string>()] =
                p.contains("case") ? p.at("case").get<std::string>()
                                   : d.at("mechanical").at("case").get<std::string>();
            return;
        }
        for (const auto& [k, v] : j.items()) walk(v);
    };
    for (std::string l; std::getline(in, l);)
        if (!l.empty()) walk(json::parse(l));
    return out;
}
double area_mm2(const std::string& code, const std::string& category) {
    const auto d = resolve_dimensions(code, category);
    REQUIRE(d);
    REQUIRE(d->length);
    REQUIRE(d->width);
    return *d->length * *d->width * 1e6;
}
}  // namespace

// Every equality below was an inequality on the old tables: "a different land pattern".
TEST_CASE("ABT #3645: two names of one drawn outline are one case", "[w7][abt3645]") {
    const auto b = cases("bjts"), i = cases("igbts"), d = cases("diodes");
    auto same = [](const std::string& cat, const std::string& x, const std::string& y) {
        INFO(cat << ": " << x << " / " << y);
        CHECK(case_identity(cat, x) == case_identity(cat, y));
    };
    same("bjt", b.at("PBSS4420D-Q"), b.at("ZXT13N20DE6"));       // TSOP6 / SOT26
    same("bjt", b.at("DTC114YM3T5G"), "SOT-723");                // SOT-723-3 / ROHM's spelling
    same("igbt", i.at("FGHL75T65MQD"), i.at("IKW50N65H5"));      // TO-247-3LD / TO-247
    same("igbt", i.at("IXYH120N65A5"), i.at("IKW50N65H5"));      // TO-247 (IXTH) / TO-247
    same("igbt", i.at("IXGT6N170AHV"), i.at("IXGT6N170AHV-TRL"));  // TO-268HV / TO-268HV (IXGT)
    same("igbt", i.at("IXGX400N30A3"), i.at("IXYX180N65A5"));    // PLUS247 / PLUS247-3
    same("diode", d.at("TZX30X"), d.at("BZX79-B30"));            // DO-35 (DO-204AH) / ALF2
    same("diode", d.at("BZX84J-C3V0"), d.at("BZX84JB3V0H"));     // SC-90 / SOD-323F
    same("diode", d.at("TZMB68-M"), d.at("BZV55-B68"));          // MiniMELF (SOD-80) / LLDS; MiniMelf
}

TEST_CASE("ABT #3645: a name without a compared drawing stays itself", "[w7][abt3645]") {
    auto differ = [](const std::string& cat, const std::string& x, const std::string& y) {
        INFO(cat << ": " << x << " / " << y);
        CHECK(case_identity(cat, x) != case_identity(cat, y));
    };
    differ("igbt", "TO-247 long leads", "TO-247");
    differ("igbt", "TO-247U", "TO-247");
    differ("igbt", "PLUS247", "TO-247");
    differ("igbt", "TO-247 PLUS", "PLUS247");
    differ("igbt", "TO-268HV (IXGT)", "TO-268");
    differ("bjt", "SOT-723 (VESM)", "SOT-723");
    differ("bjt", "PW-Mini", "SOT89");
    differ("mosfet", "TSOT26", "SOT26");
    differ("diode", "SOD-323F", "SOD-323");
}

// On the old tables each of these resolved no size, so the 2x footprint-area rule could not act.
TEST_CASE("ABT #3650: drawn package sizes reach the footprint-area rule", "[w7][abt3650]") {
    const auto b = cases("bjts"), d = cases("diodes"), m = cases("mosfets");
    CHECK(area_mm2(d.at("SMCG11A-HR"), "diode") > 2.0 * area_mm2(d.at("SMA6J11A-Q"), "diode"));
    CHECK(area_mm2(m.at("IRL40SC209"), "mosfet") > 2.0 * area_mm2(m.at("SiRA74DP"), "mosfet"));
    CHECK(area_mm2(b.at("MJL4302AG"), "bjt") > 2.0 * area_mm2("TO-92 (TO-92HS)", "bjt"));
    CHECK(std::fabs(area_mm2(d.at("BZX884S-B10"), "diode") - 0.60) < 1e-6);
    CHECK(std::fabs(area_mm2(d.at("BZB984-C10"), "diode") - 1.92) < 1e-6);
    // The seven-lead D2PAK has a size of its own and is still another case than the D2PAK.
    CHECK(case_identity("mosfet", m.at("IRL40SC209")) != case_identity("mosfet", "D2PAK"));
}

TEST_CASE("ABT #3650: the 0505 capacitor chip has a size", "[w7][abt3650]") {
    const std::string code = cases("capacitors").at("VJ0505D221GXKQJ");
    CHECK(std::fabs(area_mm2(code, "capacitor") - 1.96) < 1e-6);
    CHECK_FALSE(resolve_dimensions(code, "resistor"));
}

// Fails on the old code: "2220" was no SMD token, so the mount read "not stated".
TEST_CASE("ABT #3650: a 2220 chip is surface-mount", "[w7][abt3650]") {
    const std::string code = cases("varistors").at("B72540E0250K062");
    CHECK(mount_class("", code) == "smd");
    CHECK(compare_mount("tht", "", "TH-6mm", code) == MountMatch::Incompatible);
    CHECK(mount_class("tht", code) == "leaded");
    CHECK(mount_class("", "22205").empty());
}
