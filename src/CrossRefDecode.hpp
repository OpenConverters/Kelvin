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
enum class MpnMaker {
    Unknown, Murata, Tdk, Kemet, Yageo, Littelfuse, Nichicon, Panasonic, Samwha, Venkel
};

inline MpnMaker mpn_maker(const std::string& manufacturer) {
    static const std::map<std::string, MpnMaker> makers{
        {"murata", MpnMaker::Murata}, {"tdk", MpnMaker::Tdk},
        {"kemet", MpnMaker::Kemet},   {"yageo", MpnMaker::Yageo},
        {"littelfuse", MpnMaker::Littelfuse},
        {"nichicon", MpnMaker::Nichicon},
        {"panasonic", MpnMaker::Panasonic},
        {"samwha", MpnMaker::Samwha}, {"venkel", MpnMaker::Venkel}};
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
    // KEMET's C1076 ordering table lists AUTO7210 and AUTO7411 as automotive codes chosen by case
    // size (ABT #4061: C0805C225K3RACAUTO7210 took commercial TDK parts with no automotive row).
    // The catalogue also holds AUTO7280 / 7289 / 7805 / 7810, which were not looked up: not read.
    static const std::regex kemet_auto(R"(AUTO(7210|7411)?$)", std::regex::icase);
    const bool capacitor = category == "capacitor";
    switch (mpn_maker(manufacturer)) {
        case MpnMaker::Murata: return capacitor && std::regex_search(m, murata);
        case MpnMaker::Tdk: return capacitor && std::regex_search(m, tdk);
        case MpnMaker::Kemet: return capacitor && std::regex_search(m, kemet_auto);
        case MpnMaker::Yageo:
            return (capacitor || category == "resistor") && std::regex_search(m, yageo);
        case MpnMaker::Littelfuse:
            return category == "varistor" && std::regex_search(m, auto_suffix);
        case MpnMaker::Nichicon:
        case MpnMaker::Panasonic:
        case MpnMaker::Samwha:
        case MpnMaker::Venkel:
        case MpnMaker::Unknown: return false;
    }
    return false;
}

// ── Capacitor rated voltage / dielectric from the MPN ────────────────────────
struct CapDecode {
    std::optional<double> voltage;   // V
    std::string dielectric;          // "" when not literally present
};

