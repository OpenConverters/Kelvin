// Which curve of a curve slot a reader uses (owner 2026-12-07, PEAS curveOrFamily).
//
// A SAS curve slot states ONE curve, or a FAMILY: a list of >= 2 curves, each stating the
// conditions it was measured under (Vf(If) at Tj 25 / 125 / 175 degC, Rds(on)(Tj) at Vgs 4.5 and
// 10 V, ...). A row carries the slot as `<x>_curve` (the single curve) or `<x>_family` (the
// members), never both (Rows.hpp MosfetCurveSet / DiodeCurveSet).
//
// select_curve chooses explicitly and says what it did (CurvePick):
//   * a single curve is used as it is, exactly as before families existed (SingleCurve);
//   * a family: the conditions its members differ in are found; each must be one the operating
//     point gives a value for (junction temperature: the member's `temperature` or its
//     `junctionTemperature` condition; gate-source voltage: `gateSourceVoltage`, as a magnitude
//     on a P-channel part). The member stating the operating value (20 and 25 degC are the same
//     room temperature, CrossRefParams.hpp) is used (MemberMatched). Otherwise a typed refusal:
//     a varying condition the operating point gives no value for (NoOperatingValue), one this
//     reader does not match on (UnsupportedCondition), no member at the operating value
//     (NoMatchingMember), more than one (SeveralMatch), or the matching member's points are not
//     readable (MemberNotReadable: stated without units its record confirms).
// There is no interpolation between two members: the existing loss code reads no quantity
// between two curves of different conditions (MagneticLoss.hpp pick_l_curve: "a curve is not
// read at another temperature"), so neither does this. And there is no default member.
#pragma once
#include <cmath>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

#include "CrossRefParams.hpp"  // same_stated_value, same_room_temperature
#include "Rows.hpp"

