// Physical-fit engine for cross-referencing — ported from Heaviside's
// case_dimensions.py + crossref_pipeline.py (_footprint_penalty / _footprint_tier)
// and guardrails.py (_gfoot_footprint_compatibility mount-type rules).
//
// A substitute must fit the board space the original occupies, so the ranker
// needs real dimensions. Many catalogue records carry only a case-code string,
// so a code is resolved to (L, W, H) from published tables — IPC-7351 / EIA /
// JEDEC outlines and vendor mechanicals. Every number here comes from a
// published table; an unrecognised code yields nullopt (surface the gap, never
// guess a size).
//
// THE central rule (Heaviside's gotcha #4): the same 4-digit string means
// different things per component family — "4020" is 4.0x2.0 mm as a chip but
// 4.0x4.0x2.0 mm on a molded power inductor, and "DxL" on an electrolytic is
// diameter x height. Resolution is therefore CATEGORY-AWARE.
//
// Units: metres throughout, matching both the Python and the TAS mechanical
// fields (datasheetInfo.mechanical.length et al are metres).
#pragma once
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace kelvin::crossref {

// (length, width, height) in metres. EVERY axis is optional, because catalogue
// records are: a drawing may state a length and no width, and height is nullopt
// whenever the code fixes only a footprint (chip MLCC height varies with
// value/dielectric and is not encoded). An axis the record DOES state still
// settles what it settles — see compare_land.
struct Dims {
    std::optional<double> length;
    std::optional<double> width;
    std::optional<double> height;
    // The height is the TABLE's outline value for the code (chip EIA, JEDEC package, tantalum
    // letter), not one the code itself spells out ("8x8x11.7", "10x20", "3528-21"). A code
    // fixes a land; it does not fix how tall one vendor's body is (a "0603" chip resistor
    // ships 0.35 to 0.55 mm), so the ranker never judges clearance from such a height.
    bool height_from_table = false;
    // The same for the LAND axes: length/width are the table's outline for a named code, not
    // a body the record states. Package tables are typical outlines with their own axis
    // conventions (the TO-220 row is width x thickness x height), so a table box is never
    // weighed against a record's drawn body as if it were that part's body (Qarlos
    // 2026-11-09, seed 22041502). See CrossRef.hpp, the same-case rule.
    bool land_from_table = false;
    // Where a table land came from, for the notes that print it (Qarlos bench 20680025:
    // CWR06FH335KCB's case-gate note gave "5.08 x 1.27 mm", which its record states nowhere —
    // it is the CWR06 series' case C). Empty when the land is the record's own drawing.
    std::string land_source;
};

namespace dims_detail {

inline std::string upper(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

inline std::string trim(const std::string& s) {
    size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return "";
    size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

// Uppercase and collapse whitespace/underscores to hyphens, keeping meaningful
// hyphens (SOT-23) — mirrors Python _norm_pkg.
inline std::string norm_pkg(const std::string& s) {
    static const std::regex sep(R"([\s_]+)");
    return std::regex_replace(upper(trim(s)), sep, "-");
}

struct LWH {
    double l, w, h;  // mm; h < 0 means "not fixed by this code"
};

// Chip passives: EIA imperial code -> L, W, H (mm). H applies to thick-film chip
// RESISTORS (near-fixed); for MLCCs it is dropped by the caller.
inline const std::map<std::string, LWH>& chip_imperial() {
    static const std::map<std::string, LWH> t{
        {"01005", {0.40, 0.20, 0.13}}, {"0201", {0.60, 0.30, 0.23}},
        {"0402", {1.00, 0.50, 0.35}},  {"0603", {1.60, 0.80, 0.45}},
        {"0805", {2.00, 1.25, 0.50}},  {"1206", {3.20, 1.60, 0.55}},
        {"1210", {3.20, 2.50, 0.55}},  {"1808", {4.50, 2.00, -1}},
        {"1812", {4.50, 3.20, 0.60}},  {"2010", {5.00, 2.50, 0.55}},
        {"2220", {5.70, 5.00, 0.60}},  {"2225", {5.70, 6.35, 0.60}},
        {"2512", {6.30, 3.20, 0.55}},
    };
    return t;
}

// Metric (IEC) chip codes that are NOT also a standard imperial code, so seeing
// one unambiguously means metric.
inline const std::map<std::string, LWH>& chip_metric() {
    static const std::map<std::string, LWH> t{
        {"1005", {1.00, 0.50, -1}}, {"1608", {1.60, 0.80, -1}}, {"2012", {2.00, 1.25, -1}},
        {"3216", {3.20, 1.60, -1}}, {"3225", {3.20, 2.50, -1}}, {"4520", {4.50, 2.00, -1}},
        {"4532", {4.50, 3.20, -1}}, {"5025", {5.00, 2.50, -1}}, {"5750", {5.70, 5.00, -1}},
        {"6332", {6.30, 3.20, -1}},
    };
    return t;
}

// Molded tantalum EIA letter. A-D agree across KEMET/AVX/Vishay; later letters
// disagree by vendor and are omitted rather than guessed.
inline const std::map<std::string, LWH>& tantalum_letter() {
    static const std::map<std::string, LWH> t{
        {"A", {3.20, 1.60, 1.80}}, {"B", {3.50, 2.80, 1.90}},
        {"C", {6.00, 3.20, 2.50}}, {"D", {7.30, 4.30, 2.80}},
    };
    return t;
}

// A tantalum case LETTER means a size only within the series that defines it (owner
// 2026-11-13). The EIA letters above (A 3216, B 3528, C 6032, D 7343) are what a datasheet
// tabulates under "EIA SIZE"; the MIL extended-range CWR06 system reuses the same letters for
// other bodies (its A is 2.54 x 1.27 mm, not 3.2 x 1.6), and 595D / T95 / 594D draw their own
// A-D bodies (A 3.7 x 1.8 mm). A letter is therefore resolved only for a series whose
// datasheet was checked (Vishay datasheets, retrieved 2026-11-13, against the TAS data-9cb6cf8
// catalogue, where every letter-coded tantalum record is a Vishay series):
//  * EIA letters: 293D, 593D, T83 (doc 40002 / 40005 / 40077, "EIA SIZE" column A 3216-18,
//    B 3528-21, C 6032-28, D 7343-31); T55, T50, T51, TMCH (polymer, docs 40174 / 40254 /
//    40259 / 40182, same EIA column; T55 C is drawn 5.8 mm long under "6032-28").
//  * CWR06 (MIL-PRF-55365/4, doc 40009) and 194D (its commercial twin, doc 40000): the
//    datasheet's own A-H table below.
// Any other series — or a record naming none — resolves no letter: the footprint is then the
// record's own drawing, or unverified. Never the EIA table by default.
inline const std::set<std::string>& tantalum_eia_letter_series() {
    static const std::set<std::string> t{"293D", "593D", "T83", "T55", "T50", "T51", "TMCH"};
    return t;
}

// CWR06 / 194D case table, L x W x H in mm (datasheet nominal; the inch figures are the
// governing ones, L/W/H +/-0.015 in).
inline const std::map<std::string, LWH>& tantalum_cwr06_letter() {
    static const std::map<std::string, LWH> t{
        {"A", {2.54, 1.27, 1.27}}, {"B", {3.81, 1.27, 1.27}}, {"C", {5.08, 1.27, 1.27}},
        {"D", {3.81, 2.54, 1.27}}, {"E", {5.08, 2.54, 1.27}}, {"F", {5.59, 3.43, 1.78}},
        {"G", {6.73, 2.79, 2.79}}, {"H", {7.24, 3.81, 2.79}},
    };
    return t;
}

// The EIA-letter series' own table: the EIA A-D bodies, plus E (7343-43) and V (7343-20), which
// are D's 7.3 x 4.3 mm land at another height (owner 2026-11-13, L2: land = case, the height is
// compared separately). No height is listed for E / V: the case's height is read from its EIA
// designation (tantalum_eia_letter_designation), never from a typical table value.
inline const std::map<std::string, LWH>& tantalum_eia_series_letter() {
    static const std::map<std::string, LWH> t = [] {
        std::map<std::string, LWH> m = tantalum_letter();
        m["E"] = {7.30, 4.30, -1};
        m["V"] = {7.30, 4.30, -1};
        return m;
    }();
    return t;
}

inline const std::map<std::string, LWH>* tantalum_series_letter_table(const std::string& series) {
    const std::string s = upper(trim(series));
    if (tantalum_eia_letter_series().count(s)) return &tantalum_eia_series_letter();
    if (s == "CWR06" || s == "194D") return &tantalum_cwr06_letter();
    return nullptr;
}

// The EIA size code a tantalum case letter IS, within an EIA-letter series (owner 2026-11-13):
// A = 1206 / 3216, B = 1210 / 3528, C = 2312 / 6032, D = 2917 / 7343. The imperial code is
// the identity the case gate compares; the metric code maps onto it. E (7343-43) and V
// (7343-20) are D's 7343 land at another height: land = case, so they map to 2917 like D, and
// the height difference is compared on its own axis (owner 2026-11-13, L2).
inline const std::map<std::string, std::string>& tantalum_eia_letter_imperial() {
    static const std::map<std::string, std::string> t{
        {"A", "1206"}, {"B", "1210"}, {"C", "2312"}, {"D", "2917"}, {"E", "2917"}, {"V", "2917"}};
    return t;
}
// The EIA metric-height designation each EIA-series letter names (L x W in tenths of a mm,
// then the maximum height): A-D from the "EIA SIZE" column of the Vishay datasheets listed
// above (A 3216-18, B 3528-21, C 6032-28, D 7343-31), E 7343-43 and V 7343-20 as the owner gave
// them (2026-11-13). Used only for the height of two cases that share a land.
inline const std::map<std::string, std::string>& tantalum_eia_letter_designation() {
    static const std::map<std::string, std::string> t{
        {"A", "3216-18"}, {"B", "3528-21"}, {"C", "6032-28"},
        {"D", "7343-31"}, {"E", "7343-43"}, {"V", "7343-20"}};
    return t;
}
inline const std::map<std::string, std::string>& tantalum_eia_metric_imperial() {
    static const std::map<std::string, std::string> t{
        {"3216", "1206"}, {"3528", "1210"}, {"6032", "2312"}, {"7343", "2917"}};
    return t;
}

inline const std::map<std::string, LWH>& tantalum_metric() {
    static const std::map<std::string, LWH> t{
        {"1608", {1.60, 0.80, -1}}, {"2012", {2.00, 1.25, -1}}, {"3216", {3.20, 1.60, -1}},
        {"3528", {3.50, 2.80, -1}}, {"6032", {6.00, 3.20, -1}}, {"7343", {7.30, 4.30, -1}},
    };
    return t;
}

// Discrete semiconductor + IC packages: canonical name -> body L, W, H (mm).
inline const std::map<std::string, LWH>& package_mm() {
    static const std::map<std::string, LWH> t{
        {"SOT-23", {2.90, 1.30, 1.10}},   {"SOT-23-5", {2.90, 1.60, 1.10}},
        {"SOT-23-6", {2.90, 1.60, 1.10}}, {"SOT-323", {2.00, 1.25, 0.95}},
        {"SOT-353", {2.00, 1.25, 0.95}},  {"SOT-363", {2.00, 1.25, 0.95}},
        {"SOT-563", {1.60, 1.20, 0.60}},  {"SOT-666", {1.60, 1.20, 0.55}},
        {"SOT-89", {4.50, 2.50, 1.50}},   {"SOT-223", {6.50, 3.50, 1.80}},
        {"SOD-123", {2.70, 1.60, 1.10}},  {"SOD-323", {1.70, 1.25, 0.95}},
        {"SOD-523", {1.20, 0.80, 0.60}},  {"SOD-882", {1.00, 0.60, 0.48}},
        {"SOD-128", {3.80, 2.60, 1.00}},  {"DPAK", {6.10, 6.60, 2.30}},
        {"D2PAK", {10.00, 9.00, 4.50}},   {"TO-220", {10.16, 4.57, 15.70}},
        // TO-247 (owner 2026-11-14): JEDEC TO-247 variation AC, Vishay doc 91360 "TO-247AC"
        // drawing nominals — body width 15.70, thickness 5.02, body length 20.55 mm (the axis
        // order of the TO-220 row). Was 15.90 x 5.30 x 20.00, outside variation AC (20.00 is
        // below its 20.40 mm minimum length).
        {"TO-247", {15.70, 5.02, 20.55}}, {"TO-92", {4.50, 3.80, 5.00}},
        {"POWERPAK-1212-8", {3.30, 3.30, 1.07}}, {"POWERPAK-SO-8", {6.15, 5.15, 1.00}},
        {"SOIC-8", {4.90, 3.90, 1.75}},   {"SOIC-14", {8.65, 3.90, 1.75}},
        {"SOIC-16", {9.90, 3.90, 1.75}},  {"TSSOP-8", {3.00, 4.40, 1.20}},
        {"TSSOP-14", {5.00, 4.40, 1.20}}, {"TSSOP-16", {5.00, 4.40, 1.20}},
        {"MSOP-8", {3.00, 3.00, 1.10}},   {"MSOP-10", {3.00, 3.00, 1.10}},
        // Standard diode and power outlines (owner 2026-11-14). The MOLDED BODY, as the rows
        // above (terminals and leads excluded), L x W in mm; the value is the nominal where the
        // drawing gives one, else the midpoint of its min / max (the resolve_dimensional_values
        // rule); H is the maximum seated height, -1 where the outline fixes none (an axial
        // body's standoff is the lead form's). Each row is the registered outline it names;
        // the numbers are read from a manufacturer drawing OF that registration, because the
        // JEDEC outline documents themselves are behind a login (retrieved 2026-11-14):
        //  DO-214AC (SMA): Vishay doc 95400 "SMA (DO-214AC)", nominal 4.25 x 2.67, H max 2.29
        //    (AOS's DO-214AC drawing gives the same figures).
        {"DO-214AC", {4.25, 2.67, 2.29}},
        //  DO-214AA (SMB): onsemi CASE 403AF, "JEDEC DO-214 variation AA", body 4.05-4.75 x
        //    3.30-3.95, H max 2.65.
        {"DO-214AA", {4.40, 3.63, 2.65}},
        //  DO-214AB (SMC): onsemi CASE 403AG, "JEDEC DO-214 variation AB", body 6.60-7.15 x
        //    5.55-6.25, H max 2.65.
        {"DO-214AB", {6.88, 5.90, 2.65}},
        //  DO-204AL (DO-41): onsemi CASE 59-10, "JEDEC DO-41 outline shall apply", body
        //    4.10-5.20 long, 2.00-2.70 diameter (Vishay's 1N4001 drawing identical).
        {"DO-204AL", {4.65, 2.35, -1}},
        //  DO-204AC (DO-15): Vishay doc 88638 "DO-204AC (DO-15)", body 5.8-7.6 x 2.6-3.6 dia.
        {"DO-204AC", {6.70, 3.10, -1}},
        //  DO-201AD: Vishay doc 88516 "DO-201AD", body 7.2-9.5 x 4.8-5.3 dia (onsemi CASE 267-05
        //    7.30-9.50 x 4.80-5.30).
        {"DO-201AD", {8.35, 5.05, -1}},
        //  DO-220AA (SMP): Vishay doc 96547 "SMP (DO-220AA)", body 3.19-3.61 x 1.88-2.18, H max
        //    1.15.
        {"DO-220AA", {3.40, 2.03, 1.15}},
        //  LFPAK56 (Nexperia SOT669, registered as JEDEC MO-235): SOT669 drawing, body
        //    3.80-4.10 x 4.8-5.0, H max 1.20 (overall with leads 5.8-6.2).
        {"LFPAK56", {3.95, 4.90, 1.20}},
        //  Power56 (PQFN 5 x 6, JEDEC MO-240 issue A variation AA): Fairchild FDMS0308S package
        //    drawing citing MO-240 AA, body 4.90-5.10 x 5.90-6.25, H max 1.10.
        {"POWER56", {5.00, 6.08, 1.10}},
        //  TO-126 (= TO-225AA, ABT #3433): onsemi CASE 77-09 issue AD "TO-225" (BD675 datasheet),
        //    body E 7.40-7.80 wide, A 2.40-3.00 thick, D 10.60-11.10 long: the midpoints, in the
        //    TO-220 row's axis order (width, thickness, length).
        {"TO-126", {7.60, 2.70, 10.85}},
        //  TO-3 (= TO-204AA, ABT #3405): Central's "TO-3 (REV: R2)" drawing (2N5883-5886.PDF),
        //    flange 38.50-39.96 x 25.00-26.67 flat on the board: the midpoints. Height:
        //    onsemi CASE 1-07 (TO-204AA) C max 8.51.
        {"TO-3", {39.23, 25.84, 8.51}},
        //  onsemi's "TO-204-2 / TO-3-2", CASE 197A-05 "TO-204 (TO-3)" (MJ11028 datasheet): flange
        //    A 38.86 x B 25.15-26.67, C max 8.51. The same body on thicker pins, so another case
        //    (transistor_case_groups) with a land of its own.
        {"TO-204-2 / TO-3-2", {38.86, 25.91, 8.51}},
        // ABT #3650, each read from the drawing named:
        //  DO-215AB (SMCG): Vishay doc 88457 (09-Jan-2024) p. 4 "SMCG (DO-215AB)", body 6.60-7.11 x
        //    5.59-6.22 (9.64-10.16 over the gull-wing leads), H max 2.41.
        {"DO-215AB", {6.86, 5.91, 2.41}},
        //  D2PAK, 7 leads: Infineon IRL40SC209 datasheet (2017-05-12) p. 9 "D2Pak - 7 Pin Package
        //    Outline", body E 9.65-10.54 x D 8.38-9.65, H max 4.83. A size, not an identity: the
        //    seven-lead land is not the D2PAK's.
        {"D2PAK 7-pin", {10.10, 9.02, 4.83}},
        //  SOD882BD: Nexperia BZX884S series datasheet rev. 4 p. 10 Fig. 10, "DFN1006BD-2 ... 1 mm x
        //    0.6 mm x 0.47 mm body", H max 0.50.
        {"DFN1006BD-2", {1.00, 0.60, 0.50}},
        //  DFN1006-2 is Nexperia's name for its SOD882, the SOD-882 row above (ABT #4211; Alf
        //    2026-12-27).
        {"DFN1006-2", {1.00, 0.60, 0.48}},
        //  SOT663: Nexperia BZB984 series datasheet rev. 3 p. 7 Fig. 9, body 1.5-1.7 x 1.1-1.3 (1.5-1.7
        //    over the leads), H max 0.6.
        {"SOT663", {1.60, 1.20, 0.60}},
        //  TO-264: onsemi CASE 340G-02 issue J "TO-3BPL (TO-264)" (MJL4281A/D rev. 4 p. 5), body
        //    B 19.3-20.3 wide, C 4.7-5.3 thick, A 28.0-29.0 long, in the TO-220 row's axis order.
        //    IXYS's TO-264 AA (IXGK120N60B3 datasheet) has the same width and thickness (19.81-19.96 x
        //    4.82-5.13) and is shorter (25.91-26.16).
        {"TO-264", {19.80, 5.00, 28.50}},
    };
    return t;
}

// No "DDPAK" -> D2PAK entry: Infineon's D-DPAK / DDPAK is its double-DPAK, top-side-cooled
// outline, a different land from the D2PAK (TO-263), and the alias only waited for a record
// spelled without the hyphen to call the two one package (Qarlos 2026-11-09).
inline const std::map<std::string, std::string>& package_aliases() {
    static const std::map<std::string, std::string> t{
        {"SC-59", "SOT-23"},    {"TO-236", "SOT-23"},   {"SC-59A", "SOT-23"},
        {"SOT-25", "SOT-23-5"}, {"SC-74A", "SOT-23-5"}, {"SC-70", "SOT-323"},
        {"SC-70-3", "SOT-323"}, {"SC-70-5", "SOT-353"}, {"SC-88A", "SOT-353"},
        {"SC-70-6", "SOT-363"}, {"SC-88", "SOT-363"},   {"TO-243", "SOT-89"},
        {"SC-62", "SOT-89"},    {"TO-261", "SOT-223"},  {"SC-73", "SOT-223"},
        {"TO-252", "DPAK"},     {"TO-252AA", "DPAK"},   {"TO-263", "D2PAK"},
        {"TO-263AB", "D2PAK"},  {"SO-8", "SOIC-8"},
        {"SOIC8", "SOIC-8"},    {"SO8", "SOIC-8"},      {"SO-14", "SOIC-14"},
        {"SO-16", "SOIC-16"},
        // The JEDEC TO-220AB is the 3-lead TO-220 row (owner 2026-11-14).
        {"TO-220AB", "TO-220"},
        // Nexperia's own two names for SOT669 (its datasheets print "LFPAK56; Power-SO8"), and
        // the SOT number written beside it. LFPAK56E / LFPAK56D are other outlines and stay out.
        {"LFPAK56; Power-SO8", "LFPAK56"}, {"LFPAK56 (SOT-669)", "LFPAK56"},
        // Central's "TO-92 (TO-92HS)" (143 BJT records, ABT #3405) is sized as the TO-92: the
        // 2N5961-62-63 datasheet draws it as "TO-92 (REV: R1)", body A 4.45-5.21 x G 3.18-4.19 x
        // B 4.32-5.33. Size only: the string is in no case group, so it is not declared the same
        // land as a "TO-92".
        {"TO-92 (TO-92HS)", "TO-92"},
        // Infineon's catalogue spelling of the IRL40SC209's "D2Pak - 7 Pin" (ABT #3650).
        {"D2PAK 7pin (TO-263 7pin)", "D2PAK 7-pin"},
    };
    return t;
}

inline Dims to_metres(const LWH& v) {
    Dims d;
    d.length = v.l / 1000.0;
    d.width = v.w / 1000.0;
    if (v.h > 0) d.height = v.h / 1000.0;
    return d;
}

// The lookup key of a package name: norm_pkg, then a hyphen that only separates the
// letter prefix of a registered name from its digits is dropped ("SOD-323" and "SOD323",
// "TO-220" and "TO220", "SC-70-3" and "SC70-3" are one key). The catalogue writes these
// names both ways (1,119 diode records say "SOD323", 1,057 "SOT23", 173 MOSFETs "TO220")
// and the table held only the hyphenated spelling, so a same-package part resolved no
// dimensions at all and its footprint read 'unknown' with the unknown-dimension penalty
// (Qarlos 2026-11-09, seed 21517857: BZX384-A20 "SOD323" against GDZ20B-G "SOD-323").
// Only a LETTER-hyphen-DIGIT boundary is punctuation: "SOT-23-5" keeps its digit-digit
// hyphen, and "D-DPAK" (Infineon's double DPAK, not a D2PAK) keeps its letter-letter one.
inline std::string pkg_key(const std::string& s) {
    const std::string n = norm_pkg(s);
    std::string out;
    for (size_t i = 0; i < n.size(); ++i) {
        if (n[i] == '-' && i > 0 && i + 1 < n.size() &&
            std::isalpha(static_cast<unsigned char>(n[i - 1])) &&
            std::isdigit(static_cast<unsigned char>(n[i + 1])))
            continue;
        out += n[i];
    }
    return out;
}

inline std::optional<LWH> resolve_package(const std::string& code) {
    // Both tables re-keyed by pkg_key once, so the input and the table compare on the
    // same spelling.
    static const std::map<std::string, std::string> aliases = [] {
        std::map<std::string, std::string> t;
        for (const auto& [k, v] : package_aliases()) t[pkg_key(k)] = pkg_key(v);
        return t;
    }();
    static const std::map<std::string, LWH> table = [] {
        std::map<std::string, LWH> t;
        for (const auto& [k, v] : package_mm()) t[pkg_key(k)] = v;
        return t;
    }();
    std::string key = pkg_key(code);
    // A vendor-prepended NOISE word is tolerated ("PACKAGE-SOT-23" -> "SOT-23"), and only
    // that. The old rule accepted ANY prefix ending in a table name, so every Q-DPAK
    // (90 MOSFETs) resolved to the DPAK outline and the footprint note quoted DPAK's
    // 6.6 x 6.1 mm for a different, larger top-side-cooled package (Qarlos 2026-11-09, seed
    // 20994212, IPDQ65R040CFD7A); ThinDPAK, D-DPAK, DPAKDPAK, ITO-220 and TSOT-23-6 matched
    // the same way. A different prefix is a different outline, so it resolves nothing.
    for (const char* noise : {"PACKAGE-", "PKG-", "CASE-"}) {
        const std::string n = noise;
        if (key.size() > n.size() && key.compare(0, n.size(), n) == 0) {
            key = key.substr(n.size());
            break;
        }
    }
    auto alias = aliases.find(key);
    if (alias != aliases.end()) key = alias->second;
    auto it = table.find(key);
    if (it != table.end()) return it->second;
    return std::nullopt;
}

// The body size a leadless package name WRITES OUT (owner 2026-11-14): "SON (3x3)", "DFN 2x2",
// "QFN 5x6", "WSON 3x3mm", "PQFN 3.3 x 3.3", "DFN5x6-8L" — the generic JEDEC leadless families
// (SON / DFN / QFN, with the thickness / power prefix letters W V U X T P that the JEDEC MO-229 /
// MO-220 family names carry: WSON, VSON, USON, XDFN, TDFN, PQFN ...) followed by ONE "L x W"
// pair in mm and at most a pin-count suffix ("-8L", "-8"). Read as L x W in mm, in the order
// written; no height (the name fixes none). Unambiguous patterns only: anything else in the
// string — a variant letter ("DFN3x3A-8L"), a vendor name ("PowerFLAT 5x6", "SuperSO8 5x6"), a
// second size, a parenthesised vendor alias ("DFN-8 5x6 (SO-8FL)") — and the string resolves
// nothing here. onsemi's "name L x W x H, pitch" form is read too (below). A family name directly before
// four digits ("DFN1006", "DFN2020MD-6") is that family's own code scheme and is not a size.
inline std::optional<LWH> leadless_stated_body(const std::string& code) {
    static const std::regex stated(
        R"(^\s*[WVUXTP]{0,2}(?:SON|DFN|QFN)(?:-?\d{1,2}L?)?\s*(?:\(\s*)?(\d{1,2}(?:\.\d{1,2})?)\s*[xX]\s*(\d{1,2}(?:\.\d{1,2})?)\s*(?:mm)?\s*\)?\s*(?:-\s*\d{1,2}L?)?\s*$)",
        std::regex::icase);
    // onsemi's parametric form (owner 2026-11-14): the family name — optionally with its "W"
    // (wettable-flank) suffix and a pin count — then the body L x W x H in mm and, optionally,
    // the pitch: "DFNW5 4.90x5.90x1.00, 1.27P", "TDFN4 8.00x8.00x1.00, 2.00P", "DFN8 4.9x5.8x0.80",
    // "XDFNW-2 1.00x0.60x0.50, 0.65P". The height is the one the string states. Anything after
    // the pitch ("WDFNW8 3.3x3.3, 0.65P (Full-Cut 8FL WF)") is a vendor tail: nothing is read.
    static const std::regex stated_lwh(
        R"(^\s*[WVUXTP]{0,2}(?:SON|DFN|QFN)W?(?:-?\d{1,2})?\s+(\d{1,2}(?:\.\d{1,2})?)\s*[xX]\s*(\d{1,2}(?:\.\d{1,2})?)\s*[xX]\s*(\d(?:\.\d{1,2})?)(?:\s*,?\s*\d(?:\.\d{1,2})?\s*P)?\s*$)",
        std::regex::icase);
    std::smatch m;
    if (std::regex_match(code, m, stated_lwh)) {
        const double l = std::stod(m[1].str()), w = std::stod(m[2].str()), h = std::stod(m[3].str());
        if (!(l >= 0.5 && l <= 15.0 && w >= 0.5 && w <= 15.0 && h >= 0.1 && h <= 5.0))
            return std::nullopt;
        return LWH{l, w, h};
    }
    if (!std::regex_match(code, m, stated)) return std::nullopt;
    const double l = std::stod(m[1].str()), w = std::stod(m[2].str());
    // A pin count fused to the family name must not be read as the size ("SON8 3x3" reads
    // 3 x 3 through the group above; "SON 83x3" never matches the one-or-two-digit size).
    if (!(l >= 0.5 && l <= 15.0 && w >= 0.5 && w <= 15.0)) return std::nullopt;
    return LWH{l, w, -1};
}

}  // namespace dims_detail

// Defined below: the discrete package identity groups, used by resolve_dimensions to
// size a name the table holds under another member of its group ("SMC (DO-214AB)",
// "TO252 (DPAK)").
inline std::string canonical_mosfet_case(const std::string& s);
inline const std::vector<std::vector<std::string>>& transistor_case_groups();
inline std::string canonical_transistor_case(const std::string& s);
inline std::string canonical_diode_case(const std::string& s);
inline const std::vector<std::vector<std::string>>& mosfet_case_groups();
inline const std::vector<std::vector<std::string>>& diode_case_groups();

// A capacitor case code that is a single letter: a tantalum case letter, whose meaning is
// series-specific (see tantalum_series_letter_table).
inline bool is_case_letter(const std::string& case_code) {
    const std::string raw = dims_detail::trim(case_code);
    return raw.size() == 1 && std::isalpha(static_cast<unsigned char>(raw[0]));
}

// The body a tantalum case letter names WITHIN its series, metres; nullopt when the series is
// not one whose letter system was checked, or the letter is not in its table. The land and
// height are flagged as table values, exactly as resolve_dimensions flags the EIA letters.
inline std::optional<Dims> resolve_tantalum_letter(const std::string& case_code,
                                                   const std::string& series) {
    using namespace dims_detail;
    if (!is_case_letter(case_code)) return std::nullopt;
    const auto* table = tantalum_series_letter_table(series);
    if (!table) return std::nullopt;
    auto it = table->find(upper(trim(case_code)));
    if (it == table->end()) return std::nullopt;
    Dims d = to_metres(it->second);
    d.height_from_table = d.height.has_value();
    d.land_from_table = true;
    d.land_source = "the " + upper(trim(series)) + " series' case " + upper(trim(case_code)) +
                    " in its case table";
    return d;
}

// Resolve a case/package code to physical dimensions (metres), category-aware.
// nullopt when the code is not recognised — never a guess.
//
// `leaded_body`: the part is a LEADED body (a through-hole mount or an axial / radial form on
// record). A chip case table — EIA chip codes, the molded-tantalum letters and their metric
// footprints — describes an SMD body and its pads, so it must not size a leaded body: the
// axial M39003/01-2751/PR (case "B") was sized as an EIA 3528 tantalum chip and its radial
// candidates graded "one case size larger" against it (Qarlos 2026-11-09, seed 20994212).
// Named packages and can codes ("10x20") still resolve; a chip code on a leaded body does not.
inline std::optional<Dims> resolve_dimensions(const std::string& case_code,
                                              const std::string& category,
                                              bool leaded_body = false) {
    using namespace dims_detail;
    std::string raw = trim(case_code);
    if (raw.empty()) return std::nullopt;
    std::string cat = category;
    for (auto& c : cat) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    auto from_table = [&raw](const LWH& v) {
        Dims d = to_metres(v);
        d.height_from_table = d.height.has_value();
        d.land_from_table = true;
        d.land_source = "the case table's outline for '" + raw + "'";
        return d;
    };

    // 1) Named packages (SOT/SOD/TO/DPAK/SOIC/...) and their aliases.
    if (auto pkg = resolve_package(raw)) return from_table(*pkg);

    // 1a) Discrete semiconductors: a name the table holds under ANOTHER member of its package
    //     identity group (canonical_diode_case / canonical_mosfet_case /
    //     canonical_transistor_case), e.g. "SMC (DO-214AB)", "DO-214AA (SMB)", "TO252 (DPAK)", "DPAK-3 / TO-252-3". The group is one registered
    //     outline, so its table row sizes every spelling the identity gate already calls the
    //     same case. Members that resolve to two different rows would be a table error: thrown,
    //     never resolved to either.
    //     Diodes consult the transistor power outlines SECOND (ABT #2682, owner 2026-11-30):
    //     a rectifier in "DPAK-3" / "TO-252" / "D2PAK-3" is the same registered outline as the
    //     MOSFET of that name, but the diode groups hold only diode outlines, so onsemi's
    //     MURD320T4G "DPAK-3" resolved no body and SMA -> DPAK-3 never reached the 2x
    //     footprint-area rule (a 'warn' / minor_review where SMA -> TO-220 failed).
    auto from_groups = [&](const std::string& canon,
                           const std::vector<std::vector<std::string>>& groups)
        -> std::optional<Dims> {
        for (const auto& g : groups) {
            if (g.front() != canon) continue;
            std::optional<LWH> hit;
            for (const auto& member : g) {
                auto r = resolve_package(member);
                if (!r) continue;
                if (hit && (hit->l != r->l || hit->w != r->w || hit->h != r->h))
                    throw std::logic_error("resolve_dimensions: package group '" + g.front() +
                                           "' resolves to two different table outlines");
                hit = r;
            }
            if (hit) return from_table(*hit);
        }
        return std::nullopt;
    };
    if (cat == "diode") {
        if (auto d = from_groups(canonical_diode_case(raw), diode_case_groups())) return d;
        if (auto d = from_groups(canonical_mosfet_case(raw), mosfet_case_groups())) return d;
    } else if (cat == "mosfet") {
        if (auto d = from_groups(canonical_mosfet_case(raw), mosfet_case_groups())) return d;
    } else if (cat == "bjt" || cat == "igbt") {
        // BJTs and IGBTs through their own groups (ABT #3433): without them "D2PAK-3 /
        // TO-263-2", "SOT-223-4 / TO-261-4" and "TO-225-3" resolved no body, so a SOT666
        // ZXTN26070CV taking FJB102TM (47x its area) never reached the 2x footprint-area rule
        // and stayed a WARN, while the smaller LFPAK56 FAILed.
        if (auto d = from_groups(canonical_transistor_case(raw), transistor_case_groups()))
            return d;
    }

    // 1b) A leadless package name that writes its body size out ("SON (3x3)", "QFN 5x6").
    if (auto stated = leadless_stated_body(raw)) {
        Dims d = to_metres(*stated);  // a stated height is the string's own, not a table's
        d.land_from_table = true;
        d.land_source = "the body size its case string states ('" + raw + "')";
        return d;
    }

    // 2) Molded tantalum EIA letter (single A-D), capacitors only. This lookup has no series
    //    to go on; the ranker (CrossRef.hpp dims_of) never reaches it for a letter code — it
    //    resolves letters through resolve_tantalum_letter, which honours the series.
    if (cat == "capacitor" && !leaded_body) {
        auto it = tantalum_letter().find(upper(raw));
        if (it != tantalum_letter().end()) return from_table(it->second);
    }

    // 3) Aluminium electrolytic / any "DxL" can code -> diameter x diameter x length.
    //    A THREE-token "LxWxH" (an SMD vertical-chip can: "6.3x6.3x5.8", "8x8x11.7") is
    //    read first and as stated: the DxL pattern below matches its first two tokens and
    //    took the second WIDTH for the length, so a 5.8 mm tall can was compared as 6.3 mm
    //    and an 11.7 mm one as 8 mm, and the height verdicts were wrong both ways
    //    (ABT #2030).
    if (cat == "capacitor" || cat.empty()) {
        static const std::regex lwh(
            R"((?:^|[^0-9.])(\d{1,3}(?:\.\d{1,2})?)\s*[xX]\s*(\d{1,3}(?:\.\d{1,2})?)\s*[xX]\s*(\d{1,3}(?:\.\d{1,2})?)(?:[^0-9.]|$))");
        std::smatch m;
        if (std::regex_search(raw, m, lwh)) {
            const double l = std::stod(m[1].str()), w = std::stod(m[2].str()),
                         h = std::stod(m[3].str());
            if (l > 0 && w > 0 && h > 0 && l <= 100 && w <= 100 && h <= 100)
                return to_metres(LWH{l, w, h});
            return std::nullopt;  // three tokens that are not a body: no guess from two of them
        }
    }
    {
        static const std::regex dxl(R"((\d{1,2}(?:\.\d)?)\s*[xX]\s*(\d{1,3}(?:\.\d)?))");
        std::smatch m;
        if (std::regex_search(raw, m, dxl) && (cat == "capacitor" || cat.empty())) {
            double d = std::stod(m[1].str()), ln = std::stod(m[2].str());
            // Guard against a "4x4" that is really a footprint: a can's length is
            // comparable to or greater than its diameter.
            if (d <= 25 && ln <= 60 && ln >= d * 0.4) return to_metres(LWH{d, d, ln});
        }
    }

    // 4) Four-digit numeric codes — meaning depends on family.
    //    Never inside a NAMED package family: Nexperia's DSN0603-2 is a 0.6 x 0.3 mm
    //    silicon outline whose name happens to contain "0603", and the search below read it
    //    as the imperial 0603 chip (1.6 x 0.8 mm) — Qarlos r28 seed 33352234,
    //    JAN1N6857UR-1 -> PMEG3005ESFYL. The digits of a named family (DSN, DFN, SOD, QFN,
    //    ...) belong to that family's own size scheme, which this table does not hold, so
    //    the string resolves nothing here. "SC" is not in the list: WIMA's "SMD SC1812" is
    //    the 1812 chip size.
    static const std::regex named_family(
        R"((?:DSN|DFN|SON|QFN|SOD|SOT|SLP|LLP|MLP|CSP|LGA|BGA)[-_ ]?\d{4})",
        std::regex::icase);
    if (std::regex_search(raw, named_family)) return std::nullopt;
    static const std::regex four(R"((?:^|[^0-9])(\d{4})(?:[^0-9]|$))");
    std::smatch fm;
    if (!leaded_body && std::regex_search(raw, fm, four)) {
        const std::string code = fm[1].str();
        // 4a) Chip passives (and chip inductors): imperial EIA first.
        // A tantalum metric size WITH its height suffix ("3216-18", "7343-31": EIA 535) is read
        // before the chip tables: 3216, 2012 and 1608 are metric chip codes too, and the chip row
        // dropped the stated 1.8 mm (ABT #3936).
        if (cat == "capacitor") {
            static const std::regex with_height(R"((?:^|[^0-9])(\d{4})-(\d{2})(?:[^0-9]|$))");
            std::smatch hm;
            if (std::regex_search(raw, hm, with_height)) {
                auto tan = tantalum_metric().find(hm[1].str());
                if (tan != tantalum_metric().end()) {
                    LWH v = tan->second;
                    v.h = std::stod(hm[2].str()) / 10.0;
                    return to_metres(v);
                }
            }
        }
        // 0505, capacitors only (ABT #3650): Vishay VJ HIFREQ series, doc 45258 (30-Apr-2024) p. 4
        // "Dimensions", case 0505: L and W 0.055 in (1.40 mm) nominal. A magnetic "0505" is its own
        // family's code and is not read here.
        if (cat == "capacitor" && code == "0505") return from_table(LWH{1.40, 1.40, -1});
        auto imp = chip_imperial().find(code);
        if (imp != chip_imperial().end()) {
            LWH v = imp->second;
            // MLCC height varies with value/dielectric -> drop it; resistors keep it.
            if (cat != "resistor") v.h = -1;
            return from_table(v);
        }
        // 4b) Molded power inductor: NNMM = square footprint (NN) x height (MM),
        //     both in tenths of a mm. "4020" -> 4.0 x 4.0 x 2.0 mm.
        if (cat == "magnetic" || cat == "inductor" || cat == "chipbead") {
            double side = std::stod(code.substr(0, 2)) / 10.0;
            double hgt = std::stod(code.substr(2, 2)) / 10.0;
            if (side >= 0.5 && side <= 30 && hgt >= 0.3 && hgt <= 25)
                return to_metres(LWH{side, side, hgt});
        }
        // 4c) Metric chip code — never for a diode (ABT #2954). The diode catalogue's bare
        //     four-digit cases are Bourns chip-diode sizes in the IMPERIAL scheme (0402, 0603,
        //     0805, 1206, 1005, 1607, 2320; Taiwan Semiconductor's 0603 / 0805): its 45
        //     CD1005-Z records state "1005", which the Bourns CD0603/1005-Z datasheet prints as
        //     "1005(2512)", a 2.40-2.60 x 1.10-1.30 mm body, and this step read it as the
        //     metric 1005 (1.0 x 0.5 mm): CD1005-Z3 against BZX384C3V0 (SOD-323) was given a
        //     1 x 0.5 mm land and a "4.25x larger" area FAIL. No diode record states a metric
        //     chip code, so the metric reading is a guess here; the body stays unresolved
        //     (footprint UNVERIFIED unless the case strings decide it), never a wrong size.
        if (cat != "diode") {
            auto met = chip_metric().find(code);
            if (met != chip_metric().end()) return to_metres(met->second);
        }
        // 4d) Tantalum metric footprint without a height suffix (read above).
        if (cat == "capacitor") {
            auto tan = tantalum_metric().find(code);
            if (tan != tantalum_metric().end()) {
                return to_metres(tan->second);
            }
        }
    }
    return std::nullopt;
}

// ── Footprint-fit penalty (Heaviside _footprint_penalty) ─────────────────────
// Orientation-agnostic on the footprint (a rotated part that still fits is not
// penalised). Weights are Heaviside's: any candidate that fits outranks any
// candidate that doesn't, yet an oversize part stays finite-scored so it can
// still win when it is the only option.
//
// The two LAND axes decide the footprint and nothing else does. Height is a
// separate axis with a separate question (clearance under the enclosure, not
// which pads the part sits on) and is scored by height_fit / height_penalty
// below.
inline constexpr double kFitAreaWeight = 0.5;
inline constexpr double kOversizeBase = 10.0;
inline constexpr double kOversizeScale = 8.0;
// An unknown footprint costs exactly what an established different case does (owner
// 2026-11-13, Y3): an unknown never outranks a known-different land on the footprint term
// alone (it was 2.0 against 2.5, so BAS70L's unknown-footprint MBRS3200T3G headed the
// like-for-like 70 V parts in other cases). Equal, not more: "cannot tell" is not worse
// than an established "no", and the other terms decide between the two.
inline constexpr double kUnknownDimPenalty = 2.5;
inline constexpr double kDimTolerance = 1.02;  // 2% slack for rounding/terminations
inline constexpr double kSlightlyOversizeOverflow = 0.65;  // ~one EIA size up
inline constexpr double kSlightlyOversizeBase = 1.0;
inline constexpr double kSlightlyOversizeScale = 2.5;
// "Case kept" band (strict_case, e.g. magnetics/chip beads). A substitute whose
// every LAND dimension is at least this fraction of the original's is the SAME
// footprint — a true drop-in that keeps the land pattern. Below it the pads no
// longer match, so it is a footprint CHANGE (FootprintTier::Smaller), not a fit.
inline constexpr double kUndersizeBand = 0.85;
inline constexpr double kUndersizeWeight = 2.0;  // ranks a same-size part above a smaller one

// True when BOTH land axes are on record: only then is the box a footprint that
// can be rotated and whose area is known.
inline bool has_land(const Dims& d) {
    return d.length && *d.length > 0 && d.width && *d.width > 0;
}

// True when at least ONE land axis is on record — the least a drawing can state
// and still say something about the land pattern. A drawing that states only a
// HEIGHT is a real drawing (its clearance is judged, see height_fit) but it is
// not a land: nothing about the pads can be compared to it, either way.
inline bool has_any_land(const Dims& d) {
    return (d.length && *d.length > 0) || (d.width && *d.width > 0);
}

// What two boxes can actually be compared on.
//
// When both records state both land axes the compare is orientation-agnostic —
// longest against longest — so a part that fits once rotated still fits. When
// either side states only ONE axis there is no orientation left to choose, so the
// axes are compared BY NAME: length against length, width against width. That is
// a comparison of the same physical axis, not a guess at the missing one.
//
// A partial compare is decisive in ONE direction only. A 3.2 mm body does not sit
// on a 2 mm land however the unstated axis went — turning it to make room puts the
// terminations across the pads, which is a different land pattern either way — and
// a body 40% short of the stated axis cannot reach the same pads. But two axes
// that match say nothing about the axis nobody stated. `fit_known` carries that
// asymmetry: false means "can refute a fit, cannot confirm one". Blanking the
// whole compare instead reported a 1206 body against an 0805 original as
// "footprint": null with no note (ABT #516).
struct LandCompare {
    bool comparable = false;  // the records share at least one land axis
    bool fit_known = false;   // ... and enough of them to CONFIRM a fit
    double overflow = 0.0;    // largest fraction the substitute exceeds by (0 = none)
    double lin = 1.0;         // smallest substitute/original axis ratio (undersize test)
    double area = 1.0;        // substitute/original land area; only meaningful if fit_known
};

inline LandCompare compare_land(const Dims& source, const Dims& candidate) {
    LandCompare r;
    if (has_land(source) && has_land(candidate)) {
        const double s_long = std::max(*source.length, *source.width);
        const double s_short = std::min(*source.length, *source.width);
        const double c_long = std::max(*candidate.length, *candidate.width);
        const double c_short = std::min(*candidate.length, *candidate.width);
        r.comparable = r.fit_known = true;
        r.overflow = std::max({c_long / s_long - 1.0, c_short / s_short - 1.0, 0.0});
        r.lin = std::min(c_long / s_long, c_short / s_short);
        r.area = (c_long * c_short) / (s_long * s_short);
        return r;
    }
    // Half-stated land: the like-named axes both records give, and nothing else.
    // `lin` stays capped at 1.0 so an axis that grew never reads as undersize.
    for (const std::optional<double> Dims::*axis : {&Dims::length, &Dims::width}) {
        const std::optional<double>& s = source.*axis;
        const std::optional<double>& c = candidate.*axis;
        if (!s || !c || *s <= 0 || *c <= 0) continue;
        const double ratio = *c / *s;
        r.comparable = true;
        r.overflow = std::max(r.overflow, ratio - 1.0);
        r.lin = std::min(r.lin, ratio);
    }
    return r;
}

// ── Small bodies: an absolute spread (owner 2026-12-03, ABT #2820) ──────────
// On a small body the 2 % slack is a few hundredths of a millimetre, less than one vendor's
// drawing spread: Pulse PM0603-39NJ-RC (1.65 x 1.05 mm nominal) against Johanson
// LRW0603WJ39NGG001E (1.6 x 1.04 mm, the middle of its 1.397-1.803 x 0.838-1.245 mm drawing)
// read "about one case size larger" at +3.1 %, while the next EIA size up is 2.0 x 1.25 mm.
// Rule: on an original body under kSmallBodyLimitM (its longest land axis), a substitute that
// exceeds it by at most kSmallBodyExcessM on every land axis is the same size: it passes, with
// a note naming both bodies. Larger differences grade as before. Both land axes must be on
// record on both sides (a half land cannot vouch for the axis nobody stated), and no axis may
// be materially shorter (kUndersizeBand): that is a different land, not a spread.
inline constexpr double kSmallBodyLimitM = 2.0e-3;
inline constexpr double kSmallBodyExcessM = 0.1e-3;
inline bool small_body_within_spread(const Dims& source, const Dims& candidate) {
    if (!has_land(source) || !has_land(candidate)) return false;
    const double s_long = std::max(*source.length, *source.width);
    const double s_short = std::min(*source.length, *source.width);
    const double c_long = std::max(*candidate.length, *candidate.width);
    const double c_short = std::min(*candidate.length, *candidate.width);
    if (!(s_long < kSmallBodyLimitM)) return false;
    // A hair of slack for the metre / millimetre round trip of the drawn values.
    const double limit = kSmallBodyExcessM + 1e-9;
    return c_long - s_long <= limit && c_short - s_short <= limit &&
           compare_land(source, candidate).lin >= kUndersizeBand;
}

// ── Axial bodies: a relative spread (owner 2026-12-08, ABT #3239) ──────────
// Two axial resistor bodies whose length and diameter EACH differ by at most
// kAxialBodySpread are the same size: no "one case size larger" tier and no note. Vishay
// RN60C2343BRSL (8.74 x 3.68 mm) against KOA MF1/2CC2343D (9 x 3.5 mm) read "about one case
// size larger" at +3 % length, inside either vendor's drawing tolerance (7.95-9.53 mm and
// 8-10 mm). This extends #2820's same-size idea to the large axial bodies, where 0.1 mm is
// too tight. An axial body is the lying-flat cylinder the extractor folds a stated diameter
// into (fill_dimensions, lies_flat: width = height = diameter, the length along the board);
// the caller adds the mount and technology evidence (not SMD, not MELF).
inline constexpr double kAxialBodySpread = 0.05;
inline bool axial_cylinder_body(const Dims& d) {
    return has_land(d) && d.height && *d.height > 0 && *d.width == *d.height &&
           *d.length > *d.width;
}
inline bool axial_bodies_same_size(const Dims& source, const Dims& candidate) {
    if (!axial_cylinder_body(source) || !axial_cylinder_body(candidate)) return false;
    // The difference is taken against the larger of the two, so the answer is the same in
    // both directions (3.5 against 3.68 mm is 4.9 % either way round). A hair of slack for
    // the metre / millimetre round trip of the drawn values.
    const auto within = [](double a, double b) {
        return std::fabs(a - b) <= (kAxialBodySpread + 1e-9) * std::max(a, b);
    };
    return within(*source.length, *candidate.length) && within(*source.width, *candidate.width);
}

// Categorise the fit of the LAND PATTERN. `strict_case` (magnetics/chip beads)
// additionally splits out a materially SMALLER body as its own tier — the pads
// won't match, so it is not a drop-in even though it physically fits inside the
// original's area. Height is NOT consulted: see height_fit.
enum class FootprintTier { Fits, Smaller, OneSizeLarger, Overflows, Unknown };

inline FootprintTier footprint_tier(const std::optional<Dims>& source,
                                    const std::optional<Dims>& candidate, bool strict_case = false) {
    if (!source || !candidate) return FootprintTier::Unknown;
    const LandCompare lc = compare_land(*source, *candidate);
    if (!lc.comparable) return FootprintTier::Unknown;
    if (lc.overflow > kDimTolerance - 1.0)
        return lc.overflow <= kSlightlyOversizeOverflow ? FootprintTier::OneSizeLarger
                                                        : FootprintTier::Overflows;
    if (strict_case && lc.lin < kUndersizeBand) return FootprintTier::Smaller;
    // The axes that matched cannot vouch for an axis nobody stated.
    return lc.fit_known ? FootprintTier::Fits : FootprintTier::Unknown;
}

inline double footprint_penalty(const std::optional<Dims>& source,
                                const std::optional<Dims>& candidate, bool strict_case = false) {
    if (!source) return 0.0;  // cannot enforce; surfaced separately as a diagnostic
    if (!candidate) return kUnknownDimPenalty;
    const LandCompare lc = compare_land(*source, *candidate);
    switch (footprint_tier(source, candidate, strict_case)) {
        case FootprintTier::Fits:
            // Historical right-sizing: a smaller part is mildly PREFERRED (it frees
            // board space). Kept for chip passives that sit on standard pads.
            if (!strict_case) return kFitAreaWeight * lc.area;
            [[fallthrough]];
        case FootprintTier::Smaller:
            // strict_case: the SAME footprint (case kept) is the true drop-in and must
            // rank first, so score 0 at equal size and PENALISE undersize in proportion
            // to how far under it is — a smaller body is a different land pattern, not a
            // free win.
            return kUndersizeWeight * std::max(0.0, 1.0 - lc.lin);
        case FootprintTier::OneSizeLarger:
            return kSlightlyOversizeBase + kSlightlyOversizeScale * lc.overflow;
        case FootprintTier::Overflows:
            return kOversizeBase + kOversizeScale * lc.overflow;
        case FootprintTier::Unknown:
            break;
    }
    return kUnknownDimPenalty;
}

inline const char* footprint_tier_name(FootprintTier t) {
    switch (t) {
        case FootprintTier::Fits: return "fits";
        case FootprintTier::Smaller: return "smaller";
        case FootprintTier::OneSizeLarger: return "one_size_larger";
        case FootprintTier::Overflows: return "overflows";
        case FootprintTier::Unknown: return "unknown";
    }
    return "unknown";
}

// ── Height / clearance: the OTHER axis, judged on its own ────────────────────
// Height used to ride in the same scalar as the two land dimensions, which made
// the tool say the opposite of the geometry (ABT #513): Würth 74439346100
// (6.36 x 6.56 x 6.0 mm) against Abracon ASPI-104S-100N-T (10.3 x 10.4 x 4.0 mm)
// came out "one_size_larger — about one case size larger, verify board fit". The
// height overshoot cleared `fits`, which skipped the undersize test that would
// have called the 39%-of-the-land body Smaller, and then supplied the only ratio
// the tier was named from. A part cannot be both 37% narrower and one size
// larger; and the real risk — +50% of height — was never mentioned.
//
// The two axes ask different questions: the land decides WHICH PADS the part sits
// on, the height decides whether it clears whatever is above the board. Neither
// answers for the other, so each is classified and reported separately.
enum class HeightFit { Fits, Taller, MuchTaller, Unknown };

// How much taller the substitute is, as a fraction of the original's height
// (0.5 = +50%). 0 when it is no taller; 0 when either side does not state one,
// which is Unknown, not "fits" — callers must test height_fit for that.
inline double height_overflow(const std::optional<Dims>& source,
                              const std::optional<Dims>& candidate) {
    if (!source || !candidate || !source->height || !candidate->height) return 0.0;
    if (*source->height <= 0 || *candidate->height <= 0) return 0.0;
    return std::max(*candidate->height / *source->height - 1.0, 0.0);
}

inline HeightFit height_fit(const std::optional<Dims>& source,
                            const std::optional<Dims>& candidate) {
    if (!source || !candidate || !source->height || !candidate->height) return HeightFit::Unknown;
    if (*source->height <= 0 || *candidate->height <= 0) return HeightFit::Unknown;
    if (*candidate->height <= *source->height * kDimTolerance) return HeightFit::Fits;
    return height_overflow(source, candidate) <= kSlightlyOversizeOverflow ? HeightFit::Taller
                                                                          : HeightFit::MuchTaller;
}

// Clearance penalty, on the same ladder the land oversize term uses so a taller
// part costs what it always cost — only now it ADDS to the land verdict instead
// of replacing it. A SHORTER part is not penalised: it keeps the pads and asks
// less of the enclosure.
inline double height_penalty(const std::optional<Dims>& source,
                             const std::optional<Dims>& candidate) {
    const HeightFit hf = height_fit(source, candidate);
    if (hf == HeightFit::Fits || hf == HeightFit::Unknown) return 0.0;
    const double overflow = height_overflow(source, candidate);
    return hf == HeightFit::Taller ? kSlightlyOversizeBase + kSlightlyOversizeScale * overflow
                                   : kOversizeBase + kOversizeScale * overflow;
}

inline const char* height_fit_name(HeightFit h) {
    switch (h) {
        case HeightFit::Fits: return "fits";
        case HeightFit::Taller: return "taller";
        case HeightFit::MuchTaller: return "much_taller";
        case HeightFit::Unknown: return "unknown";
    }
    return "unknown";
}

// ── Mount-type compatibility (Heaviside guardrails GFoot) ────────────────────
// An SMD part cannot stand in for a leaded one (or vice versa) — it is a board
// respin, not a substitution. Heaviside applies this hard reject; it skips
// inductors/transformers/MOSFETs/diodes, whose package strings vary so much by
// series that generic rules produce too many false positives.
inline const std::vector<std::string>& smd_tokens() {
    static const std::vector<std::string> t{
        "0201", "0402", "0603", "0805", "1206", "1210", "1812", "2010", "2512", "2920",
        "DFN",  "SON",  "TDFN", "CSP",  "SOT",  "SOIC", "SOP",  "DPAK", "D2PAK",
        "QFN",  "BGA",  "LGA",  "SMA",  "SMB",  "SMC",
        // Infineon's TSLP ("Thin Small Leadless Package"; PG-TSLP-3-1 is a 1.0 x 0.6 x
        // 0.35 mm leadless body with a footprint drawing, distributors list BC847BL3E6327 as
        // surface mount) is an SMD outline like DFN / SON. Unclassified, BC847BL3 "TSLP-3-1" read mount 'not
        // stated' and through-hole TO-92 BC550CTA ranked first for it at minor_review instead
        // of being rejected as a different board process (ABT #3186).
        "TSLP",
        // SOJ, small outline with J leads: soldered on the board surface like SOIC / SOP. The only
        // case strings naming it are 60 crystals ("4-SOJ, 9.40mm pitch"), none with a stated mount;
        // the ECX-3SX sheet of ECS-60-32-7SX-TR is titled "SMD CRYSTAL". It took the through-hole
        // ATS060A at minor_review (ABT #4144; every family scanned on TAS 179d9a8).
        "SOJ"};
    return t;
}

inline const std::vector<std::string>& leaded_tokens() {
    static const std::vector<std::string> t{
        "DIP", "PDIP", "TO-220", "TO-247", "TO-218", "TO-3P", "TO-126", "TO-92",
        "SIP", "RADIAL", "AXIAL", "THRU-HOLE", "THROUGH", "THT", "SNAP-IN",
        // TO-264 in all its forms (AA / I / K / JD / U / PLUS / -3 / -5): every family's case
        // strings were scanned for a surface-mount or module form (ABT #4144, TAS 179d9a8) and none
        // exists: all 150 MOSFETs and 61 IGBTs naming it state tht, the 15 BJTs state no mount. The
        // SMD MMSTA42 (SOT323) took MJL4281AG (TO-264-3) at minor_review.
        "TO-264"};
    // "SCREW-TERMINAL" is not here: a screw-terminal can is its own mount class ("screw",
    // normalize_mount / mount_class), not a soldered leaded part.
    return t;
}

// A wide-terminal chip code (1225, 0612, 1218, ...; defined with the footprint rules below) is
// an SMD chip outline as surely as the 2512 / 1206 it turns, but none of them is a token
// above: YAGEO AC1225FK-07249RL and AC0612FR-07680RL (case "1225" / "0612", no assembly type
// on record) read as mount 'not stated', and ranked FIRST for the through-hole Stackpole
// RNF12DTE249R / RNMF14DTC680R instead of being rejected as a different board process
// (Qarlos bench seed 20575296). Matched on the WHOLE normalised string, never as a
// substring, so a "12.25 mm" or a part number containing the digits does not classify.
inline bool wide_terminal_chip_code(const std::string& code);
inline std::string normalize_case_code(const std::string& s);
// "SMD" itself, as a WHOLE word of the package string: Digi-Key's "Package / Case"
// descriptors that the timing catalogue carries as its package ("11x5 4-SMD, No Lead",
// "3225 4-SMD", "HC-49/US SMD 4.0mm Height", 14,261 timing records with no assemblyType) say
// outright that the part is surface-mount, yet no token above matched them, so the SMD
// ABC2-7.3728MHZ-4-T read mount 'not stated' and the through-hole WE 830003336 (HC49/4H, tht)
// ranked #1 at minor_review instead of being rejected (Qarlos r26 32200215). A whole word
// only (not inside "SMDIP"), and never the negated "Not SMD" (880 capacitor records use it
// as their case string for a leaded part).
inline bool package_says_smd_word(const std::string& upper_package) {
    const std::string& p = upper_package;
    auto alnum = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; };
    for (std::size_t at = p.find("SMD"); at != std::string::npos; at = p.find("SMD", at + 1)) {
        if (at > 0 && alnum(p[at - 1])) continue;
        if (at + 3 < p.size() && alnum(p[at + 3])) continue;
        if (at >= 4 && p.compare(at - 4, 4, "NOT ") == 0) continue;
        return true;
    }
    return false;
}
// SOT-227 (ISOTOP, "minibloc") is a screw-mounted power package with screw terminals, bolted
// to a heatsink: the "SOT" token does not make it surface-mount. Read as SMD, IXYS
// IXYN120N65B3D1 (assemblyType "chassis", case "SOT-227B") passed the mount gate silently
// against an SMT original and was called "smd" in the mount note against a through-hole one
// (Qarlos r32 seed 35027898, r34 seeds 36284646 / 36389375). It classifies as neither SMD nor
// leaded, so the gate reads it as not established, like the chassis "Module" records.
inline bool names_sot227(const std::string& upper_package) {
    return upper_package.find("SOT-227") != std::string::npos ||
           upper_package.find("SOT227") != std::string::npos;
}
// Two NXP / Philips "SOT" outline numbers are through-hole power packages, not the SMD outlines
// the "SOT" token stands for: SOT-93 (the 3-lead TO-218 class body, 82 BJT records, Bourns
// BUV48 / TIP35 / TIP36) and SOT-32 (the TO-126 outline; owner 2026-11-21, A10, folded it into
// the TO-126 identity group, 26 BJT records, ST BD135-BD140). Read as SMD, Bourns BUV48
// "SOT-93" was "substitute: smd" in the mount note against onsemi NJL3281DG (ABT #2936), and a
// stated-tht TO-218 / TO-126 original would reject it as a different board process. Matched
// as a WHOLE outline name only: "SOT-323" (SC-70) and "SOT-93x" are not "SOT-32" / "SOT-93".
inline bool names_through_hole_sot(const std::string& upper_package) {
    const std::string& p = upper_package;
    auto alnum = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; };
    for (const char* name : {"SOT-93", "SOT93", "SOT-32", "SOT32"}) {
        const std::string n(name);
        for (std::size_t at = p.find(n); at != std::string::npos; at = p.find(n, at + 1)) {
            if (at > 0 && alnum(p[at - 1])) continue;
            if (at + n.size() < p.size() && alnum(p[at + n.size()])) continue;
            return true;
        }
    }
    return false;
}
// The JEITA (EIAJ) "SC-nn" registrations of the surface-mount outlines the catalogue uses
// (ABT #3732). package_aliases() already maps several of them to their JEDEC / NXP names
// (SC-59 = SOT-23, SC-62 = SOT-89, SC-70 = SOT-323, SC-73 = SOT-223, SC-74A = SOT-23-5,
// SC-88 = SOT-363, SC-88A = SOT-353), and the catalogue's own case strings state the others
// beside the SMD name: "SOT-26 (SC-74)", "SOT-523W (SC-75)" / "SOT-543 (SC-75-4)",
// "SOD-523 (SC-79)", "SOT-523 (SC-89)", "SC-82FL / MCPH-4", and Nexperia's SC-90 (SOD323F,
// mechanical.assemblyType "smt" on all its PMEG records). Unclassified, a bare "SC-70" read
// mount 'not stated': ROHM 2SC4081U3T106R (SMD) against Nexperia 2PC4081Q "SC-70" was "mount
// type not established" (Qarlos r48), and a stated-SMD original could not reject a
// through-hole candidate against an SC-xx part. Case-string occurrences on TAS main 3734165:
// SC-70 1,343, SC-79 506, SC-90 348, SC-73 218, SC-88 202, SC-75 82, SC-59 80, SC-89 77,
// SC-74 40, SC-82 4. NOT here: the through-hole registrations (SC-43 TO-92, SC-64 IPAK, SC-65
// TO-3P, SC-67 TO-220F, ...); "TO-3P-3, SC-65-3" (2 IGBT records) stays leaded on its TO-3P.
// Matched as a WHOLE outline name: "SC" not preceded by a letter, an optional hyphen, the two
// digits, and no third digit (a variant suffix "A" / "R" / "FL" / "W" or a pin count "-3" may
// follow: SC-88A, SC-74R-6, SC-70FL, PG-SC59-3, SOT-SC70 all classify).
inline bool names_smd_sc_outline(const std::string& upper_package) {
    static const std::set<int> kSmd{59, 62, 70, 73, 74, 75, 79, 82, 88, 89, 90};
    const std::string& p = upper_package;
    auto digit = [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; };
    for (std::size_t at = p.find("SC"); at != std::string::npos; at = p.find("SC", at + 1)) {
        if (at > 0 && std::isalpha(static_cast<unsigned char>(p[at - 1]))) continue;
        std::size_t d = at + 2;
        if (d < p.size() && p[d] == '-') ++d;
        if (d + 1 >= p.size() || !digit(p[d]) || !digit(p[d + 1])) continue;
        if (d + 2 < p.size() && digit(p[d + 2])) continue;
        if (kSmd.count((p[d] - '0') * 10 + (p[d + 1] - '0'))) return true;
    }
    return false;
}
inline bool is_smd(const std::string& package) {
    if (wide_terminal_chip_code(package)) return true;
    // The bare chip code "2220", whole string only (ABT #3650): a chip outline like the 1812 / 2512
    // tokens. Vishay doc 45199 (08-May-2026), "Surface Mount Multilayer Ceramic Chip Capacitors",
    // lists case code 2220 (p. 7). TDK B72540E0250K062 (varistor, "2220", no mount stated) ranked
    // first for a through-hole original while its 1206 sibling was rejected.
    if (normalize_case_code(package) == "2220") return true;
    const std::string p = dims_detail::upper(package);
    if (names_sot227(p)) return false;
    if (names_through_hole_sot(p)) return false;
    if (names_smd_sc_outline(p)) return true;
    for (const auto& tok : smd_tokens())
        if (p.find(tok) != std::string::npos) return true;
    return package_says_smd_word(p);
}

inline bool is_leaded(const std::string& package) {
    const std::string p = dims_detail::upper(package);
    if (names_through_hole_sot(p)) return true;
    for (const auto& tok : leaded_tokens())
        if (p.find(tok) != std::string::npos) return true;
    return false;
}

// A diode / MOSFET package that is through-hole BY DEFINITION of its JEDEC outline (ABT #3401):
// the flange-mounted straight-lead headers TO-220 (with its isolated ITO-220 / FullPAK forms),
// TO-247, TO-262 (I2PAK, the straight-lead form of the TO-263) and TO-251 (IPAK, the straight-lead
// form of the TO-252), and the axial-lead bodies DO-41 (DO-204AL), DO-15 (DO-204AC) and DO-201.
// The catalogue agrees: of the 1,559 diode and MOSFET records that name one of these outlines and
// state a mount, every one states tht (refresh of 2026-12-03). Any spelling of the dash is read
// ("TO220", "TO-220", "I-PAK"). Left unclassified, as ambiguous: a string that also names a
// surface-mount outline ("I2PAK-3 / D2PAK-3 STRAIGHT LEAD"), and TO-220S / TO-220SM, which are
// gull-wing forms ("TO-220SM(W)" records state smt); TO-220SIS is a FullPAK and stays.
// TO-264 joined them with ABT #4144 (all 150 MOSFET records naming it state tht).
// Separate from leaded_tokens() on purpose: those feed the reject gate of the other families.
inline bool through_hole_by_outline(const std::string& package) {
    if (is_smd(package)) return false;
    const std::string p = dims_detail::upper(package);
    auto alnum = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; };
    auto digit = [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; };
    std::string code;              // letters and digits of p
    std::vector<std::size_t> at;   // their positions in p
    for (std::size_t i = 0; i < p.size(); ++i)
        if (alnum(p[i])) {
            code += p[i];
            at.push_back(i);
        }
    if (code.find("TO252") != std::string::npos || code.find("TO263") != std::string::npos)
        return false;
    bool found = false;
    for (const char* name : {"TO220", "TO247", "TO262", "TO264", "TO251", "I2PAK", "IPAK", "DO41",
                             "DO15", "DO201"}) {
        const std::string n(name);
        const bool pak = n.back() == 'K', to = n[0] == 'T';
        for (std::size_t k = code.find(n); k != std::string::npos; k = code.find(n, k + 1)) {
            const std::size_t b = at[k], e = at[k + n.size() - 1] + 1;
            // A whole name: not the tail of another word ("D2PAK", "DIPAK"), bar the I of
            // ITO-220 / ITO-247, and not the head of a longer number ("DO-150").
            const bool starts = b == 0 || !alnum(p[b - 1]) ||
                                (to && p[b - 1] == 'I' && (b == 1 || !alnum(p[b - 2])));
            const bool ends = e >= p.size() || !(pak ? alnum(p[e]) : digit(p[e]));
            if (!starts || !ends) continue;
            if (n == "TO220" && e < p.size() && p[e] == 'S' && p.compare(e, 3, "SIS") != 0)
                return false;
            found = true;
        }
    }
    return found;
}

