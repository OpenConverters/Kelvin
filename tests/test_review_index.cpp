// Kelvin code review 2026-12-22, index area.
//   ABT #3941: shard bytes are refused unless the header, the pool and the rows account for each
//              other exactly. Before, a wrong row count dropped parts silently and a huge pool
//              size read out of bounds.
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "Index.hpp"
#include "KelvinApi.hpp"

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
