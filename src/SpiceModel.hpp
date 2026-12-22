#pragma once
// A switching device, as a SPICE model card — with the tier it earned.
//
// ABT #806 (epic #804). A layout gives "Q1, value BSC0902NS". A transient that
// means anything needs Coss(V), Qg, Rds(on), the body diode and its recovery.
// Kelvin already holds those numbers; this turns them into something ngspice
// can run, and — the part that matters — refuses when it cannot.
//
// WHY THE TIER IS THE PRODUCT. A fabricated FET model produces a plausible
// spectrum, and nothing downstream can tell from the output that it was
// invented. This project has had that lesson four times over (#247, #316,
// #391, #557: parts that looked real and were not), so the model card carries
// its tier, its provenance and its assumptions in comments that survive into
// whatever deck includes it:
//
//   1 VENDOR      the manufacturer's own .model/.subckt for that exact part.
//                 Not produced here — Kelvin does not hold vendor model files —
//                 and reported as unavailable rather than approximated.
//   2 DATASHEET   a first-order VDMOS fitted to the catalogue's datasheet
//                 electrical block. What this file makes.
//   3 CLASS       a stand-in from the package/voltage/current class. NOT
//                 produced. A class default is indistinguishable from a real
//                 model once it is in a netlist, and a spectrum computed from
//                 one would be a guess wearing a simulation's authority.
//   4 NONE        refuse, and say which field was missing.
//
// WHAT A TIER-2 MODEL IS AND IS NOT. The card reproduces the datasheet's own
// numbers AT THE DATASHEET'S OWN TEST POINTS: Rds(on) at the stated Vgs and Id,
// and Ciss, Coss and Crss at the stated Vds. That needs the test points, so a
// record that does not state one is refused, never given a typical one
// (ABT #3940: an assumed 10 V / 1 A was printed as "From the datasheet", and
// capacitances measured at high Vds were written as zero-bias values).
// Away from those points the SHAPE is a modelling convention, not a
// measurement: a first-order square-law channel, a fixed ratio between the two
// ends of Cgd, a fixed junction grading, a single-time-constant recovery. ABT
// #810 measures how much that costs. The body diode's forward drop is NOT
// fitted: it is ngspice's default junction.
//
// THE EQUATIONS are ngspice's own (47, src/spicelib/devices). Channel, body
// diode capacitance: vdmos/vdmosload.c. Cgd: DevCapVDMOS in devsup.c.
// With tnom equal to the simulation temperature nothing is temperature-shifted.
//   Vov = ks*ln(1 + exp((Vgs - Vto)/ks))                       (ks = Ksubthres)
//   Id  = Kp*Vch*(Vov - Vch/2)   for Vch < Vov
//   Cgd = Cgdmax - s + s*atan(A*Vgd), Vgd <= 0,  s = (Cgdmax - Cgdmin)/(1 + pi/2)
//   Cds = Cjo*(1 + Vds/Vj)^-M

#include "DimensionJson.hpp"  // PEAS::resolve_dimensional_values

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

