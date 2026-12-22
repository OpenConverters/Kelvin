// Kelvin code review 2026-12-22, ABT #3940: the SPICE card's polarity, its fit to the
// datasheet's own test points, its refusals, and the kelvin-values lookup.
//
// The card is evaluated here with ngspice 47's own equations (src/spicelib/devices:
// vdmos/vdmosload.c for the channel and the body-diode capacitance, DevCapVDMOS in devsup.c
// for Cgd), written out from its source and not shared with SpiceModel.hpp. Every card of the
// catalogue was also run through Kirchhoff's in-process libngspice when this was written.
//
// Fixtures: catalogue records copied verbatim (kelvin-v32 public data).

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "ComponentValue.hpp"
#include "SpiceModel.hpp"

#include <cmath>
#include <fstream>
#include <map>
#include <string>

using Catch::Matchers::WithinRel;
using namespace Kelvin::spice;
using Kelvin::values::ValueStatus;

namespace {

nlohmann::json record(const std::string& file, const std::string& family,
                      const std::string& part) {
    std::ifstream in(std::string(KELVIN_TEST_DIR) + "/fixtures/" + file);
    REQUIRE(in.good());
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        auto j = nlohmann::json::parse(line);
        const auto& node = family == "mosfet" ? j.at("semiconductor") : j;
        if (node.contains(family) &&
            node.at(family).at("manufacturerInfo").at("reference") == part)
            return family == "mosfet" ? node.at(family) : j;
    }
    FAIL("fixture record not found: " << part);
    return {};
}
nlohmann::json mosfet(const std::string& part) {
    return record("review_spice_mosfets.ndjson", "mosfet", part);
}
nlohmann::json& electrical(nlohmann::json& m) {
    return m.at("manufacturerInfo").at("datasheetInfo").at("electrical");
}

// The .model line alone: comments also carry "name=value" text.
struct Card {
    std::string line;
    explicit Card(const ModelResult& r) {
        const size_t at = r.card.find("\n.model ");
        REQUIRE(at != std::string::npos);
        line = r.card.substr(at + 1);
    }
    bool has(const std::string& key) const {
        return line.find(" " + key + "=") != std::string::npos;
    }
    double operator[](const std::string& key) const {
        INFO("parameter " << key << " in " << line);
        const size_t at = line.find(" " + key + "=");
        REQUIRE(at != std::string::npos);
        return std::stod(line.substr(at + key.size() + 2));
    }
    // Voltages as magnitudes: vdmosload.c multiplies them by the model type.
    double overdrive(double vgs) const {
        const double ks = (*this)["Ksubthres"];
        const double vto = line.find("(pchan") != std::string::npos ? -(*this)["Vto"]
                                                                    : (*this)["Vto"];
        return ks * std::log(1.0 + std::exp((vgs - vto) / ks));
    }
    double drain_current(double vgs, double vch) const {
        const double v = overdrive(vgs);
        REQUIRE(vch < v);
        return (*this)["Kp"] * vch * (v - 0.5 * vch);
    }
    double cgd(double vds) const {
        const double hi = (*this)["Cgdmax"], lo = (*this)["Cgdmin"];
        const double s = (hi - lo) / (1.0 + std::acos(-1.0) / 2.0);
        return s * std::atan((*this)["A"] * -vds) + (hi - s);
    }
    double cds(double vds) const {
        return (*this)["Cjo"] * std::pow(1.0 + vds / (*this)["Vj"], -(*this)["M"]);
    }
};

void check_test_points(const Card& c, const nlohmann::json& e) {
    const double vds = e.at("capacitanceMeasurementVds").get<double>();
    CHECK_THAT(c.cgd(vds), WithinRel(e.at("reverseTransferCapacitance").get<double>(), 1e-4));
    CHECK_THAT(c.cgd(vds) + c.cds(vds), WithinRel(e.at("outputCapacitance").get<double>(), 1e-4));
    CHECK_THAT(c.cgd(vds) + c["Cgs"], WithinRel(e.at("inputCapacitance").get<double>(), 1e-4));
}

}  // namespace

TEST_CASE("a P-channel part gets a pchan card that is off at Vgs = 0", "[review][spice]") {
    auto m = mosfet("FQP27P06");
    const auto& e = electrical(m);
    const auto r = mosfet_model(m, "Q1");
    REQUIRE(r.tier == Tier::Datasheet);
    CHECK(r.refusal == Refusal::None);
    CHECK(r.polarity == Polarity::PChannel);
    const Card c(r);
    CHECK(c.line.rfind(".model Q1 VDMOS(pchan ", 0) == 0);
    CHECK_THAT(c["Vto"], WithinRel(-3.0, 1e-9));   // the middle of -4 .. -2 V
    CHECK(c["Kp"] > 0);
    CHECK(c["Bv"] == 60.0);
    CHECK(c.overdrive(0.0) < 1e-9);
    // Rds(on) at the record's own -10 V, 20 A
    REQUIRE(r.rds_on_basis == RdsOnBasis::AtTestCurrent);
    const double id = std::fabs(e.at("onResistanceId").get<double>());
    const double rds = e.at("onResistance").get<double>();
    CHECK_THAT(c.drain_current(10.0, id * (rds - c["Rd"])), WithinRel(id, 1e-4));
    check_test_points(c, e);
    CHECK(r.used.at("onResistanceVgs") == -10.0);
}