// True when the two package strings are opposite mount types (a hard reject).
// Both must classify — an unreadable string never triggers a rejection.
inline bool mount_type_incompatible(const std::string& original, const std::string& substitute) {
    if (original.empty() || substitute.empty()) return false;
    return (is_smd(original) && is_leaded(substitute)) ||
           (is_leaded(original) && is_smd(substitute));
}

// Normalise an explicit mechanical.assemblyType to "smd" / "leaded" / "".
// The catalogue states this directly for many parts, which beats inferring it
// from a package string — the only signal Heaviside had. "chassis" is left
// unclassified rather than forced into one of the two buckets.
// A connector's board attach (CONAS mechanical.mountingStyle) adds four classes of its own,
// each a different board process from SMD, soldered through-hole and one another: "pressfit"
// (a compliant pin pressed into a plated hole, no solder), "skedd" (a solderless direct
// plug-in into plated holes), "panel" (fastened to a panel, not to the board) and "cable"
// (a free-hanging cable-side part with no board attach at all). No PEAS assemblyType uses
// these words, so the other families classify exactly as before.
inline std::string normalize_mount(const std::string& assembly_type) {
    std::string a = assembly_type;
    for (auto& c : a) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (a == "smt" || a == "smd" || a == "surfacemount" || a == "surface_mount") return "smd";
    // "snap-in" is CAS shape.assembly's own enum value (THT / Screw Type / SMT / Snap-In /
    // Chassis Mount): a snap-in can's pins go through plated holes and are wave-soldered, so it
    // is a through-hole board process — the same class leaded_tokens() already gives the
    // "SNAP-IN" package string. Unclassified, a stated Snap-In mount was reported as "not
    // stated" (Qarlos 2026-11-09, 380LX151M450K022 / 475VXH330MEFCSN35X35).
    // "Screw Type" (CAS's enum value) is its own class, "screw": the part is fastened by
    // screw terminals — bolted to bus bars or tagged leads, the can clamped — which is neither
    // reflow on pads nor a soldered through-hole lead, so a screw-terminal part against a
    // radial-leaded or SMT one is an ESTABLISHED mount mismatch, not an unknown. KEMET
    // C315C300JDG5TA7303 (radial THT) was offered Vishay RA012020BB30036BF1 RF power tubes
    // (Screw Type), and Nichicon LNY2W472MSEH (Screw Type) radial cans, with the mount left
    // "not established" (Qarlos 2026-11-09, seeds 21098941 / 22146231). The CAS enum names
    // it outright, so nothing is inferred. "Chassis Mount" stays unclassified, like "chassis".
    if (a == "tht" || a == "th" || a == "throughhole" || a == "through_hole" || a == "radial" ||
        a == "axial" || a == "snap-in" || a == "snapin" || a == "snap_in")
        return "leaded";
    if (a == "screw type" || a == "screw-type" || a == "screw_type" || a == "screw" ||
        a == "screw terminal" || a == "screw-terminal")
        return "screw";
    // "chassis" (PEAS assemblyType) is its own class (owner 2026-11-21, A1): a part bolted to
    // the chassis / heatsink is neither reflowed on pads nor soldered through holes, so chassis
    // against smt or tht is an ESTABLISHED mount mismatch, and chassis against chassis the same
    // mount. Other unclassified strings ("Chassis Mount") keep their old reading.
    if (a == "chassis") return "chassis";
    if (a == "pressfit" || a == "press_fit" || a == "press-fit") return "pressfit";
    if (a == "skedd") return "skedd";
    if (a == "panel") return "panel";
    if (a == "cable") return "cable";
    return "";
}

