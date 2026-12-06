// [orderable-codes] manufacturerInfo.orderableCodes (PEAS, landed 2026-12-06; Alf approved the
// proposal TAS docs/proposals/orderable_codes_2026-12-05). Every family's row carries the codes
// the maker lists under the part, exactly as printed and in record order (shard format v28); a
// malformed list is a typed error, never skipped; the browse mpn filter finds a part by one of
// its codes and says which code matched.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "Browse.hpp"
#include "Index.hpp"
#include "Views.hpp"

using namespace kelvin;
using nlohmann::json;

namespace {
std::string fixtures_dir() { return std::string(KELVIN_TEST_DIR) + "/fixtures"; }

// The record's manufacturerInfo, wherever its family nests it.
json* find_mi(json& j) {
    if (!j.is_object()) return nullptr;
    if (auto it = j.find("manufacturerInfo"); it != j.end() && it->is_object()) return &*it;
    for (auto& [k, v] : j.items()) {
        (void)k;
        if (json* m = find_mi(v)) return m;
    }
    return nullptr;
}

std::vector<json> read_lines(const std::string& path) {
    std::ifstream in(path);
    REQUIRE(in.good());
    std::vector<json> out;
    std::string line;
    while (std::getline(in, line))
        if (line.find_first_not_of(" \t\r") != std::string::npos) out.push_back(json::parse(line));
    return out;
}

// The first fixture record the family's extractor reads, with `codes` set as its
// manufacturerInfo.orderableCodes.
template <class Extract>
json readable_record_with(const std::string& fixture, Extract extract, const json& codes) {
    for (json env : read_lines(fixtures_dir() + "/" + fixture)) {
        if (!extract(env)) continue;
        json* mi = find_mi(env);
        REQUIRE(mi != nullptr);
        (*mi)["orderableCodes"] = codes;
        return env;
    }
    FAIL("no readable record in " << fixture);
    return {};
}

const json kCodes = json::array({json{{"code", "LM324N"}, {"packing", "tube"}, {"quantity", 25}},
                                 json{{"code", "LM324-N/NOPB"}},
                                 json{{"code", "lm324 dr"}}});
const std::vector<std::string> kPrinted{"LM324N", "LM324-N/NOPB", "lm324 dr"};

template <class Extract>
void check_family(const std::string& fixture, Extract extract) {
    INFO(fixture);
    json env = readable_record_with(fixture, extract, kCodes);
    auto row = extract(env);
    REQUIRE(row);
    CHECK(row->order_codes == kPrinted);
    // A record that states no codes has none: nothing is derived from the MPN.
    json* mi = find_mi(env);
    mi->erase("orderableCodes");
    auto bare = extract(env);
    REQUIRE(bare);
    CHECK(bare->order_codes.empty());
}

MalformedOrderableCodes::Reason reason_of(const json& codes) {
    json env = readable_record_with("mosfets.ndjson", extract_mosfet, kCodes);
    (*find_mi(env))["orderableCodes"] = codes;
    try {
        extract_mosfet(env);
    } catch (const MalformedOrderableCodes& e) {
        return e.reason;
    }
    FAIL("a malformed orderableCodes list was read without an error");
    return MalformedOrderableCodes::Reason::NotAnArray;
}
}  // namespace

TEST_CASE("orderable codes: every family's row carries them as printed, in record order",
          "[orderable-codes]") {
    check_family("mosfets.ndjson", extract_mosfet);
    check_family("diodes.ndjson", extract_diode);
    check_family("capacitors.ndjson", extract_capacitor);
    check_family("resistors.ndjson", extract_resistor);
    check_family("controllers.ndjson", extract_controller);
    check_family("igbts.ndjson", extract_igbt);
    check_family("bjts.ndjson", extract_bjt);
    check_family("qarlos_1115_varistor_unverified_hard.ndjson", extract_varistor);
    check_family("magnetics.ndjson", extract_magnetic);
    check_family("analog_ics.ndjson", extract_analog);
    check_family("timing_devices.ndjson", extract_timing);
    check_family("connectors.ndjson", extract_connector);
}

TEST_CASE("orderable codes: a malformed list is a typed error, never skipped",
          "[orderable-codes]") {
    using R = MalformedOrderableCodes::Reason;
    CHECK(reason_of(json("LM324N")) == R::NotAnArray);
    CHECK(reason_of(json::object()) == R::NotAnArray);
    CHECK(reason_of(json::array()) == R::Empty);
    CHECK(reason_of(json::array({"LM324N"})) == R::EntryNotAnObject);
    CHECK(reason_of(json::array({json{{"packing", "tube"}}})) == R::CodeMissing);
    CHECK(reason_of(json::array({json{{"code", 324}}})) == R::CodeNotAString);
    CHECK(reason_of(json::array({json{{"code", nullptr}}})) == R::CodeNotAString);
    CHECK(reason_of(json::array({json{{"code", " \t"}}})) == R::CodeBlank);
    CHECK(reason_of(json::array({json{{"code", "LM324N"}}, json{{"code", ""}}})) == R::CodeBlank);
}

