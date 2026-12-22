// kelvin-values: refdes + manufacturer part number in, component values out.
//
// A CAD export does not have to carry values. Altium's ODB++ writes the
// manufacturer part number in the component record and nothing else, so a
// board full of Würth capacitors arrives at a layout tool as a board full of
// nameless two-terminal parts — and the PDN model, which needs capacitances,
// correctly refuses to invent them. Kelvin holds those part numbers.
//
//   faraday_cli board --parts-out parts.csv        # refdes,partNumber
//   kelvin-values --catalog capacitors.ndjson --in parts.csv --out values.csv
//   faraday_cli board --values values.csv          # now the PDN can run
//
// Unresolved parts are REPORTED, never filled with a plausible value: a wrong
// capacitance is a wrong impedance curve that looks exactly like a right one.

#include "ComponentValue.hpp"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace {

using Kelvin::values::ValueStatus;

std::string trim(std::string s) {
    const char* ws = " \t\r\n\"";
    const size_t a = s.find_first_not_of(ws);
    const size_t b = s.find_last_not_of(ws);
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> catalogs;
    std::string in_path, out_path;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--catalog" && i + 1 < argc) catalogs.push_back(argv[++i]);
        else if (a == "--in" && i + 1 < argc) in_path = argv[++i];
        else if (a == "--out" && i + 1 < argc) out_path = argv[++i];
    }
    if (catalogs.empty() || in_path.empty()) {
        std::cerr << "usage: kelvin-values --catalog <parts.ndjson> [--catalog ...] "
                     "--in <refdes,part.csv> [--out values.csv]\n";
        return 2;
    }

    // what the board asked about
    std::vector<std::pair<std::string, std::string>> wanted;   // refdes, part
    {
        std::ifstream in(in_path);
        if (!in) { std::cerr << "cannot open " << in_path << "\n"; return 2; }
        std::string line;
        while (std::getline(in, line)) {
            const size_t comma = line.find(',');
            if (comma == std::string::npos) continue;
            const std::string ref = trim(line.substr(0, comma));
            const std::string part = trim(line.substr(comma + 1));
            if (ref.empty() || part.empty() || ref == "refdes") continue;
            wanted.emplace_back(ref, part);
        }
    }
    if (wanted.empty()) {
        std::cerr << "no refdes,part rows in " << in_path << "\n";
        return 2;
    }

    std::map<std::string, std::string> want_parts;   // part -> "" (to fill)
    for (const auto& [ref, part] : wanted) want_parts[part];

    // one pass per catalogue, only touching the parts this board asks for
    std::map<std::string, Kelvin::values::ComponentValue> found;
    for (const auto& cat : catalogs) {
        std::ifstream in(cat);
        if (!in) { std::cerr << "cannot open catalogue " << cat << "\n"; return 2; }
        std::string line;
        while (std::getline(in, line)) {
            if (line.size() < 2) continue;
            bool interesting = false;
            for (const auto& [part, _] : want_parts)
                if (line.find(part) != std::string::npos) { interesting = true; break; }
            if (!interesting) continue;
            auto j = nlohmann::json::parse(line, nullptr, false);
            if (j.is_discarded()) continue;
            const auto v = Kelvin::values::value_of(j);
            if (v.status == ValueStatus::NotACandidate || !want_parts.count(v.reference))
                continue;
            auto [it, first] = found.emplace(v.reference, v);
            if (first || v.status == ValueStatus::NotStated) continue;
            // The same part number on a second record: it may fill a gap, and
            // one that states another value leaves no single value to give.
            auto& have = it->second;
            if (have.status == ValueStatus::NotStated) have = v;
            else if (have.status != v.status || have.value != v.value) {
                have.status = ValueStatus::Ambiguous;
                have.value.clear();
            }
        }
    }

    std::ostringstream out;
    out << "refdes,value\n";
    int resolved = 0;
    std::vector<std::string> missing, unstated, ambiguous;
    for (const auto& [ref, part] : wanted) {
        const std::string label = ref + " (" + part + ")";
        auto it = found.find(part);
        if (it == found.end()) {
            missing.push_back(label);
            continue;
        }
        switch (it->second.status) {
            case ValueStatus::Resolved:
                out << ref << "," << it->second.value << "\n";
                ++resolved;
                break;
            case ValueStatus::Ambiguous: ambiguous.push_back(label); break;
            default: unstated.push_back(label); break;
        }
    }

    if (out_path.empty()) std::cout << out.str();
    else {
        std::ofstream fo(out_path);
        fo << out.str();
        fo.close();
        if (!fo) { std::cerr << "cannot write " << out_path << "\n"; return 2; }
        std::cerr << "wrote " << out_path << "\n";
    }
    std::cerr << "resolved " << resolved << " of " << wanted.size()
              << " part number(s)\n";
    auto report = [](const char* what, const std::vector<std::string>& parts) {
        if (parts.empty()) return;
        std::cerr << what << ": ";
        for (size_t i = 0; i < parts.size() && i < 8; ++i)
            std::cerr << (i ? ", " : "") << parts[i];
        if (parts.size() > 8) std::cerr << ", +" << (parts.size() - 8) << " more";
        std::cerr << "\n";
    };
    report("NOT in the catalogue (left out rather than guessed)", missing);
    report("in the catalogue, but its record states NO value (left out)", unstated);
    report("in the catalogue with SEVERAL different values (left out)", ambiguous);
    return resolved > 0 ? 0 : 1;
}