namespace Kelvin::spice {

enum class Tier { Vendor = 1, Datasheet = 2, ClassDefault = 3, None = 4 };

inline const char* tier_name(Tier t) {
    switch (t) {
        case Tier::Vendor: return "vendor";
        case Tier::Datasheet: return "datasheet-parameterised";
        case Tier::ClassDefault: return "class-default";
        default: return "none";
    }
}

// Why there is no card. Callers switch on this; `why` is for people.
enum class Refusal {
    None,                    // there is a card
    NoElectricalBlock,       // no datasheetInfo.electrical (includes multi-die records)
    PolarityNotStated,       // part.subType is neither nChannel nor pChannel
    PolarityContradiction,   // an N-channel part with a negative Vds rating or Vgs test
    MalformedField,          // a field is present but holds no number
    MissingParameter,        // Vth, Rds(on), Ciss, Coss or Crss is not stated
    MissingTestCondition,    // the Vgs of Rds(on) or the Vds of the capacitances is not stated
    NotPhysical,             // the stated values contradict each other
    NoGateOverdrive,         // the Rds(on) test Vgs does not exceed the threshold
    OutsideTriode,           // no square-law channel carries the stated Id at the stated Rds(on)
    VendorModelUnavailable,  // tier 1 is not something Kelvin holds
};

inline const char* refusal_name(Refusal r) {
    switch (r) {
        case Refusal::None: return "none";
        case Refusal::NoElectricalBlock: return "no_electrical_block";
        case Refusal::PolarityNotStated: return "polarity_not_stated";
        case Refusal::PolarityContradiction: return "polarity_contradiction";
        case Refusal::MalformedField: return "malformed_field";
        case Refusal::MissingParameter: return "missing_parameter";
        case Refusal::MissingTestCondition: return "missing_test_condition";
        case Refusal::NotPhysical: return "not_physical";
        case Refusal::NoGateOverdrive: return "no_gate_overdrive";
        case Refusal::OutsideTriode: return "outside_triode";
        case Refusal::VendorModelUnavailable: return "vendor_model_unavailable";
    }
    return "unknown";
}

enum class Polarity { NotStated, NChannel, PChannel };

// What the card's Rds(on) is exact at. A record that does not state the test
// current cannot be fitted at it: the card then has the stated Rds(on) in the
// limit of small current, and says so. No current is assumed.
enum class RdsOnBasis { NotFitted, AtTestCurrent, SmallSignal };

struct ModelResult {
    Tier tier = Tier::None;
    Refusal refusal = Refusal::None;
    Polarity polarity = Polarity::NotStated;
    RdsOnBasis rds_on_basis = RdsOnBasis::NotFitted;
    std::string name;          // the .model name a deck instantiates
    std::string card;          // the .model line(s), with provenance comments
    std::string part;          // manufacturer part number
    std::string manufacturer;
    std::string why;           // on refusal: exactly what was missing
    std::vector<std::string> assumptions;   // every modelling convention used
    nlohmann::json used;       // the datasheet fields this stands on
};

// The conventions of the fit. Every one is written into the card explicitly, so
// none depends on a simulator's default.
constexpr double kRdShare = 0.1;      // of Rds(on), as series drain resistance
constexpr double kCgdRatio = 10.0;    // Cgdmax / Cgdmin
constexpr double kCgdA = 1.0;         // 1/V, slope of the Cgd transition
constexpr double kVj = 0.8;           // V, body-diode junction potential
constexpr double kM = 0.5;            // body-diode grading (abrupt junction)
constexpr double kKsubthres = 0.1;    // V, weak-inversion slope

namespace detail {
inline std::string g(double v, int sig = 6) {
    char b[64];
    std::snprintf(b, sizeof b, "%.*g", sig, v);
    return b;
}
}  // namespace detail

// `mosfet` is the catalogue's semiconductor.mosfet node (manufacturerInfo +
// datasheetInfo). `name` is what the deck will call the model.
inline ModelResult mosfet_model(const nlohmann::json& mosfet,
                                const std::string& name = "SW") {
    ModelResult r;
    r.name = name;
    const auto& mi = mosfet.contains("manufacturerInfo") ? mosfet.at("manufacturerInfo")
                                                         : nlohmann::json::object();
    r.manufacturer = mi.value("name", "");
    r.part = mi.value("reference", "");
    auto refuse = [&r](Refusal reason, const std::string& why) {
        r.tier = Tier::None;
        r.refusal = reason;
        r.why = why;
        return r;
    };
    if (!mi.contains("datasheetInfo") || !mi.at("datasheetInfo").contains("electrical"))
        return refuse(Refusal::NoElectricalBlock,
                      "the record carries no datasheetInfo.electrical block, so there "
                      "is nothing to fit a model to");
    const auto& e = mi.at("datasheetInfo").at("electrical");
    const auto& part = mi.at("datasheetInfo").contains("part")
                           ? mi.at("datasheetInfo").at("part")
                           : nlohmann::json::object();

    // Same field Views.cpp reads into MosfetRow::channel.
    const std::string sub = part.value("subType", "");
    if (sub == "nChannel") r.polarity = Polarity::NChannel;
    else if (sub == "pChannel") r.polarity = Polarity::PChannel;
    else
        return refuse(Refusal::PolarityNotStated,
                      "the record of " + r.part + " does not state nChannel or pChannel" +
                          (sub.empty() ? "" : " (part.subType is '" + sub + "')") +
                          ", and a card of the wrong polarity is on when it should be off");
    const bool p = r.polarity == Polarity::PChannel;

    std::vector<std::string> malformed;
    auto read = [&](const char* key) -> std::optional<double> {
        if (!e.contains(key)) return std::nullopt;
        const auto& v = e.at(key);
        bool usable = v.is_number();
        if (v.is_object())
            for (const char* k : {"nominal", "minimum", "maximum"})
                usable = usable || (v.contains(k) && v.at(k).is_number());
        if (!usable) {
            malformed.push_back(key);
            return std::nullopt;
        }
        return PEAS::resolve_dimensional_values(v);
    };
    // The fields a first-order VDMOS cannot be built without, and the test
    // points they were measured at. Named individually on refusal: "no model"
    // is not an answer a caller can act on.
    auto vth = read("gateThresholdVoltage");
    const auto rds = read("onResistance");
    const auto ciss = read("inputCapacitance");
    const auto coss = read("outputCapacitance");
    const auto crss = read("reverseTransferCapacitance");
    auto vgs_spec = read("onResistanceVgs");
    auto vds_cap = read("capacitanceMeasurementVds");
    // These the card can do without: absent, the parameter is left out and the
    // card says so.
    auto id_spec = read("onResistanceId");
    auto vds_max = read("drainSourceVoltage");
    const auto vf = read("bodyDiodeForwardVoltage");
    const auto qrr = read("reverseRecoveryCharge");
    const auto qg = read("totalGateCharge");
    std::optional<double> qrr_if;
    if (e.contains("reverseRecoveryTestConditions")) {
        const auto& tc = e.at("reverseRecoveryTestConditions");
        if (tc.is_object() && tc.contains("forwardCurrent")) {
            if (tc.at("forwardCurrent").is_number())
                qrr_if = std::fabs(tc.at("forwardCurrent").get<double>());
            else
                malformed.push_back("reverseRecoveryTestConditions.forwardCurrent");
        }
    }

    auto join = [](const std::vector<std::string>& v) {
        std::string out;
        for (size_t i = 0; i < v.size(); ++i) out += (i ? ", " : "") + v[i];
        return out;
    };
    if (!malformed.empty())
        return refuse(Refusal::MalformedField, "cannot build a datasheet model for " + r.part +
                                                   ": no number in " + join(malformed));
    std::vector<std::string> missing, conditions;
    if (!vth) missing.push_back("gateThresholdVoltage");
    if (!rds) missing.push_back("onResistance");
    if (!ciss) missing.push_back("inputCapacitance");
    if (!coss) missing.push_back("outputCapacitance");
    if (!crss) missing.push_back("reverseTransferCapacitance");
    if (!vgs_spec) conditions.push_back("onResistanceVgs");
    if (!vds_cap) conditions.push_back("capacitanceMeasurementVds");
    if (!missing.empty() || !conditions.empty()) {
        std::string why = "cannot build a datasheet model for " + r.part + ": missing ";
        why += join(missing);
        if (!conditions.empty())
            why += std::string(missing.empty() ? "" : ", and ") + "the test condition " +
                   join(conditions);
        why += ". A class default would fill these in and be indistinguishable "
               "from a real model in the netlist, so it is not offered.";
        return refuse(missing.empty() ? Refusal::MissingTestCondition : Refusal::MissingParameter,
                      why);
    }

    // P-channel ratings are signed as the datasheet prints them, or bare
    // magnitudes in older rows (Views.cpp rating_magnitude): both are read as
    // magnitudes. On an N-channel part a negative one contradicts the polarity.
    // An N-channel threshold keeps its sign: negative is a depletion part.
    if (p) {
        vth = std::fabs(*vth);
        vgs_spec = std::fabs(*vgs_spec);
        vds_cap = std::fabs(*vds_cap);
        if (id_spec) id_spec = std::fabs(*id_spec);
        if (vds_max) vds_max = std::fabs(*vds_max);
    } else if (*vgs_spec < 0 || *vds_cap < 0 || (id_spec && *id_spec < 0) ||
               (vds_max && *vds_max < 0)) {
        return refuse(Refusal::PolarityContradiction,
                      "the record of " + r.part + " says nChannel but states a negative "
                      "drain or gate voltage or current");
    }

    if (!(*rds > 0) || !(*ciss > 0) || !(*coss > 0) || !(*crss > 0))
        return refuse(Refusal::NotPhysical, "the record is not physical: on-resistance or a "
                                            "capacitance is not positive for " + r.part);
    if (*crss > *ciss || *crss > *coss)
        return refuse(Refusal::NotPhysical,
                      "the record is not physical: reverse-transfer capacitance "
                      "exceeds input or output capacitance for " + r.part);
    if (vds_max && *vds_cap > *vds_max)
        return refuse(Refusal::NotPhysical,
                      "the record is not physical: the capacitances of " + r.part +
                          " are stated at Vds=" + detail::g(*vds_cap) + " V, above its " +
                          detail::g(*vds_max) + " V rating");
    if (!(*vgs_spec > *vth))
        return refuse(Refusal::NoGateOverdrive,
                      "the Rds(on) of " + r.part + " is stated at Vgs=" + detail::g(*vgs_spec) +
                          " V, which does not exceed its " + detail::g(*vth) +
                          " V threshold, so no channel can be fitted to it");

    // Fit Kp to the ON-RESISTANCE, in TRIODE. Fitting it from the datasheet's Id
    // in SATURATION instead (Kp = 2Id/Vov^2) is the obvious mistake and it is
    // badly wrong in the direction that matters: on the EPC2019 it produced a
    // 360 mOhm channel for a 50 mOhm part, because the "Id" beside an Rds(on)
    // figure is a test current, not a saturation current.
    const double x = (*vgs_spec - *vth) / kKsubthres;
    const double vov = kKsubthres * (x + std::log1p(std::exp(-x)));
    const double rd = kRdShare * *rds;
    const double r_chan = *rds - rd;
    double kp = 1.0 / (r_chan * vov);   // the small-current limit
    r.rds_on_basis = RdsOnBasis::SmallSignal;
    if (id_spec && *id_spec > 0) {
        // Exact at the test current: Id = Kp*Vch*(Vov - Vch/2), Vch = Id*r_chan.
        const double vch = *id_spec * r_chan;
        if (!(vch < vov))
            return refuse(Refusal::OutsideTriode,
                          "the Rds(on) test of " + r.part + " drops " + detail::g(vch) +
                              " V across the channel at " + detail::g(*id_spec) +
                              " A, more than its " + detail::g(vov) +
                              " V overdrive: a square-law channel cannot reproduce it");
        kp = 1.0 / (r_chan * (vov - 0.5 * vch));
        r.rds_on_basis = RdsOnBasis::AtTestCurrent;
    }

    // Cgd: one stated point and two ends. With the ratio of the ends fixed, the
    // curve is scaled to pass through Crss at the stated Vds (Vgs = 0 there).
    const double s_unit = (kCgdRatio - 1.0) / (1.0 + std::acos(-1.0) / 2.0);
    const double cgd_unit = kCgdRatio - s_unit * (1.0 + std::atan(kCgdA * *vds_cap));
    const double cgd_min = *crss / cgd_unit;
    const double cgd_max = kCgdRatio * cgd_min;
    const double cgs = *ciss - *crss;
    // Cjo is the ZERO-bias value: bring Coss - Crss back from the stated Vds.
    const double cjo = (*coss - *crss) * std::pow(1.0 + *vds_cap / kVj, kM);
    // Qrr is stated at a forward current of its own, not at the Rds(on) one.
    std::optional<double> tt;
    if (qrr && *qrr > 0 && qrr_if && *qrr_if > 0) tt = *qrr / *qrr_if;

    const std::string sign = p ? "-" : "";
    const std::string rds_note =
        r.rds_on_basis == RdsOnBasis::AtTestCurrent
            ? "Rds(on) is exact at the datasheet's own Vgs and Id"
            : "Rds(on) is exact at the datasheet's own Vgs in the limit of small "
              "current: the record states no test current";
    const std::string cap_note =
        "Ciss, Coss and Crss are exact at the datasheet's own Vds and Vgs=0; between "
        "bias points Cgd follows ngspice's arctangent with Cgdmax/Cgdmin=" +
        detail::g(kCgdRatio) + ", and Cds a junction with Vj=" + detail::g(kVj) +
        " V, M=" + detail::g(kM);
    std::string qrr_note;
    if (tt)
        qrr_note = "body-diode recovery as a single time constant, Qrr over its own forward current";
    else if (qrr && *qrr > 0)
        qrr_note = "no body-diode recovery: Qrr is stated without its forward current";
    else if (qrr)
        qrr_note = "no body-diode recovery: the record states Qrr=0";
    else
        qrr_note = "no body-diode recovery: the record states no Qrr";
    r.assumptions = {
        "first-order channel fitted in triode; " + detail::g(100 * kRdShare) +
            "% of Rds(on) carried as series drain resistance",
        rds_note, cap_note, qrr_note,
        "the body diode's forward drop is not fitted (ngspice's default junction)"};
    if (!vds_max) r.assumptions.push_back("no breakdown: the record states no Vds rating");

    std::string c;
    c += "* ------------------------------------------------------------------\n";
    c += "* " + r.part + " (" + r.manufacturer + ")";
    if (part.contains("technology")) c += ", " + part.value("technology", "");
    c += p ? ", P-channel" : ", N-channel";
    c += "\n* TIER 2 — datasheet-parameterised. NOT a vendor model.\n";
    c += "* Built by Kelvin from the catalogue's datasheet electrical block.\n";
    c += "* From the datasheet: Vth=" + sign + detail::g(*vth) + " V, Rds(on)=" +
         detail::g(*rds) + " ohm at Vgs=" + sign + detail::g(*vgs_spec) + " V / Id=" +
         (id_spec ? sign + detail::g(*id_spec) + " A" : std::string("not stated")) +
         ", Ciss=" + detail::g(*ciss * 1e12) + " pF, Coss=" + detail::g(*coss * 1e12) +
         " pF, Crss=" + detail::g(*crss * 1e12) + " pF at Vds=" + sign +
         detail::g(*vds_cap) + " V";
    if (qg && *qg > 0) c += ", Qg=" + detail::g(*qg * 1e9) + " nC";
    if (vds_max) c += ", Vds(max)=" + sign + detail::g(*vds_max) + " V";
    c += ".\n";
    c += "* Model conventions, none of them measured:\n";
    for (const auto& a : r.assumptions) c += "*   - " + a + "\n";
    c += "* ------------------------------------------------------------------\n";
    c += ".model " + name + " VDMOS(" + (p ? "pchan" : "nchan");
    c += " Vto=" + detail::g(p ? -*vth : *vth);
    c += " Kp=" + detail::g(kp);
    c += " Ksubthres=" + detail::g(kKsubthres);
    c += " Rd=" + detail::g(rd);
    c += " Rs=0";
    c += " Cgs=" + detail::g(cgs);
    c += " Cgdmax=" + detail::g(cgd_max);
    c += " Cgdmin=" + detail::g(cgd_min);
    c += " A=" + detail::g(kCgdA);
    c += " Cjo=" + detail::g(cjo);
    c += " Vj=" + detail::g(kVj);
    c += " M=" + detail::g(kM);
    if (vds_max) c += " Bv=" + detail::g(*vds_max);
    if (tt) c += " Tt=" + detail::g(*tt);
    c += ")\n";

    r.tier = Tier::Datasheet;
    r.card = c;
    // Signed as the card is. A field the record does not state is not here.
    const double sg = p ? -1.0 : 1.0;
    r.used = {{"gateThresholdVoltage", sg * *vth}, {"onResistance", *rds},
              {"onResistanceVgs", sg * *vgs_spec}, {"inputCapacitance", *ciss},
              {"outputCapacitance", *coss}, {"reverseTransferCapacitance", *crss},
              {"capacitanceMeasurementVds", sg * *vds_cap}};
    if (id_spec) r.used["onResistanceId"] = sg * *id_spec;
    if (vds_max) r.used["drainSourceVoltage"] = sg * *vds_max;
    if (vf) r.used["bodyDiodeForwardVoltage"] = *vf;
    if (qrr) r.used["reverseRecoveryCharge"] = *qrr;
    if (qrr_if) r.used["reverseRecoveryForwardCurrent"] = *qrr_if;
    if (qg) r.used["totalGateCharge"] = *qg;
    return r;
}

// Tier 1 is a lookup Kelvin cannot perform: it holds parametric data, not
// vendor model files. Saying so explicitly keeps the tier honest — an absent
// vendor model must never silently become a datasheet fit that CLAIMS to be
// one.
inline ModelResult vendor_model_unavailable(const std::string& part) {
    ModelResult r;
    r.tier = Tier::Vendor;
    r.refusal = Refusal::VendorModelUnavailable;
    r.part = part;
    r.why = "Kelvin holds parametric datasheet data, not vendor SPICE model "
            "files; tier 1 must come from the manufacturer's own library";
    return r;
}

}  // namespace Kelvin::spice
