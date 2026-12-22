// Kelvin code review 2026-12-22, index area.
//   ABT #3941: shard bytes are refused unless the header, the pool and the rows account for each
//              other exactly. Before, a wrong row count dropped parts silently and a huge pool
//              size read out of bounds.
//   ABT #3942: kelvin-index: extractor identity, manifest, publishing, incremental builds, and
//              the extractor's own readings (reference voltage, Vce(sat), curve units).
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "../tools/kelvin_manifest.hpp"
#include "Index.hpp"
#include "KelvinApi.hpp"
#include "Views.hpp"

using nlohmann::json;
using namespace kelvin;
namespace fs = std::filesystem;

namespace {
std::string fixture(const std::string& f) { return std::string(KELVIN_TEST_DIR) + "/fixtures/" + f; }

// Byte offsets of the base header's fields (112 bytes) and the curve header's (64 bytes).
namespace base_at {
constexpr size_t kMagic = 0, kFormat = 8, kFamily = 12, kSourceSize = 16, kContentHash = 24,
                 kExtractorHash = 32, kRowCount = 40, kUnreadable = 48, kSourceLines = 56,
                 kPhysicalLines = 64, kBuildId = 72, kPoolSize = 80, kRowsSize = 88,
                 kCurvesBuildId = 96, kHasCurves = 104, kReserved = 108, kEnd = 112;
}
namespace curve_at {
constexpr size_t kMagic = 0, kFormat = 8, kFamily = 12, kBaseBuildId = 16, kCurvesBuildId = 24,
                 kRowCount = 32, kRecordCount = 40, kPoolSize = 48, kBodySize = 56, kEnd = 64;
}

template <class T>
T field(const std::string& bytes, size_t at) {
    T v;
    std::memcpy(&v, bytes.data() + at, sizeof v);
    return v;
}
template <class T>
std::string with(std::string bytes, size_t at, T v) {
    std::memcpy(&bytes[at], &v, sizeof v);
    return bytes;
}

// The fault a call is refused with; nullopt when it is not refused. Any other exception escapes
// and fails the test: std::bad_alloc or std::length_error is not a refusal.
template <class F>
std::optional<ShardFault> fault_of(F&& f) {
    try {
        f();
    } catch (const ShardError& e) {
        return e.fault;
    }
    return std::nullopt;
}
std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    REQUIRE(in);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}
void spill(const fs::path& p, const std::string& bytes) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << bytes;
    out.close();
    REQUIRE(out);
}
std::vector<std::string> lines_of(const std::string& text) {
    std::vector<std::string> v;
    std::istringstream in(text);
    for (std::string l; std::getline(in, l);) v.push_back(l);
    return v;
}
// A directory of this test's own: two runs of the suite at once must not share one.
struct TempDir {
    fs::path dir;
    TempDir() {
        std::random_device rd;
        dir = fs::temp_directory_path() / ("kelvin_review_index_" + std::to_string(rd()) +
                                           std::to_string(rd()));
        REQUIRE(fs::create_directories(dir));
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    std::string str() const { return dir.string(); }
};
template <class F>
std::optional<tools::ManifestFault> manifest_fault(F&& f) {
    try {
        f();
    } catch (const tools::ManifestError& e) {
        return e.fault;
    }
    return std::nullopt;
}
std::optional<ShardFault> bjt_fault(const std::string& bytes) {
    return fault_of([&] { deserialize_bjt_shard(bytes); });
}
}  // namespace