TEST_CASE("orderable codes: a v28 shard round-trips them for every row", "[orderable-codes]") {
    // A mosfet fixture with codes on one record, written to a temp NDJSON and indexed.
    std::vector<json> lines = read_lines(fixtures_dir() + "/mosfets.ndjson");
    std::string target_mpn;
    for (json& env : lines) {
        if (!extract_mosfet(env)) continue;
        (*find_mi(env))["orderableCodes"] = kCodes;
        target_mpn = extract_mosfet(env)->mpn;
        break;
    }
    REQUIRE(!target_mpn.empty());
    const std::string ndjson = (std::filesystem::temp_directory_path() / "kelvin_test_orderable_codes_roundtrip.ndjson").string();
    {
        std::ofstream out(ndjson);
        for (const json& env : lines) out << env.dump() << "\n";
    }
    auto shard = build_mosfet_shard(ndjson);
    auto back = deserialize_mosfet_shard(serialize_shard(shard));
    std::remove(ndjson.c_str());
    REQUIRE(back.rows.size() == shard.rows.size());
    size_t with_codes = 0;
    for (size_t i = 0; i < back.rows.size(); ++i) {
        CHECK(back.rows[i].order_codes == shard.rows[i].order_codes);
        if (!back.rows[i].order_codes.empty()) {
            ++with_codes;
            CHECK(back.rows[i].mpn == target_mpn);
            CHECK(back.rows[i].order_codes == kPrinted);
        }
    }
    CHECK(with_codes == 1);
}

TEST_CASE("orderable codes: the browse mpn filter finds a part by a code and names the code",
          "[orderable-codes]") {
    std::vector<json> lines = read_lines(fixtures_dir() + "/mosfets.ndjson");
    std::string target_mpn;
    for (json& env : lines) {
        if (!extract_mosfet(env)) continue;
        (*find_mi(env))["orderableCodes"] =
            json::array({json{{"code", "ZQX-ORDER-7"}}, json{{"code", "ZQX-ORDER-7/R"}}});
        target_mpn = extract_mosfet(env)->mpn;
        break;
    }
    const std::string ndjson = (std::filesystem::temp_directory_path() / "kelvin_test_orderable_codes_browse.ndjson").string();
    {
        std::ofstream out(ndjson);
        for (const json& env : lines) out << env.dump() << "\n";
    }
    auto shard = build_mosfet_shard(ndjson);
    std::remove(ndjson.c_str());

    // A substring of a code (case-insensitive, like the MPN filter) finds the base part.
    json r = browse::browse_rows(shard, json{{"filters", {{"mpn", "zqx-order-7"}}}});
    REQUIRE(r.at("total").get<uint64_t>() == 1);
    const json& row = r.at("rows")[0];
    CHECK(row.at("mpn") == target_mpn);
    CHECK(row.at("orderCodes") == json::array({"ZQX-ORDER-7", "ZQX-ORDER-7/R"}));
    // Both codes contain the substring: both are reported, as printed, in record order.
    CHECK(row.at("matchedOrderCodes") == json::array({"ZQX-ORDER-7", "ZQX-ORDER-7/R"}));

    json r2 = browse::browse_rows(shard, json{{"filters", {{"mpn", "ORDER-7/r"}}}});
    REQUIRE(r2.at("total").get<uint64_t>() == 1);
    CHECK(r2.at("rows")[0].at("matchedOrderCodes") == json::array({"ZQX-ORDER-7/R"}));

    // The hyphen is part of the code: the same letters without it match nothing.
    json r3 = browse::browse_rows(shard, json{{"filters", {{"mpn", "zqxorder7"}}}});
    CHECK(r3.at("total").get<uint64_t>() == 0);

    // A hit on the MPN itself reports no matched code; an unfiltered page carries the codes
    // but no matchedOrderCodes.
    json r4 = browse::browse_rows(shard, json{{"filters", {{"mpn", target_mpn}}}});
    REQUIRE(r4.at("total").get<uint64_t>() >= 1);
    for (const json& x : r4.at("rows")) CHECK(!x.contains("matchedOrderCodes"));
    json r5 = browse::browse_rows(shard, json{{"limit", 100000}});
    size_t carrying = 0;
    for (const json& x : r5.at("rows")) {
        CHECK(!x.contains("matchedOrderCodes"));
        if (x.contains("orderCodes")) ++carrying;
    }
    CHECK(carrying == 1);
}
