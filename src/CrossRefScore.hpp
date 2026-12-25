// Cross-reference scoring — the deterministic utility-curve engine, ported
// parity-exact from Heaviside's pipeline/scoring.py. Pure math, no data deps, so
// it is header-only and usable identically from the native lib, PyKelvin, and
// the embind WASM build the Kirchhoff GUI loads.
//
// Four comparison modes mirror the engineering direction of every real
// parameter; each yields a CONTINUOUS penalty (0 = ideal) plus a discrete
// verdict (pass/warn/fail/unverified). Everything is computed in log-ratio
// space x = ln(s/o): unit-free, multiplicatively symmetric, naturally
// compressing large ratios. No fabrication — a missing value yields UNVERIFIED,
// never a silent pass.
#pragma once
#include <algorithm>
#include <cmath>
#include <optional>
#include <string>

namespace kelvin::crossref {

enum class Mode { Exact, HigherBetter, LowerBetter, Range };

// Verdict strings match param_check.py / scoring.py exactly (shared vocabulary).
inline constexpr const char* PASS = "pass";
inline constexpr const char* WARN = "warn";
inline constexpr const char* FAIL = "fail";
inline constexpr const char* UNVERIFIED = "unverified";

// ── Curve tuning constants (identical to scoring.py) ────────────────────────
inline constexpr double kKOver = 0.6;   // over-dimensioning weight
inline const double kXOverCap = std::log(8.0);  // penalty freezes past an 8x surplus
inline constexpr double kEdgeEps = 1e-9;
inline constexpr double kKDef = 4.0;    // deficit weight
inline constexpr double kSDef = 3.0;    // deficit steepness
inline constexpr double kKProx = 2.0;   // range proximity weight

struct ScoreResult {
    double penalty = 0.0;          // 0 = ideal; larger = worse
    std::string verdict = PASS;    // pass / warn / fail / unverified
    std::optional<double> ratio;   // substitute / original when both known
};

// Concave, capped over-dimensioning penalty for a log-ratio surplus >= 0.
inline double over_penalty(double surplus) {
    return kKOver * std::sqrt(std::min(surplus, kXOverCap));
}

// Ranking tie-breaker: a rating that EXCEEDS its requirement costs a little,
// with diminishing returns; 0 at-or-under requirement or on missing input.
inline double over_dimensioning_penalty(std::optional<double> required,
                                        std::optional<double> actual, double weight = 1.0) {
    if (!required || !actual || *required <= 0 || *actual <= *required) return 0.0;
    return weight * over_penalty(std::log(*actual / *required));
}

// A surplus of at most 0.5 % of the requirement is rounding (the ABT #3023 rule), not
// over-dimensioning (ABT #4170: 6.55 V against 6.52 V, two power-limited working voltages, cost
// 0.0038, and a part stating no voltage, which pays nothing, was listed first).
inline constexpr double kOverdimRoundingFrac = 0.005;
inline bool rounding_surplus(double required, double actual) {
    return required > 0 && std::fabs(actual - required) <= kOverdimRoundingFrac * required;
}

// HIGHER_BETTER / LOWER_BETTER: surplus side passes (capped over-dim penalty),
// deficit side is a steep exponential, WARN then FAIL past the gate.
// `pass_factor` is the shortfall a directional value may have and still PASS.
// Without it ANY deficit warned: a 600 ohm bead offered for a 618 ohm one — the
// same 600 ohm-class part, 3% apart only because one record stores a measured
// curve point and the other a datasheet nominal — was reported as "deviates on
// value" and dragged the row to `partial`. 1.0 keeps the old behaviour.
inline ScoreResult score_directional(std::optional<double> original,
                                     std::optional<double> substitute, Mode mode,
                                     double warn_factor, double gate_factor,
                                     double pass_factor = 1.0) {
    if (!original && !substitute) return {0.0, UNVERIFIED, std::nullopt};
    if (!substitute) return {0.0, UNVERIFIED, std::nullopt};
    if (!original) return {0.0, UNVERIFIED, std::nullopt};
    double o = *original, s = *substitute;
    if (o <= 0 || s <= 0) {
        bool ok = (mode == Mode::HigherBetter) ? (s >= o) : (s <= o);
        return {0.0, ok ? PASS : FAIL, std::nullopt};
    }
    double ratio = s / o;
    double x = std::log(ratio);
    double surplus = (mode == Mode::HigherBetter) ? x : -x;
    if (surplus >= 0) {
        return {over_penalty(surplus), PASS, ratio};
    }
    double deficit = -surplus;
    double penalty = kKDef * (std::exp(deficit * kSDef) - 1.0);
    double pass_edge = (pass_factor > 0.0 && pass_factor < 1.0) ? std::fabs(std::log(pass_factor))
                                                               : 0.0;
    if (deficit <= pass_edge) {
        // Inside the part's own tolerance band: a real match, still carrying a
        // small penalty so the ranker prefers the closer candidate.
        return {penalty, PASS, ratio};
    }
    double warn_edge = (warn_factor != 0.0) ? std::fabs(std::log(warn_factor)) : 0.0;
    double gate_edge = (gate_factor != 0.0) ? std::fabs(std::log(gate_factor)) : warn_edge;
    std::string verdict = (deficit <= gate_edge) ? WARN : FAIL;
    (void)warn_edge;  // warn/near-limit both render WARN; kept for parity clarity
    return {penalty, verdict, ratio};
}

// RANGE / proximity: closest-to-nominal wins; inside tight = PASS, inside accept
// but off nominal = WARN, outside accept = FAIL (the 330nH-for-1.5µH rejection).
inline ScoreResult score_range(std::optional<double> original, std::optional<double> substitute,
                               double tight_lo, double tight_hi, double accept_lo,
                               double accept_hi) {
    if (!original && !substitute) return {0.0, UNVERIFIED, std::nullopt};
    if (!substitute) return {0.0, UNVERIFIED, std::nullopt};
    if (!original) return {0.0, UNVERIFIED, std::nullopt};
    double o = *original, s = *substitute;
    if (o <= 0 || s <= 0) return {0.0, (s == o) ? PASS : FAIL, std::nullopt};
    double ratio = s / o;
    double x = std::log(ratio);
    double lo_t = std::log(tight_lo), hi_t = std::log(tight_hi);
    double lo_a = std::log(accept_lo), hi_a = std::log(accept_hi);
    double dist_tight = (x < lo_t) ? (lo_t - x) : (x > hi_t ? x - hi_t : 0.0);
    if ((lo_a - kEdgeEps) <= x && x <= (hi_a + kEdgeEps)) {
        double penalty = kKProx * dist_tight;
        return {penalty, (dist_tight <= kEdgeEps) ? PASS : WARN, ratio};
    }
    double dist_accept = (x < lo_a) ? (lo_a - x) : (x - hi_a);
    double penalty = kKProx * dist_tight + kKDef * (std::exp(dist_accept * kSDef) - 1.0);
    return {penalty, FAIL, ratio};
}

//: Weight of |ln(sub/orig)| added to every accepted primary value — about the
//: old Python ranker's |1 - ratio| pull (x primary_weight 4: a 9 % shift ~ 0.38).
inline constexpr double kPrimaryProximity = 1.0;

// ── Primary-value specification per category (mirrors PRIMARY_VALUE_SPECS) ───
struct PrimaryValueSpec {
    Mode mode;
    double tight_lo, tight_hi, accept_lo, accept_hi;  // RANGE windows
    double warn_factor, gate_factor;                  // HIGHER/LOWER thresholds
    // The ORIGINAL's stated tolerance narrows the PASS window (narrow_to_tolerance).
    // Set only where the tolerance IS the value's guarantee.
    bool tolerance_bounds_pass = false;
    // Directional modes only: the shortfall that still PASSes (1.0 = none).
    double pass_factor = 1.0;
};

// A drop-in on VALUE must satisfy two independent things, and the tight window
// above expresses only the first: that the substitute carries the same CATALOGUE
// value (21.0k, 21.3k and 21.5k are three distinct E96 values, however loose the
// part). The second is the original's own guarantee — a 0.25% part promises
// +/-0.25%, so a 0.93% shift is nearly 4x the entire band the board was designed
// around and the two guaranteed windows do not even overlap. A fixed +/-1% band
// silently called that a pass, indistinguishable from an exact-value sibling
// (ABT #497). So the PASS window is the tighter of the two.
//
// It only ever NARROWS: a loose original keeps the catalogue window, because a
// wide tolerance does not make a different catalogue value the same value.
inline void narrow_to_tolerance(PrimaryValueSpec& spec, std::optional<double> tolerance_pct) {
    if (!spec.tolerance_bounds_pass || !tolerance_pct || !(*tolerance_pct > 0)) return;
    const double f = *tolerance_pct / 100.0;
    spec.tight_lo = std::max(spec.tight_lo, 1.0 - f);
    spec.tight_hi = std::min(spec.tight_hi, 1.0 + f);
}

// A two-sided band the record STATES as bounds (magnetics: inductance minimum / maximum),
// percent below / above the nominal — possibly asymmetric. Same rule as narrow_to_tolerance:
// it only ever narrows. A band with a negative side, or with no width at all, is not a band.
inline bool tolerance_band_stated(std::optional<double> minus_pct, std::optional<double> plus_pct) {
    return minus_pct && plus_pct && *minus_pct >= 0 && *minus_pct < 100 && *plus_pct >= 0 &&
           (*minus_pct > 0 || *plus_pct > 0);
}
// Whether `ratio` (substitute / original) lies outside a stated band, with score_range's
// edge slack: a part exactly on 7.056 / 7.2 nH (= -2 %) is inside a +/-2 % band.
inline bool outside_band(double ratio, double minus_pct, double plus_pct) {
    const double x = std::log(ratio);
    return x < std::log(1.0 - minus_pct / 100.0) - kEdgeEps ||
           x > std::log(1.0 + plus_pct / 100.0) + kEdgeEps;
}
inline void narrow_to_band(PrimaryValueSpec& spec, std::optional<double> minus_pct,
                           std::optional<double> plus_pct) {
    if (!spec.tolerance_bounds_pass || !tolerance_band_stated(minus_pct, plus_pct)) return;
    spec.tight_lo = std::max(spec.tight_lo, 1.0 - *minus_pct / 100.0);
    spec.tight_hi = std::min(spec.tight_hi, 1.0 + *plus_pct / 100.0);
}

// Returns the spec + true, or {} + false when the category has no primary-value
// gate (mosfet/diode/connector/analog/timeBase match on other axes).
inline bool primary_value_spec(const std::string& category, PrimaryValueSpec& out) {
    if (category == "resistor") {
        // tolerance-bounded: a resistor's whole function is its value, and the
        // tolerance is exactly the band the circuit was designed to tolerate.
        out = {Mode::Range, 0.99, 1.01, 0.95, 1.05, 0.9, 0.8, true};
        return true;
    }
    if (category == "capacitor") {
        // NOT tolerance-bounded: the asymmetric 0.90-1.50 window is a deliberate
        // oversizing allowance (more bulk C is usually fine), not a restatement
        // of the part's +/-20% marking, so a tolerance must not shrink it.
        out = {Mode::Range, 0.90, 1.50, 0.80, 4.00, 0.9, 0.8};
        return true;
    }
    if (category == "magnetic") {
        // +/-15% tight: inductor tolerance is typically +/-20%, so a 3% shift
        // is well inside the band the board was designed around.
        // Tolerance-bounded (owner 2026-11-13, R1): when the original STATES its
        // inductance band (minimum / maximum), PASS only inside it — a 7.2 nH +/-2 %
        // RF part guarantees +/-2 %, and a 6.2 nH part is not that value. Outside the
        // band but inside the accept window is a WARN. No stated band: +/-15 % stands.
        out = {Mode::Range, 0.85, 1.15, 0.80, 1.25, 0.9, 0.8, true};
        return true;
    }
    if (category == "varistor") {
        // The varistor voltage is the part's function: +/-10% is the standard
        // tolerance of the marking, so within 5% is the same part and 10% the
        // edge of it; a different voltage class clamps at the wrong level.
        out = {Mode::Range, 0.95, 1.05, 0.90, 1.10, 0.9, 0.8, true};
        return true;
    }
    if (category == "chipBead") {
        // pass_factor 0.85: impedance within 15% of the original IS the same
        // bead. Bead impedance is a +/-25% part parameter and the two sides
        // are not even measured the same way (curve sample vs datasheet
        // nominal), so warning below 15% reports our bookkeeping, not the part.
        out = {Mode::HigherBetter, 1.0, 1.0, 1.0, 1.0, 0.8, 0.7, false, 0.85};
        return true;
    }
    return false;
}

// Score the primary electrical value for a category (SI base units). has_spec is
// false when the category has no primary-value gate. `original_tolerance_pct` is
// the ORIGINAL's stated tolerance in percent, which narrows the PASS window for
// the categories whose tolerance bounds it; absent, the category window stands
// (nothing is assumed about a part that states no tolerance).
inline ScoreResult score_primary_value(
    const std::string& category, std::optional<double> original, std::optional<double> substitute,
    bool& has_spec, std::optional<double> original_tolerance_pct = std::nullopt,
    std::optional<double> original_tolerance_plus_pct = std::nullopt) {
    PrimaryValueSpec spec{};
    has_spec = primary_value_spec(category, spec);
    if (!has_spec) return {0.0, UNVERIFIED, std::nullopt};
    if (spec.mode == Mode::Range) {
        // A plus side given: original_tolerance_pct is the MINUS side of a stated
        // (possibly asymmetric) band. Otherwise it is the symmetric +/- tolerance.
        if (original_tolerance_plus_pct)
            narrow_to_band(spec, original_tolerance_pct, original_tolerance_plus_pct);
        else
            narrow_to_tolerance(spec, original_tolerance_pct);
        return score_range(original, substitute, spec.tight_lo, spec.tight_hi, spec.accept_lo,
                           spec.accept_hi);
    }
    return score_directional(original, substitute, spec.mode, spec.warn_factor,
                             spec.gate_factor, spec.pass_factor);
}

}  // namespace kelvin::crossref