// One maker's two-character rated-voltage code (V). The codes look alike across makers but are
// not one table (3F is 3150 V at Murata and 3000 V at TDK), and other makers use the same
// characters for something else: AVX 08051C104KAT2A has 1 = 100 V then C = X7R, KEMET T491A106
// has a case letter (ABT #3933). Every code below is one the maker's own records support with a
// stated ratedVoltage (v32 public data). Left out because records disagree: Murata 1J (63 V on
// 112 records, 6.3 V on 4), Samwha 0J (6.3 V on 112, 63 V on 8). Every other maker decodes
// nothing: read with these codes, the part numbers of KEMET, Vishay, KYOCERA AVX, Walsin, Samsung,
// Rubycon, Chemi-Con, Eaton and Cornell Dubilier give a wrong voltage more often than the right
// one (39,253 wrong of 40,545 decoded).
inline std::optional<double> cap_voltage_code(MpnMaker maker, const std::string& code) {
    using Table = std::map<std::string, double>;
    static const Table murata{
        {"0D", 2.0},    {"0E", 2.5},    {"0G", 4.0},    {"0J", 6.3},    {"1A", 10.0},
        {"1C", 16.0},   {"1D", 20.0},   {"1E", 25.0},   {"YA", 35.0},   {"1H", 50.0},
        {"1K", 80.0},   {"2A", 100.0},  {"2D", 200.0},  {"2E", 250.0},  {"2W", 450.0},
        {"2H", 500.0},  {"2J", 630.0},  {"3A", 1000.0}, {"3B", 1250.0}, {"3D", 2000.0},
        {"3F", 3150.0}};
    static const Table tdk{
        {"0E", 2.5},    {"0G", 4.0},    {"0J", 6.3},    {"1A", 10.0},   {"1C", 16.0},
        {"1E", 25.0},   {"1V", 35.0},   {"1H", 50.0},   {"1N", 75.0},   {"2A", 100.0},
        {"2D", 200.0},  {"2E", 250.0},  {"2V", 350.0},  {"2W", 450.0},  {"2H", 500.0},
        {"2J", 630.0},  {"3A", 1000.0}, {"3B", 1250.0}, {"3D", 2000.0}, {"3F", 3000.0}};
    static const Table nichicon{
        {"0E", 2.5},   {"0G", 4.0},   {"0J", 6.3},   {"1A", 10.0},  {"1C", 16.0},
        {"1D", 20.0},  {"1E", 25.0},  {"1V", 35.0},  {"1H", 50.0},  {"1J", 63.0},
        {"1K", 80.0},  {"2A", 100.0}, {"2B", 125.0}, {"2C", 160.0}, {"2Z", 180.0},
        {"2D", 200.0}, {"2P", 220.0}, {"2E", 250.0}, {"2F", 315.0}, {"2V", 350.0},
        {"2G", 400.0}, {"2W", 450.0}, {"2H", 500.0}, {"2L", 550.0}, {"2X", 600.0},
        {"2J", 630.0}};
    static const Table panasonic{
        {"0D", 2.0},   {"0E", 2.5},   {"0G", 4.0},   {"0J", 6.3},   {"0K", 8.0},
        {"1A", 10.0},  {"1B", 12.5},  {"1C", 16.0},  {"1D", 20.0},  {"1E", 25.0},
        {"1V", 35.0},  {"1H", 50.0},  {"1J", 63.0},  {"1K", 80.0},  {"2A", 100.0},
        {"2C", 160.0}, {"2D", 200.0}, {"2E", 250.0}, {"2V", 350.0}, {"2G", 400.0},
        {"2W", 450.0}};
    static const Table samwha{
        {"0G", 4.0},   {"1A", 10.0},  {"1C", 16.0},  {"1E", 25.0},  {"1V", 35.0},
        {"1H", 50.0},  {"1J", 63.0},  {"1K", 80.0},  {"2A", 100.0}, {"2C", 160.0},
        {"2D", 200.0}, {"2E", 250.0}, {"2G", 400.0}, {"2W", 450.0}};
    const Table* t = nullptr;
    switch (maker) {
        case MpnMaker::Murata: t = &murata; break;
        case MpnMaker::Tdk: t = &tdk; break;
        case MpnMaker::Nichicon: t = &nichicon; break;
        case MpnMaker::Panasonic: t = &panasonic; break;
        case MpnMaker::Samwha: t = &samwha; break;
        case MpnMaker::Kemet:
        case MpnMaker::Yageo:
        case MpnMaker::Littelfuse:
        case MpnMaker::Venkel:
        case MpnMaker::Unknown: return std::nullopt;
    }
    const auto it = t->find(code);
    return it == t->end() ? std::nullopt : std::optional<double>(it->second);
}

// Best-effort decode of rated voltage (and dielectric when literal). Returns an
// empty voltage when nothing is confidently decodable — never guesses; a maker
// that is not stated, or not one of the tables above, decodes no voltage. Murata
// encodes the dielectric as a coded temperature characteristic rather than
// literally, so it is only read where it appears verbatim.
inline CapDecode decode_cap_mpn(const std::string& mpn, const std::string& manufacturer = "") {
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
    const MpnMaker maker = mpn_maker(manufacturer);
    if (maker == MpnMaker::Venkel) {
        // Venkel writes the voltage as an EIA code, 3 digits right after the dielectric literal
        // (two significant figures x 10^multiplier): C0805X7R500104K is 50 V. No Venkel record is
        // in the catalogue to check it on. Read for any other maker those digits are usually the
        // capacitance (Cal-Chip GMC21X7R106K25NT is 10 uF, 25 V).
        static const std::regex eia(R"((?:C0G|NP0|X[5678][RST]|Y5V|Z5U)(\d)(\d)(\d))");
        std::smatch em;
        if (std::regex_search(m, em, eia))
            out.voltage = std::stoi(em[1].str() + em[2].str()) *
                          std::pow(10.0, std::stoi(em[3].str()));
        return out;
    }
    // Panasonic writes the code in its electrolytic lines (EEU, EEE, EEH, ...); its film and
    // chip lines (ECQ, ECW, EZP) use other tables.
    if (maker == MpnMaker::Panasonic && m.compare(0, 2, "EE") != 0) return out;
    // The 2-char voltage code immediately before the 3-digit capacitance code; the last one.
    static const std::regex vcode(R"(([0-9][A-Z]|YA)(\d{3})[A-Z])");
    std::string last;
    for (auto it = std::sregex_iterator(m.begin(), m.end(), vcode);
         it != std::sregex_iterator(); ++it)
        last = (*it)[1].str();
    out.voltage = cap_voltage_code(maker, last);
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
