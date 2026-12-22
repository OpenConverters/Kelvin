// out_dir/manifest.json — the deploy pairing record the KH web worker reads to (a) cache-bust
// shards by buildId and (b) refuse to Range-bind against an NDJSON whose size no longer matches the
// shard's `sourceSize` (a mismatched shard/NDJSON pair). buildId/contentHash are 64-bit fnv values
// -> emitted as strings so a JS consumer never rounds them past 2^53. When a single --family is
// (re)built the entry is merged into the existing manifest rather than dropping the rest.
#pragma once
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <system_error>

#include <nlohmann/json.hpp>

#include "Index.hpp"

namespace kelvin::tools {

enum class ManifestFault {
    Unreadable,   // the file exists but cannot be opened or is not JSON
    WrongShape,   // JSON, but not a formatVersion 1 manifest with a families object
    NotWritten,   // the new manifest could not be written or installed
};
struct ManifestError : std::runtime_error {
    ManifestFault fault;
    ManifestError(ManifestFault f, const std::string& detail)
        : std::runtime_error("kelvin-index: " + detail), fault(f) {}
};

inline std::string manifest_path(const std::string& out_dir) { return out_dir + "/manifest.json"; }

// The manifest in out_dir, or an empty one when there is no file. A file that is there and cannot
// be used throws: starting over from it would drop every other family from the site (ABT #3942).
inline nlohmann::json read_manifest(const std::string& out_dir) {
    using nlohmann::json;
    const std::string path = manifest_path(out_dir);
    std::error_code error;
    const bool there = std::filesystem::exists(path, error);
    if (error) throw ManifestError(ManifestFault::Unreadable, "cannot stat " + path);
    if (!there) return json{{"formatVersion", 1}, {"families", json::object()}};
    const std::string fix = "; repair it, or delete it and rebuild every family";
    std::ifstream in(path, std::ios::binary);
    if (!in) throw ManifestError(ManifestFault::Unreadable, "cannot open " + path);
    json doc;
    try {
        doc = json::parse(in);
    } catch (const json::parse_error& e) {
        throw ManifestError(ManifestFault::Unreadable, path + " is not JSON (" + e.what() + ")" + fix);
    }
    if (!doc.is_object() || !doc.contains("formatVersion") || doc["formatVersion"] != 1 ||
        !doc.contains("families") || !doc["families"].is_object())
        throw ManifestError(ManifestFault::WrongShape,
                            path + " is not a formatVersion 1 manifest with families" + fix);
    return doc;
}

inline std::uint64_t shard_file_size(const std::string& path) {
    std::error_code error;
    const auto n = std::filesystem::file_size(path, error);
    if (error) throw std::runtime_error("kelvin-index: cannot stat " + path);
    return static_cast<std::uint64_t>(n);
}

inline void write_manifest(const std::string& out_dir, Family f, const ShardMeta& m) {
    nlohmann::json doc = read_manifest(out_dir);
    const std::string fam = std::string(family_name(f));
    doc["families"][fam] = {
        {"shard", fam + ".kidx"},
        {"ndjson", fam + ".ndjson"},          // singular name the web serves (symlink to <fam>s.ndjson)
        {"buildId", std::to_string(m.build_id)},
        {"contentHash", std::to_string(m.content_hash)},
        {"rows", m.row_count},
        {"unreadableRows", m.unreadable_row_count},
        {"sourceLines", m.source_line_count},
        {"sourceSize", m.source_size},        // bytes of the NDJSON at build — the pairing anchor
        {"shardSize", shard_file_size(out_dir + "/" + fam + ".kidx")},
    };
    // v23: the family's curve shard, fetched by the browser only when something needs curves.
    // Its buildId is what the engine checks the bytes against (the curve shard also names the
    // base buildId it pairs with, and the engine refuses any other pairing).
    if (m.has_curve_shard) {
        doc["families"][fam]["curves"] = {
            {"shard", fam + ".curves.kidx"},
            {"buildId", std::to_string(m.curves_build_id)},
            {"size", shard_file_size(out_dir + "/" + fam + ".curves.kidx")},
        };
    }
    // Beside the target, then renamed: an interrupted run leaves the old manifest whole.
    const std::string path = manifest_path(out_dir), tmp = path + ".tmp";
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    out << doc.dump(2) << "\n";
    out.close();
    if (!out) throw ManifestError(ManifestFault::NotWritten, "cannot write " + tmp);
    std::error_code error;
    std::filesystem::rename(tmp, path, error);
    if (error)
        throw ManifestError(ManifestFault::NotWritten, "cannot install " + path + ": " + error.message());
}

}  // namespace kelvin::tools
