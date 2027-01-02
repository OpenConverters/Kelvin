// The two layouts of CAS mechanical: the PEAS block directly under `mechanical`, and the former groups
// `dimensions` / `shape`. Real records, copied verbatim into tests/fixtures/; moved to the new layout
// here by the table of CAS docs/schema.md.
#include <filesystem>
#include <fstream>
#include <map>
#include <string>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "Browse.hpp"
#include "CrossRefDimensions.hpp"
#include "Index.hpp"

using nlohmann::json;

namespace {
json moved(json mech) {
    static const std::map<std::string, std::string> kAssembly = {
        {"SMT", "smt"}, {"THT", "tht"}, {"Screw Type", "screw"}, {"Chassis Mount", "chassis"}, {"Snap-In", "tht"}};
    const json shape = mech.at("shape");
    const json dims = mech.value("dimensions", json::object());
    mech.erase("shape");
    mech.erase("dimensions");
    const std::string a = shape.at("assembly");
    mech["assemblyType"] = kAssembly.at(a);
    if (a == "Snap-In") mech["terminalStyle"] = "snapIn";
    for (const json& group : {dims, shape})
        for (const auto& [k, v] : group.items())
            if (k != "assembly" && !v.is_null()) mech[k] = v;
    return mech;
}
json rows(const std::string& path) {
    return kelvin::browse::browse_rows(kelvin::build_capacitor_shard(path), json{{"limit", 100}, {"curves", true}})
        .at("rows");
}
}  // namespace

TEST_CASE("A capacitor reads the same in both CAS mechanical layouts", "[w9-cap-layout][extract][capacitor]") {
    const std::string old_path = std::string(KELVIN_TEST_DIR) + "/fixtures/w9_capacitor_layouts.ndjson";
    const auto new_path = std::filesystem::temp_directory_path() / "kelvin_w9_capacitor_layouts.ndjson";
    {
        std::ifstream in(old_path);
        std::ofstream out(new_path);
        for (std::string line; std::getline(in, line);) {
            json rec = json::parse(line);
            json& mech = rec.at("capacitor").at("manufacturerInfo").at("datasheetInfo").at("mechanical");
            mech = moved(mech);
            out << rec.dump() << "\n";
        }
    }
    const json before = rows(old_path), after = rows(new_path.string());
    std::filesystem::remove(new_path);
    REQUIRE(before.size() == 8);
    REQUIRE(after.size() == before.size());
    for (size_t i = 0; i < before.size(); ++i) {
        json a = before[i], b = after[i];
        INFO(a.at("mpn"));
        const std::string old_mount = a.at("mount"), new_mount = b.at("mount");
        // "Chassis Mount" had no mount class; the shared list's "chassis" has one.
        if (old_mount == "Chassis Mount")
            CHECK(new_mount == "chassis");
        else
            CHECK(kelvin::crossref::normalize_mount(new_mount) == kelvin::crossref::normalize_mount(old_mount));
        for (const char* k : {"mount", "srcOffset", "srcLength"}) {  // the last two: place in the file
            a.erase(k);
            b.erase(k);
        }
        CHECK(a == b);
    }
}