TEST_CASE("review #3941: a base shard with a damaged header field is refused", "[review-index]") {
    const auto built = build_bjt_shard(fixture("bjts_hfe_basis.ndjson"));
    const std::string good = serialize_shard(built);
    REQUIRE(built.rows.size() == 3);
    REQUIRE(field<uint64_t>(good, base_at::kRowCount) == 3);        // the offsets are right
    REQUIRE(field<uint64_t>(good, base_at::kBuildId) == built.meta.build_id);
    REQUIRE_FALSE(bjt_fault(good).has_value());

    const uint64_t pool = field<uint64_t>(good, base_at::kPoolSize);
    const uint64_t rows = field<uint64_t>(good, base_at::kRowsSize);

    CHECK(bjt_fault(with<char>(good, base_at::kMagic, 'X')) == ShardFault::BadMagic);
    CHECK(bjt_fault(with<uint32_t>(good, base_at::kFormat, shard_format_version() - 1)) ==
          ShardFault::UnsupportedFormat);
    CHECK(bjt_fault(with<uint32_t>(good, base_at::kFamily,
                                   static_cast<uint32_t>(Family::Igbt))) == ShardFault::WrongFamily);

    // Row counts. Alone, the count contradicts the line counts; with the line counts changed to
    // agree, the rows themselves still do.
    for (uint64_t n : {uint64_t{0}, uint64_t{1}, uint64_t{2}, uint64_t{4}, uint64_t{1} << 60, ~uint64_t{0}}) {
        CAPTURE(n);
        const std::string bad = with<uint64_t>(good, base_at::kRowCount, n);
        CHECK(bjt_fault(bad) == ShardFault::HeaderInconsistent);
        const std::string agreed = with<uint64_t>(with<uint64_t>(bad, base_at::kSourceLines, n),
                                                  base_at::kPhysicalLines, ~uint64_t{0});
        const auto f = bjt_fault(agreed);
        if (n < 3) CHECK(f == ShardFault::TrailingBytes);
        else CHECK((f == ShardFault::RowCountImpossible || f == ShardFault::RowDataOutOfBounds));
    }
    CHECK(bjt_fault(with<uint64_t>(good, base_at::kUnreadable, 1)) == ShardFault::HeaderInconsistent);
    CHECK(bjt_fault(with<uint64_t>(good, base_at::kSourceLines, 4)) == ShardFault::HeaderInconsistent);
    CHECK(bjt_fault(with<uint64_t>(good, base_at::kPhysicalLines, 2)) == ShardFault::HeaderInconsistent);
    CHECK(bjt_fault(with<uint64_t>(good, base_at::kBuildId, built.meta.build_id ^ 1)) ==
          ShardFault::ContentHashMismatch);

    // Sizes, including the ones whose sum with the other wraps 2^64 (SIGSEGV before).
    for (uint64_t p : {pool + 1, uint64_t{0} - 200, ~uint64_t{0}, uint64_t{0} - 112 - rows}) {
        CAPTURE(p);
        CHECK(bjt_fault(with<uint64_t>(good, base_at::kPoolSize, p)) == ShardFault::Truncated);
    }
    for (uint64_t r : {rows + 1, ~uint64_t{0}, uint64_t{0} - 112 - pool}) {
        CAPTURE(r);
        CHECK(bjt_fault(with<uint64_t>(good, base_at::kRowsSize, r)) == ShardFault::Truncated);
    }
    CHECK(bjt_fault(with<uint64_t>(good, base_at::kPoolSize, pool - 1)) == ShardFault::TrailingBytes);
    CHECK(bjt_fault(with<uint64_t>(good, base_at::kRowsSize, rows - 1)) == ShardFault::TrailingBytes);
    // The pair of sizes shifted by the same amount: the total is right, the split is not. The
    // hash chains over pool then rows, so for a family without curves it is unchanged.
    CHECK(bjt_fault(with<uint64_t>(with<uint64_t>(good, base_at::kPoolSize, pool + 4),
                                   base_at::kRowsSize, rows - 4)).has_value());

    // A family without a curve shard names none.
    CHECK(bjt_fault(with<uint64_t>(good, base_at::kCurvesBuildId, 7)) == ShardFault::HeaderInconsistent);
    CHECK(bjt_fault(with<uint32_t>(good, base_at::kHasCurves, 1)) == ShardFault::HeaderInconsistent);
    CHECK(bjt_fault(with<uint32_t>(good, base_at::kReserved, 1)) == ShardFault::HeaderInconsistent);
}

TEST_CASE("review #3941: no single flipped header bit loads a different catalogue", "[review-index]") {
    const std::string source = fixture("bjts_hfe_basis.ndjson");
    const auto built = build_bjt_shard(source);
    const std::string good = serialize_shard(built);
    size_t refused = 0, accepted = 0;
    for (size_t bit = 0; bit < base_at::kEnd * 8; ++bit) {
        CAPTURE(bit / 8, bit % 8);
        std::string bad = good;
        bad[bit / 8] = static_cast<char>(bad[bit / 8] ^ (1 << (bit % 8)));
        std::optional<Shard<BjtRow>> sh;
        if (fault_of([&] { sh = deserialize_bjt_shard(bad); })) {
            ++refused;
            continue;
        }
        ++accepted;
        // Nothing in the bytes contradicts these four fields. The rows are whole, and the three
        // that identify the source and the extractor make the shard stale against its source;
        // the physical line count is recounted from the source before it is used (#3942).
        const size_t at = bit / 8;
        const bool identity = at >= base_at::kSourceSize && at < base_at::kRowCount;
        const bool physical = at >= base_at::kPhysicalLines && at < base_at::kBuildId;
        REQUIRE((identity || physical));
        REQUIRE(sh->rows.size() == built.rows.size());
        for (size_t i = 0; i < built.rows.size(); ++i) CHECK(sh->rows[i].mpn == built.rows[i].mpn);
        if (identity) CHECK(shard_is_stale(sh->meta, source));
    }
    CHECK(refused >= (base_at::kEnd - 32) * 8);
    CHECK(accepted >= 24 * 8);
}

