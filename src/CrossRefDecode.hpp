// MPN decoding + MLCC DC-bias — ported from Heaviside's crossref_pipeline.py
// (_AUTOMOTIVE_MPN_PAT / _decode_cap_mpn / _is_automotive_grade) and
// param_check.py (effective_capacitance_at_bias / mlcc_bias_param).
//
// Why decode the MPN at all: these gates must fire even when the ORIGINAL is not
// in the catalogue. An engineer cross-referencing a part we have no record of
// still deserves to be told that the proposed substitute is a commercial part
// standing in for an automotive one, or is rated for less voltage.
//
// Everything here is conservative by construction: an unrecognised MPN decodes to
// nothing rather than to a guess, because a wrong decode would mis-gate a real
// part. Only well-known vendor conventions are listed.
#pragma once
#include <cctype>
#include <cmath>
#include <map>
#include <optional>
#include <regex>
#include <string>

#include "MfrPolicy.hpp"  // norm_mfr

namespace kelvin::crossref {

// ── Whose part-numbering convention applies ──────────────────────────────────
// A part number means something only under its own maker's numbering, so every decode below is
// chosen from the maker the record states (manufacturerInfo.name, the spec's `manufacturer`).
// The names are the catalogue's, compared whole; any other name, or none, decodes nothing.
enum class MpnMaker { Unknown, Murata, Tdk, Kemet, Yageo, Littelfuse };

inline MpnMaker mpn_maker(const std::string& manufacturer) {
    static const std::map<std::string, MpnMaker> makers{
        {"murata", MpnMaker::Murata}, {"tdk", MpnMaker::Tdk},
        {"kemet", MpnMaker::Kemet},   {"yageo", MpnMaker::Yageo},
        {"littelfuse", MpnMaker::Littelfuse}};
    const auto it = makers.find(kelvin::norm_mfr(manufacturer));
    return it == makers.end() ? MpnMaker::Unknown : it->second;
}

// ── The qualification a record states ────────────────────────────────────────
// Read once, here, into a fixed value (ABT #3932): the grade rules decide on the enum. A denial
// ("Non-Automotive", "non-AEC") is recognised before the word it denies.
enum class StatedQualification {
    Unstated,         // no value, or the "-" placeholder
    AecQ,             // names AEC-Q
    AutomotiveLabel,  // "Automotive" without AEC-Q: a market, not a qualification
    Other             // any other grade ("Industrial", "Standard"), or a denial of the two above
};

inline StatedQualification stated_qualification(const std::string& stated) {
    std::string q;
    for (char c : stated) q += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const size_t b = q.find_first_not_of(" \t");
    if (b == std::string::npos) return StatedQualification::Unstated;
    q = q.substr(b, q.find_last_not_of(" \t") - b + 1);
    if (q == "-") return StatedQualification::Unstated;
    // The word appears at least once without "non" / "not" in front of it.
    auto affirmed = [&](const std::string& word) {
        for (size_t at = q.find(word); at != std::string::npos; at = q.find(word, at + 1)) {
            size_t e = at;
            while (e > 0 && (q[e - 1] == ' ' || q[e - 1] == '-')) --e;
            const bool negated = e >= 3 && (q.compare(e - 3, 3, "non") == 0 ||
                                            q.compare(e - 3, 3, "not") == 0) &&
                                 (e == 3 || !std::isalnum(static_cast<unsigned char>(q[e - 4])));
            if (!negated) return true;
        }
        return false;
    };
    if (affirmed("aec")) return StatedQualification::AecQ;
    if (affirmed("automotive")) return StatedQualification::AutomotiveLabel;
    return StatedQualification::Other;
}

// ── AEC-Q automotive grade from the MPN ──────────────────────────────────────
// A maker's automotive series, per family (the grade of the PART, not a preferred vendor). The
// decode is asked only when the record states no qualification. Before ABT #3932 every prefix
// was read for every maker and family, so Bourns and Vanguard inductors (AC1060R, AC2218SQ) were
// graded AEC-Q. Checked against the v32 public data, records stating AEC-Q / stating none /
// stating anything else:
//   * YAGEO AC resistors      8020 / 735 / 0
//   * KEMET ...AUTO capacitors  80 / 29937 / 0
//   * YAGEO AC capacitors        0 / 1504 / 0
//   * TDK CGA capacitors         0 / 3153 / 0
//   * Murata GCM, GCJ, GCG, GRT, KCM, GJ8 capacitors  0 / 10175 / 0
//   * Littelfuse ...AUTO varistors (AUMOV)  0 / 145 / 0 (a varistor record cannot state one)
// Dropped: Murata KRM, "for General Purpose" in Murata's catalogue K70E (GCM, GCJ, GCG, KCM are
// "for Automotive" there, GRT "AEC-Q200 compliant for infotainment"); ^AEC, which matches only
// KYOCERA AVX's AEC aluminium electrolytics, a series name none of whose 39 records states a
// qualification; ^AC for Vishay, whose AC wirewounds are automotive only in the -CS version.
// A magnetic or chip bead is never decoded: its record states part.automotive.
inline bool is_automotive_grade(const std::string& mpn, const std::string& manufacturer = "",
                                const std::string& category = "") {
    const size_t b = mpn.find_first_not_of(" \t");
    if (b == std::string::npos) return false;
    const std::string m = mpn.substr(b, mpn.find_last_not_of(" \t") - b + 1);
    static const std::regex murata(R"(^(GC[MJG]|GRT|GJ8|KCM)\d)", std::regex::icase);
    static const std::regex tdk(R"(^CGA\d)", std::regex::icase);
    static const std::regex yageo(R"(^AC\d)", std::regex::icase);
    static const std::regex auto_suffix(R"(AUTO$)", std::regex::icase);
    const bool capacitor = category == "capacitor";
    switch (mpn_maker(manufacturer)) {
        case MpnMaker::Murata: return capacitor && std::regex_search(m, murata);
        case MpnMaker::Tdk: return capacitor && std::regex_search(m, tdk);
        case MpnMaker::Kemet: return capacitor && std::regex_search(m, auto_suffix);
        case MpnMaker::Yageo:
            return (capacitor || category == "resistor") && std::regex_search(m, yageo);
        case MpnMaker::Littelfuse:
            return category == "varistor" && std::regex_search(m, auto_suffix);
        case MpnMaker::Unknown: return false;
    }
    return false;
}

// ── Capacitor rated voltage / dielectric from the MPN ────────────────────────
struct CapDecode {
    std::optional<double> voltage;   // V
    std::string dielectric;          // "" when not literally present
};

inline std::optional<double> cap_voltage_code(const std::string& code) {
    static const std::map<std::string, double> t{
        {"0E", 2.5},  {"0G", 4.0},   {"0J", 6.3},   {"1A", 10.0},  {"1C", 16.0},
        {"1D", 20.0}, {"1E", 25.0},  {"1V", 35.0},  {"YA", 35.0},  {"1H", 50.0},
        {"2A", 100.0},{"2D", 200.0}, {"2E", 250.0}, {"2W", 450.0}, {"2J", 630.0},
        {"3A", 1000.0}, {"3D", 2000.0}};
    auto it = t.find(code);
    return it == t.end() ? std::nullopt : std::optional<double>(it->second);
}

// Best-effort decode of rated voltage (and dielectric when literal). Returns an
// empty result when nothing is confidently decodable — never guesses. Murata
// encodes the dielectric as a coded temperature characteristic rather than
// literally, so it is only read where it appears verbatim.
inline CapDecode decode_cap_mpn(const std::string& mpn) {
    CapDecode out;
    if (mpn.empty()) return out;
    std::string m;
    for (char c : mpn) m += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));

    static const char* literals[] = {"C0G", "NP0", "X8R", "X7T", "X7S",
                                     "X7R", "X6S", "X5R", "U2J", "Y5V", "Z5U"};
    for (const char* d : literals) {
        if (m.find(d) != std::string::npos) {
            std::string s(d);
            out.dielectric = (s == "C0G" || s == "NP0") ? "C0G/NP0" : s;
            break;
        }
    }
    // Murata/TDK 2-char voltage code immediately before the 3-digit cap code.
    static const std::regex vcode(R"(([0-9][A-Z])(\d{3})[A-Z])");
    std::string last;
    for (auto it = std::sregex_iterator(m.begin(), m.end(), vcode);
         it != std::sregex_iterator(); ++it) {
        last = (*it)[1].str();
    }
    if (!last.empty()) {
        if (auto v = cap_voltage_code(last)) { out.voltage = *v; return out; }
    }
    if (!out.dielectric.empty()) {
        // Venkel/generic: 3 digits right after an explicit dielectric literal is
        // an EIA voltage code (two significant figures x 10^multiplier).
        static const std::regex eia(R"((?:C0G|NP0|X[5678][RST]|Y5V|Z5U)(\d)(\d)(\d))");
        std::smatch em;
        if (std::regex_search(m, em, eia)) {
            int sig = std::stoi(em[1].str() + em[2].str());
            out.voltage = sig * std::pow(10.0, std::stoi(em[3].str()));
        }
    }
    return out;
}

