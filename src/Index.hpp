// Kelvin index: a compact binary shard per family, built once offline from the NDJSON and
// consumed (native mmap-or-load / WASM ArrayBuffer) at query time. Separates the query index
// from the record store: the shard holds only the fields selection touches + the byte span of
// the full record in the source NDJSON, so a capacitor query scans ~30 MB instead of parsing
// 292 MB, then fetches full envelopes for the top-N by offset.
//
// Growth: the TAS nightly APPENDS to the main catalogs (librarian/promote.py), so
// build_*_shard() supports an incremental tail build — if the new file's prefix hashes to the
// old shard's content hash, only the appended lines are parsed. All widths are u64 so the
// format has no practical row cap.
#pragma once
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "Rows.hpp"

namespace kelvin {

// Thrown for structurally invalid NDJSON at index-build time (mirrors HS CatalogueReadError).
// A view-unreadable row is NOT this — it is counted as unreadable_row and skipped.
struct DataError : std::runtime_error {
    std::string file;
    uint32_t lineno;
    DataError(std::string f, uint32_t ln, const std::string& detail)
        : std::runtime_error(f + ":" + std::to_string(ln) + ": " + detail),
          file(std::move(f)),
          lineno(ln) {}
};

// Why shard bytes were refused (ABT #3941). Callers and tests decide on the enum; the message is
// for people and may change.
enum class ShardFault {
    TooSmall,             // fewer bytes than the header
    WrongKind,            // a curve shard handed over as a base shard
    BadMagic,
    UnsupportedFormat,
    WrongFamily,
    Truncated,            // the header states more bytes than there are
    TrailingBytes,        // more bytes than the header, or than its rows, account for
    HeaderInconsistent,   // header fields contradict each other
    ContentHashMismatch,  // the body does not hash to its build id
    RowCountImpossible,   // the stated number of rows / records cannot fit in the body
    RowDataOutOfBounds,   // a row reads past the body
    StringOutOfBounds,    // a string reference or length outside the pool
    BadValue,             // a stored value outside its domain
    CurvePairMismatch,    // the curve shard belongs to another build of the base
};
struct ShardError : std::runtime_error {
    ShardFault fault;
    ShardError(ShardFault f, const std::string& detail) : std::runtime_error(detail), fault(f) {}
};

// The shard layout this build reads. Exposed because it is part of the CACHE
// KEY a browser must vary on: a shard's URL is <family>.kidx?b=<buildId>, and
// buildId hashes the serialized ROWS only — bump the format without changing a
// row's bytes and the URL is unchanged, so a browser holding the previous file
// under "immutable, 1 year" never refetches and the new engine refuses it with
// "unsupported shard format version 10". The version has to travel in the URL.
uint32_t shard_format_version();

struct ShardMeta {
    Family family{};
    uint64_t source_size = 0;         // bytes of the source NDJSON at build time
    uint64_t content_hash = 0;        // fnv1a64 of the whole source file
    uint64_t extractor_hash = 0;      // identity of the extract_* code that produced the rows
    uint64_t row_count = 0;           // readable (indexed) rows
    uint64_t unreadable_row_count = 0;
    uint64_t source_line_count = 0;   // non-blank lines considered (== Python `total`)
    uint64_t physical_line_count = 0; // total physical lines incl. blanks (last lineno); for incremental
    uint64_t build_id = 0;            // fnv1a64 of the serialized body — content-addressed, deterministic
    // v23: a family whose rows carry measured curves has a curve shard (<family>.curves.kidx);
    // curves_build_id is that shard's content hash, part of build_id, and the curve shard
    // names build_id back, so neither half pairs with another build's other half.
    bool has_curve_shard = false;
    uint64_t curves_build_id = 0;     // meaningful only when has_curve_shard
};

template <class Row>
struct Shard {
    ShardMeta meta;
    std::vector<Row> rows;
};

// ---- build (full or incremental) -------------------------------------------
// `prev` (optional): when non-null and the new file is an append-only extension of the shard's
// source (size grew, prefix hash matches), only the appended tail is parsed; otherwise a full
// rebuild. The result is byte-identical to a full rebuild either way ([incremental] test).
Shard<MosfetRow> build_mosfet_shard(const std::string& ndjson_path,
                                    const Shard<MosfetRow>* prev = nullptr);
Shard<DiodeRow> build_diode_shard(const std::string& ndjson_path,
                                  const Shard<DiodeRow>* prev = nullptr);
Shard<CapacitorRow> build_capacitor_shard(const std::string& ndjson_path,
                                          const Shard<CapacitorRow>* prev = nullptr);
Shard<ResistorRow> build_resistor_shard(const std::string& ndjson_path,
                                        const Shard<ResistorRow>* prev = nullptr);
Shard<ControllerRow> build_controller_shard(const std::string& ndjson_path,
                                            const Shard<ControllerRow>* prev = nullptr);
Shard<IgbtRow> build_igbt_shard(const std::string& ndjson_path, const Shard<IgbtRow>* prev = nullptr);
Shard<BjtRow> build_bjt_shard(const std::string& ndjson_path, const Shard<BjtRow>* prev = nullptr);
Shard<VaristorRow> build_varistor_shard(const std::string& ndjson_path,
                                        const Shard<VaristorRow>* prev = nullptr);
Shard<MagneticRow> build_magnetic_shard(const std::string& ndjson_path,
                                        const Shard<MagneticRow>* prev = nullptr);
Shard<AnalogRow> build_analog_shard(const std::string& ndjson_path,
                                    const Shard<AnalogRow>* prev = nullptr);
Shard<TimingRow> build_timing_shard(const std::string& ndjson_path,
                                    const Shard<TimingRow>* prev = nullptr);
Shard<ConnectorRow> build_connector_shard(const std::string& ndjson_path,
                                          const Shard<ConnectorRow>* prev = nullptr);

// ---- serialize / deserialize ----------------------------------------------
// v23 (owner 2026-11-15): a family with curves (mosfet, diode, capacitor, magnetic, connector)
// is TWO files: the base shard <family>.kidx (the scalar rows) and the curve shard
// <family>.curves.kidx (every row's measured curves, keyed by row index). write_shard writes
// both, read_*_shard reads both (native callers load curves eagerly), deserialize_*_shard reads
// the base alone and leaves every row's curves DETACHED (a curve read throws CurvesNotLoaded)
// until attach_curve_shard pairs the curve bytes — the browser path, which fetches the curve
// shard only when something needs curves.
void write_shard(const std::string& out_path, const Shard<MosfetRow>&);
void write_shard(const std::string& out_path, const Shard<DiodeRow>&);
void write_shard(const std::string& out_path, const Shard<CapacitorRow>&);
void write_shard(const std::string& out_path, const Shard<ResistorRow>&);
void write_shard(const std::string& out_path, const Shard<ControllerRow>&);
void write_shard(const std::string& out_path, const Shard<IgbtRow>&);
void write_shard(const std::string& out_path, const Shard<BjtRow>&);
void write_shard(const std::string& out_path, const Shard<VaristorRow>&);
void write_shard(const std::string& out_path, const Shard<MagneticRow>&);
void write_shard(const std::string& out_path, const Shard<AnalogRow>&);
void write_shard(const std::string& out_path, const Shard<TimingRow>&);
void write_shard(const std::string& out_path, const Shard<ConnectorRow>&);

// In-memory serialization (used by write_shard and by [determinism] bit-identity tests).
std::string serialize_shard(const Shard<MosfetRow>&);
std::string serialize_shard(const Shard<DiodeRow>&);
std::string serialize_shard(const Shard<CapacitorRow>&);
std::string serialize_shard(const Shard<ResistorRow>&);
std::string serialize_shard(const Shard<ControllerRow>&);
std::string serialize_shard(const Shard<IgbtRow>&);
std::string serialize_shard(const Shard<BjtRow>&);
std::string serialize_shard(const Shard<VaristorRow>&);
std::string serialize_shard(const Shard<MagneticRow>&);
std::string serialize_shard(const Shard<AnalogRow>&);
std::string serialize_shard(const Shard<TimingRow>&);
std::string serialize_shard(const Shard<ConnectorRow>&);

Shard<MosfetRow> read_mosfet_shard(const std::string& path);
Shard<DiodeRow> read_diode_shard(const std::string& path);
Shard<CapacitorRow> read_capacitor_shard(const std::string& path);
Shard<ResistorRow> read_resistor_shard(const std::string& path);
Shard<ControllerRow> read_controller_shard(const std::string& path);
Shard<IgbtRow> read_igbt_shard(const std::string& path);
Shard<BjtRow> read_bjt_shard(const std::string& path);
Shard<VaristorRow> read_varistor_shard(const std::string& path);
Shard<MagneticRow> read_magnetic_shard(const std::string& path);
Shard<AnalogRow> read_analog_shard(const std::string& path);
Shard<TimingRow> read_timing_shard(const std::string& path);
Shard<ConnectorRow> read_connector_shard(const std::string& path);

// Bytes that are not one whole, self-consistent shard throw ShardError, never a partial catalogue.
Shard<MosfetRow> deserialize_mosfet_shard(const std::string& bytes);
Shard<DiodeRow> deserialize_diode_shard(const std::string& bytes);
Shard<CapacitorRow> deserialize_capacitor_shard(const std::string& bytes);
Shard<ResistorRow> deserialize_resistor_shard(const std::string& bytes);
Shard<ControllerRow> deserialize_controller_shard(const std::string& bytes);
Shard<IgbtRow> deserialize_igbt_shard(const std::string& bytes);
Shard<BjtRow> deserialize_bjt_shard(const std::string& bytes);
Shard<VaristorRow> deserialize_varistor_shard(const std::string& bytes);
Shard<MagneticRow> deserialize_magnetic_shard(const std::string& bytes);
Shard<AnalogRow> deserialize_analog_shard(const std::string& bytes);
Shard<TimingRow> deserialize_timing_shard(const std::string& bytes);
Shard<ConnectorRow> deserialize_connector_shard(const std::string& bytes);

// The curve shard's path beside a base shard path: <x>.kidx -> <x>.curves.kidx.
std::string curve_shard_path(const std::string& base_path);

// The curve shard of a shard whose rows carry their curves (built, or read with curves). Throws
// CurvesNotLoaded for a base-only shard.
std::string serialize_curve_shard(const Shard<MosfetRow>&);
std::string serialize_curve_shard(const Shard<DiodeRow>&);
std::string serialize_curve_shard(const Shard<CapacitorRow>&);
std::string serialize_curve_shard(const Shard<MagneticRow>&);
std::string serialize_curve_shard(const Shard<ConnectorRow>&);

// Pair curve-shard bytes with a loaded base shard. Throws ShardError (and changes nothing) when the bytes
// are not a curve shard, are another format / family, or belong to another build of the base.
void attach_curve_shard(Shard<MosfetRow>&, const std::string& bytes);
void attach_curve_shard(Shard<DiodeRow>&, const std::string& bytes);
void attach_curve_shard(Shard<CapacitorRow>&, const std::string& bytes);
void attach_curve_shard(Shard<MagneticRow>&, const std::string& bytes);
void attach_curve_shard(Shard<ConnectorRow>&, const std::string& bytes);

// Staleness: size-first (the nightly append always changes size), hash as confirmation.
// Is this shard's cached content still usable? False only when the source bytes AND the
// extractor code both match what is running now. A shard built by older extract_* code is
// stale even for a byte-identical catalogue — otherwise a fix to an extractor silently has
// no effect until someone deletes the .kidx by hand (ABT #426).
bool shard_is_stale(const ShardMeta& meta, const std::string& ndjson_path);
// The same check, saying WHY the shard is stale (nullopt when it is fresh). The content hash
// is streamed in fixed chunks, so checking a multi-GB catalogue costs no multi-GB buffer.
std::optional<std::string> shard_stale_reason(const ShardMeta& meta,
                                              const std::string& ndjson_path);

// Identity of the extract_* code compiled into this binary (see kExtractorHash in
// Index.cpp). Exposed so tests can forge a shard from a different build.
uint64_t extractor_version();

}  // namespace kelvin