TEST_CASE("review #3941: a cut, extended or altered base shard is refused", "[review-index]") {
    const std::string good = serialize_shard(build_bjt_shard(fixture("bjts_hfe_basis.ndjson")));
    CHECK(bjt_fault("") == ShardFault::TooSmall);
    CHECK(bjt_fault(good.substr(0, base_at::kEnd - 1)) == ShardFault::TooSmall);
    CHECK(bjt_fault(good.substr(0, base_at::kEnd)) == ShardFault::Truncated);
    CHECK(bjt_fault(good.substr(0, good.size() - 1)) == ShardFault::Truncated);
    CHECK(bjt_fault(good + std::string(4, '\0')) == ShardFault::TrailingBytes);
    std::string flipped = good;
    flipped[flipped.size() - 3] = static_cast<char>(flipped[flipped.size() - 3] ^ 1);
    CHECK(bjt_fault(flipped) == ShardFault::ContentHashMismatch);
    // The engine surface the browser uses refuses too, and holds no catalogue afterwards.
    api::Engine eng("", "", /*quiet=*/true);
    CHECK(fault_of([&] {
              eng.load_shard_bytes("bjt", with<uint64_t>(good, base_at::kRowCount, 1));
          }) == ShardFault::HeaderInconsistent);
}

TEST_CASE("review #3941: a curve family's base header and its curve shard are refused when damaged",
          "[review-index]") {
    const auto built = build_capacitor_shard(fixture("capacitors_op_loss.ndjson"));
    const std::string base = serialize_shard(built);
    const std::string curves = serialize_curve_shard(built);
    REQUIRE(field<uint64_t>(curves, curve_at::kRecordCount) > 0);
    auto base_fault = [](const std::string& b) {
        return fault_of([&] { deserialize_capacitor_shard(b); });
    };
    REQUIRE_FALSE(base_fault(base).has_value());
    CHECK(base_fault(curves) == ShardFault::WrongKind);
    CHECK(base_fault(with<uint64_t>(base, base_at::kCurvesBuildId, 7)) ==
          ShardFault::ContentHashMismatch);
    CHECK(base_fault(with<uint32_t>(base, base_at::kHasCurves, 0)) == ShardFault::HeaderInconsistent);

    auto curve_fault = [&](const std::string& b) {
        auto sh = deserialize_capacitor_shard(base);
        const auto f = fault_of([&] { attach_curve_shard(sh, b); });
        if (f) CHECK(sh.rows[0].curves.detached());  // a refused shard changes nothing
        return f;
    };
    REQUIRE_FALSE(curve_fault(curves).has_value());
    const uint64_t pool = field<uint64_t>(curves, curve_at::kPoolSize);
    const uint64_t body = field<uint64_t>(curves, curve_at::kBodySize);
    const uint64_t records = field<uint64_t>(curves, curve_at::kRecordCount);
    CHECK(curve_fault(curves.substr(0, curve_at::kEnd - 1)) == ShardFault::TooSmall);
    CHECK(curve_fault(base) == ShardFault::BadMagic);
    CHECK(curve_fault(with<uint32_t>(curves, curve_at::kFormat, 1)) == ShardFault::UnsupportedFormat);
    CHECK(curve_fault(with<uint32_t>(curves, curve_at::kFamily, 999)) == ShardFault::WrongFamily);
    CHECK(curve_fault(with<uint64_t>(curves, curve_at::kBaseBuildId, 7)) == ShardFault::CurvePairMismatch);
    CHECK(curve_fault(with<uint64_t>(curves, curve_at::kCurvesBuildId, 7)) == ShardFault::CurvePairMismatch);
    CHECK(curve_fault(with<uint64_t>(curves, curve_at::kRowCount, 1)) == ShardFault::CurvePairMismatch);
    CHECK(curve_fault(with<uint64_t>(curves, curve_at::kRecordCount, records - 1)) ==
          ShardFault::TrailingBytes);
    for (uint64_t n : {uint64_t{1} << 60, ~uint64_t{0}})
        CHECK(curve_fault(with<uint64_t>(curves, curve_at::kRecordCount, n)) ==
              ShardFault::RowCountImpossible);
    for (uint64_t p : {pool + 1, uint64_t{0} - 200, uint64_t{0} - 64 - body})
        CHECK(curve_fault(with<uint64_t>(curves, curve_at::kPoolSize, p)) == ShardFault::Truncated);
    CHECK(curve_fault(with<uint64_t>(curves, curve_at::kBodySize, ~uint64_t{0})) == ShardFault::Truncated);
    CHECK(curve_fault(with<uint64_t>(curves, curve_at::kBodySize, body - 1)) == ShardFault::TrailingBytes);
    CHECK(curve_fault(curves + "\n") == ShardFault::TrailingBytes);
}