// Whether a mechanical.assemblyType string names a board attach at all (ABT #2665): a value of
// the PEAS connectionType enum (pin / screw / smt / flyingLead / tht / pcbPad / chassis, compared
// case-insensitively because MAS states the field as free text: "SMT", "THT", "Chassis"), or a
// spelling normalize_mount classifies ("SMD"). Anything else is not a mount and is not read as
// one: 732 magnetic records state assemblyType "Shielded" — a shielding fact filed in the mount
// field — and XT34054-NT's mount became "Shielded". The extractor leaves such a mount unstated;
// it does not reinterpret the string as anything else.
inline bool names_mount(const std::string& assembly_type) {
    if (!normalize_mount(assembly_type).empty()) return true;
    std::string a = assembly_type;
    for (auto& c : a) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return a == "pin" || a == "flyinglead" || a == "pcbpad";
}

// One part's mount class, "smd" / "leaded" / "" (unknown): its EXPLICIT assembly type when
// the record states one, else what its package/case string classifies as. Each side is
// classified on its own, so a record that states "tht" and one that states only a "1210"
// case code are still told apart (MF1/2CC3573F vs ERJS14F3573U, Qarlos 2026-11-08: the
// old pairwise rule fell back to the package strings of BOTH parts, found the axial part
// had none, and said nothing). A package string matching both token sets is unknown.
inline std::string mount_class(const std::string& mount, const std::string& package) {
    const std::string m = normalize_mount(mount);
    if (!m.empty()) return m;
    if (package.empty()) return "";
    if (dims_detail::upper(package).find("SCREW") != std::string::npos) return "screw";
    const bool smd = is_smd(package), leaded = is_leaded(package);
    if (smd == leaded) return "";
    return smd ? "smd" : "leaded";
}

