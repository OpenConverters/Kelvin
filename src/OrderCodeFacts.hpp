// What a part's orderable codes state beside their text (PEAS manufacturerInfo.orderableCodes[]
// .status and .package), read for the cross-reference. The part-level status and case come first;
// the codes are consulted only where these functions say so.
//   #4012: the lifecycle status (read_order_code_lifecycle);
//   #3642: the package (order_code_outline, package_outline_match).
#pragma once
#include <algorithm>
#include <cctype>
#include <optional>
#include <string>
#include <vector>

#include "CrossRefDimensions.hpp"

namespace kelvin::crossref {

// ── lifecycle (ABT #4012) ───────────────────────────────────────────────────
enum class OrderCodeLifecycle {
    NotUsed,           // the part-level status stands, or neither level states one
    FromCodes,         // no part-level status; every stated code status is `status`
    CodesDiffer,       // no part-level status; the codes state different ones
    PartlyProduction,  // no part-level status; "production" on some codes, nothing on the others
    Contradiction,     // the part says production and no code is in production
};
struct LifecycleReading {
    OrderCodeLifecycle kind = OrderCodeLifecycle::NotUsed;
    std::string status;               // FromCodes only
    std::vector<std::string> stated;  // the distinct statuses the codes state, in record order
};
// `code_statuses` is RowBase.order_code_statuses: distinct, "" when some code states none.
//   * a non-production status shared by every code that states one is the part's status;
//   * "production" is taken from the codes only when every code states it;
//   * a part marked production contradicts its codes only when EVERY code states a non-production
//     status: a code stating none may be the one in production.
// A part-level status other than production always stands.
inline LifecycleReading read_order_code_lifecycle(const std::string& part_status,
                                                  const std::vector<std::string>& code_statuses) {
    LifecycleReading r;
    bool some_unstated = false;
    for (const auto& s : code_statuses) {
        if (s.empty()) some_unstated = true;
        else if (std::find(r.stated.begin(), r.stated.end(), s) == r.stated.end())
            r.stated.push_back(s);
    }
    if (r.stated.empty()) return r;
    const bool any_production =
        std::find(r.stated.begin(), r.stated.end(), "production") != r.stated.end();
    if (part_status.empty()) {
        if (r.stated.size() > 1) r.kind = OrderCodeLifecycle::CodesDiffer;
        else if (any_production && some_unstated) r.kind = OrderCodeLifecycle::PartlyProduction;
        else {
            r.kind = OrderCodeLifecycle::FromCodes;
            r.status = r.stated.front();
        }
    } else if (part_status == "production" && !any_production && !some_unstated) {
        r.kind = OrderCodeLifecycle::Contradiction;
    }
    return r;
}

// ── package (ABT #3642) ─────────────────────────────────────────────────────
// The outline family a package string names. Coarse on purpose: two strings of different known
// families are different outlines whatever else they say; the same family establishes nothing by
// itself (narrow and wide SOIC, every QFN size). Unknown: a string naming none of them, and the
// bare "SOP" / "SO", which vendors use for several bodies.
enum class PackageFamily {
    Unknown, Soic, Tssop, Msop, Ssop, Sot23, Sc70, Dip, Leadless, QuadFlat, BallGrid
};
inline PackageFamily package_family(const std::string& package) {
    const std::string n = normalize_case_code(package);
    auto has = [&](const char* w) { return n.find(w) != std::string::npos; };
    // Order matters: "LFCSP" is a leadless frame, not a CSP; "TSSOP" / "VSSOP" contain "SSOP".
    if (has("LFCSP") || has("QFN") || has("DFN") || has("SON")) return PackageFamily::Leadless;
    if (has("BGA") || has("CSP")) return PackageFamily::BallGrid;
    if (has("QFP")) return PackageFamily::QuadFlat;
    if (has("TSSOP")) return PackageFamily::Tssop;
    if (has("VSSOP") || has("MSOP") || has("MINISO")) return PackageFamily::Msop;
    if (has("SSOP") || has("QSOP")) return PackageFamily::Ssop;
    if (has("SOIC")) return PackageFamily::Soic;
    if (has("SOT23")) return PackageFamily::Sot23;
    if (has("SC70")) return PackageFamily::Sc70;
    if (has("DIP")) return PackageFamily::Dip;
    return PackageFamily::Unknown;
}

// The maker's drawing designator closing a package string: "D" of TI's "SOIC (D)", "RGZ" of
// "VQFN (RGZ)"; "" when it has none. One to three capitals or digits, the first a letter, in the
// final parentheses: "TO252 (DPAK)", "SOIC (Narrow)" and "QFN (3x3)" carry none.
inline std::string package_designator(const std::string& package) {
    const std::string s = dims_detail::trim(package);
    if (s.size() < 3 || s.back() != ')') return "";
    const auto open = s.rfind('(');
    if (open == std::string::npos || open == 0) return "";
    const std::string d = s.substr(open + 1, s.size() - open - 2);
    if (d.empty() || d.size() > 3 || !std::isupper(static_cast<unsigned char>(d[0]))) return "";
    for (const unsigned char c : d)
        if (!std::isupper(c) && !std::isdigit(c)) return "";
    return d;
}

// Two stated lead counts that cannot be one package: fewer than the original's cannot carry its
// pinout (ABT #3125); one more is not flagged, because an exposed pad may be numbered as a pin.
inline bool lead_counts_differ(std::optional<double> o_leads, std::optional<double> s_leads) {
    return o_leads && s_leads && (*s_leads < *o_leads || *s_leads > *o_leads + 1);
}

enum class OutlineMatch { Same, Different, NotEstablished };
// Whether two package strings name one outline, for the families with no alias table of their own
// (case_identity is there the plain normalised string). "SOIC (D)" against "SOIC" is never
// Different: the bare name does not say which SOIC, so it is NotEstablished. `o` is the original,
// `s` the substitute; `o_leads` / `s_leads` are the lead counts their records state.
inline OutlineMatch package_outline_match(const std::string& category, const std::string& o,
                                          const std::string& s, std::optional<double> o_leads,
                                          std::optional<double> s_leads) {
    if (lead_counts_differ(o_leads, s_leads)) return OutlineMatch::Different;
    if (case_identity(category, o) == case_identity(category, s)) return OutlineMatch::Same;
    const std::string da = package_designator(o), db = package_designator(s);
    const PackageFamily fa = package_family(o), fb = package_family(s);
    if (!da.empty() && !db.empty() && da != db) return OutlineMatch::Different;
    if (fa != PackageFamily::Unknown && fb != PackageFamily::Unknown && fa != fb)
        return OutlineMatch::Different;
    return OutlineMatch::NotEstablished;
}

// "smd" / "leaded" / "" for a package string: the shared reading (mount_class), plus the quad
// flat packages, which no token there names (LQFP, HTQFP: surface-mount by definition).
inline std::string order_code_mount_class(const std::string& package) {
    const std::string c = mount_class("", package);
    if (!c.empty()) return c;
    return package_family(package) == PackageFamily::QuadFlat ? "smd" : "";
}

// The packages of RowBase.order_code_packages (distinct, "" when some code states none).
struct OrderCodeOutline {
    enum class Kind { None, One, Several };
    Kind kind = Kind::None;
    std::string package;  // One: the package as printed
    std::string listed;   // for a note: the packages, and that some codes state none
    std::string mount;    // "smd" / "leaded" when every code's package reads so, else ""
};
// One outline needs every code to state it: a code with no package has not agreed.
inline OrderCodeOutline order_code_outline(const std::string& category,
                                           const std::vector<std::string>& packages) {
    OrderCodeOutline r;
    bool some_unstated = false, one = true, mounts_agree = true;
    for (const auto& p : packages) {
        if (p.empty()) {
            some_unstated = true;
            continue;
        }
        const std::string m = order_code_mount_class(p);
        if (r.package.empty()) {
            r.package = p;
            r.mount = m;
        } else {
            if (case_identity(category, p) != case_identity(category, r.package)) one = false;
            if (m != r.mount) mounts_agree = false;
        }
        r.listed += (r.listed.empty() ? "" : ", ") + p;
    }
    if (r.package.empty()) return r;
    r.kind = one && !some_unstated ? OrderCodeOutline::Kind::One : OrderCodeOutline::Kind::Several;
    if (!mounts_agree || some_unstated) r.mount.clear();
    if (some_unstated) r.listed += "; no package on some codes";
    if (r.kind == OrderCodeOutline::Kind::Several) r.package.clear();
    return r;
}

}  // namespace kelvin::crossref