TEST_CASE("review #3941: a shard whose counts do not match its rows is not written", "[review-index]") {
    auto sh = build_bjt_shard(fixture("bjts_hfe_basis.ndjson"));
    sh.rows.pop_back();
    CHECK(fault_of([&] { serialize_shard(sh); }) == ShardFault::HeaderInconsistent);
}

TEST_CASE("review #3942: every file the rows depend on is in the extractor hash", "[review-index]") {
    // KELVIN_EXTRACTOR_HASH is computed at configure time, so what can be checked here is the list
    // it is computed over (CMake itself refuses a new direct include that is not on it).
    const std::string cmake = slurp(fs::path(KELVIN_TEST_DIR).parent_path() / "CMakeLists.txt");
    const auto from = cmake.find("set(KELVIN_EXTRACTOR_SOURCES");
    REQUIRE(from != std::string::npos);
    const std::string list = cmake.substr(from, cmake.find(")\n", from) - from);
    for (const char* f : {"/src/Views.cpp\"", "/src/Views.hpp\"", "/src/Rows.hpp\"",
                          "/src/TerminalForm.hpp\"", "/src/Index.cpp\"",
                          "/src/CrossRefDimensions.hpp\"", "/src/CrossRefCurves.hpp\"",
                          "{KELVIN_PEAS_DIR}/DimensionJson.hpp\"", "{KELVIN_PEAS_DIR}/Dimension.hpp\""}) {
        CAPTURE(f);
        CHECK(list.find(f) != std::string::npos);
    }
}

TEST_CASE("review #3942: an unusable manifest stops the run and is left as it is", "[review-index]") {
    TempDir data, out;
    fs::copy_file(fixture("bjts_hfe_basis.ndjson"), data.dir / "bjts.ndjson");
    const ShardMeta m = api::build_and_write_index(data.str(), out.str(), "bjt");
    const fs::path path = out.dir / "manifest.json";

    // No manifest: the first family starts one.
    tools::write_manifest(out.str(), Family::Bjt, m);
    json doc = json::parse(slurp(path));
    CHECK(doc.at("formatVersion") == 1);
    CHECK(doc.at("families").at("bjt").at("rows") == 3);
    CHECK(doc.at("families").at("bjt").at("buildId") == std::to_string(m.build_id));
    CHECK(doc.at("families").at("bjt").at("shardSize") == fs::file_size(out.dir / "bjt.kidx"));

    // Another family's entry is kept.
    doc["families"]["mosfet"] = {{"shard", "mosfet.kidx"}};
    const std::string two = doc.dump(2);
    spill(path, two);
    tools::write_manifest(out.str(), Family::Bjt, m);
    CHECK(json::parse(slurp(path)).at("families").contains("mosfet"));
    CHECK_FALSE(fs::exists(out.dir / "manifest.json.tmp"));

    // Damaged: refused, and the file is not touched.
    const std::string cut = two.substr(0, two.size() / 2);
    for (const std::string& bad : {cut, std::string()}) {
        spill(path, bad);
        CHECK(manifest_fault([&] { tools::write_manifest(out.str(), Family::Bjt, m); }) ==
              tools::ManifestFault::Unreadable);
        CHECK(slurp(path) == bad);
    }
    for (const char* bad : {"[]", "{}", R"({"formatVersion":1})", R"({"formatVersion":2,"families":{}})",
                            R"({"formatVersion":1,"families":[]})"}) {
        CAPTURE(bad);
        spill(path, bad);
        CHECK(manifest_fault([&] { tools::write_manifest(out.str(), Family::Bjt, m); }) ==
              tools::ManifestFault::WrongShape);
        CHECK(slurp(path) == bad);
    }
}