// The shared mount comparison: both classes known and different -> incompatible (a board
// process change, not a substitution); either unknown -> not established. Order of
// evidence: both EXPLICIT assembly types; else both package strings (the pairwise rule this
// always had); else each side's own class (mount_class), which is what catches an explicit
// "tht" against a bare "1210".
enum class MountMatch { Same, Incompatible, Unknown };
inline MountMatch compare_mount(const std::string& o_mount, const std::string& s_mount,
                                const std::string& o_pkg, const std::string& s_pkg) {
    const std::string om = normalize_mount(o_mount), sm = normalize_mount(s_mount);
    if (!om.empty() && !sm.empty())
        return om == sm ? MountMatch::Same : MountMatch::Incompatible;
    const std::string op = mount_class("", o_pkg), sp = mount_class("", s_pkg);
    if (!op.empty() && !sp.empty())
        return op == sp ? MountMatch::Same : MountMatch::Incompatible;
    const std::string o = mount_class(o_mount, o_pkg), s = mount_class(s_mount, s_pkg);
    if (o.empty() || s.empty()) return MountMatch::Unknown;
    return o == s ? MountMatch::Same : MountMatch::Incompatible;
}

inline bool mount_incompatible(const std::string& o_mount, const std::string& s_mount,
                               const std::string& o_pkg, const std::string& s_pkg) {
    return compare_mount(o_mount, s_mount, o_pkg, s_pkg) == MountMatch::Incompatible;
}