TEST_CASE("the card reproduces Rds(on), Ciss, Coss and Crss at the datasheet's test points",
          "[review][spice]") {
    auto m = mosfet("IRF740PBF");
    const auto& e = electrical(m);
    const auto r = mosfet_model(m);
    REQUIRE(r.tier == Tier::Datasheet);
    REQUIRE(r.polarity == Polarity::NChannel);
    REQUIRE(r.rds_on_basis == RdsOnBasis::AtTestCurrent);
    const Card c(r);
    const double id = e.at("onResistanceId").get<double>();
    const double rds = e.at("onResistance").get<double>();
    CHECK_THAT(c.drain_current(e.at("onResistanceVgs").get<double>(), id * (rds - c["Rd"])),
               WithinRel(id, 1e-4));
    check_test_points(c, e);
    // recovery over its OWN 10 A forward current, not the 6 A of Rds(on)
    CHECK_THAT(c["Tt"], WithinRel(1.9e-6 / 10.0, 1e-4));
}

TEST_CASE("a missing test condition refuses the card, by enum", "[review][spice]") {
    SECTION("records as they are in the catalogue") {
        const auto no_vds = mosfet_model(mosfet("PSMN7R5-60YL"));
        CHECK(no_vds.refusal == Refusal::MissingTestCondition);
        CHECK(no_vds.tier == Tier::None);
        CHECK(no_vds.card.empty());
        const auto no_vgs = mosfet_model(mosfet("IXFA16N50P3"));
        CHECK(no_vgs.refusal == Refusal::MissingTestCondition);
        CHECK(no_vgs.card.empty());
    }
    SECTION("polarity") {
        auto m = mosfet("IRF740PBF");
        m.at("manufacturerInfo").at("datasheetInfo").at("part").erase("subType");
        const auto r = mosfet_model(m);
        CHECK(r.refusal == Refusal::PolarityNotStated);
        CHECK(r.card.empty());
    }
    SECTION("an N-channel record with a negative rating") {
        auto m = mosfet("IRF740PBF");
        electrical(m)["drainSourceVoltage"] = -400;
        CHECK(mosfet_model(m).refusal == Refusal::PolarityContradiction);
    }
}

TEST_CASE("an unstated test or recovery current is never assumed", "[review][spice]") {
    auto m = mosfet("PSMN015-60BS");
    const auto& e = electrical(m);
    REQUIRE_FALSE(e.contains("onResistanceId"));
    const auto r = mosfet_model(m);
    REQUIRE(r.tier == Tier::Datasheet);
    CHECK(r.rds_on_basis == RdsOnBasis::SmallSignal);
    CHECK_FALSE(r.used.contains("onResistanceId"));
    const Card c(r);
    const double rds = e.at("onResistance").get<double>();
    const double small = 1e-6;
    const double ch = small / c.drain_current(e.at("onResistanceVgs").get<double>(), small);
    CHECK_THAT(ch + c["Rd"], WithinRel(rds, 1e-4));

    // Qrr with no forward current of its own gives no transit time
    auto p = mosfet("FQP27P06");
    REQUIRE(electrical(p).contains("reverseRecoveryCharge"));
    REQUIRE_FALSE(electrical(p).contains("reverseRecoveryTestConditions"));
    CHECK_FALSE(Card(mosfet_model(p)).has("Tt"));
}

TEST_CASE("test points no channel can meet are refused", "[review][spice]") {
    // 9 ohm at 1 A drops 8.1 V across the channel, over its 6 V overdrive
    CHECK(mosfet_model(mosfet("AOD2N100")).refusal == Refusal::OutsideTriode);
    auto m = mosfet("IRF740PBF");
    electrical(m)["onResistanceVgs"] = 2.5;   // below the 3 V threshold
    CHECK(mosfet_model(m).refusal == Refusal::NoGateOverdrive);
    m = mosfet("IRF740PBF");
    electrical(m)["capacitanceMeasurementVds"] = 500;   // above the 400 V rating
    CHECK(mosfet_model(m).refusal == Refusal::NotPhysical);
    m = mosfet("IRF740PBF");
    electrical(m)["gateThresholdVoltage"] = nlohmann::json::object();
    CHECK(mosfet_model(m).refusal == Refusal::MalformedField);
}

TEST_CASE("kelvin-values reads a magnetic, and says which kind of nothing it found",
          "[review][values]") {
    auto value = [](const char* family, const char* part) {
        const auto v =
            Kelvin::values::value_of(record("review_spice_values.ndjson", family, part));
        CHECK(v.reference == part);
        return v;
    };
    const auto l = value("magnetic", "SM91519L");
    CHECK(l.status == ValueStatus::Resolved);
    CHECK(l.value == "10uH");
    CHECK(value("magnetic", "B0863-BLD").value == "165uH");      // only a minimum is stated
    CHECK(value("magnetic", "SM91076L").status == ValueStatus::NotStated);
    const auto two = value("magnetic", "DRQ74-151-R");           // 150 uH and 600 uH
    CHECK(two.status == ValueStatus::Ambiguous);
    CHECK(two.value.empty());
    CHECK(value("resistor", "POS100FT-52-1MAA").value == "1MOhm");
    CHECK(value("capacitor", "FK18X7R1H106M").value == "10uF");
    CHECK(Kelvin::values::value_of(nlohmann::json{{"semiconductor", nlohmann::json::object()}})
              .status == ValueStatus::NotACandidate);
}

TEST_CASE("values print with the prefix of the rounded number", "[review][values]") {
    using Kelvin::values::format_si;
    CHECK(format_si(4.7e6, "Ohm") == "4.7MOhm");
    CHECK(format_si(10e3, "Ohm") == "10kOhm");
    CHECK(format_si(1000.0, "Ohm") == "1kOhm");
    CHECK(format_si(5e-3, "Ohm") == "5mOhm");
    CHECK(format_si(1e-6, "F") == "1uF");
    CHECK(format_si(9.999999999e-7, "F") == "1uF");   // was "1000nF"
    CHECK(format_si(4.7e-10, "F") == "470pF");
}