// ── MLCC DC-bias effective capacitance ───────────────────────────────────────
// Class-2 ceramics lose capacitance under DC bias — a "10 uF" X5R can measure
// 3-4 uF at its operating voltage — so comparing nameplate values alone is
// misleading for a substitution. Model C(V) = C_nom / (1 + (V/vth)^k), fitting k
// from the two REAL anchors carried in the catalogue (no estimation):
//   * 50% loss at vthMLCC              -> C(vth) = C_nom/2  (implicit in the form)
//   * capacitanceSaturationMLCC        -> C(v_rated) = sat * C_nom
// Returns nullopt (-> "unverified", never an estimate) when an anchor is missing
// or out of range, and for class-1 (C0G/NP0) parts, which do not bias-derate.
inline std::optional<double> effective_capacitance_at_bias(std::optional<double> c_nom,
                                                           std::optional<double> v_rated,
                                                           std::optional<double> sat_ratio,
                                                           std::optional<double> vth,
                                                           double v_op) {
    if (!c_nom || *c_nom <= 0 || v_op < 0) return std::nullopt;
    if (!vth || *vth <= 0) return std::nullopt;
    if (!sat_ratio || *sat_ratio <= 0 || *sat_ratio >= 1) return std::nullopt;
    if (!v_rated || *v_rated <= 0 || *v_rated == *vth) return std::nullopt;
    double ratio = (1.0 - *sat_ratio) / *sat_ratio;  // = (v_rated/vth)^k
    if (ratio <= 0) return std::nullopt;
    double k = std::log(ratio) / std::log(*v_rated / *vth);
    if (k <= 0) return std::nullopt;
    return *c_nom / (1.0 + std::pow(v_op / *vth, k));
}

}  // namespace kelvin::crossref