// Normalise a case/package code for IDENTITY comparison ("case kept?"): keep only
// letters and digits, upper-cased. "QFN (8x8)" -> "QFN8X8", "SOT-23" -> "SOT23",
// "DO-214AB" -> "DO214AB". A conservative signal — genuinely different packages
// (different pinout/pads) compare unequal; the rare vendor alias (e.g. SMA vs
// DO-214AC) compares unequal too and is surfaced as "verify package", not hidden.
// The superscript two (UTF-8 C2 B2) is the digit 2: Taiwan Semiconductor writes the D2PAK as
// "TO-263AB (D²-PAK)" (185 diode records). Dropped as a non-alphanumeric byte pair, it read
// "D-PAK", the DPAK, so SRS20150 "TO-263AB (D²-PAK)" against Vishay VB20150S-E3/8W "D2PAK
// (TO-263AB)" was "a different land pattern" (ABT #3105).
inline std::string normalize_case_code(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c == 0xC2 && i + 1 < s.size() && static_cast<unsigned char>(s[i + 1]) == 0xB2) {
            out += '2';
            ++i;
            continue;
        }
        if (std::isalnum(c)) out += static_cast<char>(std::toupper(c));
    }
    return out;
}

// Diode package identity through an EXPLICIT alias table (Qarlos 2026-11-08). The common
// name and the JEDEC registration of one outline are the same land pattern, and the
// catalogue writes the pair every way — 'DO-214AB', 'SMC', 'SMC (DO-214AB)',
// 'DO-214AB (SMC)' (2,245 / 235 / 877 / 1,240 diode records) — so a 3KASMC36A came back
// "different package/case, different land pattern" against an SMLJ36CA it shares pads
// with. Each group below is one registered outline; a case string matches a group only
// when its normalised form EQUALS a member, or two different members written one after
// the other (the "NAME (REGISTRATION)" form, either order). No substring or fuzzy
// matching: 'SMC-2', 'SMB Flat', 'MELF (DO-213AB) glass' stay themselves and still
// compare unequal, as an unrecognised alias should ("verify package", never hidden).
// Only registrations that ARE the named outline are listed (JEDEC DO-214AA/AB/AC,
// DO-204AL/AC/AH, DO-213AB, DO-219AB/AC/AD, DO-220AA, DO-215AA/AB, DO-221AC/BC,
// TO-277A, TO-263AC, SOD-80).
// The shared matcher behind every package alias table: a group is one registered outline
// written as its normalised members; a case string matches a group only when its
// normalised form EQUALS a member, or two different members one after the other (the
// "NAME (REGISTRATION)" and "NAME / REGISTRATION" forms, either order). Anything else is
// returned as its plain normalised code. No substring, prefix or fuzzy match.
inline std::string canonical_case_in(const std::vector<std::vector<std::string>>& groups,
                                     const std::string& s) {
    const std::string n = normalize_case_code(s);
    for (const auto& g : groups) {
        for (const auto& a : g) {
            if (n == a) return g.front();
            for (const auto& b : g)
                if (&a != &b && n == a + b) return g.front();
        }
    }
    return n;
}

// MOSFET package identity through an EXPLICIT alias table (Qarlos 2026-11-09). One JEDEC
// outline under its industry name, its JEDEC registration, the 3-terminal suffix form and
// Infineon's PG- name is ONE land pattern, and the catalogue writes it every way: 'DPAK' 431,
// 'TO-252' 150, 'TO252 (DPAK)' 85, 'DPAK-3 / TO-252-3' 96, 'DPAK (TO-252)' 55 ... So TI's
// CSD20065D 'TO-252 (D-PAK)' against Infineon's IPD600N25N3 G 'DPAK' (seed 20300704), and
// Infineon's IPA90R500S7 'TO-220 FullPAK' against ST's STF8N90K5 'TO-220FP' (seed 21203670),
// came back "different package/case ... a substitute to re-lay-out". Each group is one
// outline; only names that ARE that outline are listed:
//   DPAK   = TO-252 / TO-252AA / DPAK-3 / TO-252-3 / PG-TO252-3 / D-PAK
//   D2PAK  = TO-263 / TO-263AB / TO-263AA (IXYS) / D2PAK-3 / TO-263-3 / TO-263-2 / PG-TO263-3 (the 2-lead
//            and 3-lead D2PAK share the land: two leads plus the tab; the catalogue's own
//            'D2PAK-3 / TO-263-2' record states the equivalence)
//   IPAK   = TO-251 / TO-251AA;  I2PAK = TO-262 / TO-262-3
//   TO-220 = TO-220-3 / TO-220AB / PG-TO220-3
//   TO-220FP = TO-220 FullPAK = TO-220F = TO-220-3 FullPAK = TO-220FP-3 (the fully
//            isolated TO-220; Toshiba's TO-220SIS and ROHM's TO-220CFM are vendor outlines
//            of their own and are NOT folded in)
//   TO-247 = TO-247-3 / TO-247AC / TO-247AD / PG-TO247-3
//   SOT-23 = TO-236 / TO-236AB / SOT-23-3;  SOT-223 = TO-261 / TO-261AA / SOT-223-4 / TO-261-4
//   SO-8   = SOIC-8;  SC-70 = SOT-323;  TOLL = TO-LL / HSOF-8 / PG-HSOF-8
//   TO-247-4 = TO247-4 / TO-247-4L / TO247-4L / TO247 4-pin / PG-TO247-4 (the four-lead
//            Kelvin-source TO-247; Qarlos r13 seed 25078643: onsemi FCH023N65S3L4 'TO-247-4'
//            against Infineon IPZ65R019C7 'TO247 4-pin' / PG-TO247-4 was called a different
//            package). It is NOT the 3-lead TO-247: the groups stay apart.
//   TO-247 also = ROHM's TO-247N (Qarlos r29 seed 33666421: SCT3060AL 'TO-247N' against
//            Infineon IMW65R060M2H 'TO247' / PG-TO247-3 was graded a different case). All 14
//            catalogue records naming TO-247N are ROHM's; the 4 that state a body give
//            21 x 16 x 5 mm, the 3-lead TO-247 body (table: 20 x 15.9 x 5.3 mm). ROHM's
//            four-lead part is 'TO-247-4L' and stays in the TO-247-4 group.
// Different outlines stay different: Q-DPAK, D2PAK-7 / D2PAK 7-pin / TO-263-7, the
// asymmetric-lead 'TO247 4-pin (asymmetric leads)', 'TO-247-4 HC 8.8mm', Toshiba's
// TO-247-4L(X), ST's HiP247-4, sTOLL, DPAK+, ThinDPAK, TO-220SIS each normalise to
// themselves.
// SOT-227 = SOT-227B = SOT-227B (miniBLOC) = ISOTOP (ABT #2673, owner 2026-11-30): one
// isolated-baseplate, four-screw-terminal chassis outline under its vendors' names (Vishay
// "SOT-227", IXYS / Littelfuse "SOT-227B" / "miniBLOC", ST and Microsemi "ISOTOP"; "SOT-227
// (ISOTOP)" folds through the name+alias rule, the trademark sign through the normaliser).
// IXYS's own IXTN200N10L2 datasheet (https://www.farnell.com/datasheets/3216279.pdf) prints
// the package as "miniBLOC, SOT-227" and draws it as "SOT-227B (IXTN) Outline"; the IXYS
// IXFN200N10P "SOT-227B (IXFN) Outline" (38.00-38.23 x 31.50-31.88 mm, mounting holes
// 30.12-30.30 apart, terminals 14.91-15.11 apart, height 11.68-12.22) agrees within tolerance
// with Vishay doc 95423 "SOT-227 Generation 2" (https://www.vishay.com/docs/95423/sot-227g2.pdf:
// 37.80-38.30 x 31.50-32.10, 29.80-30.50, 14.90-15.20, 11.60-12.30) and ST's ISOTOP table
// (STTH200W06TV1 datasheet: 37.80-38.20 x 31.50-31.70, 30.10-30.30, 14.90-15.10, 11.80-12.20).
// IGBTs and BJTs inherit it through transistor_case_groups, diodes list it too. "SOT-227U"
// and "SOT-227 not insulated" are other variants and stay themselves.
// A function-local static, so a group table built during another TU's static initialisation
// never copies it before it exists.
inline const std::vector<std::string>& sot227_group() {
    static const std::vector<std::string> g = {"SOT227", "SOT227B", "SOT227BMINIBLOC", "ISOTOP"};
    return g;
}
// D2PAK = TO-263 / TO-263AB / TO-263AA / D2PAK-3 / TO-263-3 / TO-263-2 / PG-TO263-3, one
// registered outline (see the MOSFET table note above). TO-263AA is IXYS / Littelfuse's name
// for its D2PAK (ABT #2957): IXYA50N65C3 "TO-263" against its own tape-and-reel
// IXYA50N65C3-TRL "TO-263AA" was "a different land pattern". Digi-Key lists that part as
// supplier package "TO-263AA", Package / Case "TO-263-3, D2PAK (2 Leads + Tab), TO-263AB"; the
// catalogue's 2 TO-263AA records (IXYA15N65C3D1, IXYA50N65C3-TRL) carry the same 3-lead + tab
// land as the TO-263 / TO-263AB ones. Vishay's TO-263AC is the SMPD diode outline and stays
// apart. Shared by the MOSFET and the diode tables (ABT #3234): a rectifier in a D2PAK is the
// same registered outline as a MOSFET in one, yet the diode table held no D2PAK group, so
// Vishay VB30202C-M3/4W "D2PAK (TO-263AB)" against onsemi MBRB40250TT4G "D2PAK-3 / TO-263-2"
// (the record whose case string states the 2-lead + tab equivalence) was "a different land
// pattern". Vishay's "D2PAK 2L (TO-263AB 2L)", "TO-263-2L" and the 7-lead outlines are not
// members and stay themselves.
inline const std::vector<std::string>& d2pak_group() {
    static const std::vector<std::string> g = {"D2PAK",  "TO263",  "TO263AB", "TO263AA",
                                               "D2PAK3", "TO2633", "TO2632",  "PGTO2633"};
    return g;
}
// DPAK and SC-70 / SOT-323, one registered outline each, shared by the MOSFET, transistor and
// diode tables (ABT #3936): the diode table held neither, so "DPAK" against "TO-252AA (DPAK)" and
// "SOT-323" against "SC-70" were "a different land pattern" for a diode and the same case for a
// MOSFET. Not members, so they stay themselves: the 5-lead TO-252-5 / DPAK 5-pin, onsemi's
// SC-70-5 / SC-70-6, "TO-252-2" / "TO-252-2L" / "DPAK R2P" / "DPAK HV 2L" (two-lead forms; no
// drawing compared), SlimDPAK, ThinDPAK, TO-252M, SOT-323F and the PowerPAK SC-70.
inline const std::vector<std::string>& dpak_group() {
    static const std::vector<std::string> g = {"DPAK",  "TO252",  "TO252AA",
                                               "DPAK3", "TO2523", "PGTO2523"};
    return g;
}
inline const std::vector<std::string>& sc70_group() {
    static const std::vector<std::string> g = {"SC70", "SOT323", "SC703", "SOT3233",
                                               "PGSOT3233"};
    return g;
}
// The six-lead, 0.95 mm-pitch SOT-457 / SC-74 / TSOP6 and the SOT26 (ABT #3645), shared by the
// MOSFET, transistor and diode tables. Nexperia PBSS5350D datasheet (1 January 2023) Fig. 8 "SC-74;
// TSOP6 (SOT457)": body 2.7-3.1 x 1.3-1.7, 2.5-3.0 over the leads; Fig. 9 reflow land: 0.95 mm pitch,
// rows 2.4 mm apart. Diodes Inc. "SOT26" package information: body 2.90-3.10 x 1.50-1.70, 2.70-3.00
// over the leads; suggested pads C1 0.95, C 2.40. The thinner TSOT-23-6 / TSOT26, TSOP6F and
// SOT-457T were not compared and stay themselves.
inline const std::vector<std::string>& sot457_group() {
    static const std::vector<std::string> g = {"SOT457", "SC74", "TSOP6", "SOT26"};
    return g;
}
inline const std::vector<std::vector<std::string>>& mosfet_case_groups() {
    static const std::vector<std::vector<std::string>> kGroups = {
        dpak_group(),
        d2pak_group(),
        {"IPAK", "TO251", "TO251AA"},
        {"I2PAK", "TO262", "TO2623"},
        {"TO220", "TO2203", "TO220AB", "PGTO2203"},
        {"TO220FP", "TO220FULLPAK", "TO220F", "TO2203FULLPAK", "TO220FP3"},
        {"TO247", "TO2473", "TO247AC", "TO247AD", "PGTO2473", "TO247N",
         // onsemi CASE 340CX (98AON93302G issue A, FGHL75T65MQD/D rev. 2 p. 8) is titled
         // "TO-247-3LD" and ordered as "TO-247-3L" (ABT #3645): body 15.37-15.87 wide, pitch 5.56,
         // leads 1.17-1.35. Infineon's PG-TO247-3 (IKW50N65H5 rev. 2.1 p. 15): 15.70-16.13, 5.44,
         // 1.07-1.33. ST's "TO-247 long leads" has no drawing on file and stays itself.
         "TO2473L", "TO2473LD"},
        sot457_group(),
        {"TO2474", "TO2474L", "TO2474PIN", "PGTO2474"},
        {"SOT23", "TO236", "TO236AB", "SOT233"},
        // SC-73 is the JEITA registration of the same outline (ABT #3352, #3378): Nexperia's
        // package information sheet SOT223.pdf prints "JEITA package outline code SC-73" and
        // "Package outline SC-73 (SOT223)". Its 172 BJT records state the case as "SC-73", and
        // FZT1147A "SOT223" -> PBSS302PZ "SC-73" was "a different land pattern".
        {"SOT223", "TO261", "TO261AA", "SOT2234", "TO2614", "SC73"},
        {"SO8", "SOIC8"},
        sc70_group(),
        // TOLLA is Alpha & Omega's TOLL variant (ABT #3231): AOS's "TOLLA PACKAGE OUTLINE"
        // (PO-00272 rev F, aosmd.com/res/packaging_information/TOLLA.pdf) and its "TOLL PACKAGE
        // OUTLINE" (PO-00251 rev H) print the same body (9.70-9.90 x 11.58-11.78 x 2.20-2.40),
        // the same eight 1.20 mm-pitch leads and the same recommended land outline (13.18 x
        // 10.20, drain pad 7.45 x 6.64); they differ only by 0.1 mm in the drain pad's inner
        // stencil subdivision. AOTL66215 "TOLLA" against Infineon IAUTN12S5N017 "TOLL" was "a
        // different land pattern". AOS's TOLLB / TOLLC and Taiwan Semi's "TOLL_A" have not been
        // compared against a drawing and stay themselves.
        {"TOLL", "TOLL8L", "HSOF8", "PGHSOF8", "TOLLA"},
        sot227_group()};
    return kGroups;
}
inline std::string canonical_mosfet_case(const std::string& s) {
    const auto& kGroups = mosfet_case_groups();
    // A '+' names a different outline ("DPAK+", "D2PAK+"), but the alnum normaliser drops it,
    // which made DPAK+ compare equal to DPAK. Keep it: such a name matches no group and
    // compares equal only to the same '+' name.
    if (s.find('+') != std::string::npos) return normalize_case_code(s) + "+";
    return canonical_case_in(kGroups, s);
}

