// Secondary-parameter gate engine — ported from Heaviside param_check.py.
// evaluate_params(category, original, substitute) runs each per-category
// ParamSpec (ESR/ripple/dielectric/Rds(on)/Isat/DCR/family/pitch/frequency/…)
// and returns a per-parameter verdict (pass/warn/fail/unverified). The verdict
// semantics mirror the Python comparators exactly so the shared golden corpus
// (tests/golden/crossref_parity.json, "evaluate_params" section) reproduces
// across languages. Program-only, no I/O.
#pragma once
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "CrossRefClasses.hpp"  // dielectric code decoding
#include "CrossRefScore.hpp"  // PASS/WARN/FAIL/UNVERIFIED

namespace kelvin::crossref {

enum class Dir { Lower, Higher, ClassMatch, ExactMatch };

using ClassRank = std::vector<std::pair<std::string, int>>;

struct ParamSpec {
    std::string key;
    Dir dir;
    double tol_factor;
    std::optional<double> abs_tol;     // additive band (temps, dB) — overrides tol_factor
    bool magnitude = false;            // compare |value| (TCR, offset, bias)
    bool exclude_missing_sub = false;  // missing substitute value disqualifies (ParamOutcome)
    const ClassRank* rank = nullptr;   // class-equivalence map (dielectric / family / y-n)
    // HIGHER only: the substitute still PASSES down to original x pass_factor.
    // For a parameter whose spread is wider than the comparison (bead impedance
    // is a +/-25 % figure, measured differently on each side), a few percent
    // short is bookkeeping, not a regression.
    std::optional<double> pass_factor = std::nullopt;
    // abs_tol specs only: the substitute still PASSES within this additive margin the wrong way
    // (an insertion-loss curve within 1 dB of the original's, owner 2026-11-14), the abs_tol
    // band beyond it is the WARN band. Either direction.
    std::optional<double> pass_abs = std::nullopt;
};

// Magnetic / chip-bead rated current far above the original's (Alf's decision 2026-12-21,
// ABT #3736; Qarlos r48 #36: TDK B86305L0035R000, a 35 A EMC power reactor, came back
// minor_review for Vanguard XT27059, a 16 mA SMT chip inductor). A substitute whose rated current
// is MORE than this many times the original's is a part made for a different job (size,
// parasitics and SRF differ): a WARN row with a note, capped like the other "different job"
// WARNs (score_candidate). Both rated currents must be stated; otherwise the rule does nothing.
constexpr double kRatedCurrentFarAboveRatio = 100.0;

// A FAIL on a PRIMARY rating grows with the size of the shortfall (decision 2026-12-22, ABT
// #3888; Qarlos r49 #33: AO3160E, a 500 ohm / 40 mA SOT23, ranked 4th for IPDQ60T017S7, a
// 17 mOhm / 113 A part, above a part three times worse on power, because every FAIL cost the
// same flat penalty whatever its size). The FAIL penalty is multiplied by
//
//     1 + kPrimaryFailLogWeight * max(0, ln(r / r_fail))
//
// where r is the shortfall as a ratio >= 1 (original / substitute for a higher-is-better
// rating, substitute / original for a lower-is-better one) and r_fail the ratio at which the
// table's fail limit sits (1 / tol_factor, or tol_factor). A FAIL at the fail limit therefore
// costs the flat penalty exactly as before (and stays just above the deepest WARN), and each
// e-fold beyond it adds one more flat penalty: a 1000x shortfall costs about 7.5x a FAIL just
// past the limit. Verdicts and grade caps are unchanged: this only orders.
// Applied by the caller to the ratings is_primary_rating lists (CrossRef.hpp); a spec with an
// additive band, no finite fail limit, or an unstated / non-positive value keeps the flat
// penalty (multiplier 1).
constexpr double kPrimaryFailLogWeight = 1.0;
inline double primary_fail_scale(const ParamSpec& spec, std::optional<double> o,
                                 std::optional<double> s) {
    if (!o || !s || spec.abs_tol) return 1.0;
    double ov = *o, sv = *s;
    if (spec.magnitude) {
        ov = std::fabs(ov);
        sv = std::fabs(sv);
    }
    if (!(ov > 0.0) || !(sv > 0.0)) return 1.0;
    if (!(spec.tol_factor > 0.0) || !std::isfinite(spec.tol_factor)) return 1.0;
    double r = 0.0, r_fail = 0.0;
    if (spec.dir == Dir::Higher) {
        r = ov / sv;
        r_fail = 1.0 / spec.tol_factor;
    } else if (spec.dir == Dir::Lower) {
        r = sv / ov;
        r_fail = spec.tol_factor;
    } else {
        return 1.0;
    }
    return 1.0 + kPrimaryFailLogWeight * std::max(0.0, std::log(r / r_fail));
}

// ── Class-rank maps (mirror param_check.py) ──────────────────────────────────
// _DIELECTRIC_RANK — insertion order preserved (CLASS_MATCH: first SUBSTRING wins).
inline const ClassRank& dielectric_rank() {
    static const ClassRank R = {
        {"c0g", 5}, {"np0", 5}, {"cog", 5}, {"x8r", 4}, {"x8l", 4}, {"x7r", 3}, {"x7s", 3},
        {"x7t", 3}, {"x6s", 2}, {"x6t", 2}, {"x5r", 1}, {"y5v", 0}, {"z5u", 0},
        {"ceramicclass1", 5}, {"ceramicclass2", 2}, {"ceramicclass3", 0}};
    return R;
}
inline const ClassRank& connector_family_rank() {  // EXACT_MATCH equivalence group
    static const ClassRank R = {{"pinheadersocket", 1}, {"boardtoboard", 1}};
    return R;
}
// EXACT_MATCH equivalence group for an oscillator's control pin (TDAS
// electrical.enableFunction). Owner decision 2026-11-09: "outputEnable" and "triState"
// are ONE pin function: both keep the oscillator running and put the output in high
// impedance when the pin is pulled low, so a board wired for one works with the other.
// "standby" (powers the device down; restart costs the start-up time) and "none" (no
// control pin) are not in the group, so each still rejects against every other value.
inline const ClassRank& enable_function_rank() {
    static const ClassRank R = {{"outputenable", 1}, {"tristate", 1}};
    return R;
}
inline const ClassRank& yes_no_rank() {  // CLASS_MATCH (rail-to-rail)
    static const ClassRank R = {{"yes", 1}, {"no", 0}};
    return R;
}
// CLASS_MATCH over a JSON boolean: detail::jstr dumps true/false, so the rank
// map is keyed on those words. Used for AEC-Q200 qualification, where an
// equal-or-better substitute is one that is at least as qualified.
inline const ClassRank& automotive_rank() {
    static const ClassRank R = {{"true", 1}, {"false", 0}};
    return R;
}

inline std::string norm_class(const std::string& v) {
    std::string out;
    for (char c : v) {
        if (c == '-' || c == ' ') continue;
        out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}
// CLASS_MATCH: first rank key that is a SUBSTRING of the normalized value.
inline std::optional<int> rank_substring(const std::string& normv, const ClassRank& r) {
    for (const auto& [k, v] : r)
        if (normv.find(k) != std::string::npos) return v;
    return std::nullopt;
}
// EXACT_MATCH equivalence: exact-key lookup, default = the string itself. Returns
// a comparable group id ("#N" for a mapped rank, else the raw normalized string).
inline std::string exact_group(const std::string& normv, const ClassRank& r) {
    for (const auto& [k, v] : r)
        if (k == normv) return "#" + std::to_string(v);
    return normv;
}

namespace detail {
inline bool present(const nlohmann::json& p, const std::string& k) {
    auto it = p.find(k);
    return it != p.end() && !it->is_null();
}
inline std::optional<double> jnum(const nlohmann::json& p, const std::string& k) {
    auto it = p.find(k);
    if (it == p.end() || it->is_null() || it->is_boolean() || !it->is_number()) return std::nullopt;
    return it->get<double>();
}
inline std::string jstr(const nlohmann::json& p, const std::string& k) {
    auto it = p.find(k);
    if (it == p.end() || it->is_null()) return "";
    if (it->is_string()) return it->get<std::string>();
    return it->dump();
}
}  // namespace detail

// The outcome of one parameter comparison. `verdict` is the reported vocabulary
// (pass/warn/fail/unverified) and converts implicitly from a bare verdict, so the
// comparators below read as they always did.
//
// `missing_required_sub` carries the one thing a verdict must NOT say: the
// original states the parameter, the substitute's record does not carry it at
// all, and the spec is one whose absence is disqualifying (exclude_missing_sub).
// That is not a FAIL — a FAIL asserts a comparison, and this comparison had no
// substitute-side operand — so it is reported UNVERIFIED, exactly as the same
// known-vs-absent situation is reported on every other spec. The disqualifying
// consequence (penalty, demotion, grade cap, and a note naming what must be
// confirmed) is applied from this flag instead, in CrossRef.hpp.
//
// `warn_depth` is set on a NUMERIC WARN only (compare_numeric): how far the substitute sits
// past the pass limit toward the fail limit, 0 at the pass limit and 1 at the fail limit
// (owner, 2026-11-13: a WARN's penalty grows with its deviation, see warn_penalty in
// CrossRef.hpp). Every other verdict, and a WARN that is not a position between two numeric
// limits, leaves it empty.
struct ParamOutcome {
    ParamOutcome(const char* v) : verdict(v) {}  // NOLINT(google-explicit-constructor)
    ParamOutcome(const char* v, bool missing) : verdict(v), missing_required_sub(missing) {}
    const char* verdict;
    bool missing_required_sub = false;
    std::optional<double> warn_depth = std::nullopt;
};

// Where `value` sits between a pass limit (0) and a fail limit (1), for a value already
// judged WARN (past the pass limit, not past the fail limit). Works for either direction:
// the fraction is (value - pass) / (fail - pass). Clamped to [0, 1] so the representation
// epsilon at either boundary cannot push it outside.
inline std::optional<double> warn_depth_between(double value, double pass_limit,
                                                double fail_limit) {
    const double span = fail_limit - pass_limit;
    if (span == 0.0) return std::nullopt;  // no band between the limits: nothing to scale on
    // An infinite ceiling over a stated 0 (0 x inf, a GaN Qrr = 0 original, ABT #3133) is no
    // band either: NaN, not a depth.
    if (std::isnan(span)) return std::nullopt;
    return std::clamp((value - pass_limit) / span, 0.0, 1.0);
}

// Two catalogue numbers that differ only in their last bits are the same stated value.
// The records carry decimal datasheet figures through binary doubles and unit scaling,
// so one vendor's 33 nC arrives as 3.3e-08 and another's as 3.3000000000000004e-08, and
// a 20 ppm stability as 1.9999999999999998e-05. A strict `sv <= ov` read the second Qg
// as HIGHER than the first and warned (SSM3J132TU vs SiA477EDJT, Qarlos 2026-11-09,
// seed 20889483). Relative 1e-9 is far below any datasheet resolution (a 1 ppm crystal
// tolerance is 1e-6 of the frequency) and far above double rounding (~1e-16), so it only
// ever merges representations of one number, never two real values.
constexpr double kRepresentationEpsilon = 1e-9;
inline bool same_stated_value(double a, double b) {
    if (a == b) return true;
    return std::abs(a - b) <= kRepresentationEpsilon * std::max(std::abs(a), std::abs(b));
}
// Room temperature (owner 2026-11-14): 20 degC and 25 degC are the same measurement
// condition, in every family — datasheets quote "room temperature" at either (Würth states
// 20 degC where Coilcraft states 25 degC for the same bench measurement). One definition for
// every caller: curve conditions (conditions_differ), a magnetic's L(I) / Isat curve
// temperatures and its rated-current ambient. Two stated temperatures name the same condition
// when they are the same stated value or both room temperature. Both values must be stated:
// a temperature stated on one side only is a different condition, and case vs ambient is the
// caller's to tell apart — the one exception is a magnetic's rated-current ambient, where an
// unstated ambient is read as room temperature (owner 2026-11-14,
// magcurve::rated_at_common_rise).
inline bool is_room_temperature(double t) {
    return same_stated_value(t, 20.0) || same_stated_value(t, 25.0);
}
inline bool same_room_temperature(double a, double b) {
    if (same_stated_value(a, b)) return true;
    return is_room_temperature(a) && is_room_temperature(b);
}

// Mirrors _compare_numeric: LOWER/HIGHER with abs_tol (additive) or tol_factor.
// Equal (within the representation epsilon above) always passes, in either direction.
inline ParamOutcome compare_numeric(const ParamSpec& spec, std::optional<double> o,
                                    std::optional<double> s) {
    if (!o && !s) return UNVERIFIED;
    if (!s) return {UNVERIFIED, spec.exclude_missing_sub};
    if (!o) return UNVERIFIED;
    double ov = *o, sv = *s;
    if (same_stated_value(sv, ov)) return PASS;
    if (spec.pass_abs && !spec.abs_tol)
        throw std::logic_error("compare_numeric: spec '" + spec.key +
                               "' has an additive pass margin but no additive band");
    if (spec.dir == Dir::Lower) {
        const double pass_ceiling = spec.pass_abs ? ov + *spec.pass_abs : ov;
        if (sv <= pass_ceiling) return PASS;
        double ceiling = spec.abs_tol ? ov + *spec.abs_tol : ov * spec.tol_factor;
        if (sv > ceiling) return FAIL;
        ParamOutcome warn(WARN);
        warn.warn_depth = warn_depth_between(sv, pass_ceiling, ceiling);
        return warn;
    }
    const double pass_floor =
        spec.pass_abs ? ov - *spec.pass_abs : ov * spec.pass_factor.value_or(1.0);
    if (sv >= pass_floor) return PASS;  // Higher
    double floor = spec.abs_tol ? ov - *spec.abs_tol : ov * spec.tol_factor;
    if (sv < floor) return FAIL;
    ParamOutcome warn(WARN);
    warn.warn_depth = warn_depth_between(sv, pass_floor, floor);
    return warn;
}

// Mirrors _compare_class: categorical equal-or-better via a SUBSTRING rank map.
inline const char* compare_class(const ParamSpec& spec, const std::string& o_raw,
                                 const std::string& s_raw) {
    const ClassRank& r = spec.rank ? *spec.rank : dielectric_rank();
    std::string on = norm_class(o_raw), sn = norm_class(s_raw);
    auto o_rank = rank_substring(on, r), s_rank = rank_substring(sn, r);
    if (!o_rank && !s_rank) {
        if (!on.empty() && !sn.empty() && on != sn) return WARN;
        if (!on.empty() && !sn.empty()) return PASS;
        return UNVERIFIED;
    }
    if (!s_rank) return UNVERIFIED;
    if (!o_rank) return UNVERIFIED;
    return (*s_rank >= *o_rank) ? PASS : FAIL;
}

// Mirrors _compare_exact: identity — equivalence groups, numeric tol, or string.
inline ParamOutcome compare_exact(const ParamSpec& spec, const nlohmann::json& orig,
                                  const nlohmann::json& sub) {
    bool o_pres = detail::present(orig, spec.key), s_pres = detail::present(sub, spec.key);
    if (!o_pres && !s_pres) return UNVERIFIED;
    if (!s_pres) return {UNVERIFIED, spec.exclude_missing_sub};
    if (!o_pres) return UNVERIFIED;
    if (spec.rank) {
        std::string og = exact_group(norm_class(detail::jstr(orig, spec.key)), *spec.rank);
        std::string sg = exact_group(norm_class(detail::jstr(sub, spec.key)), *spec.rank);
        return og == sg ? PASS : FAIL;
    }
    auto of = detail::jnum(orig, spec.key), sf = detail::jnum(sub, spec.key);
    if (of && sf) {
        if (*of == *sf) return PASS;
        double denom = std::max(std::abs(*of), std::abs(*sf));
        if (denom > 0 && std::abs(*of - *sf) / denom <= spec.tol_factor) return PASS;
        return FAIL;
    }
    std::string on = norm_class(detail::jstr(orig, spec.key)), sn = norm_class(detail::jstr(sub, spec.key));
    // Neither side states a value (both absent or empty strings): unknown, not a
    // mismatch. present() counts "" as present, so without this a blank optional
    // identity field (a connector with no interface_standard) FAILs spuriously.
    if (on.empty() && sn.empty()) return UNVERIFIED;
    if (!on.empty() && on == sn) return PASS;
    return FAIL;
}

// ── Saturation-current %-drop normalization (manufacturer-agnostic) ──────────
// A magnetic's I_sat is quoted at a roll-off criterion — the % the inductance has
// dropped from its small-signal value (|ΔL/L|). Vendors pick different criteria
// (Würth @10 %/@30 %, Coilcraft/Vishay @20 %), so comparing raw scalars manufactures
// a FALSE shortfall. This mirrors Heaviside's heaviside/pipeline/isat_normalize.py
// (proven, 13 tests): normalize BOTH sides to a common criterion before comparing.
// It reads ONLY the stated per-point %-drop of each datapoint, never the vendor.
namespace isat {
constexpr double kCanonicalPercentDrop = 20.0;  // most common industry convention
constexpr double kBasisUncertaintyBand = 1.9;   // ratio a criterion diff could explain
// The span of drop criteria vendors quote Isat at (Würth 10 % / 30 %, Coilcraft/Vishay 20 %).
constexpr double kStrictestQuotedPercentDrop = 10.0;
constexpr double kLoosestQuotedPercentDrop = 30.0;

struct Point {
    std::optional<double> percent_drop;  // |ΔL/L| %, or nullopt if basis unknown
    double current;                      // amperes
    std::optional<double> temperature;   // degC, or nullopt when the record states none
};

// Parse a saturation_points array ([{percent_drop, current, temperature?}]),
// dropping malformed entries; sorted with known-basis points first (mirrors
// _coerce_points).
inline std::vector<Point> coerce_points(const nlohmann::json& pts) {
    std::vector<Point> out;
    if (!pts.is_array()) return out;
    for (const auto& p : pts) {
        if (!p.is_object()) continue;
        auto ci = p.find("current");
        if (ci == p.end() || ci->is_null() || ci->is_boolean() || !ci->is_number()) continue;
        double cur = ci->get<double>();
        if (!(cur > 0)) continue;
        std::optional<double> pd;
        auto pi = p.find("percent_drop");
        if (pi != p.end() && !pi->is_null() && !pi->is_boolean() && pi->is_number()) {
            double v = pi->get<double>();
            if (v >= 0) pd = v;
        }
        out.push_back({pd, cur, detail::jnum(p, "temperature")});
    }
    // Stable: points of one criterion keep the record's order.
    std::stable_sort(out.begin(), out.end(), [](const Point& a, const Point& b) {
        bool an = !a.percent_drop.has_value(), bn = !b.percent_drop.has_value();
        if (an != bn) return an < bn;  // known (false) sorts before unknown (true)
        return a.percent_drop.value_or(0.0) < b.percent_drop.value_or(0.0);
    });
    return out;
}

// Best saturation representation for one candidate summary (mirrors
// resolve_saturation_points priority): explicit saturation_points table, else
// the legacy saturation_current scalar as one basis-unknown point. (The
// inductancePoints-derived path runs upstream in Heaviside, which fills
// saturation_points — Kelvin reads the already-resolved list.)
inline std::vector<Point> resolve_points(const nlohmann::json& summary) {
    auto it = summary.find("saturation_points");
    if (it != summary.end() && it->is_array() && !it->empty()) {
        auto pts = coerce_points(*it);
        if (!pts.empty()) return pts;
    }
    auto sc = detail::jnum(summary, "saturation_current");
    if (sc && *sc > 0) return {{std::nullopt, *sc, std::nullopt}};
    return {};
}

inline bool has_basis(const std::vector<Point>& pts) {
    for (const auto& p : pts)
        if (p.percent_drop) return true;
    return false;
}

// I_sat interpolated to target_pct inductance drop; nullopt when no based points or when
// the target lies OUTSIDE the stated criteria. It used to clamp to the nearest stated point,
// which read a lone 10 %-drop rating as the part's 20 %-drop rating and compared it as such
// (ABT #2042): a rating at a criterion the record does not reach is not on record.
inline std::optional<double> isat_at_percent_drop(const std::vector<Point>& all, double target) {
    std::vector<const Point*> pts;
    for (const auto& p : all)
        if (p.percent_drop) pts.push_back(&p);
    if (pts.empty()) return std::nullopt;
    for (const auto* p : pts)
        if (std::abs(*p->percent_drop - target) < 1e-9) return p->current;
    const Point* below = nullptr;  // greatest pd below target
    const Point* above = nullptr;  // smallest pd above target
    for (const auto* p : pts) {
        if (*p->percent_drop < target && (!below || *p->percent_drop > *below->percent_drop))
            below = p;
        if (*p->percent_drop > target && (!above || *p->percent_drop < *above->percent_drop))
            above = p;
    }
    if (below && above) {
        double frac = (target - *below->percent_drop) / (*above->percent_drop - *below->percent_drop);
        return below->current + frac * (above->current - below->current);
    }
    return std::nullopt;
}

// A criterion BOTH sides can be read at: the canonical 20 % first, else any criterion one
// side states that the other states or brackets. nullopt when no such criterion exists —
// the two ratings are then of different (or unknown) basis and not directly comparable.
inline std::optional<double> common_percent_drop(const std::vector<Point>& op,
                                                 const std::vector<Point>& sp) {
    if (isat_at_percent_drop(op, kCanonicalPercentDrop) &&
        isat_at_percent_drop(sp, kCanonicalPercentDrop))
        return kCanonicalPercentDrop;
    std::vector<double> targets;
    for (const auto* side : {&op, &sp})
        for (const auto& p : *side)
            if (p.percent_drop) targets.push_back(*p.percent_drop);
    std::sort(targets.begin(), targets.end(), [](double a, double b) {
        return std::abs(a - kCanonicalPercentDrop) < std::abs(b - kCanonicalPercentDrop);
    });
    for (double t : targets)
        if (isat_at_percent_drop(op, t) && isat_at_percent_drop(sp, t)) return t;
    return std::nullopt;
}

// The single most representative I_sat when bases can't be matched: a based point
// nearest the canonical criterion, else the lone scalar (mirrors _headline).
inline std::optional<double> headline(const std::vector<Point>& pts) {
    if (pts.empty()) return std::nullopt;
    const Point* best = nullptr;
    for (const auto& p : pts) {
        if (!p.percent_drop) continue;
        if (!best || std::abs(*p.percent_drop - kCanonicalPercentDrop) <
                         std::abs(*best->percent_drop - kCanonicalPercentDrop))
            best = &p;
    }
    return best ? best->current : pts.front().current;
}

enum class Verdict { Adequate, Shortfall, Uncertain };

// Mirrors compare_isat: both based -> normalize + compare; else headline compare
// that only calls SHORTFALL when the gap is too large for any basis diff.
inline Verdict compare(const std::vector<Point>& op, const std::vector<Point>& sp, double margin) {
    if (auto t = common_percent_drop(op, sp)) {
        const double o_at = *isat_at_percent_drop(op, *t), s_at = *isat_at_percent_drop(sp, *t);
        return (s_at >= margin * o_at) ? Verdict::Adequate : Verdict::Shortfall;
    }
    // One side's rating has no stated criterion, the other states a curve spanning the
    // criteria vendors quote (10 % to 30 % drop, see above). Isat rises with the drop
    // criterion, so wherever inside that span the unknown criterion lies, the based side's
    // Isat there is bracketed by its own stated points. DECISION (owner to confirm): an
    // unknown-basis rating is taken to sit inside the 10-30 % span; a criterion looser than
    // 30 % or stricter than 10 % is not assumed. Then:
    //  - unknown original vs based substitute: the substitute delivers at most its 30 % (or
    //    looser) figure; below margin x the original's figure is a shortfall
    //    (BWVS00606045150T00 3.06 A vs MSS6132T-123MLC 1.3/1.5/1.7 A at 10/20/30 % was
    //    warned through the 1.9x band, Qarlos 2026-11-08 seed 20300704);
    //  - based original vs unknown substitute: the original delivers at least its 10 % (or
    //    stricter) figure; a substitute rating below margin x that is a shortfall.
    // Everything else keeps the band below.
    auto highest_at_or_beyond = [](const std::vector<Point>& pts, double pct) {
        std::optional<double> best;
        for (const auto& p : pts)
            if (p.percent_drop && *p.percent_drop >= pct && (!best || p.current > *best))
                best = p.current;
        return best;
    };
    auto lowest_at_or_below = [](const std::vector<Point>& pts, double pct) {
        std::optional<double> best;
        for (const auto& p : pts)
            if (p.percent_drop && *p.percent_drop <= pct && (!best || p.current < *best))
                best = p.current;
        return best;
    };
    if (!has_basis(op) && has_basis(sp)) {
        const auto s_loosest = highest_at_or_beyond(sp, kLoosestQuotedPercentDrop);
        const auto o_raw = headline(op);
        if (s_loosest && o_raw && *s_loosest < margin * *o_raw) return Verdict::Shortfall;
    }
    if (has_basis(op) && !has_basis(sp)) {
        const auto o_strictest = lowest_at_or_below(op, kStrictestQuotedPercentDrop);
        const auto s_raw = headline(sp);
        if (o_strictest && s_raw && *s_raw < margin * *o_strictest) return Verdict::Shortfall;
    }
    // Both state criteria but share none (Alf 2026-12-15, ABT #3648): Isat rises with the drop
    // criterion, so a substitute figure quoted at a criterion at least as loose as one of the
    // original's, and still below margin x the original's figure there, proves a shortfall
    // (SRP1265WA-R68M 36.5 A at 30 % against IHLP5050FDERR68MA1 60 A at 20 %). Only the
    // shortfall is proven this way; the converse pass is not (owner chose the shortfall only).
    if (has_basis(op) && has_basis(sp))
        for (const auto& sp_pt : sp)
            for (const auto& op_pt : op)
                if (sp_pt.percent_drop && op_pt.percent_drop &&
                    *sp_pt.percent_drop >= *op_pt.percent_drop &&
                    sp_pt.current < margin * op_pt.current)
                    return Verdict::Shortfall;
    auto o_raw = headline(op), s_raw = headline(sp);
    if (!o_raw || !s_raw) return Verdict::Uncertain;
    double ratio = *s_raw / *o_raw;
    if (ratio * kBasisUncertaintyBand < margin) return Verdict::Shortfall;
    return Verdict::Uncertain;
}

// ── The temperature Isat is stated at (Alf 2026-12-22, ABT #3937) ────────────────────────
// Isat falls with temperature (6.7 A at 20 degC, 4.2 A at 105 degC, both at 35 % drop, on one
// record), so two stated figures are compared at a temperature BOTH records state, the one
// nearest room temperature (25 degC) first, and there at the drop criterion the records share. When
// they share no criterion there but do at a hotter shared temperature, that one is read instead.
// Records that state temperatures but share none are not compared (UNVERIFIED, never a pass or a
// fail). A point that states no temperature is never given one: two records stating none compare
// as they always did. When only one record states temperatures it is read at the one nearest
// 25 degC, with a note: its hot figure never decides against a figure of unknown temperature.
enum class TemperatureBasis {
    BothUnstated,  // neither record states a temperature (or one states no Isat at all)
    OneStated,     // only one record does: read at its temperature nearest 25 degC, with a note
    Shared,        // read at the temperature nearest 25 degC both state
    SharedForCriterion,  // no common drop criterion there: read at the next one that has one
    NoneShared,    // both state temperatures, none in common: not comparable
};
// Two stated temperatures this close are one measurement condition (20 against 25 degC, the two
// room temperatures datasheets quote). It also joins 100 and 105 degC.
constexpr double kTemperatureToleranceK = 5.0;
constexpr double kRoomTemperatureC = 25.0;
inline bool same_temperature(double a, double b) {
    return std::abs(a - b) <= kTemperatureToleranceK + 1e-9;
}

// The two records' stated Isat points as they are compared. The verdict
// (compare_saturation_current), the direction, the over-rating penalty and the notes
// (CrossRef.hpp) all read this one selection.
struct StatedPair {
    TemperatureBasis basis = TemperatureBasis::BothUnstated;
    std::vector<Point> orig, sub;               // the points that take part
    std::vector<double> orig_temps, sub_temps;  // every temperature stated, nearest 25 degC first
    std::optional<double> orig_at, sub_at;      // the temperature read on each record, if stated
    std::optional<double> drop_pct;             // the common drop criterion `like` is read at
    // The like-for-like currents (original, substitute): at the common drop criterion, or, when
    // neither states a criterion at the temperature read, the figures stated there. nullopt when
    // there is no such pair, or when no record states a temperature nor a criterion (the raw
    // figures are compared, as before ABT #3937).
    std::optional<std::pair<double, double>> like;
};

inline std::vector<double> stated_temperatures(const std::vector<Point>& pts) {
    std::vector<double> out;
    for (const auto& p : pts)
        if (p.temperature && std::find(out.begin(), out.end(), *p.temperature) == out.end())
            out.push_back(*p.temperature);
    std::sort(out.begin(), out.end(), [](double a, double b) {
        const double da = std::abs(a - kRoomTemperatureC), db = std::abs(b - kRoomTemperatureC);
        return da != db ? da < db : a < b;
    });
    return out;
}

// The points stated at one temperature. A point that states none is not taken to be at it.
inline std::vector<Point> points_at(const std::vector<Point>& pts, double t) {
    std::vector<Point> out;
    for (const auto& p : pts)
        if (p.temperature && *p.temperature == t) out.push_back(p);
    return out;
}

inline double largest_current(const std::vector<Point>& pts) {
    if (pts.empty()) throw std::logic_error("isat::largest_current: no saturation point");
    return std::max_element(pts.begin(), pts.end(), [](const Point& a, const Point& b) {
               return a.current < b.current;
           })->current;
}

inline StatedPair stated_pair(const nlohmann::json& orig, const nlohmann::json& sub) {
    StatedPair out;
    out.orig = resolve_points(orig);
    out.sub = resolve_points(sub);
    if (out.orig.empty() || out.sub.empty()) return out;
    out.orig_temps = stated_temperatures(out.orig);
    out.sub_temps = stated_temperatures(out.sub);
    if (!out.orig_temps.empty() && !out.sub_temps.empty()) {
        // Every shared temperature, nearest room as a pair; an exact match before a close one.
        struct SharedAt {
            double orig, sub, far;
        };
        std::vector<SharedAt> shared;
        for (double o : out.orig_temps)
            for (double s : out.sub_temps)
                if (same_temperature(o, s))
                    shared.push_back({o, s,
                                      std::max(std::abs(o - kRoomTemperatureC),
                                               std::abs(s - kRoomTemperatureC)) +
                                          1e-3 * std::abs(o - s)});
        if (shared.empty()) {
            out.basis = TemperatureBasis::NoneShared;
            return out;
        }
        std::stable_sort(shared.begin(), shared.end(),
                         [](const SharedAt& a, const SharedAt& b) { return a.far < b.far; });
        // The nearest one, unless the records share no drop criterion there and do at a hotter one
        // (Alf 2026-12-22): then the nearest of those. A colder one is never taken instead.
        const SharedAt nearest = shared.front();
        SharedAt at = nearest;
        out.basis = TemperatureBasis::Shared;
        for (const SharedAt& c : shared) {
            const bool colder = (c.orig < nearest.orig && !same_temperature(c.orig, nearest.orig)) ||
                                (c.sub < nearest.sub && !same_temperature(c.sub, nearest.sub));
            if (colder || !common_percent_drop(points_at(out.orig, c.orig),
                                               points_at(out.sub, c.sub)))
                continue;
            at = c;
            if (c.orig != nearest.orig || c.sub != nearest.sub)
                out.basis = TemperatureBasis::SharedForCriterion;
            break;
        }
        out.orig_at = at.orig;
        out.sub_at = at.sub;
    } else if (!out.orig_temps.empty()) {
        out.basis = TemperatureBasis::OneStated;
        out.orig_at = out.orig_temps.front();
    } else if (!out.sub_temps.empty()) {
        out.basis = TemperatureBasis::OneStated;
        out.sub_at = out.sub_temps.front();
    }
    if (out.orig_at) out.orig = points_at(out.orig, *out.orig_at);
    if (out.sub_at) out.sub = points_at(out.sub, *out.sub_at);
    if (has_basis(out.orig) || has_basis(out.sub)) {
        out.drop_pct = common_percent_drop(out.orig, out.sub);
        if (out.drop_pct)
            out.like.emplace(*isat_at_percent_drop(out.orig, *out.drop_pct),
                             *isat_at_percent_drop(out.sub, *out.drop_pct));
    } else if (out.basis != TemperatureBasis::BothUnstated) {
        // The record that states no temperature is read at its headline figure, as before.
        auto figure = [](const nlohmann::json& rec, const std::vector<Point>& pts, bool stated) {
            const auto raw = detail::jnum(rec, "saturation_current");
            return !stated && raw ? *raw : largest_current(pts);
        };
        out.like.emplace(figure(orig, out.orig, out.orig_at.has_value()),
                         figure(sub, out.sub, out.sub_at.has_value()));
    }
    return out;
}

// What the note says about the temperatures; empty when there is nothing to say (none stated, or
// both read at room temperature).
inline std::string temperature_note(const StatedPair& p) {
    auto list = [](const std::vector<double>& ts) {
        std::string s;
        for (double t : ts) {
            char b[32];
            std::snprintf(b, sizeof b, "%g", t);
            s += (s.empty() ? "" : " / ") + std::string(b);
        }
        return s + " degC";
    };
    switch (p.basis) {
        case TemperatureBasis::BothUnstated:
            return "";
        case TemperatureBasis::OneStated: {
            const bool on_orig = !p.orig_temps.empty();
            return std::string("saturation current stated at ") +
                   list(on_orig ? p.orig_temps : p.sub_temps) + " on the " +
                   (on_orig ? "original" : "substitute") + " and at no temperature on the " +
                   (on_orig ? "substitute" : "original") +
                   " — the " + (on_orig ? "original" : "substitute") + " is read at " +
                   list({on_orig ? *p.orig_at : *p.sub_at}) +
                   "; Isat falls with temperature, so confirm the temperature of the "
                   "unqualified figure";
        }
        case TemperatureBasis::NoneShared:
            return "saturation current stated at " + list(p.orig_temps) +
                   " on the original and at " + list(p.sub_temps) +
                   " on the substitute — no common temperature, and Isat falls with temperature, "
                   "so the two were not compared; confirm the substitute's Isat at the "
                   "original's temperature";
        case TemperatureBasis::Shared:
            if (same_temperature(*p.orig_at, kRoomTemperatureC) &&
                same_temperature(*p.sub_at, kRoomTemperatureC))
                return "";
            return "saturation current compared at " + list({*p.orig_at}) + " on the original and " +
                   list({*p.sub_at}) +
                   " on the substitute, the temperature nearest room temperature that both "
                   "records state";
        case TemperatureBasis::SharedForCriterion: {
            char drop[32];
            std::snprintf(drop, sizeof drop, "%g %%", *p.drop_pct);
            return "saturation current compared at " + list({*p.orig_at}) + " on the original and " +
                   list({*p.sub_at}) + " on the substitute, at " + drop +
                   " inductance drop — nearer room temperature the two records state no common "
                   "drop criterion";
        }
    }
    throw std::logic_error("isat::temperature_note: unknown temperature basis");
}

// ── Isat read on two L(I) curves (owner 2026-11-13, Z5) ──────────────────────────────────
// When BOTH records state an inductance-vs-bias curve (spec bias_curve: {current: [A],
// ratio: [L / L(0)]}, MagneticRow.bias_curve_*), Isat is compared on the curves, like for
// like, instead of on the bare saturationCurrentPeak figures, which are quoted at criteria
// that need not match: at the original's stated drop criterion(s) when its record states one
// (a saturation table it STATES, not one read off its curve), otherwise at 10, 20 and 30 %
// drop, and graded on the worst criterion. Each current is the FIRST point the curve falls to
// (1 - drop) x L(0), interpolated between the two measured points that bracket it — the
// rule magnetic_saturation_from_bias_curve uses — and never extrapolated: a drop the curve
// does not reach inside its measured range is UNVERIFIED for that criterion. Per criterion the
// like-for-like rule of compare(): substitute >= margin x original -> PASS, else FAIL.
// Over the criteria (criteria_verdict): any FAIL fails; otherwise the criteria both curves reach
// decide and pass, and a note names the ones not compared (Alf 2026-12-30, ABT #1945: an unread
// 20 % and 30 % left 74404042100, better than LPS4018-103MRC at 10 %, below a part compared at one
// point). No criterion read on both: UNVERIFIED.
struct BiasCurve {
    std::vector<double> current, ratio;
    std::optional<double> temperature;  // degC the curve is stated at (owner 2026-11-14)
};
inline std::optional<BiasCurve> bias_curve(const nlohmann::json& s) {
    if (!s.is_object()) return std::nullopt;
    auto it = s.find("bias_curve");
    if (it == s.end() || !it->is_object()) return std::nullopt;
    auto ci = it->find("current"), ri = it->find("ratio");
    if (ci == it->end() || ri == it->end() || !ci->is_array() || !ri->is_array() ||
        ci->size() != ri->size() || ci->size() < 2)
        return std::nullopt;
    BiasCurve c;
    for (size_t k = 0; k < ci->size(); ++k) {
        const auto& a = (*ci)[k];
        const auto& b = (*ri)[k];
        if (!a.is_number() || !b.is_number()) return std::nullopt;
        c.current.push_back(a.get<double>());
        c.ratio.push_back(b.get<double>());
    }
    if (c.current.front() != 0.0) return std::nullopt;  // no small-signal reference
    if (auto t = it->find("temperature"); t != it->end() && t->is_number())
        c.temperature = t->get<double>();
    return c;
}
inline std::optional<double> curve_current_at_drop(const BiasCurve& c, double drop_pct) {
    const double threshold = 1.0 - drop_pct / 100.0;
    for (size_t k = 1; k < c.current.size(); ++k) {
        if (!(c.ratio[k] <= threshold)) continue;
        if (!(c.ratio[k - 1] > threshold) || !(c.current[k] > c.current[k - 1]))
            return std::nullopt;  // undecidable
        const double frac = (c.ratio[k - 1] - threshold) / (c.ratio[k - 1] - c.ratio[k]);
        return c.current[k - 1] + frac * (c.current[k] - c.current[k - 1]);
    }
    return std::nullopt;  // not reached inside the measured range
}
// A curve that ENDS above the drop criterion: its last measured current, a LOWER BOUND of its
// current at that drop (Alf 2026-12-24, ABT #4040). nullopt when the criterion is reached or the
// curve is undecidable there (a sample at or below the threshold, currents not strictly
// ascending): curve_current_at_drop returns nothing for both, and only the first proves
// anything. Nothing is extrapolated.
inline std::optional<double> curve_current_at_least(const BiasCurve& c, double drop_pct) {
    const double threshold = 1.0 - drop_pct / 100.0;
    if (c.current.size() < 2) return std::nullopt;
    for (size_t k = 0; k < c.current.size(); ++k) {
        if (!(c.ratio[k] > threshold)) return std::nullopt;
        if (k > 0 && !(c.current[k] > c.current[k - 1])) return std::nullopt;
    }
    return c.current.back();
}
// The Isat a record STATES at exactly `drop_pct` % inductance drop — a saturation table it
// states, not one read off its own curve — at room temperature or at none. nullopt when it
// states none there.
inline std::optional<double> stated_isat_at(const nlohmann::json& side, double drop_pct) {
    if (!side.is_object() || side.value("saturation_from_curve", false)) return std::nullopt;
    auto pts = side.find("saturation_points");
    if (pts == side.end() || !pts->is_array()) return std::nullopt;
    for (const auto& p : *pts) {
        if (!p.is_object()) continue;
        const auto c = detail::jnum(p, "current"), d = detail::jnum(p, "percent_drop");
        if (!c || !(*c > 0) || !d || std::abs(*d - drop_pct) > 1e-9) continue;
        if (const auto t = detail::jnum(p, "temperature"); t && !is_room_temperature(*t))
            continue;
        return c;
    }
    return std::nullopt;
}
// Owner 2026-12-08 (ABT #3127): when a record carrying a typical L(I) curve ALSO states its
// datasheet Isat at the criterion the curve would be read at, the datasheet figure decides and
// the curve reading is a note only. A curve resolves a basis mismatch; where the datasheets
// share a criterion there is none to resolve. VLCF5028T-150MR85-2 states 0.85 A at 30 % drop,
// its typical curve falls 30 % at 0.971 A, and the curve passed it against
// LLXED4040WFL150M's 0.9 A at 30 % (Qarlos r40-42 seed 39635974).
inline std::string curve_reference_note(const std::string& readings) {
    return "typical L(I) curve read for reference only (" + readings +
           ") — the datasheets state Isat at the same inductance-drop criterion, and the "
           "stated figures decide";
}
inline std::string amps_or_unreached(const std::optional<double>& a) {
    if (!a) return std::string("not reached");
    char b[32];
    std::snprintf(b, sizeof b, "%.3g A", *a);
    return std::string(b);
}
struct CurveCriterion {
    double drop_pct;
    std::optional<double> orig_at, sub_at;
    const char* verdict;
    // orig_at is the last measured point of a curve that ends before the drop, a lower bound
    // (curve_current_at_least). Set only on a row it FAILs.
    bool orig_at_least = false;
};
// The original's curve ends before this row's criterion and the substitute's current there is
// below margin x its last measured current: a shortfall whatever the original does beyond its
// curve (Alf 2026-12-24, ABT #4040). Never a pass: at or above it the row stays UNVERIFIED.
inline void prove_shortfall_past_curve_end(CurveCriterion& row, const BiasCurve& orig_curve,
                                           double margin) {
    if (row.orig_at || !row.sub_at) return;
    const auto bound = curve_current_at_least(orig_curve, row.drop_pct);
    if (!bound || *row.sub_at >= margin * *bound) return;
    row.orig_at = bound;
    row.orig_at_least = true;
    row.verdict = FAIL;
}
inline const char* criteria_verdict(const std::vector<CurveCriterion>& rows) {
    bool passed = false;
    for (const auto& row : rows) {
        if (std::string(row.verdict) == FAIL) return FAIL;
        passed = passed || std::string(row.verdict) == PASS;
    }
    return passed ? PASS : UNVERIFIED;
}
// "; not compared at 20, 30 % drop: ..." when the axis passes on the other criteria.
inline std::string uncompared_criteria(const std::vector<CurveCriterion>& rows) {
    if (std::string(criteria_verdict(rows)) != PASS) return "";
    std::string list;
    for (const auto& row : rows) {
        if (std::string(row.verdict) != UNVERIFIED) continue;
        char buf[32];
        std::snprintf(buf, sizeof buf, "%g", row.drop_pct);
        list += (list.empty() ? "" : ", ") + std::string(buf);
    }
    if (list.empty()) return "";
    return "; not compared at " + list + " % drop, which a curve does not reach: check those before "
           "running past the compared current";
}
// "30 % drop 2.8 A vs at least 3.31 A; ..." (substitute vs original), for the notes.
inline std::string curve_readings(const std::vector<CurveCriterion>& rows) {
    std::string list;
    bool bounded = false;
    for (const auto& row : rows) {
        char buf[48];
        std::snprintf(buf, sizeof buf, "%g %% drop ", row.drop_pct);
        list += (list.empty() ? "" : "; ") + std::string(buf) + amps_or_unreached(row.sub_at) +
                " vs " + (row.orig_at_least ? "at least " : "") + amps_or_unreached(row.orig_at);
        bounded = bounded || row.orig_at_least;
    }
    if (bounded)
        list += "; 'at least' is the last measured point of the original's curve, which ends "
                "before that drop";
    return list;
}
struct CurveCompare {
    bool applies = false;
    bool stated_criterion = false;  // read at the original's stated criterion(s)
    std::vector<CurveCriterion> rows;
    const char* verdict = PASS;
    std::optional<size_t> decisive;  // the worst criterion with both currents read
    // Both records state a curve but at different temperatures (or only one states its
    // temperature): the curves are not read against each other (owner 2026-11-14) and this
    // says why; the stated Isat figures are compared instead.
    std::string not_applied_note;
};
inline CurveCompare compare_curves(const nlohmann::json& orig, const nlohmann::json& sub,
                                   double margin) {
    CurveCompare out;
    const auto oc = bias_curve(orig), sc = bias_curve(sub);
    if (!oc || !sc) return out;
    if (oc->temperature.has_value() != sc->temperature.has_value() ||
        (oc->temperature && !same_room_temperature(*oc->temperature, *sc->temperature))) {
        auto t = [](const std::optional<double>& v) {
            if (!v) return std::string("no stated temperature");
            char b[32];
            std::snprintf(b, sizeof b, "%g degC", *v);
            return std::string(b);
        };
        out.not_applied_note = "L(I) curves stated at different temperatures (original " +
                               t(oc->temperature) + ", substitute " + t(sc->temperature) +
                               ") — Isat not read off the two curves; the stated figures are "
                               "compared instead";
        return out;
    }
    out.applies = true;
    std::vector<double> drops;
    const bool from_curve = orig.is_object() && orig.value("saturation_from_curve", false);
    if (!from_curve)
        for (const auto& p : coerce_points(orig.value("saturation_points", nlohmann::json())))
            if (p.percent_drop && *p.percent_drop > 0 && *p.percent_drop < 100 &&
                std::find(drops.begin(), drops.end(), *p.percent_drop) == drops.end())
                drops.push_back(*p.percent_drop);
    out.stated_criterion = !drops.empty();
    if (drops.empty()) drops = {10.0, 20.0, 30.0};
    std::sort(drops.begin(), drops.end());
    // Both datasheets state Isat at one of the original's stated criteria: the stated figures
    // decide and the two curves are a note only (owner 2026-12-08, ABT #3127).
    if (out.stated_criterion) {
        std::string readings;
        bool shared = false;
        for (double d : drops) {
            shared = shared || (stated_isat_at(orig, d) && stated_isat_at(sub, d));
            char buf[48];
            std::snprintf(buf, sizeof buf, "%g %% drop: substitute ", d);
            readings += (readings.empty() ? "" : "; ") + std::string(buf) +
                        amps_or_unreached(curve_current_at_drop(*sc, d)) + " vs original " +
                        amps_or_unreached(curve_current_at_drop(*oc, d));
        }
        if (shared) {
            out.applies = false;
            out.not_applied_note = curve_reference_note(readings);
            return out;
        }
    }
    double worst_ratio = 0;
    for (double d : drops) {
        CurveCriterion row{d, curve_current_at_drop(*oc, d), curve_current_at_drop(*sc, d),
                           UNVERIFIED};
        if (row.orig_at && row.sub_at)
            row.verdict = *row.sub_at >= margin * *row.orig_at ? PASS : FAIL;
        prove_shortfall_past_curve_end(row, *oc, margin);
        if (row.orig_at && row.sub_at) {
            const double ratio = *row.sub_at / *row.orig_at;
            if (!out.decisive || ratio < worst_ratio) {
                out.decisive = out.rows.size();
                worst_ratio = ratio;
            }
        }
        out.rows.push_back(row);
    }
    out.verdict = criteria_verdict(out.rows);
    return out;
}
// ── Isat read on ONE L(I) curve against the other side's stated criterion ─────────────────
// The owner curve rule (2026-11-14) as the Coss / Vf / Cj basis checks apply it: a stated
// curve resolves a basis mismatch. Isat had only the two-curve case (Z5 above), so a
// substitute whose record carries an L(I) curve but quotes its Isat figure at no criterion was
// "not directly comparable" with an original rated 1.3 A at 35 % drop, and graded only WARN,
// although its own curve falls 35 % at 0.65 A (VLS3012CX-220M-1 / VLS4012CX-220M-1 for
// SCRH6D38-220, Qarlos r33 seed 35761001). Here exactly one record states a curve and the
// other states its Isat at one or more drop criteria: the curve is read at each stated
// criterion — the first point it falls to (1 - drop) x L(0), interpolated, never extrapolated
// (curve_current_at_drop) — and set against the stated current. Only a curve stated at room
// temperature is read, against stated points at room temperature or at none (a scalar that
// states no temperature is taken as 25 degC, owner 2026-11-14, as for Vf). Per criterion
// substitute >= margin x original -> PASS, else FAIL; a criterion the curve does not reach is
// UNVERIFIED; criteria_verdict decides, as in compare_curves. No criterion read -> not applied (the stated
// figures are compared as before).
struct OneCurveCompare {
    bool applies = false;
    bool curve_on_substitute = false;
    std::vector<CurveCriterion> rows;
    const char* verdict = PASS;
    std::optional<size_t> decisive;
    // The curve's record also states Isat at a criterion the other record states: not
    // applied, and this names the curve reading as a reference (owner 2026-12-08, ABT #3127).
    std::string not_applied_note;
};
inline OneCurveCompare compare_one_curve(const nlohmann::json& orig, const nlohmann::json& sub,
                                         double margin) {
    OneCurveCompare out;
    const auto oc = bias_curve(orig), sc = bias_curve(sub);
    if (oc.has_value() == sc.has_value()) return out;  // none, or both (compare_curves)
    const BiasCurve& curve = oc ? *oc : *sc;
    const nlohmann::json& stated_side = oc ? sub : orig;
    if (!curve.temperature || !is_room_temperature(*curve.temperature)) return out;
    if (stated_side.is_object() && stated_side.value("saturation_from_curve", false)) return out;
    auto pts = stated_side.is_object() ? stated_side.find("saturation_points")
                                       : nlohmann::json::const_iterator{};
    if (!stated_side.is_object() || pts == stated_side.end() || !pts->is_array()) return out;
    std::vector<std::pair<double, double>> stated;  // (drop %, current A)
    for (const auto& p : *pts) {
        if (!p.is_object()) continue;
        const auto c = detail::jnum(p, "current"), d = detail::jnum(p, "percent_drop");
        if (!c || !(*c > 0) || !d || !(*d > 0) || !(*d < 100)) continue;
        if (const auto t = detail::jnum(p, "temperature"); t && !is_room_temperature(*t))
            continue;
        bool seen = false;
        for (const auto& e : stated) seen = seen || e.first == *d;
        if (!seen) stated.emplace_back(*d, *c);
    }
    if (stated.empty()) return out;
    std::sort(stated.begin(), stated.end());
    // The curve's own record states its datasheet Isat at one of these criteria: the stated
    // figures decide (compared like for like downstream) and the curve is a note only.
    {
        const nlohmann::json& curve_side = oc ? orig : sub;
        std::string readings;
        bool shared = false;
        for (const auto& [d, c] : stated) {
            const auto own = stated_isat_at(curve_side, d);
            if (!own) continue;
            shared = true;
            char buf[160];
            std::snprintf(buf, sizeof buf, "%g %% drop: the %s's curve ", d,
                          oc ? "original" : "substitute");
            readings += (readings.empty() ? "" : "; ") + std::string(buf) +
                        amps_or_unreached(curve_current_at_drop(curve, d)) + ", its datasheet " +
                        amps_or_unreached(own) + ", the " + (oc ? "substitute" : "original") +
                        "'s datasheet " + amps_or_unreached(c);
        }
        if (shared) {
            out.not_applied_note = curve_reference_note(readings);
            return out;
        }
    }
    out.curve_on_substitute = sc.has_value();
    double worst_ratio = 0;
    bool any_read = false;
    for (const auto& [d, c] : stated) {
        const auto read = curve_current_at_drop(curve, d);
        CurveCriterion row{d, std::nullopt, std::nullopt, UNVERIFIED};
        row.orig_at = oc ? read : std::optional<double>(c);
        row.sub_at = sc ? read : std::optional<double>(c);
        if (oc) prove_shortfall_past_curve_end(row, curve, margin);
        if (row.orig_at && row.sub_at) {
            any_read = true;
            if (!row.orig_at_least)
                row.verdict = *row.sub_at >= margin * *row.orig_at ? PASS : FAIL;
            const double ratio = *row.sub_at / *row.orig_at;
            if (!out.decisive || ratio < worst_ratio) {
                out.decisive = out.rows.size();
                worst_ratio = ratio;
            }
        }
        out.rows.push_back(row);
    }
    out.verdict = criteria_verdict(out.rows);
    out.applies = any_read;
    return out;
}
// The note naming the reading (used for a pass, a warn and a rejection alike).
inline std::string one_curve_note(const OneCurveCompare& one) {
    return std::string("saturation compared at the ") +
           (one.curve_on_substitute ? "original's" : "substitute's") +
           " stated criterion on the " +
           (one.curve_on_substitute ? "substitute's" : "original's") +
           " L(I) curve (substitute vs original: " + curve_readings(one.rows) +
           ") — the curve is read at room temperature against a figure stated at room "
           "temperature or at none, never extrapolated" + uncompared_criteria(one.rows);
}
// The same for two curves (compare_curves).
inline std::string two_curve_note(const CurveCompare& two) {
    return std::string("saturation compared on both L(I) curves at ") +
           (two.stated_criterion ? "the original's stated criterion"
                                 : "10, 20 and 30 % inductance drop") +
           " (substitute vs original: " + curve_readings(two.rows) +
           ") — a drop outside a curve's measured range is not extrapolated and reads unverified" +
           uncompared_criteria(two.rows);
}
// The decisive reading rests on the original's last measured point (ABT #4040).
template <class Compare>
inline bool decided_past_curve_end(const Compare& c) {
    return c.applies && std::any_of(c.rows.begin(), c.rows.end(),
                                    [](const CurveCriterion& r) { return r.orig_at_least; });
}
}  // namespace isat

// The original states no saturation current, only its rated (thermal) current. The two
// are different quantities and are NOT compared as equals: nothing here says what the
// original's Isat is. But they are both datasheet limits in amperes, and one ordering is
// still decidable. A circuit that runs the original at its rating draws at least that
// current at its peak (peak >= RMS), so a substitute that saturates BELOW the original's
// rated current is saturated at a current the original is specified to carry
// (PL8132NLT rated 2.7 A vs VLCF4020T-270MR48 saturating at 0.48 A was graded
// minor_review, Qarlos 2026-11-08). The reverse inference does not hold — an Isat at or
// above the rated current says nothing about the original's own Isat — so that stays
// UNVERIFIED, and so does the mirror case (substitute rated current vs original Isat:
// RMS may sit far below peak). The substitute is read at the MOST lenient criterion it
// states (its highest stated Isat), so a FAIL never rests on a strict 10 %-drop figure.
// Same tolerance as a like-for-like Isat compare: below rated x tol_factor fails, the band
// up to the rating warns. A comparison of two stated values; no saturation physics.
inline std::optional<double> isat_highest_stated(const std::vector<isat::Point>& pts) {
    std::optional<double> best;
    for (const auto& p : pts)
        if (!best || p.current > *best) best = p.current;
    return best;
}
inline ParamOutcome isat_against_original_rating(const ParamSpec& spec, const nlohmann::json& orig,
                                                 const std::vector<isat::Point>& sp) {
    const auto o_rated = detail::jnum(orig, "rated_current");
    const auto s_isat = isat_highest_stated(sp);
    if (!o_rated || !(*o_rated > 0) || !s_isat) return UNVERIFIED;
    // The same stated figure in another binary rendering (0.7 against 0.7000000000000001 A) is
    // not a shortfall (ABT #4038: LQW18AS22NG00 -> CW161009A-22NJ).
    if (*s_isat >= *o_rated || same_stated_value(*s_isat, *o_rated)) return UNVERIFIED;
    return (*s_isat >= spec.tol_factor * *o_rated) ? WARN : FAIL;
}
// True when the saturation_current verdict for this pair came from the rule above
// (original has no Isat, substitute's Isat sits below the original's rated current).
inline bool isat_below_original_rating(const nlohmann::json& orig, const nlohmann::json& sub) {
    if (!isat::resolve_points(orig).empty()) return false;
    const auto o_rated = detail::jnum(orig, "rated_current");
    const auto s_isat = isat_highest_stated(isat::resolve_points(sub));
    return o_rated && *o_rated > 0 && s_isat && *s_isat < *o_rated &&
           !same_stated_value(*s_isat, *o_rated);
}

// ── DCR on the same kind of value (Alf 2026-12-24, ABT #2779) ────────────────────────────────
// A record states a maximum DCR, a typical (nominal) one, or both. The row's `dcr` is the
// maximum where there is one, so a pair could set one record's maximum against the other's
// typical with no word: AEBE003225122R2MA1 (typical 75 mOhm) warned against
// TFM322512ALVA2R2MTAA (typical 64, maximum 77). The pair is read on the kind both records
// state: maximum with maximum, else typical with typical. With no shared kind the figures are
// compared as before and a note names the two kinds. When the typicals are compared and one
// record also states a maximum, `dcr` (what a table shows) is not the figure compared, so a note
// gives the two typicals (Alf 2026-12-25; the grade is unchanged).
namespace dcr {
enum class Basis {
    AsStated,   // both maxima, or a spec that does not say its kinds: the `dcr` figures as given
    Typical,    // no shared maximum, both typicals stated: those two
    Different,  // no shared kind: the `dcr` figures, of different kinds
};
struct Pair {
    Basis basis = Basis::AsStated;
    std::optional<double> orig, sub;
    bool orig_is_maximum = false;  // Different only; the other side is then the typical one
    bool shown_is_maximum = false;  // Typical only: a record's `dcr` is its maximum, not compared
};
inline Pair like_for_like(const nlohmann::json& orig, const nlohmann::json& sub) {
    Pair out{Basis::AsStated, detail::jnum(orig, "dcr"), detail::jnum(sub, "dcr"), false, false};
    if (!out.orig || !out.sub) return out;
    const auto o_max = detail::jnum(orig, "dcr_maximum"), s_max = detail::jnum(sub, "dcr_maximum");
    if (o_max && s_max) return out;
    const auto o_typ = detail::jnum(orig, "dcr_typical"), s_typ = detail::jnum(sub, "dcr_typical");
    if (o_typ && s_typ) {
        out.basis = Basis::Typical;
        out.orig = o_typ;
        out.sub = s_typ;
        out.shown_is_maximum = o_max.has_value() || s_max.has_value();
    } else if ((o_max && s_typ) || (o_typ && s_max)) {
        out.basis = Basis::Different;
        out.orig_is_maximum = o_max.has_value();
    }
    return out;
}
inline std::string typical_basis_note(const Pair& p) {
    char buf[256];
    std::snprintf(buf, sizeof buf,
                  "DCR compared on the typical values, the only kind both records state: the "
                  "substitute's %g ohm against the original's %g ohm (a listed DCR is the maximum "
                  "where the record states one)",
                  *p.sub, *p.orig);
    return buf;
}
inline std::string different_basis_note(const Pair& p) {
    char buf[320];
    std::snprintf(buf, sizeof buf,
                  "DCR compared on different kinds of value: the substitute's %s (%g ohm) against "
                  "the original's %s (%g ohm) — the two records state no common kind; confirm "
                  "both from the datasheets",
                  p.orig_is_maximum ? "typical" : "maximum", *p.sub,
                  p.orig_is_maximum ? "maximum" : "typical", *p.orig);
    return buf;
}
}  // namespace dcr

// saturation_current gate: %-drop-normalized when either side states a real
// inductance-drop basis; otherwise the raw HIGHER_BETTER numeric compare (legacy
// basis-unknown scalars — preserves existing pass/warn/fail granularity).
inline ParamOutcome compare_saturation_current(const ParamSpec& spec, const nlohmann::json& orig,
                                               const nlohmann::json& sub) {
    // Both records state an L(I) curve: compared on the curves (owner 2026-11-13, Z5).
    if (const auto cc = isat::compare_curves(orig, sub, spec.tol_factor); cc.applies)
        return cc.verdict;
    // One record states a curve, the other a stated criterion: the curve is read there.
    if (const auto oc = isat::compare_one_curve(orig, sub, spec.tol_factor); oc.applies)
        return oc.verdict;
    // At a temperature both records state, room temperature first (Alf 2026-12-22, ABT #3937).
    const isat::StatedPair stated = isat::stated_pair(orig, sub);
    const std::vector<isat::Point>&op = stated.orig, &sp = stated.sub;
    bool o_has = !op.empty(), s_has = !sp.empty();
    if (!o_has && !s_has) return UNVERIFIED;
    if (!s_has) return {UNVERIFIED, spec.exclude_missing_sub};
    if (!o_has) return isat_against_original_rating(spec, orig, sp);
    if (stated.basis == isat::TemperatureBasis::NoneShared) return UNVERIFIED;
    if (!isat::has_basis(op) && !isat::has_basis(sp) && stated.like)
        return compare_numeric(spec, stated.like->first, stated.like->second);
    if (!isat::has_basis(op) && !isat::has_basis(sp))
        return compare_numeric(spec, detail::jnum(orig, spec.key), detail::jnum(sub, spec.key));
    switch (isat::compare(op, sp, spec.tol_factor)) {
        case isat::Verdict::Adequate:  return PASS;
        case isat::Verdict::Shortfall: return FAIL;
        case isat::Verdict::Uncertain: return WARN;
    }
    return WARN;  // unreachable
}

// dielectric_code: when both codes DECODE, the verdict is the decoded comparison — the class-1
// coefficient (class1_tc_regression) or the EIA RS-198 envelope (dielectric_regression), the
// same rules that write the note in CrossRef.hpp, so the verdict and the note cannot disagree.
// The substring rank map could not see N750 at all and left C0G -> N750 'unverified'
// (Qarlos 2026-11-09, seed 21517857), and it passed X7R -> X7S on an equal rank while the
// envelope note called it a regression. Undecodable codes keep the rank compare.
inline ParamOutcome compare_dielectric_code(const ParamSpec& spec, const std::string& o_raw,
                                            const std::string& s_raw) {
    const std::string o = dielectric_key(o_raw), s = dielectric_key(s_raw);
    if (!o.empty() && !s.empty()) {
        if (class1_tc(o) && class1_tc(s)) {
            const auto r = class1_tc_regression(o, s);
            if (!r) return UNVERIFIED;
            return r->empty() ? PASS : FAIL;
        }
        if (dielectric_envelope(o) && dielectric_envelope(s))
            return dielectric_regression(o, s).empty() ? PASS : FAIL;
    }
    return compare_class(spec, o_raw, s_raw);
}

inline ParamOutcome compare_param(const ParamSpec& spec, const nlohmann::json& orig,
                                  const nlohmann::json& sub) {
    if (spec.key == "saturation_current") return compare_saturation_current(spec, orig, sub);
    if (spec.key == "dielectric_code")
        return compare_dielectric_code(spec, detail::jstr(orig, spec.key),
                                       detail::jstr(sub, spec.key));
    if (spec.dir == Dir::ClassMatch)
        return compare_class(spec, detail::jstr(orig, spec.key), detail::jstr(sub, spec.key));
    if (spec.dir == Dir::ExactMatch) return compare_exact(spec, orig, sub);
    auto o = detail::jnum(orig, spec.key), s = detail::jnum(sub, spec.key);
    if (spec.magnitude) {
        if (o) o = std::abs(*o);
        if (s) s = std::abs(*s);
    }
    return compare_numeric(spec, o, s);
}

// PARAM_SPECS — the per-category tables (param_check.py).
inline const std::vector<ParamSpec>& params_for(const std::string& category) {
    using D = Dir;
    static const std::vector<ParamSpec> kEmpty;
    // A varistor is matched on its varistor voltage (the primary value); what it
    // lets through at a surge must not rise, and the surge it survives must not fall.
    static const std::vector<ParamSpec> kVaristor = {
        {"clamping_voltage", D::Lower, 1.05, std::nullopt, false, true, nullptr},
        {"peak_surge_current", D::Higher, 0.9, std::nullopt, false, true, nullptr},
        // The maximum continuous DC / AC working voltages and the energy rating are hard
        // critical ratings (critical_ratings("varistor"), CrossRef.hpp; owner 2026-11-15), not
        // rows of this table.
        // Capacitance (owner 2026-11-15): the load the part puts on the line it protects.
        // Lower is better; the diode junction-capacitance band (up to 2x warns, beyond FAILs).
        // The records state no measurement frequency / bias for it, so it is compared as stated.
        {"capacitance", D::Lower, 2.0, std::nullopt, false, false, nullptr},
        // Operating range (Qarlos r33 seed 35761001: B72530G1140S862, rated to 150 degC, took
        // the 125 degC AV14K1210401NIR1 as a clean drop-in/upgrade — the row never carried
        // the range). The resistor / magnetic rule: the substitute must cover the original's
        // range at both ends with NO warn band (abs_tol 0). Absent -> UNVERIFIED and noted (a
        // secondary axis: no grade cap, owner 2026-11-09).
        {"temp_min_C", D::Lower, 0.0, 0.0, false, false, nullptr},
        {"temp_max_C", D::Higher, 0.0, 0.0, false, false, nullptr},
    };
    // An IGBT's ratings Vces / Ic are critical_ratings (CrossRef.hpp). The table grades the
    // conduction drop and the junction limit (owner 2026-11-15), on the diode's conventions:
    // Vce(sat) like the diode Vf (lower is better, up to 1.2x warns), Tj max like the diode
    // tj_max (the substitute must reach it, no band). Vce(sat) is compared only when both
    // records state the same collector current (vce_sat_ic); otherwise, neither stating one
    // included, CrossRef.hpp reports it UNVERIFIED (owner 2026-12-03, ABT #2611).
    // Rth(j-c) (owner 2026-11-21, A9): lower is better, up to 1.25x warns, beyond FAILs;
    // stated by one record only -> UNVERIFIED with a note, no cap (CrossRef.hpp).
    static const std::vector<ParamSpec> kIgbt = {
        {"vce_sat", D::Lower, 1.2, std::nullopt, false, false, nullptr},
        {"tj_max", D::Higher, 0.0, 0.0, false, false, nullptr},
        {"rth_jc", D::Lower, 1.25, std::nullopt, false, false, nullptr},
        // Turn-off energy Eoff (owner 2026-12-05, ABT #2958): lower or equal passes, ANY higher
        // value WARNs (no FAIL band: an infinite ceiling), the switching loss it adds is the
        // application's to weigh. Stated by one record only -> UNVERIFIED with a note naming
        // the stated value, no cap (CrossRef.hpp). SAS states no test conditions (Vce, Ic, Rg,
        // Tj) for electrical.turnOffEnergy, so none can differ; the two figures are compared
        // as stated.
        {"eoff", D::Lower, std::numeric_limits<double>::infinity(), std::nullopt, false, false,
         nullptr},
        // The short-circuit withstand time (ABT #3285; rule R1, 2026-12-08): longer or equal
        // passes, ANY shorter one WARNs (a zero floor: no FAIL band; it is not one of the IGBT's
        // primary limits), named in a note with both times. Stated by one record only ->
        // UNVERIFIED with a note; by neither -> no row (CrossRef.hpp). SAS states no test
        // conditions (Vce, Vge, Tj) for it; the two times are compared as stated.
        {"short_circuit_time", D::Higher, 0.0, std::nullopt, false, false, nullptr},
        // The gate-emitter voltage rating, the total gate charge and the turn-on energy Eon
        // (ABT #4011; rule R1, 2026-12-08), on the Eoff / tsc pattern: ANY worse value WARNs (a
        // zero floor / an infinite ceiling, no FAIL band: none is one of the IGBT's primary
        // limits) with a note naming both. Stated by one record only -> UNVERIFIED with a note,
        // by neither -> no row (CrossRef.hpp). SAS states no test conditions for Qg (Vge, Ic,
        // Vce) or Eon (Vce, Ic, Rg, Tj), so they are compared as stated.
        {"gate_voltage_max", D::Higher, 0.0, std::nullopt, false, false, nullptr},
        {"qg", D::Lower, std::numeric_limits<double>::infinity(), std::nullopt, false, false,
         nullptr},
        {"eon", D::Lower, std::numeric_limits<double>::infinity(), std::nullopt, false, false,
         nullptr},
    };
    // A BJT (owner 2026-11-15), on the IGBT / MOSFET pattern: Vceo / Ic are critical_ratings
    // (CrossRef.hpp); the polarity is an identity like the MOSFET channel (an NPN is never a
    // PNP's substitute); the guaranteed minimum gain warns down to 0.7x, fT too (the GBW
    // band), the power rating down to 0.9x; Vce(sat) and Tj max as for the IGBT (Vce(sat)
    // compared only on a common stated collector current, CrossRef.hpp).
    static const std::vector<ParamSpec> kBjt = {
        {"polarity", D::ExactMatch, 0.0, std::nullopt, false, false, nullptr},
        {"hfe_min", D::Higher, 0.7, std::nullopt, false, false, nullptr},
        {"transition_frequency", D::Higher, 0.7, std::nullopt, false, false, nullptr},
        // Compared only when both records state the same power basis (ABT #3739, CrossRef.hpp).
        {"power_dissipation", D::Higher, 0.9, std::nullopt, false, false, nullptr},
        {"vce_sat", D::Lower, 1.2, std::nullopt, false, false, nullptr},
        {"tj_max", D::Higher, 0.0, 0.0, false, false, nullptr},
        // The collector-base voltage rating V_CBO (ABT #3093; rule R1, 2026-12-08): higher or
        // equal passes, ANY lower value WARNs (a zero floor: no FAIL band; V_CBO is not one of
        // the BJT's primary limits, Vceo is), named in a note with both ratings. Stated by one
        // record only -> UNVERIFIED with a note; by neither -> no row (CrossRef.hpp).
        {"vcbo", D::Higher, 0.0, std::nullopt, false, false, nullptr},
        // A pre-biased transistor's absolute maximum input voltages, forward and reverse (ABT
        // #4026; rule R1, 2026-12-08), as V_CBO: any lower value WARNs, never FAILs (the drive
        // level that decides it is the board's, not on either record). Stated by one record only
        // -> UNVERIFIED with a note; by neither, or against a plain BJT -> no row.
        {"input_voltage_max", D::Higher, 0.0, std::nullopt, false, false, nullptr},
        {"input_reverse_voltage_max", D::Higher, 0.0, std::nullopt, false, false, nullptr},
        // The total power of a dual's package (ABT #3652; rule R1), as V_CBO: any lower value
        // WARNs. The per-transistor power_dissipation above keeps its own band.
        {"package_power_dissipation", D::Higher, 0.0, std::nullopt, false, false, nullptr},
        // The stated maximum DC current gain, the gain group's upper bound (ABT #3187; rule R1,
        // 2026-12-08). Natural direction: a maximum, so lower or equal passes (the substitute's
        // gain stays inside the original's upper bound) and ANY higher value WARNs (an infinite
        // ceiling: no FAIL band), named in a note with both bounds. Compared on the hFE basis
        // (hfe_ic) like hfe_min. Stated by one record only -> UNVERIFIED with a note; by neither
        // -> no row (CrossRef.hpp).
        {"hfe_max", D::Lower, std::numeric_limits<double>::infinity(), std::nullopt, false,
         false, nullptr},
    };
    static const std::vector<ParamSpec> kCapacitor = {
        {"esr", D::Lower, 1.5, std::nullopt, false, true, nullptr},
        {"ripple_current", D::Higher, 0.9, std::nullopt, false, true, nullptr},
        {"technology", D::ClassMatch, 0.0, std::nullopt, false, false, &dielectric_rank()},
        {"dielectric_code", D::ClassMatch, 0.0, std::nullopt, false, false, &dielectric_rank()},
        {"temp_max_C", D::Higher, 0.0, 5.0, false, false, nullptr},
        // The minimum operating temperature (CAS thermal.temperature.minimum; ABT #3216:
        // RAVV5470M4EEH0002U, -40 degC, took MAL214297805E3, whose record states no minimum,
        // with no row and no word). A higher minimum keeps the FAIL the operating-range block
        // always gave it (no band, as every other family's temp_min_C); one side unstated is
        // UNVERIFIED with a note (CrossRef.hpp), no demotion, no cap; neither side, no row.
        {"temp_min_C", D::Lower, 0.0, 0.0, false, false, nullptr},
        {"tolerance_pct", D::Lower, 2.0, std::nullopt, false, false, nullptr},
        // The dissipation factor, tan delta (CAS electrical.dissipationFactor, a fraction; ABT
        // #3217: RAVV5470M4EEH0002U, 0.10, took EDH476M063A9MAA, 0.18 at 120 Hz, with no word).
        // Lower or equal passes, ANY higher value WARNs (no FAIL band: a secondary loss axis,
        // the IGBT Eoff precedent). Compared on the ESR's frequency basis (CrossRef.hpp). One
        // side unstated -> UNVERIFIED with a note, no demotion, no cap; neither side, no row.
        {"dissipation_factor", D::Lower, std::numeric_limits<double>::infinity(), std::nullopt,
         false, false, nullptr},
        // The rated endurance (CAS lifetime.lifetimeEndurance, h; ABT #2676: Cornell Dubilier
        // 381EL681M250A032, 7000 h, took Vishay 259 PHM-SI, 3000 h, as 'equivalent'). The
        // rating band (ripple current, IFSM): equal or higher passes, down to 90 % warns, lower
        // FAILs, counted as a regression. Compared only on a common basis, the rated (upper
        // category) temperature: both state the same temperature or neither states one;
        // otherwise UNVERIFIED with a note (CrossRef.hpp). One side unstated -> UNVERIFIED and
        // noted, no demotion, no cap.
        {"endurance_h", D::Higher, 0.9, std::nullopt, false, false, nullptr},
    };
    static const std::vector<ParamSpec> kMosfet = {
        {"rds_on", D::Lower, 1.5, std::nullopt, false, false, nullptr},
        {"qg", D::Lower, 2.0, std::nullopt, false, false, nullptr},
        {"coss", D::Lower, 2.0, std::nullopt, false, false, nullptr},
        {"vgs_threshold_max", D::Lower, 2.0, std::nullopt, false, false, nullptr},
        // A P-channel part is not a substitute for an N-channel one, whatever its ratings
        // (the ratings are magnitudes for both). Identity, so a mismatch rejects.
        {"channel", D::ExactMatch, 0.0, std::nullopt, false, false, nullptr},
        // Maximum junction temperature (ABT #2679: NTMFS5C628NL, rated to 150 degC, took the
        // 175 degC IQE022N06LM5CG as minor_review with no word about it). The diode / IGBT / BJT
        // rule: the substitute must reach the original's Tj max with NO band (abs_tol 0) — the
        // design's thermal margin was computed against it. Lower = FAIL, absent = UNVERIFIED
        // (CrossRef.hpp names both temperatures, or the gap, in a note).
        {"tj_max", D::Higher, 0.0, 0.0, false, false, nullptr},
        // Continuous power-dissipation rating (ABT #2845: TK9Q65W, 80 W IPAK, took 7.1 W SOT-223
        // IPN70R450P7S as 'upgrade'; no row carried the rating). The diode / BJT power-rating
        // rule: equal or higher passes, down to 90 % warns, lower FAILs, counted as a
        // regression. A secondary axis like the BJT's: one side unstated -> UNVERIFIED and
        // noted (CrossRef.hpp), no demotion, no cap.
        {"power_dissipation", D::Higher, 0.9, std::nullopt, false, false, nullptr},
        // Junction-to-case thermal resistance (ABT #3069: IXFT86N30T, 0.145 K/W, took
        // IPDQ60R025CFD7 at 0.28 K/W with no row and no word; ABT #3190). A secondary axis
        // (lead rule R1, 2026-12-08): lower or equal passes, ANY higher value WARNs (no FAIL
        // band: an infinite ceiling, the IGBT Eoff form), stated by one record only ->
        // UNVERIFIED; both with a note naming the stated values, no cap (CrossRef.hpp).
        {"rth_jc", D::Lower, std::numeric_limits<double>::infinity(), std::nullopt, false, false,
         nullptr},
        // Body-diode reverse recovery charge / time (ABT #3133 / #3250: fast-body-diode
        // originals took standard-diode substitutes with no word). The same R1 form: lower or
        // equal passes, ANY higher value WARNs, one side stated -> UNVERIFIED, each with a note
        // naming the values (CrossRef.hpp). The records state no recovery test conditions
        // (di/dt, If, Vr), so the figures are compared as stated and the note says so.
        {"qrr", D::Lower, std::numeric_limits<double>::infinity(), std::nullopt, false, false,
         nullptr},
        {"trr", D::Lower, std::numeric_limits<double>::infinity(), std::nullopt, false, false,
         nullptr},
    };
    static const std::vector<ParamSpec> kDiode = {
        {"vf", D::Lower, 1.2, std::nullopt, false, false, nullptr},
        {"qrr", D::Lower, 2.0, std::nullopt, false, false, nullptr},
        {"trr", D::Lower, 2.0, std::nullopt, false, false, nullptr},
        // The breakdown-voltage grade: how wide a window the part guarantees around
        // its marked voltage. Same treatment as the resistor and capacitor tolerances
        // — tighter or equal passes, up to 2x warns, looser than that is a regression
        // — because for a zener the window is what the circuit is designed around, and
        // the nominal compare (Vrrm) cannot see it. Not exclude_missing_sub: a
        // candidate whose record omits the band is UNKNOWN, and the honest report of
        // an unknown is UNVERIFIED, not a penalty for the vendor's silence (ABT #488).
        {"vz_tolerance_pct", D::Lower, 2.0, std::nullopt, false, false, nullptr},
        // Continuous power-dissipation rating (Qarlos 2026-11-08: a 0.3 W zener came back
        // drop_in for a 0.5 W one). Equal-or-higher passes, down to 90 % warns, lower
        // fails — the resistor power-rating rule. An absent value is UNVERIFIED.
        {"power_dissipation", D::Higher, 0.9, std::nullopt, false, false, nullptr},
        // Maximum junction temperature (Qarlos 2026-11-09, seeds 20575296 / 20889483: a
        // 125 degC Bourns Schottky took a 175 / 150 degC Vishay / onsemi part clean, one even
        // 'upgrade'). The substitute must reach the original's Tj max with NO band (abs_tol
        // 0): the design's thermal margin was computed against it. Lower = FAIL, absent =
        // UNVERIFIED (CrossRef.hpp names both temperatures, or the gap, in a note).
        {"tj_max", D::Higher, 0.0, 0.0, false, false, nullptr},
        // Non-repetitive peak forward surge current I_FSM (owner 2026-11-29, ABT #2609: Central
        // CMSH1-20M, 30 A, took onsemi NSR1020MW2T1G, 5 A, as an 'upgrade'). The current rating
        // band (If(AV), Pd): equal or higher passes, down to 90 % warns, lower FAILs, counted as a
        // regression. SAS states no waveform / duration for it, so two stated values are compared
        // as stated. One side unstated -> UNVERIFIED and noted (CrossRef.hpp), no demotion, no cap.
        {"surge_current", D::Higher, 0.9, std::nullopt, false, false, nullptr},
        // The IEC 61000-4-2 contact and air discharge withstand ratings (SAS
        // electrical.esdVoltageContact / esdVoltageAir; ABT #2855: Littelfuse AQ3400-02UTG,
        // 30 kV / 30 kV, took substitutes with no word about it). Ratings on the rating band
        // (IFSM, Pd): equal or higher passes, down to 90 % warns, lower FAILs, counted as a
        // regression. Both are stated to the one standard, so two stated values compare as
        // stated. A secondary axis: one side unstated -> UNVERIFIED and noted (CrossRef.hpp),
        // no demotion, no cap.
        {"esd_voltage_contact", D::Higher, 0.9, std::nullopt, false, false, nullptr},
        {"esd_voltage_air", D::Higher, 0.9, std::nullopt, false, false, nullptr},
        // Reverse leakage current Ir (SAS electrical.reverseLeakageCurrent; ABT #3166: ROHM
        // RBR2LB40CTBR1, 100 uA, took Panjit SR34, 200 uA, as a drop_in with no word about it;
        // 26,143 of 57,864 live diode records state it). Lead 2026-12-08 (R1, a dropped field
        // the catalogue states): lower or equal passes, ANY higher value WARNs (no FAIL band:
        // an infinite ceiling, as the IGBT Eoff) — a secondary axis, not a primary limit. SAS
        // states no reverse voltage or temperature for it, so two stated values are compared
        // as stated and the note says to confirm the basis. One side unstated -> UNVERIFIED
        // with a note (CrossRef.hpp), no demotion, no cap; neither side -> no row.
        {"reverse_leakage", D::Lower, std::numeric_limits<double>::infinity(), std::nullopt, false,
         false, nullptr},
    };
    static const std::vector<ParamSpec> kResistor = {
        {"power_rating", D::Higher, 0.9, std::nullopt, false, false, nullptr},
        {"tolerance_pct", D::Lower, 2.0, std::nullopt, false, false, nullptr},
        {"tcr", D::Lower, 2.0, std::nullopt, true, false, nullptr},
        // Operating range (Qarlos 2026-11-08: RNC55K1472FSB14, rated to 175 degC, took
        // 155 degC metal films as a clean pass). The substitute must cover the original's
        // range at both ends with NO warn band (abs_tol 0): a resistor that stops at 155 degC
        // is not rated at 160 degC however close the numbers look. Absent -> UNVERIFIED.
        {"temp_min_C", D::Lower, 0.0, 0.0, false, false, nullptr},
        {"temp_max_C", D::Higher, 0.0, 0.0, false, false, nullptr},
        // Maximum continuous working voltage (Qarlos r10 seed 23612437 / r8 seed 22565147: an
        // 800 V KOA HV73V and a 500 V CMF60 took substitutes with no voltage verdict, the row
        // never carried the rating). The band of the resistor power rating and the connector
        // rated voltage: equal or higher passes, down to 90 % warns, lower FAILs. Absent ->
        // UNVERIFIED and noted (CrossRef.hpp), no cap.
        {"max_voltage_V", D::Higher, 0.9, std::nullopt, false, false, nullptr},
        // Maximum overload (short-pulse) voltage, RAS electrical.maxOverloadVoltage (ABT #3737,
        // Qarlos r48 #63). Compared as stated, beside the working-voltage rule of max_voltage_V
        // (which stays): the same band, equal or higher passes, down to 90 % warns, lower
        // FAILs. One side only -> UNVERIFIED with a note (CrossRef.hpp), no demotion, no cap;
        // neither side -> no row.
        {"max_overload_voltage_V", D::Higher, 0.9, std::nullopt, false, false, nullptr},
    };
    static const std::vector<ParamSpec> kMagnetic = {
        {"saturation_current", D::Higher, 0.9, std::nullopt, false, true, nullptr},
        {"dcr", D::Lower, 1.3, std::nullopt, false, false, nullptr},
        {"rated_current", D::Higher, 0.9, std::nullopt, false, false, nullptr},
        // Operating range (Qarlos 2026-11-09, seed 20680025: XT26008-T-K, rated -55..200 degC,
        // took 125 degC chip inductors with no caveat). The resistor rule: the substitute must
        // cover the original's range at both ends with NO warn band (abs_tol 0) — a lower
        // maximum or a warmer minimum is a FAIL. Absent -> UNVERIFIED and noted (a secondary
        // axis: no grade cap, owner 2026-11-09).
        {"temp_min_C", D::Lower, 0.0, 0.0, false, false, nullptr},
        {"temp_max_C", D::Higher, 0.0, 0.0, false, false, nullptr},
        // Self-resonant frequency (Qarlos 2026-11-09, seed 21098941: AIML-0402HP-R20K-T, SRF
        // 200 MHz, graded drop_in for a 900 MHz MHQ1005PR20GTD25 — the magnetic table had no
        // SRF entry, so the 4.5x drop was never compared). Above its SRF the part is a
        // capacitor, and well below it the inductance already departs from its nominal, so a
        // substitute resonating well below the original is a downgrade at the working
        // frequency. Band: the chip bead's existing SRF spec (below), the one SRF rule Kelvin
        // already had — at or above the original's passes, down to 0.8x warns, below 0.8x
        // FAILs. A higher SRF is never a regression.
        // Pass band (owner, 2026-11-12, Qarlos bench 20470567: 2.00 vs 2.01 MHz warned): down
        // to 0.95x of the original still PASSES — a few percent is datasheet rounding of a
        // typical figure, not a regression. 0.8x-0.95x warns, below 0.8x fails.
        // One side unstated -> UNVERIFIED, uncapped: most power-inductor records state none.
        {"srf", D::Higher, 0.8, std::nullopt, false, false, nullptr, 0.95},
    };
    static const std::vector<ParamSpec> kChipBead = {
        // exclude_missing_sub: impedance IS what a bead is. A candidate with no
        // impedance data cannot be verified as a substitute for one, so its
        // absence is disqualifying rather than passing silently — otherwise a
        // part with no curve at all accrues no penalty and outranks genuinely
        // curve-matched parts, which is exactly the "missing data ranks best"
        // pathology.
        // pass_factor 0.85 matches the bead's primary-value rule (within 15 % IS
        // the same bead); below that it warns, below 80 % it fails.
        {"impedance_100mhz", D::Higher, 0.8, std::nullopt, false, true, nullptr, 0.85},
        // Peak |Z| and — critically — the frequency it occurs at. Two beads with
        // the same Z@100MHz can peak several-fold apart in height and in
        // frequency, which is what decides whether the part suppresses the noise
        // actually present. The peak FREQUENCY is a shape parameter, so a shift
        // in either direction matters: ExactMatch with a 30% band, wide enough
        // to tolerate curve-sampling differences and narrow enough to separate
        // parts that work in genuinely different bands.
        // Also exclude-if-missing: peak |Z| and its frequency are the curve. A
        // candidate carrying neither the 100 MHz value NOR a curve takes both
        // penalties and therefore sorts below one that carries the curve and
        // matches it — otherwise the part we know least about wins on having
        // accrued the fewest penalties.
        {"impedance_peak", D::Higher, 0.8, std::nullopt, false, true, nullptr},
        {"impedance_peak_freq", D::ExactMatch, 0.3, std::nullopt, false, false, nullptr},
        {"srf", D::Higher, 0.8, std::nullopt, false, false, nullptr},
        {"dcr", D::Lower, 1.3, std::nullopt, false, false, nullptr},
        {"rated_current", D::Higher, 0.9, std::nullopt, false, false, nullptr},
        // Qualification grade: not a table row. The bead's "automotive" ClassMatch entry (ABT
        // #884) read a key no magnetic row carried, so it never fired; a magnetic record states
        // the grade only as MAS part.automotive, which the magnetic automotive gate in
        // score_candidate compares (owner 2026-12-08, ABT #3199).
        // Operating range: the magnetic table's rule (above), because a bead or a signal CMC
        // is a part of the same magnetic catalogue ranked by its impedance instead of its
        // inductance. MFBA3V1608K-471-R (-55..150 degC) took MMZ1608Y471BTA00 (to 125 degC)
        // as 'upgrade' with nothing said: the bead table carried no temperature at all
        // (Qarlos r9 seed 23088792). A lower maximum or a warmer minimum is a FAIL; absent
        // -> UNVERIFIED and noted (secondary axis: no grade cap, owner 2026-11-09).
        {"temp_min_C", D::Lower, 0.0, 0.0, false, false, nullptr},
        {"temp_max_C", D::Higher, 0.0, 0.0, false, false, nullptr},
    };
    static const std::vector<ParamSpec> kConnector = {
        {"family", D::ExactMatch, 0.0, std::nullopt, false, true, &connector_family_rank()},
        {"positions", D::ExactMatch, 0.0, std::nullopt, false, true, nullptr},
        {"polarity", D::ExactMatch, 0.0, std::nullopt, false, false, nullptr},
        {"pitch_mm", D::ExactMatch, 0.02, std::nullopt, false, false, nullptr},
        {"interface_standard", D::ExactMatch, 0.0, std::nullopt, false, false, nullptr},
        // Family-variant identities (owner 2026-11-12, "Identity when stated"): the
        // structured CONAS familyFpcFfc.actuatorType and familyCircular.couplingType /
        // .coding / .shellSize, judged exactly like interface_standard — a stated
        // difference rejects (is_hard_param), one side only is UNVERIFIED (noted in
        // CrossRef.hpp, no cap), neither side is not compared. Coupling is checked before
        // shell size: in the catalogue a threaded and a bayonet circular never share a
        // shell code, so with shell size first the coupling difference would never be named.
        {"actuator_type", D::ExactMatch, 0.0, std::nullopt, false, false, nullptr},
        {"coupling_type", D::ExactMatch, 0.0, std::nullopt, false, false, nullptr},
        {"coding", D::ExactMatch, 0.0, std::nullopt, false, false, nullptr},
        {"shell_size", D::ExactMatch, 0.0, std::nullopt, false, false, nullptr},
        // No "mounting" key: the board attach is decided by the shared mount gate
        // (compare_mount in CrossRefDimensions.hpp), the one mount comparison every
        // family goes through — a second copy here pushed two verdicts and two notes.
        {"rated_current_A", D::Higher, 0.9, std::nullopt, false, true, nullptr},
        {"rated_voltage_V", D::Higher, 0.9, std::nullopt, false, false, nullptr},
        // The original's operating range must be covered at both ends with NO band (owner
        // 2026-11-14; was a 15 degC WARN band): any shortfall is a FAIL, as in the other
        // families (Qarlos r28: ABM13N-48.0000MHZ-8-D1X-T5, -40 degC, took 830108049101,
        // -30 degC, as a WARN).
        {"temp_min_C", D::Lower, 0.0, 0.0, false, false, nullptr},
        {"temp_max_C", D::Higher, 0.0, 0.0, false, false, nullptr},
        // Identity, not equal-or-better: the finish on the separable surface is a
        // compatibility property of the PAIR, so a change is a change in both directions
        // — a tin substitute cannot be mated to the gold counterpart the original was
        // chosen for, and a gold one cannot be mated to a tin counterpart either.
        {"contact_plating", D::ExactMatch, 0.0, std::nullopt, false, false, nullptr},
        {"termination", D::ExactMatch, 0.0, std::nullopt, false, false, nullptr},
        {"mating_cycles", D::Higher, 0.5, std::nullopt, false, false, nullptr},
        {"contact_resistance", D::Lower, 2.0, std::nullopt, false, false, nullptr},
        // The dielectric withstanding (proof) voltage between contacts (CONAS
        // electrical.dielectricWithstandingVoltage, V; ABT #3085). Higher is better; a lower one
        // is a WARN at any depth (tol_factor 0: no FAIL floor), never a FAIL: it is not the
        // working-voltage rating the family already fails on (lead decision 2026-12-08, R1).
        // One side only is UNVERIFIED with a note (CrossRef.hpp), no cap.
        {"dielectric_withstanding_V", D::Higher, 0.0, std::nullopt, false, false, nullptr},
    };
    // No "package" row (owner 2026-11-15): the package fit is the shared footprint / mount
    // gate on the case code, as for every semiconductor; an exact string match failed
    // "SOIC" against "SOIC-8".
    static const std::vector<ParamSpec> kAnalog = {
        {"subtype", D::ExactMatch, 0.0, std::nullopt, false, true, nullptr},
        {"channels", D::ExactMatch, 0.0, std::nullopt, false, true, nullptr},
        // A digital isolator's channels per direction (AAS digitalIsolator
        // electrical.forwardChannels / reverseChannels; owner 2026-11-21, B4): each an identity
        // compared on its own — a 3/1 isolator is not a 2/2 one, though both have 4 channels.
        // Hard keys (is_hard_param): both stated and different rejects; the substitute not
        // stating one the original states rejects as unverifiable (exclude_missing_sub, like
        // the channel count). Only isolator records state them.
        {"forward_channels", D::ExactMatch, 0.0, std::nullopt, false, true, nullptr},
        {"reverse_channels", D::ExactMatch, 0.0, std::nullopt, false, true, nullptr},
        // An ADC's conversion architecture (AAS adc electrical.architecture: SAR / deltaSigma /
        // pipeline / flash / dualSlope / folding) is an identity (Qarlos 2026-11-20): a 65 MSPS
        // pipeline AD9228 for a SAR MAX1305 has a different latency, input structure and
        // clocking, and a delta-sigma converter (AD7150, a capacitance-to-digital converter its
        // record files as an adc) is no drop-in for a pipeline one. A hard key: both stated and
        // different rejects; one side unstated is UNVERIFIED, noted and capped below drop_in
        // (CrossRef.hpp). Compared for ADC originals only — on the other analog subtypes the
        // field is stated for a few special cases (zeroDrift / currentFeedback op-amps) and its
        // absence there says nothing.
        {"architecture", D::ExactMatch, 0.0, std::nullopt, false, false, nullptr},
        // A switch's pole/throw arrangement (AAS analogSwitch electrical.switchConfiguration:
        // SPST-NO / SPST-NC / SPDT / DPDT ...) and a multiplexer's ratio (multiplexer
        // electrical.multiplexerConfiguration: 8:1 / 4:1 x2 / Crosspoint/exchange ...) are
        // identities, like the ADC architecture above (Qarlos r32-33): an SPST-NC switch is open
        // where an SPST-NO one is closed for the same logic level, an SPDT has a second throw
        // and another pinout, and a 16:1 mux is no substitute for a 16x16 crosspoint (ADG1402 ->
        // TMUX9832, ADG788 -> TMUX5411, LMH6586 -> DG406 were drop_in). A hard key: both stated
        // and different rejects; one side unstated is UNVERIFIED, noted and capped below drop_in
        // (CrossRef.hpp). Compared for analogSwitch / multiplexer originals only.
        {"configuration", D::ExactMatch, 0.0, std::nullopt, false, false, nullptr},
        {"supply_min_V", D::Lower, 0.0, 0.3, false, false, nullptr},
        {"supply_max_V", D::Higher, 0.9, std::nullopt, false, false, nullptr},
        {"gbw", D::Higher, 0.7, std::nullopt, false, false, nullptr},
        {"slew_rate", D::Higher, 0.7, std::nullopt, false, false, nullptr},
        {"input_offset_voltage", D::Lower, 2.0, std::nullopt, true, false, nullptr},
        {"offset_drift", D::Lower, 2.0, std::nullopt, true, false, nullptr},
        {"input_bias_current", D::Lower, 10.0, std::nullopt, true, false, nullptr},
        {"cmrr_db", D::Higher, 0.0, 6.0, false, false, nullptr},
        {"quiescent_current", D::Lower, 3.0, std::nullopt, false, false, nullptr},
        {"rail_to_rail_input", D::ClassMatch, 0.0, std::nullopt, false, false, &yes_no_rank()},
        {"rail_to_rail_output", D::ClassMatch, 0.0, std::nullopt, false, false, &yes_no_rank()},
        {"propagation_delay", D::Lower, 2.0, std::nullopt, false, false, nullptr},
        {"output_stage", D::ExactMatch, 0.0, std::nullopt, false, false, nullptr},
        {"resolution", D::Higher, 1.0, std::nullopt, false, false, nullptr},
        {"sample_rate", D::Higher, 0.9, std::nullopt, false, false, nullptr},
        // A digital isolator's maximum data rate per channel (AAS electrical.maximumDataRate,
        // bit/s; ABT #2933: ISOW7741DFMR, 100 Mbit/s, came back 'equivalent' for TD541S-41H5,
        // 150 Mbit/s). A rate the part must keep up with, so the table's rate rule, the
        // sample rate's above: equal or higher passes, down to 0.9x warns, below FAILs. Only
        // isolator records state it.
        {"data_rate", D::Higher, 0.9, std::nullopt, false, false, nullptr},
        // A switch / multiplexer's on-resistance (owner 2026-11-15): lower is better, the
        // MOSFET Rds(on) band (up to 1.5x warns, beyond FAILs).
        {"on_resistance", D::Lower, 1.5, std::nullopt, false, false, nullptr},
        // A switch / multiplexer's -3 dB on-path bandwidth (AAS electrical.bandwidth, Hz; ABT
        // #2977): the table's bandwidth rule, the GBW's above — equal or higher passes, down to
        // 0.7x warns, below FAILs. Compared for an analogSwitch / multiplexer original only
        // (CrossRef.hpp); on the few amplifiers stating it, it is carried, not compared.
        {"bandwidth", D::Higher, 0.7, std::nullopt, false, false, nullptr},
        // An instrumentation amplifier's specified gain range (owner 2026-11-21, B5; Qarlos
        // INA126, 5-10000 V/V, offered AD627, 5-1000, and LT1101, 10-100, as drop-in): the
        // substitute must COVER the original's range, so its minimum gain may be no higher and
        // its maximum no lower, with no band (the operating-range rule) — a shortfall is a FAIL
        // (major_review); stated by one record only it is UNVERIFIED and capped at
        // minor_review (analog_primary_axis, B2 style).
        {"gain_min", D::Lower, 0.0, 0.0, false, false, nullptr},
        {"gain_max", D::Higher, 0.0, 0.0, false, false, nullptr},
        // A digital isolator's electricals (owner 2026-11-21, B7), so a verified isolator can
        // reach drop_in; compared for a digital-isolator original only (CrossRef.hpp).
        // The withstand isolation voltage (V RMS, UL 1577 / IEC 60747-17) is a minimum rating
        // with no band: a lower one is a FAIL (a safety certification level, not a margin).
        // Different test durations make the two figures incomparable: UNVERIFIED (CrossRef.hpp).
        {"isolation_voltage_V", D::Higher, 0.0, 0.0, false, false, nullptr},
        // The operating range: the resistor / magnetic rule, both ends covered with NO band;
        // compared for every analog subtype (owner 2026-11-21, B11), one-sided UNVERIFIED with a
        // note and no cap. It lifts the B1 cap for an isolator original only (CrossRef.hpp).
        {"temp_min_C", D::Lower, 0.0, 0.0, false, false, nullptr},
        {"temp_max_C", D::Higher, 0.0, 0.0, false, false, nullptr},
        // A difference amplifier's fixed on-chip gain (AAS differenceAmplifier electrical.gain,
        // V/V; owner 2026-11-21, B12): an exact identity — a G = 1 part is no substitute for a
        // G = 0.2 one, the resistor ratio is inside the package. Equal within the representation
        // epsilon only. A hard key (is_hard_param): both stated and different rejects; stated by
        // one record only it is UNVERIFIED, noted and capped at minor_review
        // (analog_primary_axis). Compared for a difference-amplifier original only.
        {"fixed_gain", D::ExactMatch, kRepresentationEpsilon, std::nullopt, false, false, nullptr},
        // A converter's signal-to-noise ratio (AAS electrical.dynamics.signalToNoiseRatio, dB;
        // ABT #2660: ADS8684, 92 dB, took AD7655, 86 dB, as an 'upgrade' on sample rate alone).
        // The family's dB band (CMRR above): equal or higher passes, up to 6 dB lower warns,
        // more FAILs; a WARN / FAIL counts as a regression. Compared only on a common basis,
        // the input frequency it is specified at: both state the same frequency or neither
        // states one; otherwise UNVERIFIED with a note (CrossRef.hpp). One side unstated ->
        // UNVERIFIED and noted, no demotion, no cap.
        {"snr_db", D::Higher, 0.0, 6.0, false, false, nullptr},
    };
    static const std::vector<ParamSpec> kTimeBase = {
        {"subtype", D::ExactMatch, 0.0, std::nullopt, false, true, nullptr},
        {"technology", D::ExactMatch, 0.0, std::nullopt, false, true, nullptr},
        // The nominal frequency is the part's identity, not a value with a tolerance: a
        // 25.00125 MHz oscillator is a different part from a 25 MHz one, whatever its
        // stability. The old 1e-4 relative band (100 ppm) passed SG-8018CA 25.001250M
        // (+50 ppm) and 24.998700M (-52 ppm) for a 25 MHz ECS-3225SMVQ, and a 14.745 MHz
        // part (-40.7 ppm) for a 14.7456 MHz one, with no note (Qarlos 2026-11-09, seeds
        // 20889483 / 21622586). Equal within the representation epsilon only (1e-9 =
        // 0.001 ppm); a hard key, so a difference rejects, and CrossRef.hpp states both
        // frequencies and the offset in ppm.
        {"frequency", D::ExactMatch, kRepresentationEpsilon, std::nullopt, false, true, nullptr},
        {"load_capacitance_pF", D::ExactMatch, 0.05, std::nullopt, false, false, nullptr},
        {"output_type", D::ExactMatch, 0.0, std::nullopt, false, false, nullptr},
        {"mode", D::ExactMatch, 0.0, std::nullopt, false, false, nullptr},
        // The control pin's function (TDAS electrical.enableFunction: none / outputEnable /
        // standby / triState). Pin 1 of a packaged XO is wired by the board for ONE of
        // them: an output-enable pin keeps the oscillator running and gates the output, a
        // standby pin powers the whole device down (restart costs the start-up time),
        // "none" is no control pin. ISM92-3251BH-25.000 MHZ (outputEnable) took ASFL1
        // (standby) as drop_in (Qarlos 2026-11-09, seed 21832044). A hard identity key like
        // output_type: both stated and different rejects, with a note naming both; stated
        // on one side only is UNVERIFIED, noted, and caps the grade below drop_in
        // (CrossRef.hpp). outputEnable and triState are one function
        // (enable_function_rank): they pass, with no note.
        {"enable_function", D::ExactMatch, 0.0, std::nullopt, false, false,
         &enable_function_rank()},
        // Frequency tolerance and stability (+/- ppm) are the accuracy the design was built
        // around (a UART baud budget, an Ethernet +/-100 ppm link, an RTC's drift): a
        // substitute must be equal or tighter. Looser by any amount is a FAIL, not a
        // warning — the old 2x warn band let a 50 ppm part through for a 25 ppm one.
        // Unstated on the substitute is UNVERIFIED (compare_numeric). Equality is judged
        // within the representation epsilon (49.999999999999996 ppm is 50 ppm).
        {"tolerance_ppm", D::Lower, 1.0, std::nullopt, false, false, nullptr},
        {"stability_ppm", D::Lower, 1.0, std::nullopt, false, false, nullptr},
        {"aging_ppm_y", D::Lower, 2.0, std::nullopt, false, false, nullptr},
        {"esr", D::Lower, 1.5, std::nullopt, false, false, nullptr},
        // A ceramic resonator's maximum resonant impedance (TDAS electrical.resonantImpedance,
        // ohm; ABT #3426): lower or equal passes, ANY higher value WARNs with a note naming both
        // figures (R1: not a primary limit, so an infinite ceiling and no FAIL). Stated by one
        // record only -> UNVERIFIED with a note, no cap; by neither -> no row.
        {"resonant_impedance", D::Lower, std::numeric_limits<double>::infinity(), std::nullopt,
         false, false, nullptr},
        // An oscillator's RMS phase jitter (TDAS electrical.rmsPhaseJitter, s; ABT #3115:
        // AK1BDBR1-156.2500T3, 35 fs, was offered parts the judge read at 300-500 fs, and the
        // field never reached the ranker). Lower or equal passes; ANY higher value WARNs (no FAIL
        // band, an infinite ceiling: it is not a primary limit the family rejects on), with a
        // note naming both figures (CrossRef.hpp). Stated by one record only -> UNVERIFIED with
        // a note, no cap; stated by neither -> no row. TDAS states no integration band, so the
        // two figures are compared as stated.
        {"rms_phase_jitter", D::Lower, std::numeric_limits<double>::infinity(), std::nullopt,
         false, false, nullptr},
        // A controlled oscillator's absolute pull range (TDAS electrical.pullRange, +/- fraction;
        // ABT #3652). The loop that steers it must reach every frequency the original could, so
        // equal or higher passes and ANY lower value WARNs (tol_factor 0: no FAIL floor), with a
        // note naming both figures (CrossRef.hpp). Stated by one record only -> UNVERIFIED with a
        // note, no cap; stated by neither -> no row. The same shape as rms_phase_jitter above.
        {"pull_range", D::Higher, 0.0, std::nullopt, false, false, nullptr},
        // An active oscillator runs from the board's rail, and the board's rail is
        // whatever the ORIGINAL's stated supply range allows: Kelvin cannot see which
        // voltage inside it the design actually uses. So the substitute's range must
        // COVER the original's at both ends, with no tolerance band — a 3.3 V-only XO
        // does not start on a 2.5 V rail, and a 1.8 V-only one is overstressed on it.
        // The analog family's 0.3 V / 10 % warn bands were copied here and let a
        // 2.7 V-minimum part pass as a warning for a 2.5 V original. A shortfall is a
        // FAIL (a different rail is a board change), which CrossRef.hpp turns into a
        // rejection (owner 2026-11-13); an unstated range is UNVERIFIED.
        // Not applied to passive resonators (quartzCrystal / ceramicResonator), which
        // have no supply — CrossRef.hpp skips both keys for them.
        {"supply_min_V", D::Lower, 0.0, 0.0, false, false, nullptr},
        {"supply_max_V", D::Higher, 0.0, 0.0, false, false, nullptr},
        {"current_consumption", D::Lower, 3.0, std::nullopt, false, false, nullptr},
        // The original's operating range must be covered at both ends with NO band (owner
        // 2026-11-14; was a 15 degC WARN band): any shortfall is a FAIL, as in the other
        // families (Qarlos r28: ABM13N-48.0000MHZ-8-D1X-T5, -40 degC, took 830108049101,
        // -30 degC, as a WARN).
        {"temp_min_C", D::Lower, 0.0, 0.0, false, false, nullptr},
        {"temp_max_C", D::Higher, 0.0, 0.0, false, false, nullptr},
        {"package", D::ExactMatch, 0.0, std::nullopt, false, false, nullptr},
    };
    if (category == "capacitor") return kCapacitor;
    if (category == "mosfet") return kMosfet;
    if (category == "diode") return kDiode;
    if (category == "resistor") return kResistor;
    if (category == "magnetic") return kMagnetic;
    if (category == "chipBead") return kChipBead;
    if (category == "connector") return kConnector;
    if (category == "analog") return kAnalog;
    if (category == "timeBase") return kTimeBase;
    if (category == "varistor") return kVaristor;
    if (category == "igbt") return kIgbt;
    if (category == "bjt") return kBjt;
    return kEmpty;
}

// One report per parameter that has data on at least one side.
//
// `missing_required_sub` rides along rather than being folded into the verdict for the
// reason ParamOutcome gives: the verdict vocabulary must not claim a comparison that had
// no substitute-side operand. But a caller that reports verdicts and NOTHING else has no
// way to see the disqualification either, and UNVERIFIED on its own reads as benign — so
// the flag has to reach whoever is deciding, not just whoever is printing.
struct ParamReport {
    std::string key;
    std::string verdict;
    bool missing_required_sub = false;
};

inline std::vector<ParamReport> evaluate_params(const std::string& category,
                                                const nlohmann::json& orig,
                                                const nlohmann::json& sub) {
    std::vector<ParamReport> out;
    for (const ParamSpec& spec : params_for(category)) {
        bool has_data = detail::present(orig, spec.key) || detail::present(sub, spec.key);
        if (spec.key == "saturation_current")  // a multi-point table counts as data too
            has_data = has_data || detail::present(orig, "saturation_points") ||
                       detail::present(sub, "saturation_points");
        if (!has_data) continue;
        const ParamOutcome outcome = compare_param(spec, orig, sub);
        out.push_back({spec.key, outcome.verdict, outcome.missing_required_sub});
    }
    return out;
}

// How a spec key is spelled in a note an engineer reads. Only the keys whose
// bare form reads badly are listed; anything else is the key with its
// underscores opened out (dcr, srf, positions, …).
inline std::string param_label(const std::string& key) {
    static const std::vector<std::pair<std::string, std::string>> kLabels = {
        {"esr", "ESR"},
        {"resonant_impedance", "resonant impedance"},
        {"ripple_current", "RMS ripple current rating"},
        {"saturation_current", "saturation current"},
        {"impedance_100mhz", "impedance at 100 MHz"},
        {"impedance_peak", "peak impedance"},
        {"impedance_peak_freq", "peak impedance frequency"},
        {"impedance_spot", "impedance at the original's rated frequency"},
        {"positions", "position count"},
        {"channels", "channel count"},
        {"rated_current_A", "rated current"},
        {"rated_voltage_V", "rated voltage"},
        {"max_voltage_V", "maximum working voltage"},
        {"max_overload_voltage_V", "maximum overload voltage"},
        {"vz_tolerance_pct", "breakdown-voltage tolerance"},
        {"vce_sat", "collector-emitter saturation voltage"},
        {"rth_jc", "junction-to-case thermal resistance Rth(j-c)"},
        {"eoff", "turn-off energy Eoff"},
        {"short_circuit_time", "short-circuit withstand time"},
        {"gate_voltage_max", "maximum gate-emitter voltage"},  // ABT #4011
        {"eon", "turn-on energy Eon"},                         // ABT #4011
        {"isolated_package", "isolated mounting tab"},         // ABT #3245
        {"isolation_voltage", "tab isolation voltage"},        // ABT #3245
        {"clamp_voltage", "built-in collector-emitter clamp voltage"},  // ABT #3641
        {"hfe_min", "minimum DC current gain (hFE)"},
        {"transition_frequency", "transition frequency (fT)"},
        {"vcbo", "collector-base voltage rating (Vcbo)"},
        {"hfe_max", "maximum DC current gain (hFE max)"},
        {"input_voltage_max", "maximum input voltage"},                  // v34 (ABT #4026)
        {"input_reverse_voltage_max", "maximum reverse input voltage"},  // v34 (ABT #4026)
        {"package_power_dissipation", "package power dissipation rating"},  // v34 (ABT #3652)
        {"max_continuous_dc_voltage", "maximum continuous DC voltage"},
        {"max_continuous_ac_voltage", "maximum continuous AC voltage"},
        {"energy_absorption", "energy rating"},
        {"energy_absorption_2ms", "energy rating (2 ms)"},  // v34 (ABT #4024)
        {"on_resistance", "on-resistance"},
        {"gain_min", "minimum gain"},
        {"gain_max", "maximum gain"},
        {"fixed_gain", "fixed gain"},
        {"isolation_voltage_V", "withstand isolation voltage"},
        {"architecture", "conversion architecture"},
        {"configuration", "switch / multiplexer configuration"},
        {"darlington", "Darlington / single transistor"},
        {"anti_parallel_diode", "built-in anti-parallel diode"},  // R7 (ABT #3089)
        {"application", "application class"},                 // v33 (ABT #3649)
        {"number_of_windings", "winding count"},              // v34 (ABT #4134)
        {"mounting_form", "mounting form"},                   // v34 (ABT #4138)
        {"bias_r1", "built-in base resistor R1"},
        {"bias_r2", "built-in base-emitter resistor R2"},
        {"surge_current", "non-repetitive surge current (IFSM)"},
        {"reverse_leakage", "reverse leakage current (Ir)"},
        {"rectified_output_current", "bridge rectified output current (Io)"},
        {"snr_db", "signal-to-noise ratio (SNR)"},
        {"data_rate", "maximum data rate"},
        {"dielectric_withstanding_V", "dielectric withstanding voltage"},
        {"bandwidth", "-3 dB bandwidth"},
        {"charge_injection", "charge injection"},
        {"default_output_state", "default output state"},
        {"shutdown_pins", "shutdown pins"},
        {"sfdr_db", "spurious-free dynamic range (SFDR)"},
        {"output_enable", "output enable"},
        {"integrated_isolated_power", "integrated isolated power"},
        {"cmti", "common-mode transient immunity (CMTI)"},
        {"output_current", "rated output current"},
        {"integral_nonlinearity", "integral nonlinearity (INL)"},  // v34 (ABT #4065)
        {"digital_interface", "digital interface"},                // v34 (ABT #3145)
        {"surge_isolation_voltage", "surge isolation voltage"},    // v34 (ABT #3652)
        {"creepage_m", "creepage distance"},                       // v34 (ABT #3652)
        {"clearance_m", "clearance distance"},                     // v34 (ABT #3652)
        {"update_rate", "update rate"},                            // v34 (ABT #4108)
        {"settling_time", "settling time"},                        // v34 (ABT #4108)
        {"dac_output_type", "DAC output type"},                    // v34 (ABT #4108)
        {"total_resistance", "end-to-end resistance"},             // v34 (ABT #4107)
        {"wiper_positions", "wiper positions"},                    // v34 (ABT #4107)
        {"resistance_tolerance", "resistance tolerance"},      // v34 (ABT #4107)
        {"temperature_coefficient", "resistance temperature coefficient"},  // v34 (ABT #4107)
        {"potentiometer_configuration", "potentiometer / rheostat configuration"},  // v34 (ABT #4107)
        {"isolation_class", "insulation class"},             // v33 (ABT #4064)
        {"spread_bandwidth", "spread-spectrum modulation"},  // v34 (ABT #4143)
        {"endurance_h", "rated endurance"},
    };
    for (const auto& [k, label] : kLabels)
        if (k == key) return label;
    std::string out = key;
    std::replace(out.begin(), out.end(), '_', ' ');
    return out;
}

}  // namespace kelvin::crossref
