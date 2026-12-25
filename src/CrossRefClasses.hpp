// Component-class equivalence: the rules that decide whether two parts are even
// the same KIND of thing, and what a dielectric code actually promises.
//
// These exist because a parametric match is not a substitution. A 10 uF ceramic
// and a 10 uF tantalum share every catalogue column and are not interchangeable:
// different failure mode, different ESR, different derating, different bias
// behaviour. Industry cross-reference graders (SiliconExpert's A/B/C/D/SF,
// Z2Data's Drop-In A/B/C) gate their top tiers on package+pinout for exactly
// this reason — form-fit-function, not spec similarity.
//
// Everything here is a published standard (EIA RS-198 dielectric codes, IEC
// 60384 family structure) or a documented failure mode, never a guess. A code
// this file cannot decode yields "unknown", and the caller treats unknown as
// unverified rather than as a pass.
#pragma once
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <optional>
#include <regex>
#include <stdexcept>
#include <string>
#include <vector>

namespace kelvin::crossref {

// ── Capacitor construction family ────────────────────────────────────────────
// Distinct dielectric systems with distinct failure modes and derating rules.
// A swap ACROSS families is never like-for-like even at matching C/V.
enum class CapFamily {
    Unknown,
    CeramicClass1,   // C0G/NP0 — no bias derating, no ageing, low loss
    CeramicClass2,   // X7R/X5R/… — bias derating, ageing, piezo noise
    AluminiumWet,    // electrolyte evaporation wear-out, 10 degC life rule
    AluminiumPolymer,// ESR-rise wear-out, much lower ESR, no electrolyte loss
    AluminiumHybrid,
    TantalumMnO2,    // ignition failure mode -> 50% voltage derating convention
    TantalumPolymer, // benign resistive failure -> 70-80% derating
    Film,            // self-healing (metallized) vs not (film/foil)
    Supercapacitor,
    Mica,
};

inline std::string lower_copy(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

inline bool contains(const std::string& hay, const char* needle) {
    return hay.find(needle) != std::string::npos;
}

// Classify from the catalogue's `part.technology` string (the field that carries
// "ceramic-class-2", "aluminum-electrolytic-wet", "tantalum-mno2", …).
inline CapFamily cap_family(const std::string& technology) {
    const std::string t = lower_copy(technology);
    if (t.empty()) return CapFamily::Unknown;
    if (contains(t, "ceramic")) {
        if (contains(t, "class-1") || contains(t, "class1")) return CapFamily::CeramicClass1;
        if (contains(t, "class-2") || contains(t, "class2")) return CapFamily::CeramicClass2;
        return CapFamily::Unknown;  // ceramic of unstated class — do not guess
    }
    if (contains(t, "tantalum")) {
        if (contains(t, "polymer")) return CapFamily::TantalumPolymer;
        if (contains(t, "mno2") || contains(t, "manganese")) return CapFamily::TantalumMnO2;
        return CapFamily::Unknown;
    }
    if (contains(t, "aluminum") || contains(t, "aluminium")) {
        if (contains(t, "polymer")) return CapFamily::AluminiumPolymer;
        if (contains(t, "hybrid")) return CapFamily::AluminiumHybrid;
        if (contains(t, "wet") || contains(t, "electrolytic")) return CapFamily::AluminiumWet;
        return CapFamily::Unknown;
    }
    if (contains(t, "film") || contains(t, "polypropylene") || contains(t, "polyester") ||
        contains(t, "mkp") || contains(t, "mkt"))
        return CapFamily::Film;
    if (contains(t, "supercap") || contains(t, "edlc")) return CapFamily::Supercapacitor;
    if (contains(t, "mica")) return CapFamily::Mica;
    return CapFamily::Unknown;
}

// The construction group, from the technology string alone — coarser than
// cap_family, so it is defined even when the sub-type is not stated.
inline std::string cap_group(const std::string& technology) {
    std::string t;
    for (char c : technology) t += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (t.empty()) return "";
    if (t.find("ceramic") != std::string::npos || t.find("mlcc") != std::string::npos)
        return "ceramic";
    if (t.find("tantalum") != std::string::npos) return "tantalum";
    if (t.find("alumin") != std::string::npos) return "aluminium";
    if (t.find("film") != std::string::npos || t.find("polypropylene") != std::string::npos ||
        t.find("polyester") != std::string::npos)
        return "film";
    if (t.find("supercap") != std::string::npos || t.find("edlc") != std::string::npos)
        return "supercapacitor";
    if (t.find("mica") != std::string::npos) return "mica";
    return "";
}

inline const char* cap_family_name(CapFamily f) {
    switch (f) {
        case CapFamily::CeramicClass1: return "ceramic class 1";
        case CapFamily::CeramicClass2: return "ceramic class 2";
        case CapFamily::AluminiumWet: return "aluminium electrolytic (wet)";
        case CapFamily::AluminiumPolymer: return "aluminium polymer";
        case CapFamily::AluminiumHybrid: return "aluminium hybrid";
        case CapFamily::TantalumMnO2: return "tantalum (MnO2)";
        case CapFamily::TantalumPolymer: return "tantalum (polymer)";
        case CapFamily::Film: return "film";
        case CapFamily::Supercapacitor: return "supercapacitor";
        case CapFamily::Mica: return "mica";
        case CapFamily::Unknown: return "unknown";
    }
    return "unknown";
}

// Why a given cross-family swap is unsafe — surfaced to the user rather than
// just refused, because the reason is the useful part.
inline std::string cap_family_conflict(CapFamily o, CapFamily s) {
    if (o == CapFamily::Unknown || s == CapFamily::Unknown || o == s) return "";
    auto is_tant = [](CapFamily f) {
        return f == CapFamily::TantalumMnO2 || f == CapFamily::TantalumPolymer;
    };
    // The two cathode systems fail differently: MnO2 can ignite under surge and
    // carries a 50%-derating convention; polymer fails benignly and derates to
    // 70-80%. Swapping either way moves a part into a role it was not derated for.
    if (is_tant(o) && is_tant(s))
        return "tantalum cathode system differs (MnO2 vs polymer): different failure mode and "
               "voltage-derating convention";
    if (o == CapFamily::CeramicClass1 && s == CapFamily::CeramicClass2)
        return "class-1 ceramic replaced by class-2: adds DC-bias derating, ageing and "
               "piezoelectric noise the original does not have";
    if (o == CapFamily::CeramicClass2 && s == CapFamily::CeramicClass1)
        return "class-2 ceramic replaced by class-1: stable, but capacitance per volume differs "
               "sharply — confirm the value is genuinely available in this size";
    if (o == CapFamily::AluminiumWet && s == CapFamily::AluminiumPolymer)
        return "wet electrolytic replaced by polymer: far lower ESR removes loop damping, and "
               "wear-out changes from capacitance fade to ESR rise";
    if (o == CapFamily::AluminiumPolymer && s == CapFamily::AluminiumWet)
        return "polymer replaced by wet electrolytic: much higher ESR, likely to miss the ripple "
               "requirement";
    return std::string("different capacitor family (") + cap_family_name(o) + " -> " +
           cap_family_name(s) + "): different failure mode and derating rules";
}

// ── Dielectric code envelope (EIA RS-198) ────────────────────────────────────
// A class-2 code is three symbols: low temperature, high temperature, and the
// maximum capacitance change over that range. Comparing the CODES as strings
// misses that X7R and X5R differ only in upper temperature, and that X7R and X7S
// differ only in tolerance — both are real regressions that a string equality
// check calls "different" without saying how, and a rank table calls "worse"
// without saying on which axis.
// MIL-PRF-39014 / MIL-PRF-55681 characteristic BX: its temperature range, and the capacitance
// change it permits with rated DC voltage applied (+15/-25 %, positive percentages), which no
// EIA class-2 code states (CrossRef.hpp, the dc_bias_change row, ABT #3648).
inline constexpr double kBxTempMinC = -55.0;
inline constexpr double kBxTempMaxC = 125.0;
inline constexpr double kBxBiasRisePct = 15.0;
inline constexpr double kBxBiasFallPct = 25.0;

struct DielectricEnvelope {
    double temp_min_c = 0;
    double temp_max_c = 0;
    double delta_c_pct = 0;  // maximum |dC/C| over the range, percent
    bool class1 = false;     // C0G/NP0: ppm-stable, no bias derating, no ageing
    // The class-2 change as the code states it, each side as a positive percentage: X7R is
    // +15/-15, Y5V +22/-82, X8L +15/-40. delta_c_pct is the larger of the two. A band is wider
    // when EITHER side is: X8L keeps X8R's +15 % and widens the fall from -15 % to -40 %, which
    // went unseen because 'L' was not decoded at all (Qarlos 2026-11-09, seed 20889483:
    // GCJ188L81H392KA01 graded 'pass' for the X8R C0603C392G4HAC7867).
    double delta_up_pct = 0;
    double delta_down_pct = 0;
};

inline std::string dielectric_key(const std::string& code_raw) {
    std::string c;
    for (char ch : code_raw)
        if (!std::isspace(static_cast<unsigned char>(ch)))
            c += static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    return c;
}

// ── Class-1 temperature characteristic (EIA-198 / IEC 60384-8 / JIS C 5101) ──
// A class-1 dielectric is specified by a linear temperature COEFFICIENT and its tolerance, in
// ppm/K, and the coefficient is a design choice, not a quality grade: C0G (0 +/-30) is chosen
// for stability, N750 / U2J (-750) or P100 (+100) to compensate a resonator's drift on
// purpose. A substitute with another coefficient detunes the circuit either way, so two
// class-1 codes are equivalent only when the coefficient is the same and the substitute's
// tolerance is no wider. KEMET C322C270JAG5TA (C0G) took Vishay WKO330KCPQE0KR (N750) as a
// minor_review upgrade, its dielectric verdict 'unverified' because nothing decoded N750
// (Qarlos 2026-11-09, seed 21517857). Decoded spellings, all published code systems:
//   - C0G / NP0 / NPO / COG and the MIL-PRF-55681 "BP": 0 +/-30 ppm/K;
//   - X8G (Murata, TDK): 0 +/-30 ppm/K, rated to 150 degC;
//   - EIA-198 three symbols <significant figure><multiplier><tolerance>: C0G, C0H, U2J, P2H,
//     S3N, ... (significant C 0, B 0.3, L 0.8, A 0.9, M 1.0, P 1.5, R 2.2, S 3.3, T 4.7,
//     V 5.6, U 7.5; multiplier 0..4 = -1/-10/-100/-1000/-10000, 5..9 = +1/+10/+100/+1000/
//     +10000; tolerance G 30, H 60, J 120, K 250, L 500, M 1000, N 2500 ppm/K);
//   - JIS two letters <coefficient><tolerance>: C 0, P -150, R -220, S -330, T -470,
//     U -750 with G/H/J/K as above (CG, CH, UJ, ...);
//   - the IEC "N750" / "P100" form: the coefficient only, tolerance not stated.
// Anything else (SL, the MIL class-2 BX/BR, vendor codes such as R7 or R85) is NOT decoded as
// a class-1 coefficient — it is never mapped to its nearest neighbour. (The MIL class-2 "BX"
// is decoded as a class-2 temperature band in dielectric_envelope, by owner decision
// 2026-11-29, ABT #2606; "BR" is not.)
struct Class1Tc {
    double nominal_ppm = 0;
    std::optional<double> tol_ppm;  // nullopt: the code states no tolerance
    double temp_max_c = 125;
};
inline std::optional<Class1Tc> class1_tc(const std::string& code_raw) {
    const std::string c = dielectric_key(code_raw);
    if (c.empty()) return std::nullopt;
    if (c == "C0G" || c == "NP0" || c == "NPO" || c == "COG" || c == "BP")
        return Class1Tc{0.0, 30.0, 125};
    if (c == "X8G") return Class1Tc{0.0, 30.0, 150};
    auto tol_of = [](char t) -> std::optional<double> {
        switch (t) {
            case 'G': return 30.0;
            case 'H': return 60.0;
            case 'J': return 120.0;
            case 'K': return 250.0;
            case 'L': return 500.0;
            case 'M': return 1000.0;
            case 'N': return 2500.0;
            default: return std::nullopt;
        }
    };
    if (c.size() == 3 && std::isdigit(static_cast<unsigned char>(c[1]))) {
        static const struct { char k; double v; } kSig[] = {
            {'C', 0.0}, {'B', 0.3}, {'L', 0.8}, {'A', 0.9}, {'M', 1.0}, {'P', 1.5},
            {'R', 2.2}, {'S', 3.3}, {'T', 4.7}, {'V', 5.6}, {'U', 7.5}};
        static const double kMult[] = {-1, -10, -100, -1000, -10000, 1, 10, 100, 1000, 10000};
        std::optional<double> sig;
        for (const auto& x : kSig)
            if (x.k == c[0]) sig = x.v;
        const auto tol = tol_of(c[2]);
        if (sig && tol) return Class1Tc{*sig * kMult[c[1] - '0'], tol, 125};
        return std::nullopt;
    }
    if (c.size() == 2) {
        static const struct { char k; double v; } kJis[] = {
            {'C', 0.0}, {'P', -150.0}, {'R', -220.0}, {'S', -330.0}, {'T', -470.0}, {'U', -750.0}};
        const auto tol = (c[1] == 'G' || c[1] == 'H' || c[1] == 'J' || c[1] == 'K')
                             ? tol_of(c[1])
                             : std::nullopt;
        for (const auto& x : kJis)
            if (x.k == c[0] && tol) return Class1Tc{x.v, tol, 125};
        return std::nullopt;
    }
    if (c.size() >= 2 && c.size() <= 5 && (c[0] == 'N' || c[0] == 'P')) {
        for (size_t i = 1; i < c.size(); ++i)
            if (!std::isdigit(static_cast<unsigned char>(c[i]))) return std::nullopt;
        const double mag = std::stod(c.substr(1));
        return Class1Tc{c[0] == 'N' ? -mag : mag, std::nullopt, 125};
    }
    return std::nullopt;
}

// Two decodable class-1 codes compared: "" when the substitute is equivalent; the regression
// otherwise; nullopt when equivalence cannot be decided (same coefficient, but a tolerance one
// code does not state). Both arguments must decode (class1_tc).
inline std::optional<std::string> class1_tc_regression(const std::string& o_code,
                                                       const std::string& s_code) {
    const auto o = class1_tc(o_code), s = class1_tc(s_code);
    if (!o || !s) return std::nullopt;
    auto ppm = [](double v) {
        char b[32];
        std::snprintf(b, sizeof b, "%+g", v);
        return std::string(v == 0.0 ? "0" : b);
    };
    std::vector<std::string> issues;
    if (std::fabs(o->nominal_ppm - s->nominal_ppm) > 1e-9)
        issues.push_back("class-1 temperature coefficient differs: " + dielectric_key(s_code) +
                         " (" + ppm(s->nominal_ppm) + " ppm/K) for " + dielectric_key(o_code) +
                         " (" + ppm(o->nominal_ppm) +
                         " ppm/K) — a class-1 coefficient is chosen for the circuit (stability "
                         "or deliberate drift compensation), not interchangeable");
    else if (o->tol_ppm && s->tol_ppm && *s->tol_ppm > *o->tol_ppm)
        issues.push_back("temperature-coefficient tolerance +/-" + ppm(*s->tol_ppm).substr(1) +
                         " ppm/K vs the original's +/-" + ppm(*o->tol_ppm).substr(1) + " ppm/K");
    if (s->temp_max_c < o->temp_max_c)
        issues.push_back("upper temperature " + std::to_string(static_cast<int>(s->temp_max_c)) +
                         " degC vs " + std::to_string(static_cast<int>(o->temp_max_c)));
    if (!issues.empty()) {
        std::string out = "dielectric regression: " + issues[0];
        for (size_t i = 1; i < issues.size(); ++i) out += "; " + issues[i];
        return out;
    }
    if (std::fabs(o->nominal_ppm - s->nominal_ppm) <= 1e-9 && (!o->tol_ppm || !s->tol_ppm) &&
        dielectric_key(o_code) != dielectric_key(s_code))
        return std::nullopt;  // same coefficient, a tolerance not stated: undecided
    return std::string();
}

inline std::optional<DielectricEnvelope> dielectric_envelope(const std::string& code_raw) {
    const std::string c = dielectric_key(code_raw);
    if (c.empty()) return std::nullopt;

    // Class 1: C0G / NP0 are the same material system (±30 ppm/degC).
    if (c == "C0G" || c == "NP0" || c == "NPO") return DielectricEnvelope{-55, 125, 0.3, true};
    if (c == "U2J") return DielectricEnvelope{-55, 125, 0.75, true};
    if (c == "CH" || c == "CG") return DielectricEnvelope{-55, 125, 0.6, true};
    // Every other decodable class-1 code (class1_tc): its total change over the 100 K from
    // 25 degC to either end of the class-1 range, (|coefficient| + tolerance) x 100 K.
    if (auto tc = class1_tc(c))
        return DielectricEnvelope{-55, tc->temp_max_c,
                                  (std::fabs(tc->nominal_ppm) + tc->tol_ppm.value_or(0.0)) * 0.01,
                                  true};

    // MIL-PRF-39014 / MIL-PRF-55681 characteristic "BX": +/-15 % over -55..125 degC with no
    // voltage applied, the same temperature band as EIA X7R (owner decision 2026-11-29, ABT
    // #2606), so an X7R substitute passes and X7S (+/-22 %) fails, exactly as X7R -> X7S does.
    // BX also limits the change under rated DC voltage (+15/-25 %), which no EIA code states;
    // that half is not decoded here and CrossRef.hpp notes it for every EIA class-2 substitute
    // of a BX original. "BR" (+15/-40 % under voltage) is not decoded.
    if (c == "BX") return DielectricEnvelope{-55, 125, 15.0, false, 15.0, 15.0};

    // JIS characteristic "B": +/-10 % over -25..85 degC (ABT #4168; Murata's part-numbering page,
    // p. 3, codes B1 and B3; its reference temperature is 20 degC, one with 25 degC by the owner's
    // room-temperature rule). TDK's "JB" is not decoded: no TDK document is on file.
    if (c == "B") return DielectricEnvelope{-25, 85, 10.0, false, 10.0, 10.0};

    // Class 2: <low temp><high temp><max change>.
    static const struct { char k; double v; } kLow[] = {
        {'X', -55}, {'Y', -30}, {'Z', 10}};
    static const struct { char k; double v; } kHigh[] = {
        {'4', 65}, {'5', 85}, {'6', 105}, {'7', 125}, {'8', 150}, {'9', 200}};
    // The third symbol, +rise / -fall in percent (EIA-198, with the asymmetric letters as
    // published: T +22/-33, U +22/-56, V +22/-82, and L +15/-40, the letter Murata and TDK
    // print on X8L / X7L / X6L). The symmetric letters are +/- the same value.
    static const struct { char k; double up, down; } kDelta[] = {
        {'A', 1.0, 1.0},   {'B', 1.5, 1.5},   {'C', 2.2, 2.2},   {'D', 3.3, 3.3},
        {'E', 4.7, 4.7},   {'F', 7.5, 7.5},   {'P', 10.0, 10.0}, {'R', 15.0, 15.0},
        {'L', 15.0, 40.0}, {'S', 22.0, 22.0}, {'T', 22.0, 33.0}, {'U', 22.0, 56.0},
        {'V', 22.0, 82.0}};
    if (c.size() != 3) return std::nullopt;
    DielectricEnvelope e;
    bool lo = false, hi = false, d = false;
    for (const auto& x : kLow)
        if (x.k == c[0]) { e.temp_min_c = x.v; lo = true; }
    for (const auto& x : kHigh)
        if (x.k == c[1]) { e.temp_max_c = x.v; hi = true; }
    for (const auto& x : kDelta)
        if (x.k == c[2]) {
            e.delta_up_pct = x.up;
            e.delta_down_pct = x.down;
            e.delta_c_pct = std::max(x.up, x.down);
            d = true;
        }
    if (!lo || !hi || !d) return std::nullopt;
    return e;
}

// Compare two dielectric codes on all three axes. Returns an empty string when
// the substitute's envelope covers the original's; otherwise the specific
// regression, naming the axis. Empty also when either code is undecodable — the
// caller reports that as unverified, never as a pass.
inline std::string dielectric_regression(const std::string& original, const std::string& substitute) {
    auto o = dielectric_envelope(original);
    auto s = dielectric_envelope(substitute);
    if (!o || !s) return "";
    // Two class-1 codes: judged on the coefficient itself (class1_tc_regression), not on the
    // total-change envelope, which would let N750 stand in for C0G at any spread.
    if (o->class1 && s->class1 && class1_tc(original) && class1_tc(substitute))
        return class1_tc_regression(original, substitute).value_or("");
    std::vector<std::string> issues;
    if (s->temp_max_c < o->temp_max_c)
        issues.push_back("upper temperature " + std::to_string(static_cast<int>(s->temp_max_c)) +
                         " degC vs " + std::to_string(static_cast<int>(o->temp_max_c)));
    if (s->temp_min_c > o->temp_min_c)
        issues.push_back("lower temperature " + std::to_string(static_cast<int>(s->temp_min_c)) +
                         " degC vs " + std::to_string(static_cast<int>(o->temp_min_c)));
    // The capacitance change, side by side for two class-2 codes (a class-1 envelope carries
    // only a magnitude, delta_c_pct, and is compared on it as before).
    if (!o->class1 && !s->class1) {
        if (s->delta_up_pct > o->delta_up_pct || s->delta_down_pct > o->delta_down_pct) {
            auto band = [](const DielectricEnvelope& e) {
                char b[48];
                if (e.delta_up_pct == e.delta_down_pct)
                    std::snprintf(b, sizeof b, "+/-%g%%", e.delta_up_pct);
                else
                    std::snprintf(b, sizeof b, "+%g/-%g%%", e.delta_up_pct, e.delta_down_pct);
                return std::string(b);
            };
            issues.push_back("capacitance change " + band(*s) + " vs " + band(*o) +
                             " over the temperature range");
        }
    } else if (o->class1 && s->delta_c_pct > o->delta_c_pct) {
        issues.push_back("capacitance change +/-" + std::to_string(static_cast<int>(s->delta_c_pct)) +
                         "% vs +/-" + std::to_string(static_cast<int>(o->delta_c_pct)) + "%");
    }
    // Class 1 for class 2 is an improvement in the capacitance change only, so that axis raises
    // no issue above. The temperature range still counts: C0G (125 degC) for X8R (150 degC) is
    // a regression at the hot end, exactly as X7R for X8R is (ABT #3936).
    if (o->class1 && !s->class1)
        issues.push_back("class-1 dielectric replaced by class-2 (adds bias derating and ageing)");
    if (issues.empty()) return "";
    std::string out = "dielectric regression: " + issues[0];
    for (size_t i = 1; i < issues.size(); ++i) out += "; " + issues[i];
    return out;
}

// ── Capacitor line-safety subclass (IEC 60384-14: X1/X2/X3, Y1/Y2/Y3/Y4) ────
// A capacitor across the mains is not judged by its numbers. It is judged by the
// SAFETY APPROVAL it carries, because the thing the approval buys is what happens
// when the part fails: an X capacitor sits line-to-line, where a shorted part is a
// fire, and a Y capacitor sits line-to-earth, where a shorted part puts mains on
// the chassis. IEC 60384-14 grades that by the impulse the part must survive —
// X1 2.5 < Up <= 4 kV, X2 Up <= 2.5 kV, X3 no impulse test; Y1 8 kV, Y2 5 kV,
// Y3 none, Y4 2.5 kV — and by the insulation duty each class is approved for.
//
// So X1 -> X2 is a downgrade in the one property the part exists for, and no
// margin anywhere else compensates: a WIMA MKP-X1 R (440 VAC, X1) came back with
// six KEMET R46 X2 candidates graded recommended / drop_in / UPGRADE, voltage
// "pass", notes null (ABT #557). The ranker compared a 560 V figure against 440 V
// and never saw the class at all.
//
// There is no safety-class field in the catalogue schema (filed as ABT #677), so
// what is read is the only evidence a TAS capacitor record carries: the series /
// family string, where the approval is written into the series NAME — "MKP-X1 R",
// "MKP-X2", "MKP-Y2", "R47 X1 440 VAC", "R53 X2 310 VAC". 4,227 of the 253,830
// capacitor records name a class this way, in 7 distinct strings, all of them
// unambiguous.
//
// What is NOT done here is a guess. A series string that names no class yields
// UNKNOWN — not "probably X2", not "not a safety part". KEMET's R46 is in fact an
// X2 line ("R46 275 VAC" plus an X2 datasheet URL), but the string the shard
// carries does not say so, and a ranker that inferred it would be asserting a
// safety approval it cannot show. Unknown is reported as unknown, and the caller
// treats it as unverified — never as a pass.
//
// Since then CAS has gained the field (part.safetyClass.class); v20 rows carry it and
// safety_class_from_token() reads it. The series-name decode below stays for records that
// state the class only in their series name.
struct SafetyClass {
    // Rank within an axis, higher = the more onerous approval. Absent = the
    // record names no class on that axis, which is UNKNOWN, not "none".
    std::optional<int> x;  // X3=1, X2=2, X1=3   (line-to-line, across the mains)
    std::optional<int> y;  // Y4=1, Y3=2, Y2=3, Y1=4 (line-to-earth)
    bool any() const { return x.has_value() || y.has_value(); }
};

// The class name as the datasheet writes it, from a rank on one axis.
inline std::string safety_class_name(char axis, int rank) {
    const int digit = (axis == 'X') ? (4 - rank) : (5 - rank);
    return std::string(1, axis) + std::to_string(digit);
}

// Decode X1/X2/X3/Y1..Y4 out of a series / family string.
//
// Matched as a whole TOKEN, never as a substring: the string is split on every
// character that is not a letter or a digit, and a piece counts only when it is
// exactly the two characters. That boundary is what keeps the decode honest —
// substring matching would read Murata's "X2Y" integrated EMI filter as an X2
// approval, and would fire on any series code that happens to contain the pair.
inline SafetyClass safety_class(const std::string& series) {
    SafetyClass out;
    std::string tok;
    const auto take = [&] {
        if (tok.size() != 2) return;
        const char a = static_cast<char>(std::toupper(static_cast<unsigned char>(tok[0])));
        const char d = tok[1];
        if (d < '1' || d > '4') return;
        if (a == 'X' && d <= '3') {
            const int rank = 4 - (d - '0');
            if (!out.x || rank > *out.x) out.x = rank;
        } else if (a == 'Y') {
            const int rank = 5 - (d - '0');
            if (!out.y || rank > *out.y) out.y = rank;
        }
    };
    for (char c : series) {
        if (std::isalnum(static_cast<unsigned char>(c))) tok += c;
        else { take(); tok.clear(); }
    }
    take();
    return out;
}

// The class a record STATES in CAS part.safetyClass.class (v20 rows carry it verbatim as
// `safety_class`). The schema enum is x1 / x2 / y1 / y2 / y4 / x1y2 / x1y1 / none; "none" is the
// datasheet positively stating no approval, and decodes to an empty class (any() false) — the
// caller tells it apart from "not stated" by the token being non-empty. A token outside the
// enum is malformed data and throws: reading it as "no class" would be exactly the silent
// guess this gate exists to refuse.
inline SafetyClass safety_class_from_token(const std::string& token) {
    SafetyClass out;
    if (token == "none") return out;
    if (token == "x1") out.x = 3;
    else if (token == "x2") out.x = 2;
    else if (token == "y1") out.y = 4;
    else if (token == "y2") out.y = 3;
    else if (token == "y4") out.y = 1;
    else if (token == "x1y2") { out.x = 3; out.y = 3; }
    else if (token == "x1y1") { out.x = 3; out.y = 4; }
    else
        throw std::invalid_argument("capacitor safety_class '" + token +
                                    "' is not a CAS part.safetyClass.class value");
    return out;
}

// A substitute whose record STATES its safety class (part.safetyClass) and that class does not
// hold the original's approval axis at all — an X2 original against a stated Y2, or against a
// stated "none". Not an absence of evidence: the record says what the part is certified as, and
// it is not certified on this axis. X never covers Y and Y is not read as covering X (the rule
// compares like with like within one family).
inline std::string safety_class_not_held(char axis, int orig_rank, const std::string& sub_token) {
    const std::string o = safety_class_name(axis, orig_rank);
    std::string up = sub_token;
    for (auto& c : up) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    const std::string said = sub_token == "none"
                                 ? "states it carries NO safety-class approval"
                                 : "states safety class " + up + ", which holds no " +
                                       std::string(1, axis) + "-class approval";
    return "line-safety approval not held: the original is an IEC 60384-14 class-" + o +
           " capacitor and the substitute's record " + said +
           ". This is a safety approval, not a margin — no rated-voltage headroom substitutes "
           "for it, and the swap is not certifiable where the original's class was the "
           "requirement";
}

// Why an X1 is not replaced by an X2. Stated as the approval change it is, with
// both class names, because "voltage: pass" is what the engineer would otherwise
// read off the row.
inline std::string safety_class_downgrade(char axis, int orig_rank, int sub_rank) {
    const std::string o = safety_class_name(axis, orig_rank), s = safety_class_name(axis, sub_rank);
    const std::string where = (axis == 'X')
                                  ? "line-to-line across the mains, where a shorted capacitor is "
                                    "a fire"
                                  : "line-to-earth, where a shorted capacitor puts mains on the "
                                    "chassis";
    return "line-safety approval downgrade " + o + " -> " + s +
           ": the original is an IEC 60384-14 class-" + o + " capacitor and the substitute's "
           "record names class " + s + ", a lower impulse-withstand grade for a part sitting " +
           where + ". This is a safety approval, not a margin — no rated-voltage headroom "
           "substitutes for it, and the swap is not certifiable where the original's class was "
           "the requirement";
}

// Why an X1 original and a substitute whose record names no class are not
// comparable. The claim made is exactly the true one — the check could not be
// run — and never that the substitute is or is not a safety part.
inline std::string safety_class_unverified(char axis, int orig_rank,
                                           const std::string& substitute_series) {
    const std::string o = safety_class_name(axis, orig_rank);
    const std::string names = substitute_series.empty()
                                  ? "this substitute's record names no series at all"
                                  : "this substitute's record names series \"" +
                                        substitute_series + "\"";
    return "line-safety class UNVERIFIED: the original is an IEC 60384-14 class-" + o +
           " mains capacitor and " + names +
           " and states no safety class (no part.safetyClass, and the series name names "
           "none), so the approval could not be compared. This is an absence of evidence, not "
           "evidence the substitute is unapproved. The rated-voltage row above compares "
           "catalogue voltages and is NOT the AC mains rating this class is granted against. "
           "Confirm the substitute's X/Y approval on its datasheet before this swap";
}

// ── Resistor device class: discrete chip vs multi-element array/network ──────
// A catalogue "resistor" is normally a two-terminal discrete. A chip resistor
// ARRAY (network) is a different device: N isolated elements in one body, 2N
// terminals along the long edges, and a power rating quoted PER ELEMENT. Its
// body OUTLINE is an ordinary chip size — a Panasonic EXB-V8V is 3.2 x 1.6 mm,
// exactly a 1206 — so a footprint check made on the outline alone reports "fits"
// for a discrete 1206 whose two end terminations land on none of the array's
// eight pads: three of the four nets are left open. Replacing one array takes a
// discrete PER ELEMENT and a new land pattern (ABT #481).
//
// The only device-class evidence a RAS resistor record carries is
// manufacturerInfo.family / part.series — the schema has no element- or
// terminal-count field — so that string is what is read. It comes in two forms:
//   * self-describing: "Chip Resistor Array", "Chip Resistor Networks",
//     "Anti-Sulfurated Chip Resistor Array", "AF_Array" (2,724 records);
//   * a vendor series designator that names an array line without saying so in
//     English (1,183 records), listed below — each confirmed against the
//     datasheet the catalogue record ITSELF links, and each verified to be
//     carried by every record of that line and by no other part.
// A record matching neither is NOT asserted to be discrete: it carries no
// declaration, and the gate below only fires when exactly one side declares a
// network. An undeclared array offered against a discrete original therefore
// still slips through — that is a catalogue data gap, not something to guess at.
//
// A third declaration is the record's CASE string when it names an element count beside a
// chip code: "0402x4" (four 0402 elements in one body), "0603x8", "1206x4". 700 resistor
// records state their case this way (data-3d2be2e: 0603x4 267, 0402x4 249, 1206x4 121, 0402x2
// 30, 0603x8 18, 0603x2 15), every one a Stackpole RAVF array whose family string ("RAVF")
// does not say so; RAVF104DGT39R0 ("0402x4") took the discrete RC0402FR-0739RL as
// minor_review (Qarlos r19 seed 28429971). This reads the structured case field, exactly as a
// metric-height "3528-21" is read; it is not a description or an MPN parse. The count must
// be 2 or more and the chip half a 4-digit code: anything else declares nothing.
// The element count such a case string names (AA2, owner 2026-11-13: a STATED
// electrical.numberOfElements wins over it, and the two disagreeing is a data defect the
// ranker reports instead of choosing). nullopt when the case names no count.
inline std::optional<int> case_resistor_element_count(const std::string& case_code) {
    static const std::regex chip_times_n(R"(^\s*\d{4}\s*[xX]\s*(\d{1,2})\s*$)");
    std::smatch m;
    if (!std::regex_match(case_code, m, chip_times_n)) return std::nullopt;
    const int n = std::stoi(m[1].str());
    if (n < 2) return std::nullopt;
    return n;
}
inline bool case_declares_resistor_network(const std::string& case_code) {
    return case_resistor_element_count(case_code).has_value();
}
inline bool declares_resistor_network(const std::string& family, const std::string& mpn,
                                      const std::string& case_code = std::string()) {
    if (case_declares_resistor_network(case_code)) return true;
    const std::string f = lower_copy(family);
    if (contains(f, "array") || contains(f, "network")) return true;
    const std::string m = lower_copy(mpn);
    auto starts = [&m](const char* p) { return m.rfind(p, 0) == 0; };
    // YAGEO YC / TC — "Chip Resistor Arrays", datasheet PYU-YC_TC_GROUP_51_ROHS_L.
    // Family designator and MPN prefix agree on all 1,172 records and no other
    // part carries either, so both are required rather than either alone.
    if ((f == "yc" && starts("yc")) || (f == "tc" && starts("tc"))) return true;
    // Bourns CAT / CAY — "Chip Resistor Arrays", datasheet CATCAY.pdf. These
    // records carry no family and no series at all, so the MPN is the only handle.
    if ((starts("cat") || starts("cay")) && m.size() > 3 &&
        std::isdigit(static_cast<unsigned char>(m[3])))
        return true;
    // Panasonic EXB — the whole EXB line is chip resistor arrays/networks
    // (datasheets AOC0000C12 / C14 / C20). 2,605 of the 2,606 EXB records say so
    // in their family string; this catches the one that does not.
    if (starts("exb")) return true;
    return false;
}

// Why an array <-> discrete swap is not a substitution, phrased for the direction
// it actually happened in. Empty when the two sides agree, or when neither side
// declares a class.
inline std::string resistor_network_conflict(bool original_is_network, bool substitute_is_network) {
    if (original_is_network == substitute_is_network) return "";
    if (original_is_network)
        return "the original is a multi-element chip resistor array/network and this is a "
               "discrete two-terminal resistor: the body outline may match, but the land "
               "pattern does not — one discrete covers two of the array's pads and leaves the "
               "other elements' nets open. It takes one discrete PER ELEMENT plus a new PCB "
               "land pattern to replace the array, and the array's power rating is per "
               "element, not per package";
    return "this is a multi-element chip resistor array/network and the original is a discrete "
           "two-terminal resistor: it carries several isolated elements on a land pattern the "
           "original's two pads cannot connect";
}

// ── Resistor sulfuration resistance: a construction class, not a parameter ──
// A standard thick-film chip resistor's inner electrode is silver. In a
// sulfur-bearing atmosphere — automotive, HVAC, rubber-sealed enclosures — that
// silver corrodes to Ag2S, the termination loses contact with the resistive
// element, and the part fails OPEN. No catalogue column predicts it, which is
// exactly why vendors sell a sulfur-resistant series ALONGSIDE the electrically
// identical standard one: Panasonic's ERJ-S beside ERJ, YAGEO's AF beside RC.
//
// So the two records agree on every number — 63.4 ohm, 1 %, 1 W, 2512,
// 100 ppm/degC — and both read technology "thickFilm". No parametric verdict can
// ever separate them, and offered against Panasonic ERJS1TF63R4U the ordinary
// Bourns CR2512-FX-63R4ELF came back drop_in / recommended, all four verdicts
// "pass" and notes null (ABT #518).
//
// The only evidence a RAS resistor record carries is manufacturerInfo.family /
// part.series — the schema has no termination-metallisation field — so that
// string is what is read, in two forms, both counted over the whole resistor
// catalogue (149,255 records):
//   * self-describing: "Anti-Sulfurated Thick Film Chip Resistors" and its
//     Anti-Surge / Precision / Array / Wide-Terminal variants (32,656 records);
//   * a vendor series designator whose OWN linked datasheet titles the line
//     anti-sulfurated (4,428 records), listed below.
// Two different questions are asked of that string, and the asymmetry is the
// point:
//   by design — was the ORIGINAL specified for sulfur resistance? Only a series
//               that EXISTS for it counts, or every part that merely lists the
//               property among its features would drag the catalogue through
//               this gate;
//   declares  — does the SUBSTITUTE state sulfur resistance at all? Here a
//               feature bullet is enough: a part that claims the property claims
//               it, whatever its series was named for.
// A record matching neither is NOT asserted to be sulfur-vulnerable. It states
// nothing, and that is what the note says.

// A vendor series designator, matched the way a global part number is built: the
// code, then the size digits ("AF2512…"). The family string must agree or be
// absent — never name a DIFFERENT line — which is what stops a two-letter code
// from firing on another vendor's part. Verified across all 149,255 resistor
// records: every code below is carried by exactly one manufacturer.
inline bool named_series(const std::string& family, const std::string& mpn, const char* code) {
    const size_t n = std::char_traits<char>::length(code);
    if (mpn.size() <= n || mpn.compare(0, n, code) != 0 ||
        !std::isdigit(static_cast<unsigned char>(mpn[n])))
        return false;
    if (family.empty()) return true;  // 68 rows carry the part number and nothing else
    if (family.size() < n || family.compare(0, n, code) != 0) return false;
    // "AF" and "AF_Array" are the same line; "PS" and "PSP" are not.
    return family.size() == n || !std::isalpha(static_cast<unsigned char>(family[n]));
}

// True when the series EXISTS for sulfur resistance — the question asked of the
// ORIGINAL, because that is what makes the attribute a specified requirement
// rather than a bonus the datasheet happens to mention.
inline bool sulfur_resistant_by_design(const std::string& family, const std::string& mpn) {
    const std::string f = lower_copy(family);
    // Panasonic says it in English, in both family and part.series.
    if (contains(f, "sulfur") || contains(f, "sulphur")) return true;
    const std::string m = lower_copy(mpn);
    // YAGEO AA / AF (and AF_Array) / AH / AS / RP — each titled "ANTI-SULFURATED
    // …" on the datasheet the catalogue record itself links (PYU-AA_51,
    // PYU-AF_51, PYU-AH_51, PYU-AS, PYU-RP_51).
    for (const char* code : {"aa", "af", "ah", "as", "rp"})
        if (named_series(f, m, code)) return true;
    // Bourns CR-A-AS, "Sulfur-Resistant, AEC-Q200 Compliant Chip Resistors", tested to
    // ASTM B-809 (cr-a-as.pdf, ABT #4169). The series name is the handle: 75 records, all
    // of them Bourns, and its part numbers share the "CR" of the ordinary chips.
    if (f == "cr-a-as") return true;
    // Würth WRIS-RSKS, "Thick Film - AntiSulfur General Purpose", sulfur
    // resistance tested to ASTM-B-809. Its part numbers are bare order codes, so
    // the family string is the only handle there is.
    return f == "wris-rsks";
}

// True when the record states sulfur resistance at all — the question asked of
// the SUBSTITUTE. Every series above, plus the lines whose datasheets carry the
// property without being named for it.
inline bool declares_sulfur_resistance(const std::string& family, const std::string& mpn) {
    if (sulfur_resistant_by_design(family, mpn)) return true;
    const std::string f = lower_copy(family), m = lower_copy(mpn);
    // YAGEO thin films AT / NT / VT and current sensors PA / PE / PS / PK
    // ("Superior resistance against sulfur", "Resistance against sulfur-
    // containing atmosphere"), and the MELF bodies — Vishay SMM0102, YAGEO
    // Vitrohm ZCM — whose "intrinsic sulfur resistance" is having no silver
    // inner electrode to lose in the first place.
    for (const char* code : {"at", "nt", "vt", "pa", "pe", "ps", "pk", "smm", "zcm"})
        if (named_series(f, m, code)) return true;
    return false;
}

// Why an anti-sulfurated original and a substitute that states nothing are not
// the same part, phrased from what the substitute's record actually says. Asked
// one way only: a sulfur-resistant substitute for an ordinary original is a
// strictly added property and costs the engineer nothing, so it is not a caveat.
inline std::string sulfur_resistance_conflict(const std::string& substitute_family) {
    const std::string names = substitute_family.empty()
                                  ? "this substitute's record names no series at all"
                                  : "this substitute's record names series \"" +
                                        substitute_family + "\"";
    return "the original is an anti-sulfurated series — a sulfur-resistant inner electrode, "
           "the property it exists for and one no catalogue number shows — and " +
           names +
           " and states no sulfur resistance: a standard thick-film chip's silver inner "
           "electrode corrodes to Ag2S in a sulfur-bearing atmosphere (automotive, HVAC, "
           "rubber-sealed enclosures) and the resistor fails OPEN. Electrically identical is "
           "not equivalent here — confirm the substitute's construction against its datasheet "
           "before using it where the original's anti-sulfuration was the reason for it";
}

// ── TVS polarity, from the classic series part number ───────────────────────
// SAS records state no polarity, but the classic TVS series encode it in the order code
// the same way at every vendor: <series><standoff V><grade>, where a grade beginning
// with C (C / CA) is BIDIRECTIONAL and A (or no grade letter) is unidirectional —
// 15KP30CA / 15KP30A, SMBJ15CA / SMBJ15A, 3KP210C / 3KP210. A unidirectional part does
// not clamp a negative excursion (it conducts as a forward diode), so it is not a
// substitute for a bidirectional one (ABT #2038, #2049). Only the series listed here are
// decoded; any other part number is UNKNOWN, never guessed.
enum class TvsPolarity { Unknown, Uni, Bi };

inline TvsPolarity tvs_polarity_from_mpn(const std::string& mpn) {
    std::string u;
    for (char c : mpn) u += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    // Longest first, so 15KPA is not read as 15KP + "A…".
    // 5KSMC (Taiwan Semiconductor, owner 2026-11-13): 5KSMC75AH uni, 5KSMC75CAH bi — the
    // grade letter after the standoff is read the same way (68 records, 34 AH / 34 CAH,
    // every one agreeing with the record's own description).
    // 1V5KE (Taiwan Semiconductor's 1.5KE, same grade convention, Qarlos r23 30629280 /
    // 30524551): 1V5KE120A uni, 1V5KE170CA bi. 86 records; the 78 with an integer standoff
    // code decode (39 A / 39 CA), every one agreeing with its description ("Unidirectional"
    // / "Bidirectional"); the 8 with a V-as-decimal-point code (1V5KE6V8A, 1V5KE6V8CA, ...)
    // stop at the 'V' and stay UNKNOWN, never guessed.
    // TP5.0SMDJ / TP8.0SMDJ (Littelfuse, owner 2026-11-21): the SMDJ grade rule, "CA" bi,
    // "A" uni. TAS 33069cb: TP5.0SMDJ 21 ...A, 21 ...CA, 17 ...AS, 17 ...CAS; TP8.0SMDJ 10
    // ...CA; none of the 86 states electrical.polarity.
    // TPSMA / TPSMB / TPSMC / TPSMD (Littelfuse, Vishay; owner 2026-11-30, ABT #2683): the
    // SMxJ grade rule, "CA" bi, "A" uni — TPSMC47CA bi, TPSMC47A uni. Live catalogue (diode
    // shard data of 2026-11-30): 682 records, 2 stating electrical.polarity (TPSMB A parts,
    // "unidirectional", agreeing). Decoded: TPSMA 47 CA / 87 A (Littelfuse 47 / 47 -EVR,
    // Vishay 40 AH), TPSMB 80 CA / 123 A, TPSMC 81 CA / 114 A, TPSMD 36 CA / 37 A; the 77
    // TPSMA6L* (a 'L' after the standoff code) stop at the 'L' and stay UNKNOWN, never guessed.
    // TPSMF / TPSMP are not decoded.
    static const char* const kSeries[] = {"TP5.0SMDJ", "TP8.0SMDJ", "TPSMA", "TPSMB",
                                          "TPSMC",     "TPSMD",
                                          "5.0SMDJ", "1.5SMC", "1.5SMB", "5KSMC", "1V5KE",
                                          "30KPA",   "20KPA",
                                          "15KPA",   "1.5KE",  "P4SMA",  "P6SMB", "P4KE",
                                          "P6KE",    "SMAJ",   "SMBJ",   "SMCJ",  "SMDJ",
                                          "SMLJ",    "15KP",   "5KP",    "3KP",   "SA"};
    // SMF (Qarlos r29 seed 33561692: SMF26AH's polarity was "unreadable" though its record
    // calls it Unidirectional). Read with the STRICT grade grammar only — 'A' uni, 'CA' bi,
    // anything else UNKNOWN — because the prefix is shared: onsemi's SMF05CT1G / SMF12CT1G /
    // SMF15CT1G are ESD arrays whose 'C' is not the TVS grade, and they stay unknown (as do
    // SMF05T1G, ROHM's SMF10VTR, Eaton's SMFE*, and every SMF4L*). Catalogue count (data
    // 524a699): Taiwan Semiconductor 80 SMF<standoff>A[H] records, every one described
    // "Unidirectional"; Littelfuse 28 ...A and 38 ...CA, which state no polarity in words.
    {
        static const std::string strict = "SMF";
        if (u.compare(0, strict.size(), strict) == 0) {
            size_t i = strict.size();
            const size_t digits_at = i;
            while (i < u.size() && std::isdigit(static_cast<unsigned char>(u[i]))) ++i;
            if (i == digits_at) return TvsPolarity::Unknown;
            if (i + 1 < u.size() && u[i] == '.' &&
                std::isdigit(static_cast<unsigned char>(u[i + 1]))) {
                ++i;
                while (i < u.size() && std::isdigit(static_cast<unsigned char>(u[i]))) ++i;
            }
            if (i < u.size() && u[i] == 'A') return TvsPolarity::Uni;
            if (i + 1 < u.size() && u[i] == 'C' && u[i + 1] == 'A') return TvsPolarity::Bi;
            return TvsPolarity::Unknown;
        }
    }
    for (const char* series : kSeries) {
        const std::string p(series);
        if (u.compare(0, p.size(), p) != 0) continue;
        size_t i = p.size();
        const size_t digits_at = i;
        while (i < u.size() && std::isdigit(static_cast<unsigned char>(u[i]))) ++i;
        if (i == digits_at) return TvsPolarity::Unknown;  // no standoff code: not this series
        if (i + 1 < u.size() && u[i] == '.' && std::isdigit(static_cast<unsigned char>(u[i + 1]))) {
            ++i;
            while (i < u.size() && std::isdigit(static_cast<unsigned char>(u[i]))) ++i;
        }
        if (i == u.size()) return TvsPolarity::Uni;
        const char g = u[i];
        if (g == 'C') return TvsPolarity::Bi;
        if (g == 'A') return TvsPolarity::Uni;
        // No grade letter, straight into a packing / qualification suffix (SMBJ15-E3/52).
        if (g == '-' || g == '/' || g == '_' || g == ' ') return TvsPolarity::Uni;
        return TvsPolarity::Unknown;
    }
    return TvsPolarity::Unknown;
}

// ── Diode device configuration: two-terminal discrete vs bridge module ───────
// The ranker models a catalogue "diode" as a two-terminal device: one Vrrm, one
// Vf, one If(AV), two pads. A single-phase BRIDGE RECTIFIER is a different
// device — four dies on four terminals (AC, AC, +, -) in one body — and its
// catalogue columns do not mean the same thing. Vf is quoted PER ELEMENT while
// the current path runs through TWO elements in series, so the real in-circuit
// drop is about twice the number being compared; If(AV) is the bridge's DC
// OUTPUT current, about twice what any one element carries. Offered against a
// two-terminal original the whole verdict table compares the wrong quantities,
// and no land pattern makes a four-terminal part sit on two pads (ABT #521).
//
// The only device-class evidence a TAS diode record carries is its PACKAGE — the
// schema has no terminal- or element-count field — so that string is what is
// read. It comes in two forms, both counted over the whole diode catalogue
// (134 of 18,065 records):
//   * an outline that exists only as a single-phase bridge — GBPC (51), GBU (21),
//     GBJ (18), KBPC (12), KBP (5), MBS (5): 112 records;
//   * a generic package whose NAME states four leads — DIP-4 (11), SOIC-4 (5),
//     TSSOP-4 (3), SIP-4 (2), SOIC4 W (1): 22 records, every one of them a bridge
//     (Diodes DF/DB and MB*S/MB*M, onsemi MB1S, MDB*S, GBU8KS, DFB25100).
// A package that states neither declares nothing, and is NOT asserted to be a
// discrete: the gate below fires only when exactly one side declares a module.
// It also judges FOUR leads only — the dual/array outlines (SO-8, SOT-363-6,
// three-lead TO-220 common-cathode pairs) are multi-die parts too, but their
// case strings do not state a terminal count, so they are a separate catalogue
// gap rather than something to guess at here.

// The leading package token of a case string, lowercased:
// "GBPC4 28.75x28.75x11.10" -> "gbpc4", "SMC (DO-214AB)" -> "smc",
// "SOIC4 W" -> "soic4", "SC-88-6 / SC-70-6" -> "sc-88-6".
inline std::string case_token(const std::string& case_code) {
    std::string t;
    for (char ch : lower_copy(case_code)) {
        if (ch == ' ' || ch == '(' || ch == '/' || ch == ',') break;
        t += ch;
    }
    return t;
}

// True when the package IS a single-phase bridge outline. The trailing digits of
// "GBPC4" are the current rating of the outline, not a lead count, so they are
// stripped before the family is matched, after the "-M" / "-W" lead-form suffix of the
// GBPC variants ("GBPC-W", "GBPC40-M").
//
// The list covers every outline the catalogue's bridge records use (Qarlos r12 seed
// 24659727: Taiwan Semiconductor's TS10P06G-K, a 10 A bridge in TS-6P, took 10A07 / S10CK
// single diodes as minor_review upgrades, because TS-6P was not in it). Counted over the
// TAS 0d5241d diode file (47,192 records): the outlines below appear on 630 records, and
// every one of them is a bridge — 518 carry a manufacturerInfo.family naming a bridge
// ("Standard Bridge", "Schottky Bridge", ...) and the other 112 are the GBPC / GBU / GBJ /
// KBPC / KBP / MBS parts already listed; no record outside a bridge family uses any of
// them. The family string itself is not read: the package is the evidence, as before.
inline bool bridge_outline(const std::string& case_code) {
    std::string t = case_token(case_code);
    if (t.size() > 2 && (t.compare(t.size() - 2, 2, "-m") == 0 ||
                         t.compare(t.size() - 2, 2, "-w") == 0))
        t.resize(t.size() - 2);
    while (!t.empty() && std::isdigit(static_cast<unsigned char>(t.back()))) t.pop_back();
    static const char* kBridgeOutlines[] = {"gbpc", "gbu",  "gbj",  "kbpc",   "kbp",  "mbs",
                                            "kbu",  "kbl",  "kbjl", "kbpf",   "gbl",  "dbl",
                                            "dbls", "abs",  "tbs",  "ybs",    "d3k",  "ts4k",
                                            "ts-6p", "ts-6pl"};
    for (const char* o : kBridgeOutlines)
        if (t == o) return true;
    return false;
}

// The lead count a GENERIC package name states, when it states one. Only the
// families whose trailing number IS the lead count are read this way: on a chip
// or JEDEC diode outline that number is a size or a registration number
// ("SOD-123", "SOT-23", "DO-214AB"), and reading it as terminals would turn most
// of the catalogue into a module.
inline std::optional<int> declared_lead_count(const std::string& case_code) {
    const std::string t = case_token(case_code);
    static const char* kLeadCountFamilies[] = {"dip",   "sip",  "soic", "ssop",
                                               "tssop", "msop", "sop"};
    for (const char* fam : kLeadCountFamilies) {
        const std::string f(fam);
        if (t.size() <= f.size() || t.compare(0, f.size(), f) != 0) continue;
        std::string rest = t.substr(f.size());
        if (rest[0] == '-') rest.erase(0, 1);
        if (rest.empty() || rest.size() > 3) continue;
        bool digits = true;
        for (char ch : rest)
            if (!std::isdigit(static_cast<unsigned char>(ch))) digits = false;
        if (!digits) continue;
        return std::stoi(rest);
    }
    return std::nullopt;
}

// True when the record's package declares a device that is not a two-terminal
// diode: a bridge outline, or a generic package stating the four terminals a
// single-phase bridge needs.
inline bool declares_diode_module(const std::string& case_code) {
    if (bridge_outline(case_code)) return true;
    const auto leads = declared_lead_count(case_code);
    return leads.has_value() && *leads == 4;
}

// Which four-terminal device it is — consulted ONLY once the package has already
// declared a module, so it can sharpen the wording and can never widen the gate.
// The series letters are required to be followed by a digit, which is what
// separates the bridge lines (GBU8K, MB6S, DF02M, DB107, MDB10S) from every other
// part whose MPN happens to start with the same letters.
inline bool names_bridge_series(const std::string& mpn) {
    const std::string m = lower_copy(mpn);
    static const char* kBridgeSeries[] = {"gbpc", "gbu", "gbj", "kbpc", "kbp", "mdb", "mb", "df",
                                          "db"};
    for (const char* s : kBridgeSeries) {
        const std::string p(s);
        if (m.size() > p.size() && m.compare(0, p.size(), p) == 0 &&
            std::isdigit(static_cast<unsigned char>(m[p.size()])))
            return true;
    }
    return false;
}

// A diode record that states it is a single-phase bridge rectifier (part.internalConnection
// "bridge", ABT #2768). SAS: an unstated configuration means one die, so anything else is a
// non-bridge diode. A bridge and a non-bridge diode are never substitutes.
enum class DiodeBridgeClass { Bridge, NotBridge };
inline DiodeBridgeClass diode_bridge_class(const std::string& ic) {
    return ic == "bridge" ? DiodeBridgeClass::Bridge : DiodeBridgeClass::NotBridge;
}

// Why a module <-> discrete swap is not a substitution, phrased for the direction
// it actually happened in. Empty when the two sides agree, or when neither
// package declares a module.
inline std::string diode_configuration_conflict(const std::string& original_case,
                                                const std::string& original_mpn,
                                                const std::string& substitute_case,
                                                const std::string& substitute_mpn) {
    const bool original_is_module = declares_diode_module(original_case);
    const bool substitute_is_module = declares_diode_module(substitute_case);
    if (original_is_module == substitute_is_module) return "";
    const std::string& mod_case = original_is_module ? original_case : substitute_case;
    const std::string& mod_mpn = original_is_module ? original_mpn : substitute_mpn;
    const bool bridge = bridge_outline(mod_case) || names_bridge_series(mod_mpn);
    const std::string what =
        bridge ? "a single-phase BRIDGE RECTIFIER module: four dies on four terminals "
                 "(AC, AC, +, -)"
               : "a multi-terminal module: its package (" + mod_case +
                     ") states four leads, where a two-terminal diode has two";
    const std::string ratings =
        bridge ? "its Vf is quoted PER ELEMENT and the current runs through TWO elements in "
                 "series, so the real in-circuit drop is about twice the figure compared here, "
                 "and its If(AV) is the bridge's DC OUTPUT current, about twice what any one "
                 "element carries — neither is a per-diode rating comparable to the other side's"
               : "its Vf and If(AV) are the MODULE's ratings, not the per-diode ratings this "
                 "table has put beside them";
    if (substitute_is_module)
        return "this is " + what +
               ", and the original is a two-terminal diode: no land pattern makes it sit on the "
               "original's two pads, and " +
               ratings;
    return "the original is " + what +
           ", and this is a two-terminal diode: it replaces ONE of the module's elements on a "
           "different land pattern — a bridge takes four discretes plus a new land pattern to "
           "replace — and " +
           ratings;
}

// ── IGBT power module vs discrete IGBT (Qarlos 2026-11-20) ───────────────────
// SAS igbt.json describes a DISCRETE IGBT: part.dieConfiguration admits only "single" ("absent
// also means one die"), and a multi-die IGBT package is a power module, described by
// module.json. A record in the IGBT catalogue is therefore a discrete unless it SAYS otherwise —
// and what says otherwise is its case string (part.case / mechanical.case, the row's
// case_code): 143 IGBT records state the case "Module" outright, others name a power-module
// outline (ACEPACK, INT-A-PAK, EconoPACK, EasyPACK, PrimePACK, 62mm, SEMITRANS / SEMITOP /
// SKiiP, EMIPAK, Vishay MTP, Infineon IHM / IHV, Microchip SP1-SP6). Such a part was offered as
// a minor-review substitute for a discrete: DF100R07W1H5FPB53BPSA2 (case "Module") for
// NGTB35N65FL2WG. Only outlines that exist solely as multi-chip modules are listed; a SOT-227 /
// ISOTOP carries one IGBT die as often as not and is NOT a module here (its board attach is the
// mount gate's business). An unstated or unreadable case ("Unknown", "-", none) declares
// nothing, so the record is the discrete its schema defines it to be.
inline bool declares_igbt_module(const std::string& case_code) {
    std::string u;
    for (char ch : case_code) {
        const auto c = static_cast<unsigned char>(ch);
        if (c >= 0x80) continue;  // "ACEPACK(TM) 1", "SEMITOP(R)2": the mark is not the outline
        u += static_cast<char>(std::toupper(c));
    }
    static const char* kModuleOutlines[] = {"MODULE",    "ACEPACK",  "INT-A-PAK", "ECONO",
                                            "EASYPACK",  "AG-EASY",  "PRIMEPACK", "AG-PRIME",
                                            "62MM",      "SEMITRANS", "SEMITOP",  "SKIIP",
                                            "EMIPAK",    "AG-IHM",   "AG-IHV"};
    for (const char* o : kModuleOutlines)
        if (u.find(o) != std::string::npos) return true;
    // Vishay's MTP module ("MTP", "12-MTP") as a whole word, and Microchip's SP1 ... SP6 outlines
    // ("SP3F", "SP6-P") as the whole case string.
    static const std::regex mtp(R"((^|[^A-Z])MTP([^A-Z]|$))");
    static const std::regex sp(R"(^\s*SP[1-6]F?(-P)?\s*$)");
    // Microsemi / Littelfuse D1, D3, D4 module housings and onsemi's F2 PIM housing, as the
    // whole case string (Qarlos r32 seed 35342085, r34 seed 36389375: Littelfuse
    // MG06400D-BN4MM / MG12300D-BN3MM, case "D3", half-bridge modules, were graded
    // minor_review for a discrete TO-264 IXYK220N65A5 / IXYK110N120A4). Every igbts.ndjson
    // record naming one of them is a multi-chip module (Microsemi APTG...D1G/D3G/D4G,
    // Littelfuse MG...D-BN, onsemi FPF2G120BF07AS); "D3PAK" stays the discrete it is.
    // Littelfuse "S3" and Fuji "M274" / "M277" too (owner 2026-11-21, A4, checked against the
    // makers' outlines): S3 is Littelfuse's screw-terminal half-bridge "Package S" (MG06100S-BN4MM
    // datasheet: 2x(IGBT+FWD), M5 terminals, M6 to the sink; MG1750S-BN4MM / MG1775S-BN4MM here),
    // M274 (92 x 45 x 30 mm) and M277 (80 x 110 mm) are Fuji's 2-in-1 "2MBI" packages
    // (2MBI400VB-060-50, 2MBI300XEE170-50; 2MBI...XBE / XEE here).
    static const std::regex dseries(R"(^\s*(D[134]|F2|S3|M27[47])\s*$)");
    return std::regex_search(u, mtp) || std::regex_match(u, sp) || std::regex_match(u, dseries);
}

// The DISCRETE side of the comparison: a case string naming a discrete power outline (TO-xxx,
// D2PAK / DPAK / I2PAK / IPAK / H2PAK, PLUS220/247/264, ISOPLUS, MAX247, T-MAX, SOT-223, an
// Infineon PG-TO / PG-HSIP package, TO-LL, PQFN), or a record that states no case at all
// ("", "Unknown", "-", "Package Unavailable") — the discrete its schema defines it to be. Any
// other case string ("SOT-227", "SMPD", ...) is unknown: it is neither listed
// as a module nor read as a discrete, so it raises no conflict either way. Without that third
// state a Fuji 2MBI module whose case reads "M274" (now a listed module outline) was taken for a discrete and every real
// module offered for it was flagged.
inline bool declares_igbt_discrete(const std::string& case_code) {
    std::string u;
    for (char ch : case_code) {
        const auto c = static_cast<unsigned char>(ch);
        if (c >= 0x80) continue;
        u += static_cast<char>(std::toupper(c));
    }
    const auto b = u.find_first_not_of(" \t");
    if (b == std::string::npos) return true;  // no case on record
    u = u.substr(b, u.find_last_not_of(" \t") - b + 1);
    if (u == "UNKNOWN" || u == "-" || u == "PACKAGE UNAVAILABLE") return true;
    if (declares_igbt_module(u)) return false;
    static const std::regex discrete(
        R"((^|[^A-Z])(TO-?\d|D2PAK|D3PAK|DPAK|I2PAK|IPAK|H2PAK|PLUS2(20|47|64)|ISOPLUS ?(2|I4|I5)|MAX247|T-MAX|SOT-?223|PG-TO|PG-HSIP|TO-LL|PQFN))");
    return std::regex_search(u, discrete);
}

// Why a module <-> discrete IGBT swap is not a substitution, phrased for the direction it
// happened in. Empty when the two sides agree, or when either side's case is neither a module
// outline nor a discrete one (declares_igbt_discrete).
inline std::string igbt_configuration_conflict(const std::string& original_case,
                                               const std::string& substitute_case) {
    const bool o_mod = declares_igbt_module(original_case);
    const bool s_mod = declares_igbt_module(substitute_case);
    if (o_mod == s_mod) return "";
    if (o_mod ? !declares_igbt_discrete(substitute_case) : !declares_igbt_discrete(original_case))
        return "";
    const std::string ratings =
        "its Vces, Ic and Vce(sat) are the module's per-switch ratings, compared here against a "
        "single discrete die, and its board attach, isolation, thermal path and gate drive are a "
        "different design";
    if (s_mod)
        return "this is a multi-chip IGBT POWER MODULE (case '" + substitute_case +
               "'), and the original is a discrete IGBT: no land pattern makes it sit on the "
               "original's pads, and " + ratings;
    return "the original is a multi-chip IGBT POWER MODULE (case '" + original_case +
           "'), and this is a discrete IGBT: it replaces at most one switch of the module, on a "
           "different board and heatsink layout, and " + ratings;
}

// The third state of the comparison above (ABT #2672): one side's case declares a power module
// and the other side's case is neither a module outline nor a discrete one (declares_igbt_discrete:
// "SOT-227", "SMPD", ...), so no conflict can be ESTABLISHED — but nothing establishes the same
// configuration either. BSM150GB170DLCHOSA1 (case "Module") took the IXGN100N170 / IXGN200N170
// SOT-227 parts as clean drop_in with no word about the switch configuration. The decision rests
// on the two case fields only, never on a part number. Empty when no module is declared, when
// both sides declare one, or when igbt_configuration_conflict already decides the pair.
inline std::string igbt_configuration_unverified(const std::string& original_case,
                                                 const std::string& substitute_case) {
    const bool o_mod = declares_igbt_module(original_case);
    const bool s_mod = declares_igbt_module(substitute_case);
    if (o_mod == s_mod) return "";
    if (o_mod ? declares_igbt_discrete(substitute_case) : declares_igbt_discrete(original_case))
        return "";  // an established module <-> discrete conflict, not an unknown
    if (o_mod)
        return "the original is a multi-chip IGBT POWER MODULE (case '" + original_case +
               "'); the substitute's case '" + substitute_case +
               "' does not establish its switch configuration (single switch, half-bridge, "
               "chopper ...) or a co-packed freewheel diode — UNVERIFIED; confirm both from the "
               "datasheets before this swap";
    return "this is a multi-chip IGBT POWER MODULE (case '" + substitute_case +
           "'); the original's case '" + original_case +
           "' does not establish its switch configuration (single switch, half-bridge, chopper "
           "...) or a co-packed freewheel diode — UNVERIFIED; confirm both from the datasheets "
           "before this swap";
}

// ── Quartz crystal load capacitance ──────────────────────────────────────────
// A crystal does not have a frequency on its own: it has a frequency AT a
// specified load capacitance. The board's load network (two capacitors plus
// stray) is designed for that CL, so dropping in a crystal specified for a
// different CL leaves the same load network pulling it to the wrong frequency.
// Nothing about the part looks wrong — the marking still says 16 MHz.
//
// For parallel resonance the pull is
//     f_L = f_s * (1 + C1 / (2 * (C0 + C_L)))
// so swapping C_L(orig) for C_L(sub) shifts the frequency by
//     df/f ~= (C1/2) * (1/(C0 + CL_orig) - 1/(C0 + CL_sub))
// Typical AT-cut values (C1 ~ 5 fF motional, C0 ~ 3 pF shunt) give tens of ppm
// for a few pF of mismatch — usually several times a typical +/-20 ppm budget.
// The estimate below uses those typical values and is reported as an ESTIMATE,
// because the real C1/C0 are per-part and most catalogue records omit them.
inline constexpr double kTypicalMotionalC = 5e-15;  // C1, farads
inline constexpr double kTypicalShuntC = 3e-12;     // C0, farads

// Frequency pull in ppm from using cl_sub where the board expects cl_orig.
// Both in farads. Returns nullopt when either is missing or non-physical.
inline std::optional<double> crystal_pull_ppm(std::optional<double> cl_orig,
                                              std::optional<double> cl_sub) {
    if (!cl_orig || !cl_sub || *cl_orig <= 0 || *cl_sub <= 0) return std::nullopt;
    const double a = kTypicalShuntC + *cl_orig, b = kTypicalShuntC + *cl_sub;
    if (a <= 0 || b <= 0) return std::nullopt;
    return (kTypicalMotionalC / 2.0) * (1.0 / a - 1.0 / b) * 1e6;
}

// True when the record is a passive resonator, whose frequency depends on the
// board's load network. An oscillator (XO/TCXO/VCXO/MEMS) contains its own
// circuit and has no load-capacitance dependency, so the gate must not fire.
//
// `technology` is the authoritative discriminator and device_type is only a
// fallback: in TAS every timing part sits under the `timeBase.oscillator`
// container, so device_type reads "oscillator" even for a plain quartz crystal.
// Treating that as disqualifying silently disabled this gate on all 518 crystals
// in the catalogue. The data confirms the rule cleanly — load capacitance is
// present on 99% of technology=quartzCrystal parts and on 0% of every active
// type (crystalOscillator, mems, tcxo, ocxo, vcxo, programmable).
inline bool is_passive_resonator(const std::string& technology, const std::string& device_type) {
    const std::string t = lower_copy(technology);
    if (!t.empty()) {
        if (contains(t, "oscillator") || contains(t, "tcxo") || contains(t, "vcxo") ||
            contains(t, "ocxo") || contains(t, "mems") || contains(t, "programmable"))
            return false;
        return contains(t, "crystal") || contains(t, "quartz") || contains(t, "resonator");
    }
    const std::string d = lower_copy(device_type);
    return contains(d, "crystal") || contains(d, "resonator");
}

// ── Timing technology crossings (owner decisions 2026-11-13) ─────────────────
// A timing part's technology (TDAS utils.json#/$defs/oscillatorTechnology) is an identity,
// with exactly two owner-approved exceptions, both between fixed-frequency complete
// oscillators:
//   MemsQuartz   — a MEMS oscillator ("mems") and a quartz XO ("crystalOscillator") stand in
//                  for each other, in either direction. Graded at most major_review with a
//                  note: jitter / phase noise, shock and vibration, aging and start-up differ.
//   TcxoUpgrade  — a TCXO ("tcxo") offered for a quartz-XO original only: an upgrade, graded
//                  at most minor_review, with a note on its higher supply current and cost.
//                  An XO for a TCXO original, and a TCXO for a MEMS original, stay excluded.
// Every other pair of different technologies (VCXO, OCXO, programmable, siliconRC, a crystal
// or ceramic resonator against anything else) is None: a strict identity. The values are the
// schema's enum strings, compared exactly. web/src/crossref.js timingTechnologyCross is the
// pool pre-gate's copy of this function: keep the two in step.
enum class TimingTechCross { Same, MemsQuartz, TcxoUpgrade, None };

inline TimingTechCross timing_technology_cross(const std::string& original,
                                               const std::string& substitute) {
    if (original == substitute) return TimingTechCross::Same;
    const bool o_mems = original == "mems", o_xo = original == "crystalOscillator";
    const bool s_mems = substitute == "mems", s_xo = substitute == "crystalOscillator";
    if ((o_mems && s_xo) || (o_xo && s_mems)) return TimingTechCross::MemsQuartz;
    if (o_xo && substitute == "tcxo") return TimingTechCross::TcxoUpgrade;
    return TimingTechCross::None;
}

// ── Semiconductor process technology ─────────────────────────────────────────
// Si, SiC and GaN are not drop-in for one another even at matching Vds/Id: gate
// drive differs (GaN needs a tightly controlled, lower Vgs and has no body
// diode in the usual sense; SiC typically wants a higher, often negative-off
// drive). A swap across processes is a gate-driver redesign, not a substitution.
inline std::string process_technology(const std::string& raw) {
    const std::string t = lower_copy(raw);
    if (contains(t, "gan")) return "GaN";
    if (contains(t, "sic") || contains(t, "silicon carbide")) return "SiC";
    if (contains(t, "si") || contains(t, "silicon")) return "Si";
    return "";
}

inline std::string process_conflict(const std::string& original, const std::string& substitute) {
    const std::string o = process_technology(original), s = process_technology(substitute);
    if (o.empty() || s.empty() || o == s) return "";
    return o + " device replaced by " + s +
           ": different gate-drive requirements — not a drop-in without driver changes";
}

}  // namespace kelvin::crossref