// Two more groups (Qarlos r14/r15):
//   * onsemi's parametric package names 'SMA-2' (116 diode records) and 'SMB-2' (131) are its
//     SMA and SMB: the 1SMA59xxBT3G and 1SMB59xxBT3G datasheets, whose parts carry those
//     records, print the package as "SMA CASE 403D" and "SMB CASE 403A" and order them as
//     'SMA' / 'SMB'. 1SMA5940BT3G 'SMA-2' was "a different land pattern" from 1SMA5940H
//     'DO-214AC (SMA)' (r14 seed 25707017). onsemi's 'SMC-2' is NOT folded in: no datasheet
//     has been read for it, so it stays itself.
//   * SOT-23 = TO-236 / TO-236AB / SOT-23-3, the same group the MOSFET table has; it was
//     missing here.
// onsemi also appends the body and pitch to the name ("SOT-23 (TO-236) 2.90x1.30x1.00, 1.90P",
// 480 diode records). That suffix is dropped only when the name before it is a member of a
// group AND the stated length and width agree (within kSuffixBodyTolMm, either way round) with
// the registered outline's table body (dims_detail::package_mm); anything else is left as
// written. SZMMBZ5228BLT1G was "different_case" against BZX84-A3V9 'SOT-23' with identical
// pads (r15 seed 26544849).
//
// TO-220 and TO-247 (ABT #3936) are NOT shared with the MOSFET table: a rectifier comes in a
// two-lead and a three-lead form of each, with different holes. JEDEC names them TO-220AC (two
// leads) and TO-220AB (three); for the TO-247 the lead count is written beside the name (Vishay
// "TO-247AD 2L" 111 records, "TO-247AD 3L" 75). Each form is a group of the spellings that state
// it. A BARE "TO-220", "TO-247" or "TO-247AD" does not state it, and in the diode records it
// names both (v32: 123 of the 141 "TO-247" records draw two pads; the 55 "TO-220" hold ROHM and
// onsemi single diodes and ST common-cathode duals), so it equals only itself. The full-pack
// forms (ITO-220, TO-220FP, TO-220 FullPAK 2L) and "TO-247AC modified (2 pins)" stay themselves.
inline const std::vector<std::vector<std::string>>& diode_case_groups() {
    static const std::vector<std::vector<std::string>> kGroups = {
        {"DO214AC", "SMA", "SMA2"}, {"DO214AA", "SMB", "SMB2"}, {"DO214AB", "SMC"},
        {"SOT23", "TO236", "TO236AB", "SOT233"},
        {"DO204AL", "DO41"},     {"DO204AC", "DO15"},    
        // ALF2 is Nexperia's catalogue name for the SOD27 of its BZX79 (ABT #3645): the BZX79 series
        // datasheet (2002 Feb 27) p. 8 draws SOD27 with JEDEC reference DO-35, body at most 4.25 x
        // 1.85, leads 0.56 max; Vishay doc 85614 p. 6 "DO-35 (DO-204AH)": 3.1-3.9 x 1.3-1.7.
        {"DO204AH", "DO35", "SOD27", "ALF2"},
        {"DO213AB", "MELF"},     
        // "LLDS; MiniMelf" is Nexperia's catalogue name for the SOD80C of its BZV55 (ABT #3645):
        // BZV55 series datasheet rev. 5 p. 8 Fig. 6, 3.3-3.7 x 1.45-1.60 dia; Vishay doc 83393 p. 5
        // "MiniMELF (SOD-80)": 3.3-3.7 x 1.4-1.6 dia.
        {"SOD80", "MINIMELF", "SOD80C", "LLDSMINIMELF"},
        // SC-90 is the JEITA name of the SOD323F (ABT #3645): Nexperia BZX84J series datasheet rev. 4
        // p. 10 Fig. 11 "SC-90 (SOD323F)", body 1.6-1.8 x 1.15-1.35, 2.3-2.7 over the leads; Taiwan
        // Semiconductor BZX84JB2V4H series (A2503) p. 5 "SOD-323F", the same limits, "EIAJ
        // ED-7500A-1, SC-90".
        {"SC90", "SOD323F"},
         {"DO219AB", "SMF"},
        {"DO219AC", "MICROSMF"}, {"DO219AD", "MICROSMP"}, {"DO220AA", "SMP"},
        {"DO215AA", "SMBG"},     {"DO215AB", "SMCG"},    {"DO221AC", "SLIMSMA"},
        {"DO221BC", "SMPA"},     {"TO277A", "SMPC"},     {"TO263AC", "SMPD"},
        d2pak_group(),           sot227_group(),         dpak_group(),
        sc70_group(),            sot457_group(),
        {"TO220AB", "TO2203", "PGTO2203", "TO220AB3L", "3LTO220AB"},
        {"TO220AC", "TO2202", "TO2202L", "PGTO2202", "TO220AC2L", "2LTO220AC"},
        {"TO247AC", "TO2473", "PGTO2473", "TO2473L", "TO2473LD", "TO247AC3L", "TO247AD3L"},
        {"TO2472", "TO2472L", "TO2472LD", "TO247AC2L", "TO247AD2L", "TO247AD2LD"}};
    return kGroups;
}
// onsemi's "<name> LxW[xH][, pitchP]" form (see diode_case_groups above), for any group table:
// `plain` is the identity of the whole string, returned unless the suffix is a body that
// agrees with the named group's table outline.
inline std::string canonical_case_with_body_suffix(
    const std::vector<std::vector<std::string>>& kGroups, const std::string& s,
    const std::string& plain) {
    // onsemi's "<name> LxW[xH][, pitchP]" form (see above).
    static const std::regex onsemi_body(
        R"(^\s*(.*\S)\s+(\d+(?:\.\d+)?)\s*[xX]\s*(\d+(?:\.\d+)?)(?:\s*[xX]\s*\d+(?:\.\d+)?)?(?:\s*,\s*\d+(?:\.\d+)?\s*P)?\s*$)");
    std::smatch m;
    if (!std::regex_match(s, m, onsemi_body)) return plain;
    const std::string head = m[1].str();
    const std::string c = canonical_case_in(kGroups, head);
    const bool in_group = std::any_of(kGroups.begin(), kGroups.end(),
                                      [&](const auto& g) { return g.front() == c; });
    if (!in_group) return plain;
    // The registered outline's body: resolved from the group's members, so a pair form
    // like "SOT-23 (TO-236)" finds the SOT-23 row through its first name.
    std::optional<dims_detail::LWH> body;
    for (const auto& g : kGroups) {
        if (g.front() != c) continue;
        for (const auto& member : g)
            if (!body) body = dims_detail::resolve_package(member);
    }
    if (!body) return plain;  // no table outline to check the stated body against
    constexpr double kSuffixBodyTolMm = 0.1;
    const double l = std::stod(m[2].str()), w = std::stod(m[3].str());
    auto near = [&](double a, double b) { return std::fabs(a - b) <= kSuffixBodyTolMm; };
    const bool agrees = (near(l, body->l) && near(w, body->w)) ||
                        (near(l, body->w) && near(w, body->l));
    return agrees ? c : plain;
}
inline std::string canonical_diode_case(const std::string& s) {
    // A '+' names a different outline ("D2PAK+"), as in canonical_mosfet_case (ABT #3936).
    if (s.find('+') != std::string::npos) return normalize_case_code(s) + "+";
    const auto& kGroups = diode_case_groups();
    return canonical_case_with_body_suffix(kGroups, s, canonical_case_in(kGroups, s));
}

// The lead count of a diode case, for the ABT #4050 note only; nullopt for a case not listed
// (never guessed). Keyed by canonical_diode_case. Evidence, 2026-12-25:
//  * read off the package drawing: SOT-363 6 (Diodes Inc. DS30108 Rev. 17-2 p.4, pad layout),
//    SOT-563 6 (DS30561 Rev. 8-2 p.4), SOT-353 5 (DS36559 Rev. 10-2 p.3);
//  * stated by the catalogue's own records (mechanical.pinout / landPattern pads, TAS 179d9a8),
//    every one of which agrees: SOD-323 2 (812 diode pinouts), SOD-123 2 (569), SOD-523 2 (21),
//    SOT-23 3 (90 diode pinouts, 849 land patterns), SC-70 / SOT-323 3 (54 pinouts, 243).
inline std::optional<int> diode_case_leads(const std::string& case_code) {
    static const std::map<std::string, int> k = {
        {"SOT363", 6}, {"SOT563", 6}, {"SOT353", 5}, {"SOD323", 2},
        {"SOD123", 2}, {"SOD523", 2}, {"SOT23", 3},  {"SC70", 3}};
    const auto it = k.find(canonical_diode_case(case_code));
    if (it == k.end()) return std::nullopt;
    return it->second;
}

// BJT / IGBT package identity (Qarlos 2026-11-15). Both families compared case codes as plain
// normalised strings, so TIP42C-S 'TO-220' against TIP42CG 'TO-220-3' and BC817-Q 'SOT23'
// against MMBT100 'SOT-23 (TO-236) 2.90x1.30x1.00, 1.90P' were "a different land pattern"
// with identical pads. They now read the MOSFET outline table (mosfet_case_groups: the same
// JEDEC TO / SOT outlines) plus three small-signal outlines, with three rules:
//   1. case and punctuation folding (normalize_case_code);
//   2. a pin-count suffix that EQUALS the outline's standard pin count is the outline itself
//      ('TO-220-3', 'SOT-23-3', 'SOT-223-4', 'TO-92-3'); any other count is another package
//      ('SOT-23-5', 'SOT-23-6', 'TO-247-4' stay themselves);
//   3. JEDEC registrations of the same outline, from JEDEC JEP95 (Registered and Standard
//      Outlines for Semiconductor Devices) as cross-referenced in the manufacturers' package
//      drawings: SOT-23 = TO-236AB, SOT-223 = TO-261AA, DPAK = TO-252AA, D2PAK = TO-263AB,
//      TO-220 = TO-220AB, TO-247 = TO-247AC/AD (mosfet_case_groups), and here
//      TO-92 = TO-226AA, SOT-89 = TO-243AA, TO-126 = TO-225AA (= the bare TO-225).
// Different pad layouts are never folded: the full-pack TO-220 (TO-220F / FP / FullPAK) is its
// own group, and vendor outlines (TO-220SIS, TO-220NIS, TSOT-23-6, SOT-23F) stay themselves.
inline const std::vector<std::vector<std::string>>& transistor_case_groups() {
    static const std::vector<std::vector<std::string>> kGroups = [] {
        auto g = mosfet_case_groups();
        g.push_back({"TO92", "TO226AA"});
        // onsemi's combined case string "SOT-89 / PCP-1" (34 BJT records) names the SOT-89 itself
        // (ABT #4144: 2DD1664R, SOT89, called 2SD1624S-TD-E a different land pattern). The whole
        // string only: a bare "PCP-1" is stated equal to nothing and stays itself.
        g.push_back({"SOT89", "TO243AA", "SOT89PCP1"});
        // The bare "TO-225" names TO-225AA too (Qarlos r35 seed 36913020: onsemi BD681G,
        // "TO-225-3", case 77, against BD677A "TO-126" read as a different land). JEDEC's
        // outline index files TO-126 under TO-225AA, onsemi's case 77 drawing (10.6-11.1 x
        // 7.4-7.8 mm, 2.29 mm pitch) is NXP's TO-126 (SOT32) body, and no other TO-225
        // variant is in the catalogue.
        // SOT-32 is NXP's / Nexperia's name for that same TO-126 outline (owner 2026-11-21,
        // A10; 26 BJT records state "SOT-32"). The trap is SOT-323 (= SC-70, a 2 x 1.25 mm
        // SMD): its folded form "SOT323" is "SOT32" + the TO-126 pin count 3, but it is a
        // member of the SC70 group, so it never reaches the pin-count rule below.
        g.push_back({"TO126", "TO225AA", "TO225", "SOT32"});
        // TO-3 = TO-204AA, and onsemi's parametric "TO-204-2" is that outline (ABT #3365; 22 BJT
        // records): the MJ11012 / MJ15001 datasheets draw it as CASE 1-07, "referenced TO-204AA
        // outline shall apply", with 0.97-1.09 mm pins 10.92 mm apart and mounting holes 30.15 mm
        // apart. Central's "TO-3 (REV: R2)" drawing (2N5883-5886.PDF; 77 records) has the same
        // holes: pins 0.90-1.15 mm, spacing 10.67-11.18, mounting 29.90-30.40. onsemi's
        // "TO-204-2 / TO-3-2" (7 records: MJ11028-33, BUV21, BUV22) is CASE 197A-05, whose pins
        // are 1.45-1.60 mm: they do not enter a TO-204AA board's holes, so that string is NOT
        // folded in. No entry in transistor_case_pin_counts for the same reason: its pair form
        // would fold "TO-204-2 / TO-3-2" here.
        g.push_back({"TO3", "TO204AA", "TO2042"});
        // TO-264 (ABT #3650), IXYS's "TO-264 AA"; onsemi's "TO-264-3" folds through the pin count.
        // Pitch 5.45 / 5.46 mm on both drawings named in package_mm.
        g.push_back({"TO264", "TO264AA"});
        // SOT-723 (ABT #3645): onsemi CASE 631AA issue E is titled "SOT-723" (DTC114Y/D p. 15), a
        // three-lead outline, and its records say "SOT-723-3". Toshiba's "SOT-723 (VESM)" has no
        // drawing on file and stays itself.
        g.push_back({"SOT723"});
        // IXYS PLUS247, with or without the lead count (ABT #3645): IXYX180N65A5 datasheet p. 8 and
        // IXGK120N60B3 datasheet "PLUS247 (IXGX) Outline" draw the same three leads on 5.45 mm. Not
        // the TO-247 (no mounting hole). "TO-247 PLUS" is left out: folded it equals Infineon's
        // "TO247PLUS", which also names four-lead IKY parts.
        g.push_back({"PLUS247"});
        return g;
    }();
    return kGroups;
}
// The standard pin count of each outline the pin-count rule applies to (by group front).
inline const std::map<std::string, int>& transistor_case_pin_counts() {
    static const std::map<std::string, int> k = {
        {"DPAK", 3},  {"D2PAK", 3},  {"IPAK", 3},  {"I2PAK", 3}, {"TO220", 3},
        {"TO220FP", 3}, {"TO247", 3}, {"SOT23", 3}, {"SOT223", 4}, {"SC70", 3},
        {"TO92", 3},  {"SOT89", 3},  {"TO126", 3},
        {"TO264", 3}, {"SOT723", 3}, {"PLUS247", 3}};
    return k;
}
// The pin-count forms of every outline in transistor_case_pin_counts, folded, mapped to the
// group front: rule 2's single form ('SOT23' + '3') and the pair form with the standard pin
// count on each name (ABT #3110): onsemi's "SC-70-3 / SOT-323-3" (102 BJT records, MUN5114T1G)
// is the SC-70 under both its names, each with its standard 3 pins, and was "a different land
// pattern" from "SC-70" / "SOT-323" parts. Two DIFFERENT members of the same group, each written
// bare or with exactly the standard count, one after the other; any other count ("SC-70-5",
// "SC-70-6 / SOT-363-6") matches no pair and stays itself. Built once, in group order with the
// first group to name a form kept, so a lookup answers what scanning the groups in order would;
// building these strings per call made transistor cross-references ~1.4x slower.
inline const std::map<std::string, std::string>& transistor_case_pin_forms() {
    static const std::map<std::string, std::string> k = [] {
        std::map<std::string, std::string> m;
        for (const auto& g : transistor_case_groups()) {
            const auto pc = transistor_case_pin_counts().find(g.front());
            if (pc == transistor_case_pin_counts().end()) continue;
            const std::string pins = std::to_string(pc->second);
            for (const auto& a : g) m.emplace(a + pins, g.front());
            for (const auto& a : g)
                for (const auto& b : g) {
                    if (&a == &b) continue;
                    for (const std::string& x : {a, a + pins})
                        for (const std::string& y : {b, b + pins}) m.emplace(x + y, g.front());
                }
        }
        return m;
    }();
    return k;
}
inline std::string canonical_transistor_case(const std::string& s_in) {
    // IXYS prints the order-code prefix beside the outline name (ABT #3645): "TO-247 (IXYH) Outline"
    // (IXYH120N65B3 datasheet p. 2), "TO-264 AA (IXGK) Outline" (IXGK120N60B3). The bracket names the
    // part series, not another outline, so 'TO-247 (IXTH)' is the TO-247 and 'TO-268HV (IXGT)' the
    // TO-268HV. Exactly four letters starting IX, at the end of the string.
    std::string s = s_in;
    if (const std::string t = dims_detail::trim(s_in); t.size() > 6 && t.back() == ')') {
        const std::string b = dims_detail::upper(t.substr(t.size() - 6));
        if (b.compare(0, 3, "(IX") == 0 && std::isalpha(static_cast<unsigned char>(b[3])) &&
            std::isalpha(static_cast<unsigned char>(b[4])))
            s = dims_detail::trim(t.substr(0, t.size() - 6));
    }
    if (s.find('+') != std::string::npos) return normalize_case_code(s) + "+";
    const auto& kGroups = transistor_case_groups();
    std::string plain = canonical_case_in(kGroups, s);
    const bool in_group = std::any_of(kGroups.begin(), kGroups.end(),
                                      [&](const auto& g) { return g.front() == plain; });
    if (!in_group) {
        const auto& forms = transistor_case_pin_forms();
        const auto f = forms.find(plain);
        if (f != forms.end()) return f->second;
    }
    return canonical_case_with_body_suffix(kGroups, s, plain);
}

// Chip-passive case identity with EXPLICITLY marked metric codes resolved to their imperial
// equivalent (Qarlos 2026-11-09, seed 21936773: CDR37BR331AJUMAC "0402" against Murata
// GRM155R71H331KA01 "1005M/0402" was called a different land pattern). The catalogue marks a
// metric code with an "M" suffix, alone ("1005M") or beside its imperial name ("1005M/0402",
// the Murata form: 0603M/0201 4,754 records, 1005M/0402 3,533, 1608M/0603 2,475, ...). Rule:
//   - "<metric>M/<imperial>" (either order) -> the imperial half, which the record states
//     outright; when the metric half is in the table below and maps to a DIFFERENT imperial
//     code the string contradicts itself and is left as written (never silently resolved);
//   - a lone "<metric>M" listed below -> its imperial equivalent;
//   - "<imperial> (<metric> Metric)" (capacitors: 0402 (1005 Metric) 259 records, ...) -> as
//     the "M" pair: the word marks the metric half;
//   - an unmarked "A(B)" (Walsin resistors: 0201(0603) 11,630, 0603(1608) 10,274,
//     1206(3216) 9,522, ...) -> the half that is imperial when exactly one reading of the pair
//     is in the table below; WK12S182 JTLJ "1206(3216)" was called a different case from
//     ERJUP8F1801V "1206" and WR06X5113FTR "0603(1608)" from AC0603FR-07511KL "0603"
//     (Qarlos bench 20575296 / 20284866). Walsin's "2512(6432)" settles through the vendor
//     spelling table below (chip_vendor_metric_to_imperial); pairs nothing settles
//     ("1218(3248)") stay as written;
//   - anything else, including every UNMARKED 4-digit code, is the plain normalised code: a
//     bare "0603" could be imperial 0603 or metric 0603 (imperial 0201), and which one it is
//     is never guessed.
// The table is the IEC 60062 / EIA-198 metric<->imperial chip-size pairs.
// IEC metric chip code -> its EIA imperial code.
inline const std::map<std::string, std::string>& chip_metric_to_imperial() {
    static const std::map<std::string, std::string> t = {
        {"0201", "008004"}, {"0402", "01005"}, {"0603", "0201"}, {"1005", "0402"},
        {"1608", "0603"},   {"2012", "0805"},  {"3216", "1206"}, {"3225", "1210"},
        {"4516", "1806"},   {"4520", "1808"},  {"4532", "1812"}, {"5025", "2010"},
        {"5750", "2220"},   {"6332", "2512"},  {"2828", "1111"}, {"5728", "2211"},
        {"3212", "1205"},   {"0510", "0204"}};
    return t;
}

// Vendor metric spellings of an imperial chip code that are NOT the IEC 60062 pair, read ONLY in
// an unmarked "A(B)" pair whose other half is that imperial code (canonical_chip_case). Each
// entry is checked against the catalogue's own stated bodies (data 524a699, resistors):
//   6432 -> 2512: Walsin writes "2512(6432)" (6,207 records, none stating a body); 6.4 x 3.2 mm
//     is what 131 records whose case is '2512' state as their length x width (and the 2512-class
//     bodies stated across the catalogue run 6.3-6.4 x 3.1-3.2 mm), so 6432 is 2512's body in
//     0.1 mm units (Qarlos r30 seed 34190066: WR25X3650FTR "2512(6432)" against Panasonic
//     ERJS1TF3650U, a 2512 stated 6.4 x 3.2 mm, was graded different_case).
//   3264 -> 1225, 1632 -> 0612, 2550 -> 1020 (ABT #4062, TAS 2bf5301, Walsin): 878 of the 1,708
//     "1225(3264)" records state 3.2 x 6.3 mm (other makers' 1225: 3.1-3.2 x 6.3-6.5), 878 of the
//     1,725 "0612(1632)" state 1.6 x 3.2 mm and all 878 "1020(2550)" 2.5 x 5.0 mm, the bodies
//     other makers state for 0612 and 1020.
// NOT listed: Walsin's "1218(3248)" (2,904 records): every record stating a 1218-class body gives
// 3.05-3.2 x 4.6 mm (2,483 records), none 4.8 mm, so 3248 is not verified as 1218's body and the
// string stays as written. 1218 is not in the IEC table either.
inline const std::map<std::string, std::string>& chip_vendor_metric_to_imperial() {
    static const std::map<std::string, std::string> t = {
        {"6432", "2512"}, {"3264", "1225"}, {"1632", "0612"}, {"2550", "1020"}};
    return t;
}