namespace kelvin {

enum class CurvePick {
    NotStated,             // the slot states nothing
    SingleCurve,           // the slot states one curve: used as stated
    MemberMatched,         // a family member stated at the operating conditions
    NoOperatingValue,      // the members differ in a condition the operating point gives no value for
    UnsupportedCondition,  // the members differ in a condition this reader does not match on
    NoMatchingMember,      // no member is stated at the operating value
    SeveralMatch,          // more than one member is stated at the operating value
    MemberNotReadable,     // the matching member's points are not readable (units unconfirmed)
};

inline const char* to_string(CurvePick p) {
    switch (p) {
        case CurvePick::NotStated: return "notStated";
        case CurvePick::SingleCurve: return "singleCurve";
        case CurvePick::MemberMatched: return "memberMatched";
        case CurvePick::NoOperatingValue: return "noOperatingValue";
        case CurvePick::UnsupportedCondition: return "unsupportedCondition";
        case CurvePick::NoMatchingMember: return "noMatchingMember";
        case CurvePick::SeveralMatch: return "severalMatch";
        case CurvePick::MemberNotReadable: return "memberNotReadable";
    }
    return "?";
}

// Whether a family was stated and no member of it was chosen.
inline bool refused(CurvePick p) {
    return p != CurvePick::NotStated && p != CurvePick::SingleCurve && p != CurvePick::MemberMatched;
}

// The operating values a member can be matched on (SI; degC for temperature).
struct CurveOperatingConditions {
    std::optional<double> junction_temperature;
    std::optional<double> gate_source_voltage;  // a magnitude
    bool p_channel = false;  // a P-channel record states its gate voltages negative
};

struct CurveSelection {
    CurvePick outcome = CurvePick::NotStated;
    const CurvePts* curve = nullptr;  // set for SingleCurve / MemberMatched only
    bool from_family = false;
    std::string why;  // a refusal's reason, in words ("" otherwise)
};

namespace curve_family_detail {

// A member's junction temperature: its `temperature`, else its junctionTemperature condition.
inline std::optional<double> member_tj(const CurvePts& c) {
    if (!std::isnan(c.temperature)) return c.temperature;
    for (std::size_t i = 0; i < c.cond_keys.size(); ++i)
        if (c.cond_keys[i] == "junctionTemperature") return c.cond_vals[i];
    return std::nullopt;
}
inline std::optional<double> member_cond(const CurvePts& c, const std::string& key) {
    for (std::size_t i = 0; i < c.cond_keys.size(); ++i)
        if (c.cond_keys[i] == key) return c.cond_vals[i];
    return std::nullopt;
}
inline bool same_opt(const std::optional<double>& a, const std::optional<double>& b) {
    if (!a || !b) return !a && !b;
    return crossref::same_stated_value(*a, *b);
}
inline std::string num(double v) {
    char b[48];
    std::snprintf(b, sizeof b, "%g", v);
    return b;
}
// The stated values of one condition across the members, for a reason text.
inline std::string listed(const std::vector<CurvePts>& fam,
                          std::optional<double> (*get)(const CurvePts&, const std::string&),
                          const std::string& key, const char* unit) {
    std::string s;
    for (const CurvePts& c : fam) {
        const auto v = get(c, key);
        s += (s.empty() ? "" : ", ") + (v ? num(*v) + " " + unit : std::string("not stated"));
    }
    return s;
}
inline std::optional<double> get_tj(const CurvePts& c, const std::string&) { return member_tj(c); }

}  // namespace curve_family_detail

inline CurveSelection select_curve(const CurvePts& single, const std::vector<CurvePts>& family,
                                   const CurveOperatingConditions& op) {
    using namespace curve_family_detail;
    CurveSelection out;
    if (family.empty()) {
        if (!single.is_default()) {
            out.outcome = CurvePick::SingleCurve;
            out.curve = &single;
        }
        return out;
    }
    out.from_family = true;
    const std::string n = std::to_string(family.size());
    // The conditions the members differ in.
    bool tj_varies = false, vgs_varies = false;
    std::vector<std::string> other;
    for (std::size_t i = 1; i < family.size(); ++i) {
        if (!same_opt(member_tj(family[i]), member_tj(family[0]))) tj_varies = true;
        if (!same_opt(member_cond(family[i], "gateSourceVoltage"),
                      member_cond(family[0], "gateSourceVoltage")))
            vgs_varies = true;
        if (family[i].cond_text != family[0].cond_text) other.push_back("its free-text condition");
        if (!same_opt(std::isnan(family[i].dc_bias) ? std::nullopt : std::optional(family[i].dc_bias),
                      std::isnan(family[0].dc_bias) ? std::nullopt : std::optional(family[0].dc_bias)))
            other.push_back("dcBias");
        if (!same_opt(std::isnan(family[i].frequency) ? std::nullopt
                                                      : std::optional(family[i].frequency),
                      std::isnan(family[0].frequency) ? std::nullopt
                                                      : std::optional(family[0].frequency)))
            other.push_back("frequency");
    }
    // Any other named condition differing between members.
    for (const CurvePts& a : family)
        for (const std::string& k : a.cond_keys) {
            if (k == "junctionTemperature" || k == "gateSourceVoltage") continue;
            for (const CurvePts& b : family)
                if (!same_opt(member_cond(a, k), member_cond(b, k))) {
                    other.push_back(k);
                    break;
                }
        }
    if (!other.empty()) {
        out.outcome = CurvePick::UnsupportedCondition;
        out.why = "its " + n + " curves differ in " + other.front() +
                  ", which is not matched against the operating point; which one applies is not "
                  "stated";
        return out;
    }
    if (!tj_varies && !vgs_varies) {
        out.outcome = CurvePick::SeveralMatch;
        out.why = "its " + n + " curves state the same conditions; which one applies is not stated";
        return out;
    }
    if (tj_varies && !op.junction_temperature) {
        out.outcome = CurvePick::NoOperatingValue;
        out.why = "its " + n + " curves are stated at junction temperatures " +
                  listed(family, get_tj, "", "degC") +
                  " and no operating junction temperature is given to choose one";
        return out;
    }
    if (vgs_varies && !op.gate_source_voltage) {
        out.outcome = CurvePick::NoOperatingValue;
        out.why = "its " + n + " curves are stated at gate-source voltages " +
                  listed(family, member_cond, "gateSourceVoltage", "V") +
                  " and no gate drive voltage is given to choose one";
        return out;
    }
    std::vector<const CurvePts*> hit;
    for (const CurvePts& c : family) {
        bool ok = true;
        if (tj_varies) {
            const auto t = member_tj(c);
            ok = t && crossref::same_room_temperature(*t, *op.junction_temperature);
        }
        if (ok && vgs_varies) {
            const auto v = member_cond(c, "gateSourceVoltage");
            // A P-channel record states its gate voltage negative; on an N-channel record a
            // negative gate voltage is not a magnitude of anything (MosfetLoss.hpp
            // condition_magnitude) and matches nothing.
            const std::optional<double> mag =
                !v ? std::nullopt
                   : *v < 0 ? (op.p_channel ? std::optional<double>(-*v) : std::nullopt)
                            : std::optional<double>(*v);
            ok = mag && crossref::same_stated_value(*mag, *op.gate_source_voltage);
        }
        if (ok) hit.push_back(&c);
    }
    std::string at;
    if (tj_varies) at = "Tj " + num(*op.junction_temperature) + " degC";
    if (vgs_varies) at += (at.empty() ? "" : ", ") + std::string("Vgs ") + num(*op.gate_source_voltage) + " V";
    if (hit.empty()) {
        out.outcome = CurvePick::NoMatchingMember;
        out.why = "none of its " + n + " curves (" +
                  (tj_varies ? "Tj " + listed(family, get_tj, "", "degC") : std::string()) +
                  (tj_varies && vgs_varies ? "; " : "") +
                  (vgs_varies ? "Vgs " + listed(family, member_cond, "gateSourceVoltage", "V")
                              : std::string()) +
                  ") is stated at the operating " + at +
                  ", and a curve is not read at other conditions (no interpolation between curves)";
        return out;
    }
    if (hit.size() > 1) {
        out.outcome = CurvePick::SeveralMatch;
        out.why = std::to_string(hit.size()) + " of its " + n + " curves are stated at the operating " +
                  at + "; which one applies is not stated";
        return out;
    }
    if (hit.front()->empty()) {
        out.outcome = CurvePick::MemberNotReadable;
        out.why = "its curve at the operating " + at + " is not readable" +
                  (hit.front()->unit_note.empty() ? std::string(" (no units on record)")
                                                  : " (" + hit.front()->unit_note + ")");
        return out;
    }
    out.outcome = CurvePick::MemberMatched;
    out.curve = hit.front();
    return out;
}

}  // namespace kelvin