TEST_CASE("review #3942: a published shard is replaced, never written into", "[review-index]") {
    TempDir data, out;
    const fs::path src = data.dir / "capacitors.ndjson";
    const auto lines = lines_of(slurp(fixture("capacitors_op_loss.ndjson")));
    REQUIRE(lines.size() >= 4);
    spill(src, lines[0] + "\n" + lines[1] + "\n");
    api::build_and_write_index(data.str(), out.str(), "capacitor");
    const std::string old_base = slurp(out.dir / "capacitor.kidx");
    const std::string old_curves = slurp(out.dir / "capacitor.curves.kidx");

    // A second name on each published file stands for a reader that has it open.
    fs::create_hard_link(out.dir / "capacitor.kidx", out.dir / "reader.base");
    fs::create_hard_link(out.dir / "capacitor.curves.kidx", out.dir / "reader.curves");
    spill(src, lines[0] + "\n" + lines[1] + "\n" + lines[2] + "\n" + lines[3] + "\n");
    api::build_and_write_index(data.str(), out.str(), "capacitor");
    CHECK(slurp(out.dir / "capacitor.kidx") != old_base);
    CHECK(slurp(out.dir / "reader.base") == old_base);
    CHECK(slurp(out.dir / "reader.curves") == old_curves);
    CHECK(read_capacitor_shard((out.dir / "capacitor.kidx").string()).rows.size() == 4);
    // Only the published names remain: no cache copy in a deploy tree.
    for (const auto& e : fs::directory_iterator(out.dir)) {
        const std::string n = e.path().filename().string();
        if (n.size() > 5 && n.compare(n.size() - 5, 5, ".kidx") == 0)
            CHECK((n == "capacitor.kidx" || n == "capacitor.curves.kidx"));
    }
}

TEST_CASE("review #3942: kelvin-index builds an append from the published shard", "[review-index]") {
    TempDir data, out, fresh;
    const fs::path src = data.dir / "capacitors.ndjson";
    const auto lines = lines_of(slurp(fixture("capacitors_op_loss.ndjson")));
    REQUIRE(lines.size() >= 4);
    const std::string two = lines[0] + "\n" + lines[1] + "\n";
    spill(src, two);
    api::build_and_write_index(data.str(), out.str(), "capacitor");

    // Mark the published shard: a prefix row only this shard has. An incremental build reuses the
    // prefix rows; a full rebuild parses them again and the mark is gone.
    const std::string base = (out.dir / "capacitor.kidx").string();
    auto marked = read_capacitor_shard(base);
    marked.rows[0].mpn = "MARKED-PREFIX-ROW";
    write_shard(base, marked);
    spill(src, two + lines[2] + "\n" + lines[3] + "\n");
    api::build_and_write_index(data.str(), out.str(), "capacitor");
    const auto grown = read_capacitor_shard(base);
    REQUIRE(grown.rows.size() == 4);
    CHECK(grown.rows[0].mpn == "MARKED-PREFIX-ROW");
    CHECK(grown.rows[3].lineno == 4);

    // Unmarked, the incremental result is the full rebuild's, byte for byte, curves included.
    TempDir out2;
    spill(src, two);
    api::build_and_write_index(data.str(), out2.str(), "capacitor");
    spill(src, two + lines[2] + "\n" + lines[3] + "\n");
    api::build_and_write_index(data.str(), out2.str(), "capacitor");
    api::build_and_write_index(data.str(), fresh.str(), "capacitor");
    CHECK(slurp(out2.dir / "capacitor.kidx") == slurp(fresh.dir / "capacitor.kidx"));
    CHECK(slurp(out2.dir / "capacitor.curves.kidx") == slurp(fresh.dir / "capacitor.curves.kidx"));

    // A damaged published shard is rebuilt from the source, not used and not fatal.
    spill(base, slurp(base).substr(0, 500));
    api::build_and_write_index(data.str(), out.str(), "capacitor");
    CHECK(slurp(base) == slurp(fresh.dir / "capacitor.kidx"));
}