// A case string that is a body size in millimetres with the unit written out ("6.3x8mm",
// "7.2x6x4.5mm"; 9,932 capacitor records in data-3d2be2e) is the same case as the same size
// written without it ("6.3x8"): KEMET A758EK477M0ECAE018 "6.3x8mm" was called a different case
// from Nichicon RS80E471MCNASQ "6.3x8", the same 6.3 x 8 mm radial can (Qarlos r19 seed
// 28325242). Only a pure "AxB[xC] mm" string loses its unit; anything else is untouched.
// A can case string that is PURELY a diameter x length in millimetres: "35x35", "Ø35x30",
// "ø16 x 25", "10x20mm" (ABT #2677). Returns {diameter, length} in mm, in the order written
// (the CAS / vendor convention for a cylindrical can: diameter first). The diameter sign is
// matched as its UTF-8 bytes (U+00D8 'Ø' = C3 98, U+00F8 'ø' = C3 B8). Anything else in the
// string (a series, a lead code, a third size) and nothing is read.
struct CanCase {
    double diameter_mm;
    double length_mm;
};
inline std::optional<CanCase> can_diameter_length_case(const std::string& s) {
    static const std::regex can(
        "^\\s*(?:\\xC3\\x98|\\xC3\\xB8)?\\s*(\\d+(?:\\.\\d+)?)\\s*[xX]\\s*(\\d+(?:\\.\\d+)?)\\s*(?:mm)?\\s*$");
    std::smatch m;
    if (!std::regex_match(s, m, can)) return std::nullopt;
    return CanCase{std::stod(m[1].str()), std::stod(m[2].str())};
}

inline std::string strip_mm_unit(const std::string& s) {
    static const std::regex sized_mm(
        R"(^\s*(\d+(?:\.\d+)?(?:\s*[xX]\s*\d+(?:\.\d+)?){1,2})\s*mm\s*$)", std::regex::icase);
    std::smatch m;
    return std::regex_match(s, m, sized_mm) ? m[1].str() : s;
}

inline std::string canonical_chip_case(const std::string& s_in) {
    const std::string s = strip_mm_unit(s_in);
    const std::map<std::string, std::string>& kMetricToImperial = chip_metric_to_imperial();
    static const std::regex pair_mi(R"(^\s*(\d{4,5})M\s*/\s*(\d{4,6})\s*$)",
                                    std::regex::icase);
    static const std::regex pair_im(R"(^\s*(\d{4,6})\s*/\s*(\d{4,5})M\s*$)",
                                    std::regex::icase);
    static const std::regex lone_m(R"(^\s*(\d{4,5})M\s*$)", std::regex::icase);
    static const std::regex pair_word(R"(^\s*(\d{4,6})\s*\(\s*(\d{4,5})\s*Metric\s*\)\s*$)",
                                      std::regex::icase);
    static const std::regex pair_paren(R"(^\s*(\d{4,6})\s*\(\s*(\d{4,6})\s*\)\s*$)");
    std::smatch m;
    std::string metric, imperial;
    if (std::regex_match(s, m, pair_mi)) {
        metric = m[1].str();
        imperial = m[2].str();
    } else if (std::regex_match(s, m, pair_im)) {
        imperial = m[1].str();
        metric = m[2].str();
    } else if (std::regex_match(s, m, lone_m)) {
        auto it = kMetricToImperial.find(m[1].str());
        return it != kMetricToImperial.end() ? it->second : normalize_case_code(s);
    } else if (std::regex_match(s, m, pair_word)) {
        // "<imperial> (<metric> Metric)": the metric half is marked by the word, exactly as
        // by the "M" suffix above, so the same rule applies.
        imperial = m[1].str();
        metric = m[2].str();
    } else if (std::regex_match(s, m, pair_paren)) {
        // An UNMARKED pair "A(B)": which half is the metric code is not written, so it is
        // read only when exactly ONE reading is a metric/imperial pair of the IEC 60062 /
        // EIA-198 table — "1206(3216)" (3216 metric = 1206; 1206 is no metric code) or
        // "3216 (1206)". Neither or both readings consistent: left as written.
        // A vendor metric spelling (chip_vendor_metric_to_imperial, e.g. Walsin's 2512(6432))
        // counts too, only as the metric half of its own imperial code.
        const std::string a = m[1].str(), b = m[2].str();
        const auto& vendor = chip_vendor_metric_to_imperial();
        auto metric_of = [&](const std::string& metric, const std::string& imperial) {
            auto it = kMetricToImperial.find(metric);
            if (it != kMetricToImperial.end() && it->second == imperial) return true;
            auto iv = vendor.find(metric);
            return iv != vendor.end() && iv->second == imperial;
        };
        const bool a_imperial = metric_of(b, a);
        const bool b_imperial = metric_of(a, b);
        if (a_imperial == b_imperial) return normalize_case_code(s);
        return a_imperial ? a : b;
    } else {
        return normalize_case_code(s);
    }
    auto it = kMetricToImperial.find(metric);
    if (it != kMetricToImperial.end() && it->second != imperial) return normalize_case_code(s);
    return imperial;
}

// The identity a case-kept gate compares: the alias-resolved form for diodes, MOSFETs, BJTs and IGBTs,
// the metric-resolved chip code for chip passives (capacitors, resistors), the plain
// normalised code everywhere else (an 'SMA' connector is an RF interface, not DO-214AC).
inline std::string case_identity(const std::string& category, const std::string& s) {
    if (category == "diode") return canonical_diode_case(s);
    if (category == "mosfet") return canonical_mosfet_case(s);
    if (category == "bjt" || category == "igbt") return canonical_transistor_case(s);
    if (category == "capacitor" || category == "resistor") return canonical_chip_case(s);
    return normalize_case_code(s);
}

// ── Tantalum EIA letter = EIA size code (owner 2026-11-13) ───────────────────
// Within an EIA-letter series (tantalum_eia_letter_series: 293D, 593D, T83, T55, T50, T51,
// TMCH) a case letter and its EIA size code are ONE case identity: a 293D "A" and KEMET
// T499A225K010ATE8K0, whose record says "1206" for its A case, name the same land. The
// letter side reads as its imperial code (tantalum_eia_letter_imperial); the other side is
// then read as an EIA tantalum size when it spells one (tantalum_eia_numeric_size). A letter
// of any other series (CWR06 / 194D, whose A is 2.54 x 1.27 mm; 595D, T95, ... which draw
// their own bodies) is never mapped: against an EIA-series letter the plain strings are
// compared exactly as before, and the bodies (or an UNVERIFIED footprint) decide.

// The imperial size an EIA-letter series' case letter names; nullopt for any other code or
// series, and for letters outside A-D, E and V.
inline std::optional<std::string> tantalum_eia_letter_size(const std::string& code,
                                                           const std::string& series) {
    using namespace dims_detail;
    if (!is_case_letter(code)) return std::nullopt;
    if (!tantalum_eia_letter_series().count(upper(trim(series)))) return std::nullopt;
    const auto& t = tantalum_eia_letter_imperial();
    auto it = t.find(upper(trim(code)));
    if (it == t.end()) return std::nullopt;
    return it->second;
}

// A numeric case string read as one of the four EIA tantalum sizes, as its imperial code:
//   imperial "1206" (also the marked-metric chip forms canonical_chip_case resolves,
//   "3216M/1206"); metric "3216"; metric-height "3216-18" (EIA 535 / IEC 60384-3 style, the
//   height suffix is not part of the land); dual "2917 (7343 Metric)" by its metric half,
//   unless its imperial half names a DIFFERENT one of the four sizes (a string that
//   contradicts itself is left alone, as canonical_chip_case does). nullopt otherwise.
// Used only against an EIA-series letter, so a bare metric "3216" is read as metric here and
// nowhere else (canonical_chip_case never guesses an unmarked 4-digit code).
inline std::optional<std::string> tantalum_eia_numeric_size(const std::string& code) {
    const auto& m2i = dims_detail::tantalum_eia_metric_imperial();
    auto is_imperial = [&m2i](const std::string& c) {
        for (const auto& [metric, imperial] : m2i)
            if (imperial == c) return true;
        return false;
    };
    static const std::regex dual(R"(^\s*(\d{4})\s*\(\s*(\d{4})\s*metric\s*\)\s*$)",
                                 std::regex::icase);
    static const std::regex metric_height(R"(^\s*(\d{4})\s*-\s*(\d{2})\s*$)");
    static const std::regex bare(R"(^\s*(\d{4})\s*$)");
    std::smatch m;
    if (std::regex_match(code, m, dual)) {
        auto it = m2i.find(m[2].str());
        if (it == m2i.end()) return std::nullopt;
        const std::string imperial_half = m[1].str();
        if (is_imperial(imperial_half) && imperial_half != it->second) return std::nullopt;
        return it->second;
    }
    if (std::regex_match(code, m, metric_height)) {
        auto it = m2i.find(m[1].str());
        if (it == m2i.end()) return std::nullopt;
        return it->second;
    }
    if (std::regex_match(code, m, bare)) {
        const std::string c = m[1].str();
        if (is_imperial(c)) return c;
        auto it = m2i.find(c);
        if (it != m2i.end()) return it->second;
        return std::nullopt;
    }
    const std::string canon = canonical_chip_case(code);
    if (is_imperial(canon)) return canon;
    return std::nullopt;
}

// A package string that names a MOUNTING STYLE and a pad/lead count but no size and no
// registered outline: Digi-Key's generic "Package / Case" descriptors such as "4-SMD, No Lead",
// "2-SMD, No Lead", "SMD", "3-SMD, Non-Standard", "4-SMD, Flat Leads", "Cylindrical Can,
// Radial", "2 Lead Plastic", "Radial". Two records stating the same such string have NOT been
// shown to share a land: "4-SMD, No Lead" covers the 1612, 2016, 2520, 3225, 5032 and 7050
// crystal bodies alike (3,306 TDAS records state exactly that string and no dimensions).
// The positive "same case = same land" rules therefore do not apply to it (Qarlos r12/r13:
// 7M-26.000MAHE-T -> FA-20H, SG-210STF -> ECS-3225SMVQ, 7V-62.500MAAV-T -> ECS-625-CDX,
// ECS-2012MV-327KE-TR -> AUZ-32.768KBE-T were graded footprint 'fits' on that string alone).
// It is a classification of the case STRING the record states — the same kind of reading as
// the placeholder rule in Views.cpp fill_dimensions — never a value parsed out of an MPN or a
// description. Every token must be one of the style words or a bare 1-2 digit count; any size
// ("3225 4-SMD", "14x9 4-SMD"), outline name (HC-49/US, DIP, SOT-23) or vendor package code
// (IQXC-42) makes the string specific, and it keeps its old meaning.
inline bool generic_package_names_no_land(const std::string& code) {
    static const std::set<std::string> kStyleWords = {
        "smd", "smt", "no", "lead", "leads", "flat", "non", "standard", "nonstandard",
        "plastic", "radial", "formed", "cylindrical", "can",
        // "Module" (143 IGBT records state exactly that) covers every power-module outline
        // alike, 62mm, EconoDUAL, PrimePACK ...: Powerex CM400HA-24H "Module" took Infineon
        // FF600R12IP4VBOSA1 "Module" as footprint 'fits' (Qarlos r35 seed 37017749).
        "module"};
    bool any_word = false;
    std::string tok;
    auto flush = [&]() -> bool {
        if (tok.empty()) return true;
        bool ok;
        if (std::all_of(tok.begin(), tok.end(), [](unsigned char c) { return std::isdigit(c); }))
            ok = tok.size() <= 2;
        else {
            ok = kStyleWords.count(tok) > 0;
            any_word = any_word || ok;
        }
        tok.clear();
        return ok;
    };
    for (char ch : code) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (std::isalnum(c)) {
            tok += static_cast<char>(std::tolower(c));
        } else if (!flush()) {
            return false;
        }
    }
    if (!flush()) return false;
    return any_word;
}

// The crystal / oscillator body size a timing device's CASE STRING names, when it names one:
// "2520 4-SMD" (Abracon) and "IQXO-951 2520" (Würth, vendor package code + size) both name the
// 2.5 x 2.0 mm body, written two ways, and the case gate called ASDMB-25.000MHZ-XY-T ->
// 830208483509 a different land pattern with the same penalty as a 3225 or a 2016 (Qarlos r24
// seed 30943467). A token of the string (split on anything not alphanumeric) is a body code
// only when it EQUALS one of the standard LLWW crystal / oscillator body codes below (L and W in
// tenths of a millimetre); the string names a body only when exactly one such code appears.
// When the record states its length and width they must agree with the code within
// kTimingBodyTolMm (either orientation), otherwise nothing is read. Never read from an MPN or a
// description: the case string is the record's own package field.
// The standard crystal / oscillator body codes a timing case string's tokens name (see
// timing_case_body_code below), as found; empty when it names none.
inline std::set<std::string> timing_case_body_tokens(const std::string& code) {
    static const std::set<std::string> kBodies = {"1210", "1612", "2012", "2016", "2520",
                                                  "3215", "3225", "5032", "6035", "7050",
                                                  // 8.0 x 4.5 mm (owner 2026-11-21, C6)
                                                  "8045"};
    std::set<std::string> found;
    std::string tok;
    auto flush = [&] {
        if (kBodies.count(tok)) found.insert(tok);
        tok.clear();
    };
    for (char ch : code) {
        if (std::isalnum(static_cast<unsigned char>(ch))) tok += ch;
        else flush();
    }
    flush();
    return found;
}

// Whether a stated length and width (metres, both required) are the LLWW body code's within
// kTimingBodyTolMm, either orientation.
inline bool timing_body_agrees(const std::string& body, std::optional<double> length_m,
                               std::optional<double> width_m) {
    if (!length_m || !width_m) return false;
    static constexpr double kTimingBodyTolMm = 0.2;
    const double l = std::stod(body.substr(0, 2)) / 10.0, w = std::stod(body.substr(2)) / 10.0;
    const double sl = *length_m * 1e3, sw = *width_m * 1e3;
    auto near = [](double a, double b) { return std::fabs(a - b) <= kTimingBodyTolMm; };
    return (near(l, sl) && near(w, sw)) || (near(l, sw) && near(w, sl));
}

// The named two-terminal crystal holders a timing case string can name (ABT #2824, owner
// 2026-12-03): HC-49/U and HC-49/US, standard outlines of about 11 x 4.7 mm with two leads
// (the "SMD" variants bend the same two leads into two pads). The string must name the outline
// and nothing else but "SMD" and a stated height ("HC-49/US SMD 4.5mm Height"): "HC-49/US -
// 3 Lead", "- 4 Lead" and "SMD Half Size" are other bodies and name no outline here.
// ECS-110.5-S-1 "HC-49/U" and ABLS-11.0592MHZ-S-B4-T "HC-49/US" against 7V-11.0592MAAV-T
// "4-SMD, No Lead" (3.2 x 2.5 mm) were graded footprint 'unknown', ABLS ranked first.
struct TimingNamedOutline {
    const char* name;
    int terminals;
    double length_mm, width_mm;  // the standard outline's approximate body, not a record's
};
// A record that states only its length and width, against a side whose case string names a
// standard holder outline (timing_named_outline), is a DIFFERENT case only when its stated
// body is more than this factor smaller or larger than the outline's approximate body on
// either (sorted) axis (ABT #2986, decided 2026-12-05, modelled on kMagneticCodeBodyBand).
// Inside the band nothing is established either way: UNVERIFIED, never 'fits'. The outline's
// body is a standard approximate size, so kTimingBodyTolMm (0.2 mm) does not apply: it would
// call a real 11.4 x 4.7 mm HC-49/US record a different case from the 11 x 4.7 mm outline.
inline constexpr double kTimingOutlineBodyBand = 1.5;
inline std::optional<TimingNamedOutline> timing_named_outline(const std::string& code) {
    static const std::regex hc49(
        R"(^\s*HC-?49\s*/?\s*(US|U)(\s+SMD)?(\s+\d+(\.\d+)?\s*mm\s+Height)?\s*$)",
        std::regex::icase);
    std::smatch m;
    if (!std::regex_match(code, m, hc49)) return std::nullopt;
    const bool us = m[1].str().size() == 2;
    return TimingNamedOutline{us ? "HC-49/US" : "HC-49/U", 2, 11.0, 4.7};
}

// The pad count a timing case string STATES in the Digi-Key "N-SMD" form ("5032 4-SMD",
// "2-SMD, No Lead", "3225 2-SMD"; ABT #2680, owner 2026-11-30): a 1-2 digit count joined by a
// hyphen to "SMD", standing as its own token. nullopt when the string states none, or states
// two different counts. Read from the record's own case string, never from an MPN.
inline std::optional<int> timing_case_pad_count(const std::string& code) {
    static const std::regex n_smd(R"((?:^|[^0-9A-Za-z])(\d{1,2})-SMD(?![0-9A-Za-z]))",
                                  std::regex::icase);
    std::optional<int> count;
    for (auto it = std::sregex_iterator(code.begin(), code.end(), n_smd);
         it != std::sregex_iterator(); ++it) {
        const int n = std::stoi((*it)[1].str());
        if (count && *count != n) return std::nullopt;
        count = n;
    }
    return count;
}

inline std::optional<std::string> timing_case_body_code(const std::string& code,
                                                        std::optional<double> length_m,
                                                        std::optional<double> width_m) {
    const std::set<std::string> found = timing_case_body_tokens(code);
    if (found.size() != 1) return std::nullopt;
    const std::string body = *found.begin();
    if (length_m && width_m && !timing_body_agrees(body, length_m, width_m)) return std::nullopt;
    return body;
}

// The EIA imperial chip sizes a MAGNETIC case code can denote, or none when it is not a chip
// size code. A magnetic's case string is often no size at all ("No Tabs", "Nonstandard",
// "0805A") and a bare four-digit code may be either system, so only three forms decode:
//   * "IIII (MMMM Metric)": the record names both systems. It decodes to the imperial code,
//     unless the metric half resolves to a DIFFERENT imperial code (then nothing decodes);
//   * "MMMM/IIII" or "IIII/MMMM" (ABT #3452): the same pair written with a slash, Murata's and
//     Walsin's "1005/0402", Taiyo Yuden's "0402/1005". It decodes to the imperial code only when
//     the IEC table maps one half to the other, which also says which half is which; any other
//     pair ("2015/0805", "4040/1515") decodes to nothing. Checked on the catalogue's own bodies
//     (2026-12-13): "1005/0402" states 1.0-1.1 x 0.5-0.65 mm on all 4,589 records, "0402/01005"
//     0.4 x 0.2 mm on all 1,389, "0402/1005" 1.0 x 0.5-0.6 mm on all 242, "0603/0201" 0.6 x
//     0.3 mm on 2,493 of 2,501 (the other 8 state 0.53 x 0.4 mm). "2016/0806" is one size too
//     (Alf 2026-12-25, ABT #4136; 2.0 x 1.6 mm on all 561 records): the shared metric table has no
//     2016, which other families read, so the pair is known here only, never as a bare code;
//   * a bare code in the standard tables, to EVERY reading of it: the imperial chip code it
//     spells and the imperial code of the metric chip code it spells ("0402" is the imperial
//     0402 or the metric 0402 = imperial 01005, and nothing says which).
// Anything else decodes to nothing. Power-inductor LLHH size codes are never guessed at.
inline std::set<std::string> magnetic_chip_case_readings(const std::string& s) {
    static const std::regex pair_metric(R"(^\s*(\d{4,5})\s*\(\s*(\d{4,5})\s*metric\s*\)\s*$)",
                                        std::regex::icase);
    static const std::regex pair_slash(R"(^\s*(\d{4,6})\s*/\s*(\d{4,6})\s*$)");
    static const std::regex bare(R"(^\s*(\d{4,5})\s*$)");
    std::smatch m;
    std::set<std::string> out;
    if (std::regex_match(s, m, pair_metric)) {
        const auto it = chip_metric_to_imperial().find(m[2].str());
        if (it == chip_metric_to_imperial().end() || it->second == m[1].str())
            out.insert(m[1].str());
    } else if (std::regex_match(s, m, pair_slash)) {
        const auto& table = chip_metric_to_imperial();
        for (const auto& [metric, imperial] :
             {std::pair{m[1].str(), m[2].str()}, std::pair{m[2].str(), m[1].str()}})
            if (const auto it = table.find(metric); it != table.end() && it->second == imperial)
                out.insert(imperial);
        if ((m[1].str() == "2016" && m[2].str() == "0806") ||
            (m[1].str() == "0806" && m[2].str() == "2016"))
            out.insert("0806");
    } else if (std::regex_match(s, m, bare)) {
        const std::string code = m[1].str();
        if (dims_detail::chip_imperial().count(code)) out.insert(code);
        const auto it = chip_metric_to_imperial().find(code);
        if (it != chip_metric_to_imperial().end()) out.insert(it->second);
    }
    return out;
}

// The body a MAGNETIC case code spells, decoded ONLY from the dual form
// "IIII (MMMM Metric)" and only from its metric half, read LL WW in units of 0.1 mm
// ("3131 (8080 Metric)" -> 8.0 x 8.0 mm, "01005 (0402 Metric)" -> 0.4 x 0.2 mm). Owner
// decision 2026-11-13: a bare four-digit code is never decoded (it may be either system, or
// a power-inductor LLHH code), and neither is a dual form whose metric half the IEC table
// maps to a DIFFERENT imperial code (the record contradicts itself). Axes are sorted:
// length is the longer one. Height is never decoded. The result is a code's nominal body,
// not a drawing: CrossRef.hpp only ever uses it to establish a size DIFFERENCE beyond
// kMagneticCodeBodyBand, never a fit.
inline std::optional<Dims> magnetic_dual_code_body(const std::string& s) {
    static const std::regex pair_metric(R"(^\s*(\d{4,5})\s*\(\s*(\d{4})\s*metric\s*\)\s*$)",
                                        std::regex::icase);
    std::smatch m;
    if (!std::regex_match(s, m, pair_metric)) return std::nullopt;
    const std::string metric = m[2].str();
    const auto it = chip_metric_to_imperial().find(metric);
    if (it != chip_metric_to_imperial().end() && it->second != m[1].str()) return std::nullopt;
    const double a = std::stoi(metric.substr(0, 2)) * 0.1e-3;
    const double b = std::stoi(metric.substr(2, 2)) * 0.1e-3;
    if (!(a > 0) || !(b > 0)) return std::nullopt;
    Dims d;
    d.length = std::max(a, b);
    d.width = std::min(a, b);
    return d;
}
// A drawn body more than this factor larger, or smaller, than a decoded dual code's body on
// either (sorted) axis is an ESTABLISHED size difference (owner, 2026-11-13). Inside the band
// the code establishes nothing either way: UNVERIFIED, never 'fits'.
inline constexpr double kMagneticCodeBodyBand = 1.5;

// True only when both magnetic case codes decode (above) and NO reading of one is a reading
// of the other: the two parts are then different chip sizes however their codes are read, so
// a different land pattern. Undecodable or overlapping readings establish nothing.
inline bool magnetic_case_codes_differ(const std::string& a, const std::string& b) {
    const auto ra = magnetic_chip_case_readings(a), rb = magnetic_chip_case_readings(b);
    if (ra.empty() || rb.empty()) return false;
    for (const auto& x : ra)
        if (rb.count(x)) return false;
    return true;
}

// Wide-terminal ("reverse geometry", long-side termination) chip codes: the EIA imperial
// code read LLWW has its FIRST pair smaller than its second, because the terminations run
// along the long sides — 1225 is the 2512 outline turned 90 degrees, 0612 the 1206, 0508 the
// 0805, 1020 the 2010, 1218 the 1812, 0306 the 0603, 0406 the 0604. The body outline is the
// same box, so a rotation-agnostic size compare calls it a fit, but the pads are not: the
// land is two long strips instead of two short ones. The codes listed are the ones the
// resistor catalogue states (survey 2026-11-08: 1218 2,518; 0612 2,082; 1225 1,484; 1020
// 1,076; 0406 831; 0508 273; 0306 16). MELF size codes such as 0204/0207 are NOT chips and
// are deliberately absent.
inline bool wide_terminal_chip_code(const std::string& code) {
    static const char* kCodes[] = {"0306", "0406", "0508", "0612", "1020", "1218", "1225"};
    const std::string n = normalize_case_code(code);
    for (const char* c : kCodes)
        if (n == c) return true;
    // A dual form ("1225(3264)", ABT #4062) is read by the code canonical_chip_case settles it
    // to; the guard keeps every other package string off its regexes.
    if (n.empty() || !std::isdigit(static_cast<unsigned char>(n[0])) ||
        code.find_first_of("(/") == std::string::npos)
        return false;
    const std::string settled = canonical_chip_case(code);
    for (const char* c : kCodes)
        if (settled == c) return true;
    return false;
}

// A standard EIA chip code both records state ("0603" and "0603") fixes ONE land pattern.
// The vendors' nominal drawings of that code still differ by a few percent (Vishay CRCW0603
// draws 1.55 x 0.85 mm, YAGEO AT0603 1.6 x 0.8 mm; the CRCW drawing's own tolerance runs to
// 1.65 mm), which the 2 % slack of the size compare read as "one case size larger" (Qarlos
// 2026-11-08). One EIA size step is 25 % or more in length, so a same-code body within this
// spread of the original's is the same land, not a larger one.
inline constexpr double kSameChipCodeBodySpread = 0.10;
// Compared on the chip-case identity (canonical_chip_case), so a record writing the code with
// its metric twin, Walsin's "1206(3216)", is the same 1206 as one writing "1206": compared on
// the bare normalised string it read "12063216" and the 3.1 mm against 3.2 mm drawings were
// called one case size larger (ABT #2831, WF12P5R76FTLJ against ERJUP8F5R76V).
inline bool same_standard_chip_code(const std::string& a, const std::string& b) {
    const std::string na = canonical_chip_case(a), nb = canonical_chip_case(b);
    if (na.empty() || na != nb) return false;
    return dims_detail::chip_imperial().count(na) > 0;
}

// Whether two stated case codes establish a different TERMINAL SIDE (ABT #3424): one is a
// wide-terminal code (terminations along the long sides) and the other a standard EIA chip code
// (terminations on the short sides). RMWA0508FT3R24 ("0508") is the 2.0 x 1.25 mm box of
// SG73S2AATTD3R24F ("0805"), with its pads on the other two sides. Either code unreadable as a
// chip code establishes nothing.
inline bool chip_terminal_sides_differ(const std::string& a, const std::string& b) {
    const std::string na = canonical_chip_case(a), nb = canonical_chip_case(b);
    const auto& standard = dims_detail::chip_imperial();
    return (wide_terminal_chip_code(na) && standard.count(nb) > 0) ||
           (wide_terminal_chip_code(nb) && standard.count(na) > 0);
}

// ── Tantalum case identity: KEMET codes and stated bodies (owner 2026-11-13, L1) ──
// KEMET writes its EIA tantalum bodies with codes of its own: "1411" for the 3528 B body
// (2,995 records, all 3.5 x 2.8 mm) and "2817" for the 7343 D body (6,578 tantalum records,
// 7.3 x 4.3 mm, at heights from 1.4 to 4.1 mm). On a TANTALUM record (CAS technology
// tantalum-*) they are the B and D sizes. The 247 KEMET aluminium-polymer records that also
// write "2817" are not covered by the owner's decision and keep their plain string.
inline bool capacitor_is_tantalum(const std::string& technology) {
    std::string t;
    for (unsigned char c : technology) t += static_cast<char>(std::tolower(c));
    return t.rfind("tantalum", 0) == 0;
}
inline std::optional<std::string> kemet_tantalum_case_size(const std::string& code,
                                                           const std::string& technology) {
    if (!capacitor_is_tantalum(technology)) return std::nullopt;
    const std::string n = normalize_case_code(code);
    if (n == "1411") return std::string("1210");
    if (n == "2817") return std::string("2917");
    return std::nullopt;
}

// "Map by dimensions, not only case" (owner 2026-11-13): a tantalum record that DRAWS its body
// (length x width stated in the record, never a table outline) is the EIA size whose body it
// draws, as its imperial code (3216 -> 1206, 3528 -> 1210, 6032 -> 2312, 7343 -> 2917). Matched
// orientation-agnostic within kSameChipCodeBodySpread on BOTH axes, the spread one chip code's
// drawings take; the four EIA bodies are 20 % or more apart on at least one axis, so no
// drawing can match two. A record with no complete drawing reads nothing (unverified, as
// before) — never a guessed size.
inline std::optional<std::string> tantalum_eia_body_size(const std::optional<Dims>& drawn) {
    if (!drawn || !has_land(*drawn) || drawn->land_from_table) return std::nullopt;
    std::optional<std::string> hit;
    for (const auto& [metric, imperial] : dims_detail::tantalum_eia_metric_imperial()) {
        const auto body = dims_detail::tantalum_metric().find(metric);
        if (body == dims_detail::tantalum_metric().end())
            throw std::logic_error("tantalum_eia_body_size: no body for EIA size " + metric);
        const LandCompare lc = compare_land(dims_detail::to_metres(body->second), *drawn);
        if (lc.overflow <= kSameChipCodeBodySpread && lc.lin >= 1.0 - kSameChipCodeBodySpread) {
            if (hit) return std::nullopt;  // cannot happen with the four bodies; never guess
            hit = imperial;
        }
    }
    return hit;
}

// One side of the capacitor case gate: the record's case string, series, technology, whether
// its letter may be read as a chip case (false for a leaded body), and its DRAWN body.
struct CapacitorCaseSide {
    std::string code;
    std::string series;
    std::string technology;
    bool letter_ok = true;
    std::optional<Dims> drawn;
};

// The two identities the capacitor case gate compares. With no EIA reading on either side this
// is exactly case_identity on both codes. An EIA reading is:
//   * strong — an EIA-series letter (tantalum_eia_letter_size) or a KEMET tantalum code
//     (kemet_tantalum_case_size): the string names its EIA size outright;
//   * a numeric EIA size string (tantalum_eia_numeric_size: "1210", "3528", "3528-21",
//     "2917 (7343 Metric)") — read only against an EIA reading on the other side, so an
//     unmarked metric "3216" is never guessed in a plain chip compare;
//   * the drawn body of a tantalum record (tantalum_eia_body_size) — read only for a side whose
//     string gives no EIA reading, against a strong or numeric reading on the other side.
// A letter that is NOT an EIA-series letter (CWR06, T95, 595D, or no series) is its series' own
// drawing (owner 2026-11-13, J4): against it the plain strings are compared as before.
inline std::pair<std::string, std::string> capacitor_case_identities(const CapacitorCaseSide& o,
                                                                     const CapacitorCaseSide& s) {
    auto strong = [](const CapacitorCaseSide& x) -> std::optional<std::string> {
        if (x.letter_ok)
            if (auto l = tantalum_eia_letter_size(x.code, x.series)) return l;
        return kemet_tantalum_case_size(x.code, x.technology);
    };
    auto body = [](const CapacitorCaseSide& x) -> std::optional<std::string> {
        if (!capacitor_is_tantalum(x.technology)) return std::nullopt;
        return tantalum_eia_body_size(x.drawn);
    };
    const std::string oi = case_identity("capacitor", o.code), si = case_identity("capacitor", s.code);
    const auto os = strong(o), ss = strong(s);
    if (os || ss) {
        if ((os && !ss && is_case_letter(s.code)) || (ss && !os && is_case_letter(o.code)))
            return {oi, si};
        auto read = [&](const std::optional<std::string>& st, const CapacitorCaseSide& x,
                        const std::string& plain) {
            if (st) return *st;
            if (auto n = tantalum_eia_numeric_size(x.code)) return *n;
            if (auto b = body(x)) return *b;
            return plain;
        };
        return {read(os, o, oi), read(ss, s, si)};
    }
    // No strong reading: a numeric EIA size string against a tantalum body drawn by a record
    // whose own string reads as no EIA size.
    const auto on = is_case_letter(o.code) ? std::nullopt : tantalum_eia_numeric_size(o.code);
    const auto sn = is_case_letter(s.code) ? std::nullopt : tantalum_eia_numeric_size(s.code);
    if (on && !sn && !is_case_letter(s.code))
        if (auto b = body(s)) return {*on, *b};
    if (sn && !on && !is_case_letter(o.code))
        if (auto b = body(o)) return {*b, *sn};
    return {oi, si};
}

// The pre-L1 signature (no technology, no drawing): only the letter / numeric readings.
inline std::pair<std::string, std::string> capacitor_case_identities(
    const std::string& oc, const std::string& o_series, bool o_letter_ok,
    const std::string& sc, const std::string& s_series, bool s_letter_ok) {
    return capacitor_case_identities(CapacitorCaseSide{oc, o_series, "", o_letter_ok, std::nullopt},
                                     CapacitorCaseSide{sc, s_series, "", s_letter_ok, std::nullopt});
}

// The height a tantalum case string designates, metres, with the designation it was read
// from (owner 2026-11-13, L2): an EIA-series letter through its EIA designation
// (tantalum_eia_letter_designation: E -> 7343-43 -> 4.3 mm), or a metric-height string
// ("7343-43", "3528-21") through its own suffix. nullopt for anything else, KEMET's "2817"
// included (its height is the record's drawing). Used only when two different case strings
// name the same land, so that the height they differ in is compared on its own axis.
struct CaseHeight {
    std::string designation;
    double height_m = 0.0;
};
inline std::optional<CaseHeight> tantalum_case_height(const CapacitorCaseSide& x) {
    std::string designation;
    if (x.letter_ok && tantalum_eia_letter_size(x.code, x.series)) {
        const auto& t = dims_detail::tantalum_eia_letter_designation();
        auto it = t.find(dims_detail::upper(dims_detail::trim(x.code)));
        if (it == t.end())
            throw std::logic_error("tantalum_case_height: EIA letter '" + x.code +
                                   "' has no designation");
        designation = it->second;
    } else {
        designation = dims_detail::trim(x.code);
    }
    static const std::regex metric_height(R"(^\s*(\d{4})\s*-\s*(\d{2})\s*$)");
    std::smatch m;
    if (!std::regex_match(designation, m, metric_height)) return std::nullopt;
    if (!dims_detail::tantalum_eia_metric_imperial().count(m[1].str())) return std::nullopt;
    return CaseHeight{m[1].str() + "-" + m[2].str(), std::stod(m[2].str()) / 10000.0};
}

// Categories whose land pattern is the part's BODY, so an original with no body
// on record has no land pattern on record either. Connectors are the exception:
// their records carry no outline at all and their land IS the contact pitch,
// which is compared on its own axis and reported as the footprint verdict — for
// them "no dimensions" is not "no land datum" (ABT #485).
inline bool footprint_is_the_body(const std::string& category) {
    return category != "connector";
}

// Categories whose package strings vary too much by series for the generic mount
// rule to be safe (mirrors Heaviside's GFoot skip list). IGBTs are gated: TAS 33069cb
// corrected their mounts from each record's stated package (ABT #2428).
// A bare die sold unpackaged (ABT #3763; Qarlos r49 #60: TI LM311-MIL, part.package
// "WAFERSALE", orderable LM311-MWC "WAFERSALE (YS)", was offered at minor_review for the MAX40002
// comparator). Read from the package / case string the RECORD states, never from the part number:
// TI writes the die-sale outline "DIESALE" / "WAFERSALE" with an optional designator in
// parentheses ("DIESALE (Y)", "DIESALE (KGD)"); a stated "bare die" / "KGD" (known good die) is
// the same thing. No substring match elsewhere in the string: "SOIC-DIE" is not read as a die.
inline bool is_bare_die_package(const std::string& package) {
    std::string n;
    for (const char ch : package)
        if (std::isalnum(static_cast<unsigned char>(ch)))
            n += static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    if (n.empty()) return false;
    auto starts = [&](const char* p) { return n.rfind(p, 0) == 0; };
    return starts("DIESALE") || starts("WAFERSALE") || starts("BAREDIE") || n == "DIE" ||
           n == "WAFER" || n == "KGD" || n == "KNOWNGOODDIE";
}

inline bool mount_gate_applies(const std::string& category) {
    return !(category == "magnetic" || category == "chipBead" || category == "mosfet" ||
             category == "diode");
}

}  // namespace kelvin::crossref