TEST_CASE("review #3942: an append after a last line with no newline equals a full rebuild",
          "[review-index]") {
    TempDir data;
    const std::string src = (data.dir / "bjts.ndjson").string();
    const auto lines = lines_of(slurp(fixture("bjts_hfe_basis.ndjson")));
    REQUIRE(lines.size() == 3);
    spill(src, lines[0] + "\n" + lines[1]);  // the last line is not ended
    const auto prev = build_bjt_shard(src);
    spill(src, lines[0] + "\n" + lines[1] + "\n" + lines[2] + "\n");
    const auto incremental = build_bjt_shard(src, &prev);
    REQUIRE(incremental.rows.size() == 3);
    CHECK(incremental.rows[2].lineno == 3);
    CHECK(serialize_shard(incremental) == serialize_shard(build_bjt_shard(src)));

    // The line numbers of an append come from the source, not from the old shard's header.
    spill(src, lines[0] + "\n" + lines[1] + "\n");
    auto miscounted = build_bjt_shard(src);
    miscounted.meta.physical_line_count += 1000;
    spill(src, lines[0] + "\n" + lines[1] + "\n" + lines[2] + "\n");
    CHECK(serialize_shard(build_bjt_shard(src, &miscounted)) == serialize_shard(build_bjt_shard(src)));
}

TEST_CASE("review #3942: a controller reference voltage goes through the PEAS resolver",
          "[review-index]") {
    // TAS records, verbatim: UCC28782 states {minimum 4.9, maximum 5.13} and LM5035C {maximum 6}.
    const auto shard = build_controller_shard(fixture("review_3942_controller_vref.ndjson"));
    REQUIRE(shard.rows.size() == 2);
    CHECK(shard.rows[0].mpn == "UCC28782");
    CHECK(shard.rows[0].vref == Catch::Approx(5.015));
    CHECK(shard.rows[1].mpn == "LM5035C");
    CHECK(shard.rows[1].vref == 6.0);
}

TEST_CASE("review #3942: an IGBT Vce(sat) of zero or less is not stated", "[review-index]") {
    std::ifstream in(fixture("igbts.ndjson"));
    json env;
    std::string line;
    const char* const key = "collectorEmitterSaturation";
    auto elec = [](json& e) -> json& {
        return e.at("semiconductor").at("igbt").at("manufacturerInfo").at("datasheetInfo").at("electrical");
    };
    while (std::getline(in, line)) {
        env = json::parse(line);
        if (elec(env).contains(key)) break;
    }
    REQUIRE(elec(env).contains(key));
    const auto stated = extract_igbt(env);
    REQUIRE(stated.has_value());
    CHECK(stated->vce_sat == elec(env).at(key).get<double>());
    for (double v : {0.0, -1.0}) {
        elec(env)[key] = v;
        const auto r = extract_igbt(env);
        REQUIRE(r.has_value());
        CHECK(std::isnan(r->vce_sat));
    }
}

TEST_CASE("review #3942: a curve's unit is matched whole", "[review-index]") {
    // The first record of the curve fixture that states an ESR curve; only its labels change.
    std::ifstream in(fixture("curves_capacitors.ndjson"));
    json env;
    auto elec = [](json& e) -> json& {
        return e.at("capacitor").at("manufacturerInfo").at("datasheetInfo").at("electrical");
    };
    bool found = false;
    for (std::string line; !found && std::getline(in, line);) {
        env = json::parse(line);
        found = elec(env).contains("esrPoints");
    }
    REQUIRE(found);
    auto kept = [&](const char* x, const char* y) {
        elec(env)["esrPoints"]["xLabel"] = x;
        elec(env)["esrPoints"]["yLabel"] = y;
        const auto r = extract_capacitor(env);
        REQUIRE(r.has_value());
        return !r->curves->esr_curve.empty();
    };
    CHECK(kept("Frequency [Hz]", "ESR [Ohm]"));
    CHECK(kept("Frequency [Hz]", "ESR [\u03a9]"));
    CHECK_FALSE(kept("Frequency [Hz]", "ESR [kOhm]"));
    CHECK_FALSE(kept("Frequency [Hz]", "ESR [mOhm]"));
    CHECK_FALSE(kept("Frequency [Hz]", "ESR [k\u03a9]"));
    CHECK_FALSE(kept("Frequency [kHz]", "ESR [Ohm]"));
    CHECK_FALSE(kept("Frequency [Hz]", "ESR (Ohm)"));  // names no unit in brackets
}
